#include "VertexAccess.hpp"

#include "VertexFormats.hpp"

#include "MayaFlux/Kakshya/Utils/DataUtils.hpp"
#include "MayaFlux/Transitive/Facet/Accessor.hpp"

namespace MayaFlux::Kakshya {

namespace {

    constexpr size_t k_vertex_bytes = sizeof(Vertex);

    // Canonical field layout: vec3 pos(12) | vec4 color(16) | float scalar(4) | vec2 uv(8) | vec3 normal(12) | vec4 tangent(16) | uint group(4)
    // Channel slot -> (offset, size)
    constexpr std::array<std::pair<size_t, size_t>, 7> k_channel_layout { {
        { 0, 12 }, // vec3  position
        { 12, 16 }, // vec4  color
        { 28, 4 }, // float scalar
        { 32, 8 }, // vec2  uv
        { 40, 12 }, // vec3  normal
        { 52, 16 }, // vec4  tangent
        { 68, 4 }, // uint  group
    } };

    /**
     * Returns (data pointer, element count, element size in bytes) for a channel variant.
     * Element size is the sizeof of the stored type, not the canonical field size.
     */
    struct ChannelView {
        const uint8_t* ptr;
        size_t count;
        size_t element_bytes;
    };

    ChannelView channel_view(const DataVariant& v)
    {
        return std::visit([](const auto& vec) -> ChannelView {
            using V = typename std::decay_t<decltype(vec)>::value_type;
            if (vec.empty())
                return { .ptr = nullptr, .count = 0, .element_bytes = sizeof(V) };
            return {
                reinterpret_cast<const uint8_t*>(vec.data()),
                vec.size(),
                sizeof(V)
            };
        },
            v);
    }

    void assemble_vertices(
        std::span<const DataVariant> channels,
        size_t count,
        const VertexAccessConfig& cfg,
        float slot24_default,
        std::byte* dst)
    {
        const glm::vec4 default_tangent(cfg.default_tangent, 1.0F);
        const void* defaults[7] = {
            nullptr,
            &cfg.default_color,
            &slot24_default,
            &cfg.default_uv,
            &cfg.default_normal,
            &default_tangent,
            &cfg.default_group,
        };

        for (size_t i = 0; i < count; ++i) {
            std::byte* v = dst + i * k_vertex_bytes;
            for (size_t s = 0; s < k_channel_layout.size(); ++s) {
                auto [dst_off, dst_sz] = k_channel_layout[s];
                if (s < channels.size()) {
                    auto cv = channel_view(channels[s]);
                    // copy min(src element size, dst field size) bytes, zero-pad remainder
                    const size_t copy_sz = std::min(cv.element_bytes, dst_sz);
                    std::memcpy(v + dst_off, cv.ptr + i * cv.element_bytes, copy_sz);
                    if (copy_sz < dst_sz) {
                        std::memset(v + dst_off + copy_sz, 0, dst_sz - copy_sz);
                        if ((s == 1 || s == 5) && copy_sz == sizeof(glm::vec3)) {
                            const float opaque = 1.0F;
                            std::memcpy(v + dst_off + copy_sz, &opaque, sizeof(float));
                        }
                    }
                } else {
                    std::memcpy(v + dst_off, defaults[s], dst_sz);
                }
            }
        }
    }

} // namespace

std::optional<VertexAccess> as_vertex_access(
    std::span<const DataVariant> channels,
    const VertexAccessConfig& config)
{
    return as_point_vertex_access(channels, config);
}

std::optional<VertexAccess> as_point_vertex_access(
    std::span<const DataVariant> channels,
    const VertexAccessConfig& config)
{
    if (channels.empty()) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_point_vertex_access: no channels supplied");
        return std::nullopt;
    }

    // Zero-copy path: single uint8_t channel of N whole records is already interleaved.
    if (channels.size() == 1) {
        if (const auto* b = std::get_if<std::vector<uint8_t>>(&channels[0])) {
            if (b->size() % k_vertex_bytes != 0) {
                MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
                    "as_point_vertex_access: uint8_t byte count {} not a multiple of {}",
                    b->size(), k_vertex_bytes);
                return std::nullopt;
            }
            const auto count = static_cast<uint32_t>(b->size() / k_vertex_bytes);
            auto layout = VertexLayout::for_points();
            layout.vertex_count = count;
            return VertexAccess { .data_ptr = b->data(), .byte_count = b->size(), .layout = layout };
        }
    }

    const size_t count = channel_view(channels[0]).count;
    if (count == 0) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_point_vertex_access: position channel (slot 0) is empty or unsupported");
        return std::nullopt;
    }

    VertexAccess va;
    va.conversion_buffer.resize(count * k_vertex_bytes);
    assemble_vertices(channels, count, config, config.default_size,
        va.conversion_buffer.data());
    va.data_ptr = va.conversion_buffer.data();
    va.byte_count = va.conversion_buffer.size();
    va.layout = VertexLayout::for_points();
    va.layout.vertex_count = static_cast<uint32_t>(count);
    return va;
}

