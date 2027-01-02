#pragma once

#include <glm/glm.hpp>

namespace MayaFlux::Kakshya {

/**
 * @enum GpuDataFormat
 * @brief GPU data formats with explicit precision levels
 */
enum class GpuDataFormat : uint8_t {
    FLOAT32, ///< 32-bit float (standard GPU)
    VEC2_F32, ///< glm::vec2 (32-bit components)
    VEC3_F32, ///< glm::vec3 (32-bit components), not a sampled image format
    VEC4_F32, ///< glm::vec4 (32-bit components)

    FLOAT64, ///< 64-bit double (audio precision)
    VEC2_F64, ///< glm::dvec2 (64-bit components)
    VEC3_F64, ///< glm::dvec3 (64-bit components)
    VEC4_F64, ///< glm::dvec4 (64-bit components)

    INT32,
    UINT32,

    UINT8, ///< uint8_t, R8 / RGBA8 texel data
    UINT16, ///< uint16_t, R16F raw half-float storage, packed formats

    MAT4_F32, ///< glm::mat4 (column-major), not a sampled image format

    VEC2_U32, ///< glm::uvec2: a 64-bit value as low word (x) and high word (y), not a sampled image format
};

/**
 * @brief Byte size of one element of a GpuDataFormat.
 *
 * Single authoritative source for format sizing. Used by TextureAccess,
 * ShaderSpec, and any other system that needs to derive byte counts from
 * GpuDataFormat without duplicating the switch.
 *
 * @param fmt GpuDataFormat value.
 * @return Byte size of one element, or 0 for unrecognised formats.
 */
MAYAFLUX_API size_t gpu_data_format_bytes(GpuDataFormat fmt) noexcept;

/**
 * @brief Base alignment in bytes of one element, following std430 rules.
 *
 * Differs from gpu_data_format_bytes for three-component vectors, which
 * align as four.
 *
 * @param fmt GpuDataFormat value.
 * @return Alignment in bytes, or 0 for unrecognised formats.
 */
MAYAFLUX_API size_t gpu_data_format_align(GpuDataFormat fmt) noexcept;

/**
 * @brief Number of scalar components in one element of a GpuDataFormat.
 *
 * @param fmt GpuDataFormat value.
 * @return 1 for scalars, 2 to 4 for vectors, 16 for MAT4_F32, 0 for unrecognised formats.
 */
MAYAFLUX_API size_t gpu_data_format_components(GpuDataFormat fmt) noexcept;

/**
 * @struct GpuBlockLayout
 * @brief Member offsets and total size of a block of GpuDataFormat fields.
 */
struct GpuBlockLayout {
    std::vector<uint32_t> offsets;
    uint32_t size {};
};

/**
 * @brief Lay out fields in declaration order under std430 rules.
 *
 * Each offset is the running end rounded up to the field's alignment, and the
 * size is the end rounded up to the widest alignment, never less than four.
 * This is the layout Vulkan applies to push constant blocks, which the GLSL
 * path leaves to the compiler and the SPIR-V path must state itself.
 *
 * @param fields Field formats in declaration order.
 * @return One offset per field. Unrecognised formats take no space and
 *         report the current end as their offset.
 */
MAYAFLUX_API GpuBlockLayout gpu_block_layout(std::span<const GpuDataFormat> fields);

/**
 * @struct GpuRecordField
 * @brief One member of a struct as a shader reads it.
 */
struct GpuRecordField {
    std::string_view name;
    GpuDataFormat format { GpuDataFormat::FLOAT32 };
    /** Elements of an array, 0 for a member that is not one. */
    uint32_t count { 0 };
    /** Bytes from the start of the record. */
    uint32_t offset { 0 };
};

/**
 * @struct GpuRecordLayout
 * @brief A struct as an array of it lies in a storage buffer, under std430 rules.
 */
struct GpuRecordLayout {
    /** Name of the struct in a shader. */
    std::string_view name;
    std::vector<GpuRecordField> fields;
    /** Bytes from one record to the next. */
    uint32_t stride { 0 };
    uint32_t alignment { 0 };
};

/**
 * @brief Place the fields of a record in declaration order under std430 rules.
 * @param name Name of the struct. The characters must outlive the layout.
 * @param fields Names, formats and counts. Their offsets are filled in.
 */
[[nodiscard]] MAYAFLUX_API GpuRecordLayout gpu_record_layout(std::string_view name, std::vector<GpuRecordField> fields);

/**
 * @brief Maps a C++ type to its GpuDataFormat.
 *
 * Specialised for float, double, int32_t, uint32_t, uint8_t, uint16_t,
 * glm::vec2/3/4, glm::dvec2/3/4, glm::mat4 and glm::uvec2. Unspecialised types have no
 * `value` member.
 */
template <typename T>
struct gpu_data_format_of { };

template <>
struct gpu_data_format_of<float> {
    static constexpr GpuDataFormat value = GpuDataFormat::FLOAT32;
};

template <>
struct gpu_data_format_of<glm::vec2> {
    static constexpr GpuDataFormat value = GpuDataFormat::VEC2_F32;
};

template <>
struct gpu_data_format_of<glm::vec3> {
    static constexpr GpuDataFormat value = GpuDataFormat::VEC3_F32;
};

template <>
struct gpu_data_format_of<glm::vec4> {
    static constexpr GpuDataFormat value = GpuDataFormat::VEC4_F32;
};

template <>
struct gpu_data_format_of<double> {
    static constexpr GpuDataFormat value = GpuDataFormat::FLOAT64;
};

template <>
struct gpu_data_format_of<glm::dvec2> {
    static constexpr GpuDataFormat value = GpuDataFormat::VEC2_F64;
};

template <>
struct gpu_data_format_of<glm::dvec3> {
    static constexpr GpuDataFormat value = GpuDataFormat::VEC3_F64;
};

template <>
struct gpu_data_format_of<glm::dvec4> {
    static constexpr GpuDataFormat value = GpuDataFormat::VEC4_F64;
};

template <>
struct gpu_data_format_of<int32_t> {
    static constexpr GpuDataFormat value = GpuDataFormat::INT32;
};

template <>
struct gpu_data_format_of<uint32_t> {
    static constexpr GpuDataFormat value = GpuDataFormat::UINT32;
};

template <>
struct gpu_data_format_of<uint8_t> {
    static constexpr GpuDataFormat value = GpuDataFormat::UINT8;
};

template <>
struct gpu_data_format_of<uint16_t> {
    static constexpr GpuDataFormat value = GpuDataFormat::UINT16;
};

template <>
struct gpu_data_format_of<glm::mat4> {
    static constexpr GpuDataFormat value = GpuDataFormat::MAT4_F32;
};

template <>
struct gpu_data_format_of<glm::uvec2> {
    static constexpr GpuDataFormat value = GpuDataFormat::VEC2_U32;
};

/**
 * @concept GpuFormatElement
 * @brief A type with a GpuDataFormat mapping.
 *
 * Wider than DataVariantElement: includes int32_t and the double precision
 * glm types, which DataVariant cannot hold.
 */
template <typename T>
concept GpuFormatElement = requires {
    { gpu_data_format_of<std::remove_cvref_t<T>>::value } -> std::convertible_to<GpuDataFormat>;
};

/**
 * @brief The GpuDataFormat of a GpuFormatElement type.
 */
template <GpuFormatElement T>
inline constexpr GpuDataFormat gpu_data_format_v = gpu_data_format_of<std::remove_cvref_t<T>>::value;

/**
 * @brief One value of any GpuDataFormat.
 *
 * Alternatives follow GpuDataFormat order, so the active index is the
 * format. Construct with the exact type; an untyped literal is ambiguous.
 */
using GpuValue = std::variant<
    float, glm::vec2, glm::vec3, glm::vec4,
    double, glm::dvec2, glm::dvec3, glm::dvec4,
    int32_t, uint32_t,
    uint8_t, uint16_t,
    glm::mat4,
    glm::uvec2>;

namespace detail {

