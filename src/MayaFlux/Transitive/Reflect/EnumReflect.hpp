#pragma once

#include <bit>

#if __has_include("magic_enum/magic_enum.hpp")
#include "magic_enum/magic_enum.hpp"
#elif __has_include("magic_enum.hpp")
#include "magic_enum.hpp"
#else
#error "magic_enum.hpp not found"
#endif

namespace MayaFlux::Reflect {

/**
 * @brief Convert string to lowercase
 */
inline std::string to_lowercase(std::string_view str)
{
    std::string result;
    result.reserve(str.size());
    std::ranges::transform(str, std::back_inserter(result),
        [](char c) { return std::tolower(c); });
    return result;
}

/**
 * @brief Convert string to uppercase
 */
inline std::string to_uppercase(std::string_view str)
{
    std::string result;
    result.reserve(str.size());
    std::ranges::transform(str, std::back_inserter(result),
        [](char c) { return std::toupper(c); });
    return result;
}

/**
 * @brief Universal enum to lowercase string converter using magic_enum
 * @tparam EnumType Any enum type
 * @param value Enum value to convert
 * @return Lowercase string representation of the enum
 */
template <typename EnumType>
std::string enum_to_lowercase_string(EnumType value) noexcept
{
    auto name = magic_enum::enum_name(value);
    return to_lowercase(name);
}

/**
 * @brief Universal enum to string converter using magic_enum (original case)
 * @tparam EnumType Any enum type
 * @param value Enum value to convert
 * @return String representation of the enum
 */
template <typename EnumType>
constexpr std::string_view enum_to_string(EnumType value) noexcept
{
    return magic_enum::enum_name(value);
}

/**
 * @brief Universal case-insensitive string to enum converter using magic_enum
 * @tparam EnumType Any enum type
 * @param str String to convert (case-insensitive)
 * @return Optional enum value if valid, nullopt otherwise
 */
template <typename EnumType>
std::optional<EnumType> string_to_enum_case_insensitive(std::string_view str) noexcept
{
    return magic_enum::enum_cast<EnumType>(str, magic_enum::case_insensitive);
}

/**
 * @brief Universal string to enum converter using magic_enum (exact case match)
 * @tparam EnumType Any enum type
 * @param str String to convert
 * @return Optional enum value if valid, nullopt otherwise
 */
template <typename EnumType>
constexpr std::optional<EnumType> string_to_enum(std::string_view str) noexcept
{
    return magic_enum::enum_cast<EnumType>(str);
}

/**
 * @brief Get all enum values as lowercase strings
 * @tparam EnumType Any enum type
 * @return Vector of all enum value names in lowercase
 */
template <typename EnumType>
std::vector<std::string> get_enum_names_lowercase() noexcept
{
    auto names = magic_enum::enum_names<EnumType>();
    std::vector<std::string> lowercase_names;
    lowercase_names.reserve(names.size());

    for (const auto& name : names) {
        lowercase_names.push_back(to_lowercase(name));
    }

    return lowercase_names;
}

/**
 * @brief Whether the enumerators of E can be listed.
 *
 * False for an enum whose values all lie outside magic_enum's range. The
 * functions below do not compile for such an enum.
 */
template <typename EnumType>
inline constexpr bool is_enum_listable = magic_enum::detail::is_reflected_v<EnumType, magic_enum::detail::subtype_v<EnumType>>;

/**
 * @brief Get all enum values as strings (original case)
 * @tparam EnumType Any enum type
 * @return Vector of all enum value names
 */
template <typename EnumType>
constexpr auto get_enum_names() noexcept
{
    return magic_enum::enum_names<EnumType>();
}

/**
 * @brief Get all enum values
 * @tparam EnumType Any enum type
 * @return Array of all enum values
 */
template <typename EnumType>
constexpr auto get_enum_values() noexcept
{
    return magic_enum::enum_values<EnumType>();
}

/**
 * @brief Validate if string is a valid enum value (case-insensitive)
 * @tparam EnumType Any enum type
 * @param str String to validate
 * @return True if string represents a valid enum value
 */
template <typename EnumType>
bool is_valid_enum_string_case_insensitive(std::string_view str) noexcept
{
    return string_to_enum_case_insensitive<EnumType>(str).has_value();
}

/**
 * @brief Get enum count
 * @tparam EnumType Any enum type
 * @return Number of enum values
 */
template <typename EnumType>
constexpr size_t enum_count() noexcept
{
    return magic_enum::enum_count<EnumType>();
}

/**
 * @brief Convert string to enum with exception on failure (case-insensitive)
 * @tparam EnumType Any enum type
 * @param str String to convert
 * @param context Optional context for error message
 * @return Enum value
 * @throws std::invalid_argument if string is not valid enum
 */
template <typename EnumType>
EnumType string_to_enum_or_throw_case_insensitive(std::string_view str,
    std::string_view context = "")
{
    auto result = string_to_enum_case_insensitive<EnumType>(str);
    if (!result.has_value()) {
        std::string error_msg = "Invalid enum value: '" + std::string(str) + "'";
        if (!context.empty()) {
            error_msg += " for " + std::string(context);
        }

        error_msg += ". Valid values are: ";
        auto names = get_enum_names_lowercase<EnumType>();
        for (size_t i = 0; i < names.size(); ++i) {
            if (i > 0)
                error_msg += ", ";
            error_msg += names[i];
        }

        throw std::invalid_argument(error_msg);
    }
    return *result;
}

/** @brief An enum whose values are bits that combine, as one declared with MF_BITMASK_OPERATORS. */
template <typename E>
concept FlagSet = std::is_enum_v<E> && requires(E flags) { any_flag(flags); };

/** @brief The enum a vector holds, as `type`. Empty for anything else. */
template <typename T>
struct SequencedEnum { };

template <typename E, typename A>
    requires std::is_enum_v<E>
struct SequencedEnum<std::vector<E, A>> {
    using type = E;
};

/** @brief A vector of an enum whose enumerators can be listed. */
template <typename T>
concept EnumSequence = requires { typename SequencedEnum<T>::type; }
    && is_enum_listable<typename SequencedEnum<T>::type>;

/**
 * @brief The enumerators of E that can each be chosen, and how many there are.
 *
 * Every one of a plain enum. For a FlagSet only those of a single bit, so
 * neither the empty set nor a named combination is among them.
 */
template <typename E>
    requires std::is_enum_v<E>
[[nodiscard]] constexpr auto enum_choices() noexcept
{
    constexpr auto all = get_enum_values<E>();
    std::array<E, all.size()> choices {};
    size_t count = 0;
    for (const E value : all) {
        if constexpr (FlagSet<E>) {
            using U = std::make_unsigned_t<std::underlying_type_t<E>>;
            if (!std::has_single_bit(static_cast<U>(value)))
                continue;
        }
        choices[count++] = value;
    }
    return std::pair { choices, count };
}

/**
 * @struct EnumByte
 * @brief Stores a scoped enum in its underlying integer type.
 *
 * Use as a struct field to keep one byte per enum value while the field
 * still accepts the scoped enum directly, so callers write
 * `.method = EnergyMethod::RMS` with no cast. Reads convert back to the
 * scoped enum implicitly. Integers do not convert to the wrapper, so an
 * out-of-range or wrong-family value cannot be stored by accident.
 *
 * For a flag enum, one declared with MF_BITMASK_OPERATORS, the literal 0
 * also converts and means no flags, so `.mods = 0` stays valid. Any other
 * integer, and any non-constant integer, is a compile error.
 *
 * @tparam E A scoped enumeration type.
 */
template <typename E>
    requires std::is_enum_v<E>
struct EnumByte {
    using enum_type = E;
    using underlying_type = std::underlying_type_t<E>;

