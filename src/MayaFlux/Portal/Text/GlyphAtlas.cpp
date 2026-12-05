#include "GlyphAtlas.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <utf8proc.h>

namespace MayaFlux::Portal::Text {

namespace {
    constexpr uint32_t k_pad = 1;
    constexpr uint32_t k_largest_added = 2048;
    constexpr uint32_t k_largest_atlas = 16384;
    constexpr uint32_t k_private_first = 0xE000;
    constexpr uint32_t k_private_last = 0xF8FF;
}

GlyphAtlas::GlyphAtlas(FontFace& face, uint32_t pixel_size, uint32_t atlas_size)
    : m_face(face)
    , m_pixel_size(pixel_size)
    , m_atlas_size(atlas_size)
{
    m_texture = std::make_unique<Kakshya::TextureContainer>(
        atlas_size, atlas_size, Portal::Graphics::ImageFormat::R8);

    FT_Set_Pixel_Sizes(m_face.get_face(), 0, m_pixel_size);
}

const GlyphMetrics* GlyphAtlas::get_or_rasterize(FT_UInt glyph_index)
{
    return get_or_rasterize_from(m_face, glyph_index);
}

const GlyphMetrics* GlyphAtlas::get_or_rasterize(FT_ULong codepoint)
{
    if (const auto added = m_added.find(static_cast<uint32_t>(codepoint)); added != m_added.end()) {
        return &added->second.metrics;
    }

    if (!m_face.is_loaded()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "GlyphAtlas::get_or_rasterize: FontFace not loaded");
        return nullptr;
    }

    if (const FT_UInt idx = FT_Get_Char_Index(m_face.get_face(), codepoint); idx != 0) {
        return get_or_rasterize_from(m_face, idx);
    }

    for (FontFace* fallback : m_fallbacks) {
        if (!fallback || !fallback->is_loaded()) {
            continue;
        }
        if (const FT_UInt idx = FT_Get_Char_Index(fallback->get_face(), codepoint); idx != 0) {
            return get_or_rasterize_from(*fallback, idx);
        }
    }

    MF_WARN(Journal::Component::Portal, Journal::Context::API,
        "GlyphAtlas: no glyph for codepoint U+{:04X} in primary or {} fallback face(s)",
        static_cast<uint32_t>(codepoint), m_fallbacks.size());
    return nullptr;
}

const GlyphMetrics* GlyphAtlas::get_or_rasterize_from(FontFace& face, FT_UInt glyph_index)
{
    auto& face_cache = m_cache[&face];
    if (auto it = face_cache.find(glyph_index); it != face_cache.end()) {
        return &it->second;
    }

    if (!rasterize(face, glyph_index)) {
        return nullptr;
    }

    return &m_cache.at(&face).at(glyph_index);
}

uint32_t GlyphAtlas::add_glyph(GlyphBitmap bitmap, std::optional<uint32_t> codepoint)
{
    const uint32_t w = bitmap.width;
    const uint32_t h = bitmap.height;
    if (w == 0 || h == 0 || w > k_largest_added || h > k_largest_added
        || bitmap.coverage.size() != static_cast<size_t>(w) * h) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "GlyphAtlas::add_glyph: {}x{} with {} values is not a glyph",
            w, h, bitmap.coverage.size());
    }

    if (!codepoint) {
        for (uint32_t at = k_private_first; at <= k_private_last && !codepoint; ++at) {
            const bool in_face = m_face.is_loaded() && FT_Get_Char_Index(m_face.get_face(), at) != 0;
            const bool in_fallback = std::ranges::any_of(m_fallbacks, [at](const FontFace* face) {
                return face && face->is_loaded() && FT_Get_Char_Index(face->get_face(), at) != 0;
            });
            if (!in_face && !in_fallback && !has_glyph(at)) {
                codepoint = at;
            }
        }
        if (!codepoint) {
            error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "GlyphAtlas::add_glyph: no private use codepoint is free");
        }
    } else if (!utf8proc_codepoint_valid(static_cast<utf8proc_int32_t>(*codepoint)) || has_glyph(*codepoint)) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "GlyphAtlas::add_glyph: U+{:04X} cannot take a glyph", *codepoint);
    }

    GlyphMetrics metrics;
    metrics.width = w;
    metrics.height = h;
    if (bitmap.bearing) {
        metrics.bearing_x = bitmap.bearing->x;
        metrics.bearing_y = bitmap.bearing->y;
    } else {
        metrics.bearing_x = 1;
        metrics.bearing_y = static_cast<int32_t>(ascender())
            - (static_cast<int32_t>(line_height()) - static_cast<int32_t>(h)) / 2;
    }
    metrics.advance_x = bitmap.advance.value_or(static_cast<int32_t>(w) + 2 * metrics.bearing_x);

    auto at = claim(w, h);
    while (!at) {
        if (m_atlas_size >= k_largest_atlas) {
            error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "GlyphAtlas::add_glyph: no room for {}x{}", w, h);
        }
        grow();
        at = claim(w, h);
    }

    blit(bitmap.coverage.data(), w, *at, metrics);
    m_added.emplace(*codepoint, Added { .coverage = std::move(bitmap.coverage), .metrics = metrics });
    m_dirty = true;
    return *codepoint;
}

std::optional<std::pair<uint32_t, uint32_t>> GlyphAtlas::claim(uint32_t width, uint32_t height)
{
    uint32_t x = m_cursor_x;
    uint32_t y = m_cursor_y;
    uint32_t shelf = m_shelf_height;
    if (x + width + k_pad > m_atlas_size) {
        x = 0;
        y += shelf + k_pad;
        shelf = 0;
    }
    if (width + k_pad > m_atlas_size || y + height + k_pad > m_atlas_size) {
        return std::nullopt;
    }
    m_cursor_x = x + width + k_pad;
    m_cursor_y = y;
    m_shelf_height = std::max(shelf, height);
    return std::pair { x, y };
}