std::optional<VertexAccess> as_line_vertex_access(
    std::span<const DataVariant> channels,
    const VertexAccessConfig& config)
{
    if (channels.empty()) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_line_vertex_access: no channels supplied");
        return std::nullopt;
    }

    if (channels.size() == 1) {
        if (const auto* b = std::get_if<std::vector<uint8_t>>(&channels[0])) {
            if (b->size() % k_vertex_bytes != 0) {
                MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
                    "as_line_vertex_access: uint8_t byte count {} not a multiple of {}",
                    b->size(), k_vertex_bytes);
                return std::nullopt;
            }
            const auto count = static_cast<uint32_t>(b->size() / k_vertex_bytes);
            auto layout = VertexLayout::for_lines();
            layout.vertex_count = count;
            return VertexAccess { .data_ptr = b->data(), .byte_count = b->size(), .layout = layout };
        }
    }

    const size_t count = channel_view(channels[0]).count;
    if (count == 0) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_line_vertex_access: position channel (slot 0) is empty or unsupported");
        return std::nullopt;
    }

    VertexAccess va;
    va.conversion_buffer.resize(count * k_vertex_bytes);
    assemble_vertices(channels, count, config, config.default_thickness,
        va.conversion_buffer.data());
    va.data_ptr = va.conversion_buffer.data();
    va.byte_count = va.conversion_buffer.size();
    va.layout = VertexLayout::for_lines();
    va.layout.vertex_count = static_cast<uint32_t>(count);
    return va;
}

std::optional<VertexAccess> as_mesh_vertex_access(
    std::span<const DataVariant> channels,
    const VertexAccessConfig& config)
{
    if (channels.empty()) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_mesh_vertex_access: no channels supplied");
        return std::nullopt;
    }

    if (channels.size() == 1) {
        if (const auto* b = std::get_if<std::vector<uint8_t>>(&channels[0])) {
            if (b->size() % k_vertex_bytes != 0) {
                MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
                    "as_mesh_vertex_access: uint8_t byte count {} not a multiple of {}",
                    b->size(), k_vertex_bytes);
                return std::nullopt;
            }
            const auto count = static_cast<uint32_t>(b->size() / k_vertex_bytes);
            auto layout = VertexLayout::for_meshes();
            layout.vertex_count = count;
            return VertexAccess { .data_ptr = b->data(), .byte_count = b->size(), .layout = layout };
        }
    }

    const size_t count = channel_view(channels[0]).count;
    if (count == 0) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_mesh_vertex_access: position channel (slot 0) is empty or unsupported");
        return std::nullopt;
    }

    VertexAccess va;
    va.conversion_buffer.resize(count * k_vertex_bytes);
    assemble_vertices(channels, count, config, config.default_weight,
        va.conversion_buffer.data());
    va.data_ptr = va.conversion_buffer.data();
    va.byte_count = va.conversion_buffer.size();
    va.layout = VertexLayout::for_meshes();
    va.layout.vertex_count = static_cast<uint32_t>(count);
    return va;
}

} // namespace MayaFlux::Kakshya

namespace MayaFlux {

namespace {

    using Kakshya::Vertex;
    using Kakshya::VertexAccess;

    constexpr size_t k_page = 256;
    constexpr size_t k_step = 64;

    bool canonical(const std::optional<VertexAccess>& access)
    {
        return access && access->layout.stride_bytes == sizeof(Vertex)
            && access->layout.find_word_offset(Kakshya::DataModality::VERTEX_POSITIONS_3D) == 0U;
    }

    /** The stretch of vertices the records are of, read once for all of them when the tree is refreshed. */
    struct VertexPage {
        std::function<std::optional<VertexAccess>(size_t, size_t)> read;
        size_t first {};
        std::optional<std::vector<Vertex>> held;
        bool shaping {}; ///< The records are being made and take their shape from any vertex

        static size_t count_of(const std::optional<VertexAccess>& access)
        {
            return canonical(access) ? access->layout.vertex_count : 0;
        }

