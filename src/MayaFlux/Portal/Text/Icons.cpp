#include "Icons.hpp"

#include "FontFace.hpp"
#include "TypeFaceFoundry.hpp"
#include "TypeSetter.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <filesystem>

namespace MayaFlux::Portal::Text {

namespace {

    constexpr size_t k_icons = 11;

    /** A set of icons by the family that holds it, and where each of Icon lies in it. */
    struct IconSet {
        std::string_view family;
        std::array<uint32_t, k_icons> codepoints;
    };

    /** In order of preference. Codepoints are those of the fonts' own lists. */
    constexpr std::array<IconSet, 2> k_sets { {
        { "Material Design Icons", { 0xF040A, 0xF04DB, 0xF0143, 0xF0140, 0xF0156, 0xF03EB, 0xF01A3, 0xF0E47, 0xF01BE, 0xF05E7, 0xF0489 } },
        { "Material Symbols", { 0xE037, 0xE047, 0xE5CE, 0xE5CF, 0xE5CD, 0xF097, 0xE55C, 0xE925, 0xE89F, 0xF69B, 0xF74D } },
    } };

    const IconSet* g_set {};
    std::string g_looked;
    FontFace* g_face {}; ///< The font that g_set was found in, for pictures. Let go by forget_icon_font(), when FreeType is shut down.
    FT_Library g_library {}; ///< The FreeType that g_face is of

    /** Whether the font found is still there, FreeType not having been shut down and started again since. */
    [[nodiscard]] bool live()
    {
        const auto& foundry = TypeFaceFoundry::instance();
        if (g_set && (!foundry.is_initialized() || foundry.get_library() != g_library)) {
            forget_icon_font();
        }
        return g_set != nullptr;
    }

    /** Which of the sets a font file is, by family name, or k_sets.size(). */
    size_t set_of(const std::filesystem::path& file)
    {
        FontFace face;
        if (!face.load(file.string()) || !face.get_face()->family_name) {
            return k_sets.size();
        }
        const std::string_view family = face.get_face()->family_name;
        for (size_t i = 0; i < k_sets.size(); ++i) {
            if (family.starts_with(k_sets[i].family)) {
                return i;
            }
        }
        return k_sets.size();
    }

}

void forget_icon_font()
{
    if (g_face) {
        g_face->unload();
        delete g_face;
        g_face = nullptr;
    }
    g_set = nullptr;
    g_looked.clear();
}

bool load_icon_font(const std::string& directory)
{
    if (live() && g_looked == directory) {
        return true;
    }
    if (!g_set && g_looked == directory && TypeFaceFoundry::instance().get_library() == g_library) {
        return false;
    }
    if (!TypeFaceFoundry::instance().get_default_glyph_atlas()) {
        return false;
    }
    g_looked = directory;
    g_library = TypeFaceFoundry::instance().get_library();
    g_set = nullptr;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error)) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Icons: no directory '{}' (looked for in '{}'), views show words", directory,
            std::filesystem::absolute(directory, error).string());
        return false;
    }

    size_t best = k_sets.size();
    std::string chosen;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(directory, error)) {
        const auto extension = entry.path().extension().string();
        if (!entry.is_regular_file() || (extension != ".ttf" && extension != ".otf")) {
            continue;
        }
        if (const size_t found = set_of(entry.path()); found < best) {
            best = found;
            chosen = entry.path().string();
        }
    }
    if (best == k_sets.size() || !TypeFaceFoundry::instance().add_fallback_font(chosen)) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Icons: no known icon font in '{}', views show words", directory);
        return false;
    }
    auto face = std::make_unique<FontFace>();
    if (!face->load(chosen)) {
        return false;
    }
    g_face = face.release();
    g_library = TypeFaceFoundry::instance().get_library();
    g_set = &k_sets[best];
    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Icons from '{}' ({})", chosen, g_set->family);
    return true;
}

std::optional<std::string> icon(Icon which)
{
    if (!live()) {
        return std::nullopt;
    }
    return encode_utf8(g_set->codepoints[static_cast<size_t>(which)]);
}

std::optional<GlyphBitmap> icon_bitmap(Icon which, uint32_t size)
{
    if (!live() || !g_face->is_loaded() || size < 8 || size > 256) {
        return std::nullopt;
    }
    const FT_Face face = g_face->get_face();
    const FT_UInt glyph = FT_Get_Char_Index(face, g_set->codepoints[static_cast<size_t>(which)]);
    if (glyph == 0 || FT_Set_Pixel_Sizes(face, 0, size) != 0 || FT_Load_Glyph(face, glyph, FT_LOAD_RENDER | FT_LOAD_NO_HINTING) != 0) {
        return std::nullopt;
    }
    const FT_Bitmap& drawn = face->glyph->bitmap;
    GlyphBitmap out;
    out.width = size;
    out.height = size;
    out.coverage.assign(static_cast<size_t>(size) * size, 0);
    const int32_t left = (static_cast<int32_t>(size) - static_cast<int32_t>(drawn.width)) / 2;
    const int32_t top = (static_cast<int32_t>(size) - static_cast<int32_t>(drawn.rows)) / 2;
    for (uint32_t y = 0; y < drawn.rows; ++y) {
        for (uint32_t x = 0; x < drawn.width; ++x) {
            const int32_t at_x = left + static_cast<int32_t>(x);
            const int32_t at_y = top + static_cast<int32_t>(y);
            if (at_x >= 0 && at_y >= 0 && at_x < static_cast<int32_t>(size) && at_y < static_cast<int32_t>(size)) {
                out.coverage[static_cast<size_t>(at_y) * size + static_cast<size_t>(at_x)] = drawn.buffer[y * static_cast<uint32_t>(drawn.pitch) + x];
            }
        }
    }
    return out;
}

std::string icon_or(Icon which, std::string_view word)
{
    auto text = icon(which);
    return text ? std::move(*text) : std::string(word);
}

} // namespace MayaFlux::Portal::Text