void GlyphAtlas::blit(const uint8_t* source, size_t pitch, std::pair<uint32_t, uint32_t> at, GlyphMetrics& metrics)
{
    const std::span<uint8_t> pixels = m_texture->pixel_bytes(0);
    for (uint32_t row = 0; row < metrics.height; ++row) {
        std::memcpy(pixels.data() + static_cast<size_t>(at.second + row) * m_atlas_size + at.first,
            source + row * pitch, metrics.width);
    }

    const float inv = 1.F / static_cast<float>(m_atlas_size);
    metrics.uv_x0 = static_cast<float>(at.first) * inv;
    metrics.uv_y0 = static_cast<float>(at.second) * inv;
    metrics.uv_x1 = static_cast<float>(at.first + metrics.width) * inv;
    metrics.uv_y1 = static_cast<float>(at.second + metrics.height) * inv;
}

void GlyphAtlas::add_fallback(FontFace& face)
{
    m_fallbacks.push_back(&face);
}

[[nodiscard]] uint32_t GlyphAtlas::line_height() const
{
    FT_Face face = m_face.get_face();
    if (!face || face->size == nullptr) {
        return m_pixel_size;
    }
    const int32_t h = (face->size->metrics.ascender - face->size->metrics.descender) >> 6;
    return h > 0 ? static_cast<uint32_t>(h) : m_pixel_size;
}

[[nodiscard]] uint32_t GlyphAtlas::ascender() const
{
    FT_Face face = m_face.get_face();
    if (!face || face->size == nullptr)
        return m_pixel_size;
    const int32_t a = face->size->metrics.ascender >> 6;
    return a > 0 ? static_cast<uint32_t>(a) : m_pixel_size;
}

void GlyphAtlas::grow()
{
    const uint32_t new_size = m_atlas_size * 2;

    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "GlyphAtlas: growing {}x{} -> {}x{} (pixel_size={})",
        m_atlas_size, m_atlas_size, new_size, new_size, m_pixel_size);

    struct CachedGlyph {
        FontFace* face;
        FT_UInt glyph_index;
    };

    std::vector<CachedGlyph> cached;
    for (const auto& [face, glyphs] : m_cache) {
        for (const auto& glyph_entry : glyphs) {
            cached.push_back({ face, glyph_entry.first });
        }
    }

    m_atlas_size = new_size;
    m_texture = std::make_unique<Kakshya::TextureContainer>(
        new_size, new_size, Portal::Graphics::ImageFormat::R8);

    m_cursor_x = 0;
    m_cursor_y = 0;
    m_shelf_height = 0;
    m_cache.clear();

    for (auto& [codepoint, added] : m_added) {
        if (const auto at = claim(added.metrics.width, added.metrics.height)) {
            blit(added.coverage.data(), added.metrics.width, *at, added.metrics);
        }
    }

    for (const auto& c : cached) {
        rasterize(*c.face, c.glyph_index);
    }

    m_dirty = true;
}

bool GlyphAtlas::rasterize(FontFace& face_ref, FT_UInt glyph_index)
{
    FT_Face face = face_ref.get_face();

    if (const FT_Error err = FT_Set_Pixel_Sizes(face, 0, m_pixel_size); err != 0) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "FT_Set_Pixel_Sizes({}) failed: {}", m_pixel_size, static_cast<int>(err));
        return false;
    }

    if (const FT_Error err = FT_Load_Glyph(face, glyph_index, FT_LOAD_RENDER); err != 0) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "FT_Load_Glyph({}) failed: {}", glyph_index, static_cast<int>(err));
        return false;
    }

    const FT_Bitmap* bmp = &face->glyph->bitmap;
    uint32_t gw = bmp->width;
    uint32_t gh = bmp->rows;

    auto at = claim(gw, gh);
    if (!at) {
        grow();

        // grow() re-rasterized every previously cached glyph, possibly from
        // other faces, which overwrites face->glyph in between; reload
        // this glyph before placing it in the now-larger atlas.
        if (const FT_Error err = FT_Set_Pixel_Sizes(face, 0, m_pixel_size); err != 0) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::API,
                "FT_Set_Pixel_Sizes({}) failed after growth: {}", m_pixel_size, static_cast<int>(err));
            return false;
        }
        if (const FT_Error err = FT_Load_Glyph(face, glyph_index, FT_LOAD_RENDER); err != 0) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::API,
                "FT_Load_Glyph({}) failed after growth: {}", glyph_index, static_cast<int>(err));
            return false;
        }

        bmp = &face->glyph->bitmap;
        gw = bmp->width;
        gh = bmp->rows;

        at = claim(gw, gh);
        if (!at) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::API,
                "GlyphAtlas still full after growth to {}x{} at pixel_size={}",
                m_atlas_size, m_atlas_size, m_pixel_size);
            return false;
        }
    }

    if (m_texture->pixel_bytes(0).empty()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "GlyphAtlas: TextureContainer pixel_bytes returned empty span");
        return false;
    }

    GlyphMetrics m;
    m.bearing_x = face->glyph->bitmap_left;
    m.bearing_y = face->glyph->bitmap_top;
    m.width = gw;
    m.height = gh;
    m.advance_x = static_cast<int32_t>(face->glyph->advance.x >> 6);
    m.face = &face_ref;
    m.glyph_index = glyph_index;

    blit(bmp->buffer, static_cast<size_t>(std::abs(bmp->pitch)), *at, m);
    m_cache[&face_ref].emplace(glyph_index, m);

    m_dirty = true;
    return true;
}

} // namespace MayaFlux::Portal::Text