    /** @brief Holds the zero value. */
    constexpr EnumByte() noexcept = default;

    /** @brief Stores @p value in its underlying integer type. */
    constexpr EnumByte(E value) noexcept
        : raw(static_cast<underlying_type>(value))
    {
    }

    /** @brief Accepts the literal 0 as the empty flag set; flag enums only. */
    consteval EnumByte(int zero)
        requires requires(E flags) { any_flag(flags); }
        : raw(zero == 0 ? underlying_type {} : throw std::invalid_argument("EnumByte accepts only the literal 0 as an integer"))
    {
    }

    /** @brief Converts back to the scoped enum. */
    constexpr operator E() const noexcept { return static_cast<E>(raw); }

    /** Underlying integer storage. */
    underlying_type raw {};
};

namespace detail {

    /** @brief The enum behind a type that stores one. */
    template <typename T>
    struct EnumValue {
        using type = T;
    };

    template <typename E>
    struct EnumValue<EnumByte<E>> {
        using type = E;
    };

} // namespace detail

/** @brief The enum an EnumByte stores, and any other type unchanged. */
template <typename T>
using enum_value_t = typename detail::EnumValue<T>::type;

/** @brief A type that stores an enum as something else, as EnumByte does. */
template <typename T>
concept EnumStorage = !std::same_as<enum_value_t<T>, T>;

}
