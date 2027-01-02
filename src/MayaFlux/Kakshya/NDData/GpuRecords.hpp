#pragma once

#include "GpuDataFormat.hpp"

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

#include <glm/gtc/quaternion.hpp>

/**
 * @file GpuRecords.hpp
 * @brief Described structs as an array of structs in a storage buffer.
 */

namespace MayaFlux::Kakshya {

namespace detail {

    /** @brief What a member is on the device, or nothing for one that has no form there. */
    template <typename T>
    struct GpuRecordCell {
        static constexpr bool is = false;
    };

    /** @brief A member kept as it is. */
    template <typename T>
        requires std::same_as<T, glm::vec2> || std::same_as<T, glm::vec3> || std::same_as<T, glm::vec4>
        || std::same_as<T, glm::mat4> || std::same_as<T, glm::uvec2>
    struct GpuRecordCell<T> {
        static constexpr bool is = true;
        using type = T;
        static T to(const T& value) { return value; }
        static T from(const T& value) { return value; }
    };

    template <typename T>
        requires std::is_floating_point_v<T>
    struct GpuRecordCell<T> {
        static constexpr bool is = true;
        using type = float;
        static float to(T value) { return static_cast<float>(value); }
        static T from(float value) { return static_cast<T>(value); }
    };

    template <typename T>
        requires std::is_integral_v<T> && (sizeof(T) <= 4)
    struct GpuRecordCell<T> {
        static constexpr bool is = true;
        using type = std::conditional_t<std::is_signed_v<T>, int32_t, uint32_t>;
        static type to(T value) { return static_cast<type>(value); }
        static T from(type value) { return static_cast<T>(value); }
    };

    /** @brief A 64-bit whole number as its low word and its high word. */
    template <typename T>
        requires std::is_integral_v<T> && (sizeof(T) == 8)
    struct GpuRecordCell<T> {
        static constexpr bool is = true;
        using type = glm::uvec2;
        static type to(T value)
        {
            const auto bits = static_cast<uint64_t>(value);
            return { static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32U) };
        }
        static T from(const type& value) { return static_cast<T>(static_cast<uint64_t>(value.x) | (static_cast<uint64_t>(value.y) << 32U)); }
    };

    template <typename T>
        requires std::is_enum_v<T>
    struct GpuRecordCell<T> {
        using Number = GpuRecordCell<std::underlying_type_t<T>>;
        static constexpr bool is = true;
        using type = typename Number::type;
        static type to(T value) { return Number::to(static_cast<std::underlying_type_t<T>>(value)); }
        static T from(const type& value) { return static_cast<T>(Number::from(value)); }
    };

    /** @brief A rotation as x, y, z and w. */
    template <>
    struct GpuRecordCell<glm::quat> {
        static constexpr bool is = true;
        using type = glm::vec4;
        static type to(const glm::quat& value) { return { value.x, value.y, value.z, value.w }; }
        static glm::quat from(const type& value) { return { value.w, value.x, value.y, value.z }; }
    };

    template <typename T>
    struct GpuRecordMember {
        using Cell = GpuRecordCell<T>;
        static constexpr uint32_t count = 0;
        static const T& at(const T& value, size_t) { return value; }
        static T& at(T& value, size_t) { return value; }
    };

    template <typename T, size_t Count>
    struct GpuRecordMember<std::array<T, Count>> {
        using Cell = GpuRecordCell<T>;
        static constexpr uint32_t count = Count;
        static const T& at(const std::array<T, Count>& value, size_t i) { return value[i]; }
        static T& at(std::array<T, Count>& value, size_t i) { return value[i]; }
    };

    /** @brief Call visit(member, field) for each member of T that has a form on the device, field counting those alone. */
    template <Reflect::Described T, typename Visit>
    void each_gpu_member(Visit&& visit)
    {
        size_t field = 0;
        const auto one = [&]<typename Member>(const Member& member) {
            if constexpr (GpuRecordMember<typename Member::value_type>::Cell::is) {
                visit(member, field++);
            }
        };
        std::apply([&](const auto&... members) { (one(members), ...); }, Reflect::Generated::Description<T>::members());
    }

}

/**
 * @brief How a described struct lies in a storage buffer, and how a shader declares it.
 *
 * Members keep their names and their order:
 * - float, glm::vec2, glm::vec3, glm::vec4, glm::mat4 and glm::uvec2 as they are, and a double as a float;
 * - bool, whole numbers of up to 32 bits and enums as int or uint, and those of 64 bits as a uvec2, low word first;
 * - glm::quat as a vec4 of x, y, z and w;
 * - a std::array of any of these as an array.
 *
 * Members of any other type, such as text, lists and nested structs, are not in the buffer.
 */
template <Reflect::Described T>
[[nodiscard]] const GpuRecordLayout& gpu_record_layout()
{
    static const GpuRecordLayout layout = [] {
        std::vector<GpuRecordField> fields;
        detail::each_gpu_member<T>([&]<typename Member>(const Member& member, size_t) {
            using Held = detail::GpuRecordMember<typename Member::value_type>;
            fields.push_back({ .name = member.name, .format = gpu_data_format_v<typename Held::Cell::type>, .count = Held::count });
        });
        return gpu_record_layout(Reflect::short_type_name<T>('<'), std::move(fields));
    }();
    return layout;
}

/** @brief Structs as the bytes of a storage buffer that holds an array of them. See gpu_record_layout. */
template <Reflect::Described T>
[[nodiscard]] std::vector<std::byte> pack_gpu_records(std::span<const T> records)
{
    const auto& layout = gpu_record_layout<T>();
    std::vector<std::byte> out(records.size() * layout.stride);
    detail::each_gpu_member<T>([&]<typename Member>(const Member& member, size_t field) {
        using Held = detail::GpuRecordMember<typename Member::value_type>;
        using Value = typename Held::Cell::type;
        const size_t align = gpu_data_format_align(gpu_data_format_v<Value>);
        const size_t step = (sizeof(Value) + align - 1) / align * align;
        for (size_t row = 0; row < records.size(); ++row) {
            for (size_t i = 0; i < std::max<size_t>(Held::count, 1); ++i) {
                const Value value = Held::Cell::to(Held::at(member.get(records[row]), i));
                std::memcpy(out.data() + row * layout.stride + layout.fields[field].offset + i * step, &value, sizeof(Value));
            }
        }
    });
    return out;
}

/**
 * @brief Give structs the members that a storage buffer holds of them. Members that are not in it keep what they have.
 * @return False, and nothing is changed, when there are fewer bytes than the records take.
 */
template <Reflect::Described T>
[[nodiscard]] bool unpack_gpu_records(std::span<const std::byte> bytes, std::span<T> records)
{
    const auto& layout = gpu_record_layout<T>();
    if (bytes.size() < records.size() * layout.stride) {
        return false;
    }
    detail::each_gpu_member<T>([&]<typename Member>(const Member& member, size_t field) {
        using Held = detail::GpuRecordMember<typename Member::value_type>;
        using Value = typename Held::Cell::type;
        const size_t align = gpu_data_format_align(gpu_data_format_v<Value>);
        const size_t step = (sizeof(Value) + align - 1) / align * align;
        for (size_t row = 0; row < records.size(); ++row) {
            for (size_t i = 0; i < std::max<size_t>(Held::count, 1); ++i) {
                Value value {};
                std::memcpy(&value, bytes.data() + row * layout.stride + layout.fields[field].offset + i * step, sizeof(Value));
                Held::at(member.get(records[row]), i) = Held::Cell::from(value);
            }
        }
    });
    return true;
}

}