        [[nodiscard]] size_t count() const { return count_of(read(0, 0)); }

        [[nodiscard]] std::vector<Vertex> copy(size_t from, size_t most) const
        {
            const auto access = read(from, most);
            std::vector<Vertex> out(canonical(access) && access->data_ptr ? std::min(most, access->byte_count / sizeof(Vertex)) : 0);
            if (!out.empty())
                std::memcpy(out.data(), access->data_ptr, out.size() * sizeof(Vertex));
            return out;
        }

        [[nodiscard]] std::optional<Vertex> at(size_t record) const
        {
            if (shaping)
                return Vertex {};
            if (held)
                return record < held->size() ? std::optional((*held)[record]) : std::nullopt;
            const auto one = copy(first + record, 1);
            return one.empty() ? std::nullopt : std::optional(one.front());
        }
    };

    /** All of a few, and otherwise in steps, so that a count that keeps changing seldom remakes the records. */
    size_t records_for(size_t count)
    {
        return count <= k_step ? count : std::min(k_page, (count + k_step - 1) / k_step * k_step);
    }

    /** Show the numbers of a float or a vector to three digits, so that several fit a cell. */
    template <typename... T>
    void shorten(Accessor& value)
    {
        const auto show = [&value]<typename Held>(const Access<Held>* access) {
            if (!access)
                return;
            value.set_codec(
                [read = access->read] {
                    const auto now = read();
                    if (!now)
                        return std::string {};
                    if constexpr (std::is_same_v<Held, float>) {
                        return std::format("{:.3g}", *now);
                    } else {
                        std::string out;
                        for (glm::length_t i = 0; i < Held::length(); ++i)
                            out += std::format("{}{:.3g}", i ? " " : "", (*now)[i]);
                        return out;
                    }
                },
                {});
        };
        (show(value.as<T>()), ...);
    }

    AccessorTree records_of(const std::shared_ptr<VertexPage>& page)
    {
        AccessorTree out { .name = std::string(Reflect::short_type_name<Vertex>()) };
        const auto access = page->read(0, 0);
        const size_t records = records_for(VertexPage::count_of(access));
        out.stale = [page, records] { return records_for(page->count()) != records; };
        out.remake = [page] { return records_of(page); };
        out.sources.push_back({ .refresh = [page] { page->held = page->copy(page->first, k_page); },
            .release = [page] { page->held.reset(); } });
        if (records == 0)
            return out;

        if (records == k_page) {
            out.add(accessor<uint32_t>([page]() -> std::optional<uint32_t> { return static_cast<uint32_t>(page->first); },
                        [page](const uint32_t& wanted) {
                            const size_t count = page->count();
                            page->first = std::min<size_t>(wanted, count - std::min(count, k_page));
                        },
                        "from vertex"))
                .key
                = FacetMember<&VertexPage::first>::id();
        }

        const auto& fields = access->layout.attributes;
        const auto varying = std::ranges::find(fields, offsetof(Vertex, scalar), &Kakshya::VertexAttributeLayout::offset_in_vertex);
        page->shaping = true;
        for (size_t record = 0; record < records; ++record) {
            auto& vertex = out.trees.emplace_back(members(
                Access<Vertex> { .read = [page, record] { return page->at(record); }, .write = {} }, std::format("+{}", record)));
            for (auto& value : vertex.values) {
                shorten<float, glm::vec2, glm::vec3, glm::vec4>(value);
                if (value.key == FacetMember<&Vertex::scalar>::id() && varying != fields.end() && !varying->name.empty())
                    value.name = varying->name;
            }
        }
        page->shaping = false;
        return out;
    }

}

AccessorTree vertex_members(std::function<std::optional<VertexAccess>()> read)
{
    return vertex_members([read = std::move(read)](size_t first, size_t count) {
        auto access = read();
        if (!access)
            return access;
        const size_t whole = canonical(access) && access->data_ptr ? access->byte_count / sizeof(Vertex) : 0;
        const size_t from = std::min(first, whole);
        access->layout.vertex_count = static_cast<uint32_t>(whole);
        access->byte_count = std::min(count, whole - from) * sizeof(Vertex);
        if (whole > 0)
            access->data_ptr = static_cast<const std::byte*>(access->data_ptr) + from * sizeof(Vertex);
        return access;
    });
}

AccessorTree vertex_members(std::function<std::optional<VertexAccess>(size_t, size_t)> read)
{
    return records_of(std::make_shared<VertexPage>(VertexPage { .read = std::move(read), .held = {} }));
}

} // namespace MayaFlux
