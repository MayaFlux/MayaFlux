#include "SpatialAccess.hpp"

namespace MayaFlux::Kakshya {

namespace {

    /**
     * @brief Spread an attribute's values over every vertex of the frame.
     * @return One value per vertex, or an empty vector when the attribute holds another
     *         type than T or its size does not match its scope.
     */
    template <typename T>
    std::vector<T> per_vertex(const SpatialData& frame, const SpatialAttribute& attribute)
    {
        const auto* values = std::get_if<std::vector<T>>(&attribute.values);
        if (!values) {
            return {};
        }

        const size_t count = std::views::transform(frame.vertices, &Vertex::position).size();
        const bool curves = !frame.vertex_counts_per_curve.empty();

        const SpatialScope scope = (attribute.scope == SpatialScope::Uniform && !curves)
            ? SpatialScope::Constant
            : attribute.scope;

        if (scope == SpatialScope::Varying) {
            return values->size() == count ? *values : std::vector<T> {};
        }

        if (scope == SpatialScope::Constant) {
            return values->size() == 1 ? std::vector<T>(count, values->front()) : std::vector<T> {};
        }

        if (values->size() != frame.vertex_counts_per_curve.size()) {
            return {};
        }

        std::vector<T> spread;
        spread.reserve(count);
        for (size_t curve = 0; curve < values->size(); ++curve) {
            const auto length = static_cast<size_t>(std::max(frame.vertex_counts_per_curve[curve], 0));
            spread.insert(spread.end(), length, (*values)[curve]);
        }
        return spread.size() == count ? spread : std::vector<T> {};
    }

    const SpatialAttribute* find_attribute(const SpatialData& frame, std::string_view name)
    {
        const auto it = std::ranges::find_if(frame.attributes,
            [name](const SpatialAttribute& attribute) { return attribute.name == name; });
        return it == frame.attributes.end() ? nullptr : &*it;
    }

    /** @brief The layout's entry for the column at @p offset, or nullptr when it is not listed. */
    const VertexAttributeLayout* listed_column(const VertexLayout& layout, size_t offset)
    {
        const auto it = std::ranges::find(layout.attributes, offset, &VertexAttributeLayout::offset_in_vertex);
        return it == layout.attributes.end() ? nullptr : &*it;
    }

    template <typename T>
    void write_field(std::byte* records, size_t index, size_t offset, const T& value)
    {
        std::memcpy(records + index * sizeof(Vertex) + offset, &value, sizeof(T));
    }

    template <typename T>
    T read_field(const Vertex& vertex, size_t offset)
    {
        T value;
        std::memcpy(&value, reinterpret_cast<const std::byte*>(&vertex) + offset, sizeof(T));
        return value;
    }

    /**
     * @brief Write the named attribute into one column of every record.
     * @tparam Field Type of the column in Vertex.
     * @tparam Held  Type the attribute holds. A vec3 for a vec4 column is given a w of 1.
     * @return Whether the frame has the attribute and it fits.
     */
    template <typename Field, typename Held = Field>
    bool write_column(const SpatialData& frame, std::string_view name, size_t offset, std::byte* records)
    {
        const auto* attribute = find_attribute(frame, name);
        if (!attribute) {
            return false;
        }

        const auto values = per_vertex<Held>(frame, *attribute);
        for (size_t i = 0; i < values.size(); ++i) {
            if constexpr (std::is_same_v<Field, Held>) {
                write_field(records, i, offset, values[i]);
            } else {
                write_field(records, i, offset, Field(values[i], 1.0F));
            }
        }
        return !values.empty();
    }

