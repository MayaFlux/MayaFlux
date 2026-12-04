#pragma once

#include "EnumReflect.hpp"

#include <charconv>

namespace MayaFlux::Reflect {

/** @brief Why text did not decode: malformed, the wrong number of values, or no such value. */
enum class TextError { Invalid, Cardinality, Unsupported };

/**
 * @brief Parse whitespace separated finite numbers.
 * @return The values, or std::nullopt for any malformed or non-finite token.
 */
template <typename T>
    requires(std::is_integral_v<T> || std::is_floating_point_v<T>)
[[nodiscard]] std::optional<std::vector<T>> parse_numbers(std::string_view source)
{
    const auto whitespace = [](char value) {
        return value == ' ' || value == '\t' || value == '\n' || value == '\r';
    };

    std::vector<T> values;
    const char* current = source.data();
    const char* end = current + source.size();
    while (current != end) {
        while (current != end && whitespace(*current))
            ++current;
        if (current == end)
            break;

        const bool positive_sign = *current == '+';
        if (positive_sign)
            ++current;

        T value {};
        const auto [next, status] = std::from_chars(current, end, value);
        if ((positive_sign && (current == end || *current == '+' || *current == '-'))
            || status != std::errc {} || next == current
            || (std::is_floating_point_v<T> && !std::isfinite(value))
            || (next != end && !whitespace(*next))) {
            return std::nullopt;
        }
        values.push_back(value);
        current = next;
    }
    return values;
}

/**
 * @brief Parse exactly N whitespace separated finite numbers.
 * @param error Receives Invalid for a malformed token and Cardinality for a wrong count.
 */
template <typename T, size_t N>
[[nodiscard]] std::optional<std::array<T, N>> parse_tuple(std::string_view source,
    TextError& error)
{
    const auto values = parse_numbers<T>(source);
    if (!values) {
        error = TextError::Invalid;
        return std::nullopt;
    }
    if (values->size() != N) {
        error = TextError::Cardinality;
        return std::nullopt;
    }
    std::array<T, N> result;
    std::ranges::copy(*values, result.begin());
    return result;
}

/**
 * @brief Conversion of authored text to one value type.
 *
 * Any text leaf can use it: a document attribute, a delimited cell, a
 * command argument. Specialize for a type that needs another spelling.
 * A specialization provides extent (expected component count, 0 when not
 * numeric) and decode(source, value, error).
 */
template <typename T>
struct TextCodec { };

template <typename T>
    requires((std::is_integral_v<T> || std::is_floating_point_v<T>)
        && !std::same_as<T, bool>)
struct TextCodec<T> {
    static constexpr size_t extent = 1;

    static bool decode(std::string_view source, T& value, TextError& error)
    {
        const auto decoded = parse_tuple<T, 1>(source, error);
        if (!decoded)
            return false;
        value = (*decoded)[0];
        return true;
    }
};

template <>
struct TextCodec<bool> {
    static constexpr size_t extent = 1;

    static bool decode(std::string_view source, bool& value, TextError& error)
    {
        if (source == "true" || source == "1") {
            value = true;
            return true;
        }
        if (source == "false" || source == "0") {
            value = false;
            return true;
        }
        error = TextError::Invalid;
        return false;
    }
};

template <>
struct TextCodec<std::string> {
    static constexpr size_t extent = 0;

    static bool decode(std::string_view source, std::string& value, TextError&)
    {
        value = source;
        return true;
    }
};

template <typename T>
    requires(std::is_enum_v<T> && !FlagSet<T>)
struct TextCodec<T> {
    static constexpr size_t extent = 0;

    static bool decode(std::string_view source, T& value, TextError& error)
    {
        const auto decoded = string_to_enum<T>(source);
        if (!decoded) {
            error = TextError::Unsupported;
            return false;
        }
        value = *decoded;
        return true;
    }
};

namespace detail {

    /** @brief Call @p take on each whitespace separated token until it answers false. */
    template <typename Take>
    [[nodiscard]] bool each_token(std::string_view source, Take&& take)
    {
        constexpr std::string_view space = " \t\r\n";
        for (size_t at = source.find_first_not_of(space); at != std::string_view::npos;
            at = source.find_first_not_of(space, at)) {
            const size_t end = std::min<size_t>(source.find_first_of(space, at), source.size());
            if (!take(source.substr(at, end - at)))
                return false;
            at = end;
        }
        return true;
    }

}

/**
 * @brief Flags: whitespace separated enumerator names, combined. An empty source is no flags.
 */
template <FlagSet T>
struct TextCodec<T> {
    static constexpr size_t extent = 0;