    template <size_t... I>
    constexpr bool gpu_value_follows_format_order(std::index_sequence<I...>)
    {
        return ((gpu_data_format_of<std::variant_alternative_t<I, GpuValue>>::value == static_cast<GpuDataFormat>(I)) && ...);
    }

} // namespace detail

static_assert(detail::gpu_value_follows_format_order(std::make_index_sequence<std::variant_size_v<GpuValue>> {}));

/**
 * @brief The GpuDataFormat of the value held.
 */
[[nodiscard]] inline GpuDataFormat gpu_value_format(const GpuValue& value) noexcept
{
    return static_cast<GpuDataFormat>(value.index());
}

/**
 * @brief Copies the held value's bytes into out, unconverted.
 *
 * @param value Source value.
 * @param out Destination, at least gpu_data_format_bytes(gpu_value_format(value)).
 * @return Bytes written, or 0 if out is too small.
 */
MAYAFLUX_API size_t gpu_value_write(const GpuValue& value, std::span<std::byte> out) noexcept;

/**
 * @brief Writes scalar components into out as one element of dst.
 *
 * Each component is converted to the component type of dst. Integer
 * destinations saturate and map NaN to zero.
 *
 * @param dst Destination format.
 * @param components Source components, in element order (column-major for MAT4_F32).
 * @param out Destination bytes, at least gpu_data_format_bytes(dst).
 * @return False, with out untouched, if the component count does not equal
 *         gpu_data_format_components(dst) or out is too small.
 */
MAYAFLUX_API bool pack_gpu_components(
    GpuDataFormat dst,
    std::span<const double> components,
    std::span<std::byte> out) noexcept;

/**
 * @brief Writes a typed value into out as one element of dst.
 *
 * The value's component count must equal that of dst, so a glm::vec3 packs
 * into VEC3_F32 or VEC3_F64 but not into FLOAT32.
 *
 * @param dst Destination format.
 * @param value Source value.
 * @param out Destination bytes, at least gpu_data_format_bytes(dst).
 * @return False if the component counts differ or out is too small.
 */
template <GpuFormatElement T>
[[nodiscard]] bool pack_gpu_value(
    GpuDataFormat dst,
    const T& value,
    std::span<std::byte> out) noexcept
{
    using V = std::remove_cvref_t<T>;

    std::array<double, 16> components {};
    size_t count = 0;

    if constexpr (ArithmeticData<V>) {
        components[count++] = static_cast<double>(value);
    } else if constexpr (GlmMatrixType<V>) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                components[count++] = static_cast<double>(value[c][r]);
            }
        }
    } else {
        for (int i = 0; i < static_cast<int>(glm_component_count<V>()); ++i) {
            components[count++] = static_cast<double>(value[i]);
        }
    }

    return pack_gpu_components(dst, std::span<const double>(components.data(), count), out);
}

} // namespace MayaFlux::Kakshya