    /**
     * @brief Write every attribute that fits the frame into its column.
     * @return A layout entry for each column written.
     */
    std::vector<VertexAttributeLayout> write_attribute_columns(const SpatialData& frame, std::byte* records)
    {
        std::vector<VertexAttributeLayout> written;
        const auto add = [&written](DataModality modality, size_t offset, std::string name) {
            written.push_back({ .component_modality = modality,
                .offset_in_vertex = static_cast<uint32_t>(offset),
                .name = std::move(name) });
        };

        if (write_column<glm::vec4>(frame, "color", offsetof(Vertex, color), records)) {
            add(DataModality::VERTEX_COLORS_RGBA, offsetof(Vertex, color), "color");
        } else if (write_column<glm::vec4, glm::vec3>(frame, "color", offsetof(Vertex, color), records)) {
            add(DataModality::VERTEX_COLORS_RGB, offsetof(Vertex, color), "color");
        }

        if (write_column<float>(frame, "scalar", offsetof(Vertex, scalar), records)) {
            add(DataModality::SCALAR_F32, offsetof(Vertex, scalar), "scalar");
        } else if (write_column<float>(frame, "width", offsetof(Vertex, scalar), records)) {
            add(DataModality::SCALAR_F32, offsetof(Vertex, scalar), "width");
        }

        if (write_column<glm::vec2>(frame, "uv", offsetof(Vertex, uv), records)) {
            add(DataModality::TEXTURE_COORDS_2D, offsetof(Vertex, uv), "uv");
        }
        if (write_column<glm::vec3>(frame, "normal", offsetof(Vertex, normal), records)) {
            add(DataModality::VERTEX_NORMALS_3D, offsetof(Vertex, normal), "normal");
        }

        if (write_column<glm::vec4>(frame, "tangent", offsetof(Vertex, tangent), records)) {
            add(DataModality::VERTEX_TANGENTS_4D, offsetof(Vertex, tangent), "tangent");
        } else if (write_column<glm::vec4, glm::vec3>(frame, "tangent", offsetof(Vertex, tangent), records)) {
            add(DataModality::VERTEX_TANGENTS_3D, offsetof(Vertex, tangent), "tangent");
        }

        if (write_column<uint32_t>(frame, "group", offsetof(Vertex, group), records)) {
            add(DataModality::SCALAR_U32, offsetof(Vertex, group), "group");
        }

        return written;
    }

} // namespace

std::optional<VertexAccess> as_spatial_vertex_access(
    const SpatialData& frame,
    const VertexAccessConfig& config)
{
    const size_t count = frame.vertices.size();
    if (count == 0) {
        return std::nullopt;
    }

    const bool curves = !frame.vertex_counts_per_curve.empty();

    VertexAccess access;
    access.conversion_buffer.resize(count * sizeof(Vertex));
    auto* records = reinterpret_cast<std::byte*>(access.conversion_buffer.data());
    std::memcpy(records, frame.vertices.data(), count * sizeof(Vertex));

    const auto written = write_attribute_columns(frame, records);
    const auto fall_back = [&](size_t offset, const auto& value) {
        if (listed_column(frame.layout, offset)
            || std::ranges::contains(written, offset, &VertexAttributeLayout::offset_in_vertex)) {
            return;
        }
        for (size_t i = 0; i < count; ++i) {
            write_field(records, i, offset, value);
        }
    };

    fall_back(offsetof(Vertex, color), config.default_color);
    fall_back(offsetof(Vertex, scalar), curves ? config.default_thickness : config.default_size);
    fall_back(offsetof(Vertex, uv), config.default_uv);
    fall_back(offsetof(Vertex, normal), config.default_normal);
    fall_back(offsetof(Vertex, tangent), glm::vec4(config.default_tangent, 1.0F));
    fall_back(offsetof(Vertex, group), config.default_group);

    access.data_ptr = access.conversion_buffer.data();
    access.byte_count = access.conversion_buffer.size();
    access.layout = curves ? VertexLayout::for_lines() : VertexLayout::for_points();
    access.layout.vertex_count = static_cast<uint32_t>(count);
    return access;
}

void fill_spatial_columns(SpatialData& frame)
{
    auto* records = reinterpret_cast<std::byte*>(frame.vertices.data());
    for (auto& column : write_attribute_columns(frame, records)) {
        std::erase_if(frame.layout.attributes,
            [&column](const auto& held) { return held.offset_in_vertex == column.offset_in_vertex; });
        frame.layout.attributes.push_back(std::move(column));
        frame.layout.stride_bytes = sizeof(Vertex);
    }
}

std::vector<SpatialAttribute> spatial_attributes(const SpatialData& frame)
{
    auto attributes = frame.attributes;

    const auto add = [&]<typename T>(std::string name, size_t offset) {
        if (find_attribute(frame, name)) {
            return;
        }
        std::vector<T> values;
        values.reserve(frame.vertices.size());
        for (const Vertex& vertex : frame.vertices) {
            values.push_back(read_field<T>(vertex, offset));
        }
        attributes.push_back({ .name = std::move(name),
            .scope = SpatialScope::Varying,
            .values = DataVariant { std::move(values) } });
    };

    for (const auto& column : frame.layout.attributes) {
        switch (column.offset_in_vertex) {
        case offsetof(Vertex, color):
            if (column.component_modality == DataModality::VERTEX_COLORS_RGB) {
                add.template operator()<glm::vec3>("color", offsetof(Vertex, color));
            } else {
                add.template operator()<glm::vec4>("color", offsetof(Vertex, color));
            }
            break;
        case offsetof(Vertex, scalar):
            if (!find_attribute(frame, "scalar") && !find_attribute(frame, "width")) {
                add.template operator()<float>(column.name == "width" ? "width" : "scalar", offsetof(Vertex, scalar));
            }
            break;
        case offsetof(Vertex, uv):
            add.template operator()<glm::vec2>("uv", offsetof(Vertex, uv));
            break;
        case offsetof(Vertex, normal):
            add.template operator()<glm::vec3>("normal", offsetof(Vertex, normal));
            break;
        case offsetof(Vertex, tangent):
            if (column.component_modality == DataModality::VERTEX_TANGENTS_3D) {
                add.template operator()<glm::vec3>("tangent", offsetof(Vertex, tangent));
            } else {
                add.template operator()<glm::vec4>("tangent", offsetof(Vertex, tangent));
            }
            break;
        case offsetof(Vertex, group):
            add.template operator()<uint32_t>("group", offsetof(Vertex, group));
            break;
        default:
            break;
        }
    }

    return attributes;
}

Vertex blend_spatial_columns(
    const VertexLayout& layout,
    Vertex into,
    std::span<const std::pair<const Vertex*, float>> sources)
{
    const auto blend = [&]<typename T>(size_t offset) {
        T sum(0.0F);
        for (const auto& [vertex, weight] : sources) {
            sum += read_field<T>(*vertex, offset) * weight;
        }
        std::memcpy(reinterpret_cast<std::byte*>(&into) + offset, &sum, sizeof(T));
    };

    for (const auto& column : layout.attributes) {
        switch (column.offset_in_vertex) {
        case offsetof(Vertex, color):
            blend.template operator()<glm::vec4>(offsetof(Vertex, color));
            break;
        case offsetof(Vertex, scalar):
            blend.template operator()<float>(offsetof(Vertex, scalar));
            break;
        case offsetof(Vertex, uv):
            blend.template operator()<glm::vec2>(offsetof(Vertex, uv));
            break;
        case offsetof(Vertex, normal):
            blend.template operator()<glm::vec3>(offsetof(Vertex, normal));
            break;
        case offsetof(Vertex, tangent):
            blend.template operator()<glm::vec4>(offsetof(Vertex, tangent));
            break;
        default:
            break;
        }
    }

    return into;
}

bool spatial_widths_are_extents(const SpatialData& frame)
{
    const auto fits = [&frame](std::string_view name) {
        const auto* attribute = find_attribute(frame, name);
        return attribute && !per_vertex<float>(frame, *attribute).empty();
    };

    if (fits("scalar")) {
        return false;
    }
    if (fits("width")) {
        return true;
    }
    const auto* column = listed_column(frame.layout, offsetof(Vertex, scalar));
    return column && column->name == "width";
}

std::vector<uint32_t> spatial_cluster_ids(const SpatialData& frame)
{
    if (const auto* attribute = find_attribute(frame, "cluster")) {
        if (auto ids = per_vertex<uint32_t>(frame, *attribute); !ids.empty()) {
            return ids;
        }
    }
    return std::vector<uint32_t>(std::views::transform(frame.vertices, &Vertex::position).size(), 0U);
}

} // namespace MayaFlux::Kakshya