    static bool decode(std::string_view source, T& value, TextError& error)
    {
        T bits {};
        const bool read = detail::each_token(source, [&bits](std::string_view token) {
            const auto flag = string_to_enum<T>(token);
            if (flag)
                bits |= *flag;
            return flag.has_value();
        });
        if (!read) {
            error = TextError::Unsupported;
            return false;
        }
        value = bits;
        return true;
    }
};

/**
 * @brief A sequence of enumerators: every whitespace separated name is one element.
 */
template <typename E>
    requires(std::is_enum_v<E> && is_enum_listable<E>)
struct TextCodec<std::vector<E>> {
    static constexpr size_t extent = 0;
    static constexpr bool sequence = true;

    static bool decode(std::string_view source, std::vector<E>& value, TextError& error)
    {
        std::vector<E> decoded;
        const bool read = detail::each_token(source, [&decoded](std::string_view token) {
            const auto element = string_to_enum<E>(token);
            if (element)
                decoded.push_back(*element);
            return element.has_value();
        });
        if (!read) {
            error = TextError::Unsupported;
            return false;
        }
        value = std::move(decoded);
        return true;
    }
};

/**
 * @brief A sequence of numbers: every whitespace separated token is one element.
 *
 * Marked with sequence so diagnostics speak of groups.
 */
template <typename T>
    requires((std::is_integral_v<T> || std::is_floating_point_v<T>)
        && !std::same_as<T, bool>)
struct TextCodec<std::vector<T>> {
    static constexpr size_t extent = 1;
    static constexpr bool sequence = true;

    static bool decode(std::string_view source, std::vector<T>& value, TextError& error)
    {
        auto decoded = parse_numbers<T>(source);
        if (!decoded) {
            error = TextError::Invalid;
            return false;
        }
        value = std::move(*decoded);
        return true;
    }
};

/**
 * @brief A GLM vector as whitespace separated finite components, one per component.
 */
template <GlmVectorType T>
struct TextCodec<T> {
    static constexpr size_t extent = glm_component_count<T>();

    static bool decode(std::string_view source, T& value, TextError& error)
    {
        using Scalar = typename T::value_type;
        constexpr size_t count = glm_component_count<T>();
        const auto decoded = parse_tuple<Scalar, count>(source, error);
        if (!decoded)
            return false;
        for (size_t i = 0; i < count; ++i)
            value[static_cast<glm::length_t>(i)] = (*decoded)[i];
        return true;
    }
};

/**
 * @brief A sequence of GLM vectors: numbers are read in groups of the vector's component count.
 *
 * Reports Cardinality when the number of values is not a multiple of the
 * component count. An empty source gives an empty sequence.
 */
template <GlmVectorType T>
struct TextCodec<std::vector<T>> {
    static constexpr size_t extent = glm_component_count<T>();
    static constexpr bool sequence = true;

    static bool decode(std::string_view source, std::vector<T>& value, TextError& error)
    {
        using Scalar = typename T::value_type;
        constexpr size_t count = glm_component_count<T>();
        const auto numbers = parse_numbers<Scalar>(source);
        if (!numbers) {
            error = TextError::Invalid;
            return false;
        }
        if (numbers->size() % count != 0) {
            error = TextError::Cardinality;
            return false;
        }
        std::vector<T> decoded(numbers->size() / count);
        for (size_t i = 0; i < decoded.size(); ++i) {
            for (size_t j = 0; j < count; ++j)
                decoded[i][static_cast<glm::length_t>(j)] = (*numbers)[i * count + j];
        }
        value = std::move(decoded);
        return true;
    }
};

template <typename T>
concept TextDecodable = requires(std::string_view source, T& value, TextError& error) {
    { TextCodec<T>::decode(source, value, error) } -> std::same_as<bool>;
};

template <TextDecodable T>
struct TextCodec<std::optional<T>> {
    static constexpr size_t extent = TextCodec<T>::extent;

    static bool decode(std::string_view source, std::optional<T>& value,
        TextError& error)
    {
        T decoded = value.value_or(T {});
        if (!TextCodec<T>::decode(source, decoded, error))
            return false;
        value = std::move(decoded);
        return true;
    }
};

}
