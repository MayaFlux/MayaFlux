#pragma once

#include "pch_minimal.h"

#include <glm/fwd.hpp>

/**
 * @def MF_BITMASK_OPERATORS
 * @brief Generate bitwise operators for a scoped enum, in the enum's own namespace.
 *
 * Invoke immediately after the enum declaration, inside the same namespace.
 * Placement is the point: operators defined alongside the enum are found by
 * argument-dependent lookup, so nothing declared in an enclosing namespace can
 * hide them and a sibling operator| on an unrelated type becomes an overload
 * rather than a shadow.
 *
 * A trait-and-template mechanism was measured against this and rejected. Global
 * operator templates are found by ordinary unqualified lookup rather than ADL,
 * which means any operator| declared anywhere in an enclosing namespace silently
 * removes them from consideration, with the failure surfacing at a distant call
 * site long after the change that caused it.
 *
 * operator~ does not clamp to declared bits. Compose it with a mask that does:
 * a & ~b keeps only bits that were in a to begin with.
 *
 * @code
 * namespace MayaFlux::Kinesis {
 * enum class FieldTarget : uint8_t { NONE = 0U, POSITION = 1U << 0U, ... };
 * MF_BITMASK_OPERATORS(FieldTarget)
 * }
 * @endcode
 */
#define MF_BITMASK_OPERATORS(T)                                       \
    [[nodiscard]] constexpr T operator|(T a, T b) noexcept            \
    {                                                                 \
        using U = std::underlying_type_t<T>;                          \
        return static_cast<T>(static_cast<U>(a) | static_cast<U>(b)); \
    }                                                                 \
    [[nodiscard]] constexpr T operator&(T a, T b) noexcept            \
    {                                                                 \
        using U = std::underlying_type_t<T>;                          \
        return static_cast<T>(static_cast<U>(a) & static_cast<U>(b)); \
    }                                                                 \
    [[nodiscard]] constexpr T operator^(T a, T b) noexcept            \
    {                                                                 \
        using U = std::underlying_type_t<T>;                          \
        return static_cast<T>(static_cast<U>(a) ^ static_cast<U>(b)); \
    }                                                                 \
    [[nodiscard]] constexpr T operator~(T a) noexcept                 \
    {                                                                 \
        using U = std::underlying_type_t<T>;                          \
        return static_cast<T>(~static_cast<U>(a));                    \
    }                                                                 \
    constexpr T& operator|=(T& a, T b) noexcept { return a = a | b; } \
    constexpr T& operator&=(T& a, T b) noexcept { return a = a & b; } \
    constexpr T& operator^=(T& a, T b) noexcept { return a = a ^ b; } \
    [[nodiscard]] constexpr bool any_flag(T a) noexcept               \
    {                                                                 \
        return static_cast<std::underlying_type_t<T>>(a) != 0;        \
    }                                                                 \
    [[nodiscard]] constexpr bool has_flag(T mask, T bits) noexcept    \
    {                                                                 \
        return static_cast<std::underlying_type_t<T>>(mask & bits)    \
            == static_cast<std::underlying_type_t<T>>(bits);          \
    }

// === Core MayaFlux Type System ===

namespace MayaFlux {

// === Universal Type Concepts ===

template <typename T>
concept IntegerData = std::is_integral_v<T>;

template <typename T>
concept DecimalData = std::is_floating_point_v<T>;

template <typename T>
concept ArithmeticData = IntegerData<T> || DecimalData<T>;

template <typename T>
concept ComplexData = std::is_same_v<T, std::complex<float>> || std::is_same_v<T, std::complex<double>>;

template <typename T>
concept StringData = std::is_same_v<T, std::string> || std::is_same_v<T, const char*> || std::is_same_v<T, char*>;

// template <typename T>
// concept ProcessableData = ArithmeticData<T> || ComplexData<T>;

// === Universal Container Concepts ===

template <typename T>
concept ContiguousContainer = requires(T t) {
    { t.data() } -> std::convertible_to<typename T::value_type*>;
    { t.size() } -> std::convertible_to<std::size_t>;
    typename T::value_type;
};

template <typename T>
concept SpanLike = requires(T t) {
    { t.data() } -> std::convertible_to<const typename T::element_type*>;
    { t.size() } -> std::convertible_to<std::size_t>;
};

// === Range and Iterator Concepts ===

template <typename T>
concept RandomAccessRange = std::ranges::random_access_range<T>;

/** @brief A range of numbers. A string is text and not one, though its characters are arithmetic. */
template <typename T>
concept ArithmeticRange = std::ranges::input_range<const T> && !std::convertible_to<const T&, std::string_view>
    && requires { requires ArithmeticData<std::ranges::range_value_t<const T>>; };

template <typename T>
concept SortableContainer = RandomAccessRange<T> && requires(T& container) {
    std::ranges::sort(container);
};

// === Conversion Safety Concepts ===

template <typename From, typename To>
concept SafeIntegerConversion = IntegerData<From> && IntegerData<To> && (sizeof(From) <= sizeof(To)) && (std::is_signed_v<From> == std::is_signed_v<To>);

template <typename From, typename To>
concept SafeDecimalConversion = DecimalData<From> && DecimalData<To> && (sizeof(From) <= sizeof(To));

/**
 * @brief Same-domain widening only: integer to a same-signedness,
 *        no-narrower integer, or decimal to a no-narrower decimal.
 *
 * Deliberately excludes integer-to-decimal, which this concept used to
 * include unconditionally regardless of width — int64_t -> float satisfied
 * it despite being lossy for any value outside float's 24-bit mantissa
 * range, and int32_t -> float satisfied it too despite being same-width
 * rather than narrower, which is what the old sizeof(From) > sizeof(To)
 * precision check downstream relied on to flag it and didn't. Both
 * remaining disjuncts are provably lossless for every value of From, not
 * just typical ones, which is the property that lets try_convert skip a
 * runtime check for them entirely — nothing else in this codebase earns
 * that shortcut, and int-to-decimal, decimal-to-int, and any narrowing or
 * sign-mismatched pair all fall through to try_convert's general path.
 */
template <typename From, typename To>
concept SafeArithmeticConversion = SafeIntegerConversion<From, To> || SafeDecimalConversion<From, To>;

// === Safe Any Cast System ===

template <typename T>
struct CastResult {
    std::optional<T> value;
    std::string error;
    bool precision_loss = false;

    explicit operator bool() const { return value.has_value(); }
    T value_or(const T& default_val) const { return value.value_or(default_val); }

    // Implicit conversion to std::optional for compatibility
    operator std::optional<T>() const { return value; }

    // Implicit conversion to T (throws if no value) - exclude bool to avoid conflict
    // operator std::enable_if_t<!std::is_same_v<U, bool>, U>() const
    template <typename U = T>
    operator U() const
        requires(!std::is_same_v<U, bool>)
    {
        if (!value.has_value()) {
            throw std::runtime_error("Safe cast failed: " + error);
        }
        return *value;
    }
};

/**
 * @brief Convert value to To, reporting whether the round trip is exact.
 *
 * A SafeArithmeticConversion pair — same-domain widening, provably lossless
 * for every value of From — skips the runtime check entirely and reports
 * precision_loss = false unconditionally, since it is a compile-time fact
 * rather than something any particular value could contradict. Every other
 * arithmetic pair — narrowing, cross-domain (int to decimal or back), or
 * sign-mismatched — is checked by converting to To and back to From and
 * comparing against the original: a direction-agnostic check that replaces
 * what used to be a sizeof(From) > sizeof(To) heuristic applied too broadly
 * (int32_t -> float satisfied the old SafeArithmeticConversion despite
 * being same-width, not narrower, and losing precision above 2^24) and a
 * decimal-to-integer-only floor check that left decimal-to-decimal
 * narrowing, including double -> float, unchecked entirely.
 */
template <typename To, typename From>
CastResult<To> try_convert(const From& value)
{
    CastResult<To> result;

    if constexpr (!ArithmeticData<To> && !ComplexData<To> && !StringData<To>) {
        result.error = "Unsupported target type";
        return result;
    }

    if constexpr (std::is_same_v<From, To>) {
        result.value = value;
    } else if constexpr (SafeArithmeticConversion<From, To>) {
        result.value = static_cast<To>(value);
    } else if constexpr (ArithmeticData<From> && ArithmeticData<To>) {
        const To converted = static_cast<To>(value);
        result.value = converted;
        result.precision_loss = (static_cast<From>(converted) != value);
    } else if constexpr (ComplexData<From> && ArithmeticData<To>) {
        result.value = static_cast<To>(std::abs(value));
        result.precision_loss = (std::imag(value) != 0);
    } else if constexpr (ArithmeticData<From> && ComplexData<To>) {
        using Component = typename To::value_type;
        const auto converted = static_cast<Component>(value);
        result.value = To(converted, Component { 0 });
        result.precision_loss = (static_cast<From>(converted) != value);
    } else if constexpr (ComplexData<From> && ComplexData<To>) {
        using Component = typename To::value_type;
        const To converted(static_cast<Component>(value.real()), static_cast<Component>(value.imag()));
        result.value = converted;
        result.precision_loss = (static_cast<From>(converted) != value);
    } else {
        result.error = "No conversion available";
    }

    return result;
}

/**
 * @brief Convert a double to an arithmetic type, saturating integer targets.
 *
 * Integer targets clamp to their representable range and map NaN to zero.
 * Decimal targets are a plain cast.
 */
template <ArithmeticData To>
[[nodiscard]] constexpr To saturate_cast(double value) noexcept
{
    if constexpr (IntegerData<To>) {
        constexpr auto lo = static_cast<double>(std::numeric_limits<To>::lowest());
        constexpr auto hi = static_cast<double>(std::numeric_limits<To>::max());
        if (value != value) {
            return To {};
        }
        if (value <= lo) {
            return std::numeric_limits<To>::lowest();
        }
        if (value >= hi) {
            return std::numeric_limits<To>::max();
        }
    }
    return static_cast<To>(value);
}

/**
 * @brief Convert the value held by an any if its type is one of Sources.
 * @return The conversion of the first matching source type, or nullopt when
 *         the any holds none of them.
 */
template <typename To, typename... Sources>
std::optional<CastResult<To>> try_convert_any(const std::any& any_val)
{
    std::optional<CastResult<To>> converted;
    ((any_val.type() == typeid(Sources) && (converted = try_convert<To>(std::any_cast<Sources>(any_val)), true)) || ...);
    return converted;
}

template <typename T>
    requires(ArithmeticData<T> || ComplexData<T> || StringData<T>)
CastResult<T> safe_any_cast(const std::any& any_val)
{
    CastResult<T> result;

    if (!any_val.has_value()) {
        result.error = "Empty any";
        return result;
    }

    if (any_val.type() == typeid(T)) {
        try {
            result.value = std::any_cast<T>(any_val);
        } catch (const std::bad_any_cast& e) {
            result.error = e.what();
        }
        return result;
    }

    if constexpr (!ArithmeticData<T> && !ComplexData<T> && !StringData<T>) {
        result.error = "Unsupported target type for conversion";
        return result;
    }

    if constexpr (ArithmeticData<T>) {
        if (auto converted = try_convert_any<T, bool, char, signed char, unsigned char, short, unsigned short,
                int, unsigned, long, unsigned long, long long, unsigned long long, float, double,
                std::complex<float>, std::complex<double>>(any_val)) {
            return *converted;
        }
    }

    if constexpr (StringData<T>) {
        if (any_val.type() == typeid(const char*)) {
            if constexpr (std::is_same_v<T, std::string>) {
                result.value = std::string(std::any_cast<const char*>(any_val));
                return result;
            } else if constexpr (std::is_same_v<T, const char*>) {
                result.value = std::any_cast<const char*>(any_val);
                return result;
            }
        }
    }

    if constexpr (ComplexData<T>) {
        if (any_val.type() == typeid(std::complex<float>)) {
            return try_convert<T>(std::any_cast<std::complex<float>>(any_val));
        } else if (any_val.type() == typeid(std::complex<double>)) {
            return try_convert<T>(std::any_cast<std::complex<double>>(any_val));
        } else if (any_val.type() == typeid(float)) {
            return try_convert<T>(std::any_cast<float>(any_val));
        } else if (any_val.type() == typeid(double)) {
            return try_convert<T>(std::any_cast<double>(any_val));
        }
    }

    result.error = "No safe conversion found";
    return result;
}

template <typename T>
    requires(!ArithmeticData<T> && !ComplexData<T> && !StringData<T>)
CastResult<T> safe_any_cast(const std::any& any_val)
{
    CastResult<T> result;

    if (!any_val.has_value()) {
        result.error = "Empty any";
        return result;
    }

    if (any_val.type() == typeid(T)) {
        try {
            result.value = std::any_cast<T>(any_val);
        } catch (const std::bad_any_cast& e) {
            result.error = "Failed to cast to " + std::string(typeid(T).name()) + ": " + e.what();
        }
    } else {
        result.error = "Type mismatch: expected " + std::string(typeid(T).name()) + ", got " + std::string(any_val.type().name());
    }

    return result;
}

template <typename T>
T safe_any_cast_or_throw(const std::any& any_val)
{
    auto result = safe_any_cast<T>(any_val);
    if (!result)
        throw std::runtime_error("Safe cast failed: " + result.error);
    return *result.value;
}

template <typename T>
T safe_any_cast_or_default(const std::any& any_val, const T& default_value)
{
    return safe_any_cast<T>(any_val).value_or(default_value);
}

template <typename T>
    requires(ArithmeticData<T> || ComplexData<T> || StringData<T>)
bool any_equal(const std::any& a, const std::any& b)
{
    const auto va = safe_any_cast<T>(a);
    const auto vb = safe_any_cast<T>(b);
    if (!va || !vb)
        return false;
    return *va.value == *vb.value;
}

template <typename T>
    requires(!ArithmeticData<T> && !ComplexData<T> && !StringData<T>)
bool any_equal(const std::any& a, const std::any& b)
{
    if (a.type() != b.type())
        return false;
    const auto va = safe_any_cast<T>(a);
    const auto vb = safe_any_cast<T>(b);
    if (!va || !vb)
        return false;
    return *va.value == *vb.value;
}

/**
 * @brief Extract T from a variant or throw with a diagnostic message.
 *
 * @tparam T Expected alternative type.
 * @param v Variant to inspect.
 * @param context_msg Diagnostic prefix identifying the calling site.
 * @throws std::runtime_error if the active alternative is not T.
 */
template <typename T, typename Variant>
T safe_variant_get_or_throw(const Variant& v, std::string_view context_msg)
{
    if (const auto* p = std::get_if<T>(&v))
        return *p;
    throw std::runtime_error(std::string(context_msg) + ": expected alternative not active");
}

// === Universal Type Handler System ===

template <typename T>
struct TypeHandler {
    static constexpr bool is_supported = false;
    static constexpr const char* name = "unsupported";
};

template <>
struct TypeHandler<float> {
    static constexpr bool is_supported = true;
    static constexpr const char* name = "float";
    using processing_type = float;
};

template <>
struct TypeHandler<double> {
    static constexpr bool is_supported = true;
    static constexpr const char* name = "double";
    using processing_type = double;
};

template <>
struct TypeHandler<std::complex<float>> {
    static constexpr bool is_supported = true;
    static constexpr const char* name = "complex_float";
    using processing_type = std::complex<float>;
};

template <>
struct TypeHandler<std::complex<double>> {
    static constexpr bool is_supported = true;
    static constexpr const char* name = "complex_double";
    using processing_type = std::complex<double>;
};

template <>
struct TypeHandler<int> {
    static constexpr bool is_supported = true;
    static constexpr const char* name = "int";
    using processing_type = int;
};

template <>
struct TypeHandler<std::uint32_t> {
    static constexpr bool is_supported = true;
    static constexpr const char* name = "uint32";
    using processing_type = std::uint32_t;
};

template <>
struct TypeHandler<std::size_t> {
    static constexpr bool is_supported = true;
    static constexpr const char* name = "size_t";
    using processing_type = std::size_t;
};

template <typename T>
concept SupportedDataType = TypeHandler<T>::is_supported;

template <typename T>
inline constexpr bool always_false_v = false;

template <typename T>
concept GlmVec2Type = std::is_same_v<T, glm::vec2> || std::is_same_v<T, glm::dvec2>;

template <typename T>
concept GlmVec3Type = std::is_same_v<T, glm::vec3> || std::is_same_v<T, glm::dvec3>;

template <typename T>
concept GlmVec4Type = std::is_same_v<T, glm::vec4> || std::is_same_v<T, glm::dvec4>;

template <typename T>
concept GlmVectorType = GlmVec2Type<T> || GlmVec3Type<T> || GlmVec4Type<T>;

template <typename T>
concept GlmMatrixType = std::is_same_v<T, glm::mat2> || std::is_same_v<T, glm::mat3> || std::is_same_v<T, glm::mat4> || std::is_same_v<T, glm::dmat2> || std::is_same_v<T, glm::dmat3> || std::is_same_v<T, glm::dmat4>;

template <typename T>
concept GlmType = GlmVectorType<T> || GlmMatrixType<T>;

template <typename T>
constexpr size_t glm_component_count()
{
    if constexpr (GlmVec2Type<T>) {
        return 2;
    } else if constexpr (GlmVec3Type<T>) {
        return 3;
    } else if constexpr (GlmVec4Type<T>) {
        return 4;
    } else if constexpr (std::is_same_v<T, glm::mat2> || std::is_same_v<T, glm::dmat2>) {
        return 4;
    } else if constexpr (std::is_same_v<T, glm::mat3> || std::is_same_v<T, glm::dmat3>) {
        return 9;
    } else if constexpr (std::is_same_v<T, glm::mat4> || std::is_same_v<T, glm::dmat4>) {
        return 16;
    } else {
        return 0;
    }
}

template <typename T>
using glm_component_type = typename T::value_type;

template <typename T>
concept GlmVectorData = GlmVectorType<T>;

template <typename T>
concept GlmMatrixData = GlmMatrixType<T>;

template <typename T>
concept GlmData = GlmVectorData<T> || GlmMatrixData<T>;

template <typename T>
concept ProcessableData = ArithmeticData<T> || ComplexData<T> || GlmData<T>;

template <typename T>
concept ComponentProcessableData = ArithmeticData<T> || ComplexData<T>;

template <typename From, typename To>
struct is_convertible_data : std::false_type { };

template <typename From, typename To>
    requires ArithmeticData<From> && ArithmeticData<To> && (!GlmType<From>) && (!GlmType<To>)
struct is_convertible_data<From, To> : std::true_type { };

template <typename From, typename To>
    requires ComplexData<From> && ArithmeticData<To> && (!GlmType<From>) && (!GlmType<To>)
struct is_convertible_data<From, To> : std::true_type { };

template <typename From, typename To>
    requires ArithmeticData<From> && ComplexData<To> && (!GlmType<From>) && (!GlmType<To>)
struct is_convertible_data<From, To> : std::true_type { };

template <typename From, typename To>
    requires ComplexData<From> && ComplexData<To> && (!GlmType<From>) && (!GlmType<To>)
struct is_convertible_data<From, To> : std::true_type { };

template <typename From, typename To>
    requires GlmType<From> && GlmType<To> && (glm_component_count<From>() == glm_component_count<To>())
struct is_convertible_data<From, To> : std::true_type { };

template <typename From, typename To>
    requires GlmType<From> && ArithmeticData<To> && (!GlmType<To>)
struct is_convertible_data<From, To> : std::true_type { };

template <typename From, typename To>
    requires ArithmeticData<From> && GlmType<To> && (!GlmType<From>)
struct is_convertible_data<From, To> : std::true_type { };

template <typename From, typename To>
inline constexpr bool is_convertible_data_v = is_convertible_data<From, To>::value;

/**
 * @brief Resolves the type that legally multiplies/divides T by a scalar.
 * @tparam T Any type. Plain arithmetic T is its own scalar. GlmType T
 *           (vec2/vec3/vec4/dvec2/dvec3/dvec4/mat2/mat3/mat4/dmat2/dmat3/dmat4)
 *           resolves to its glm_component_type.
 *
 * glm vector and matrix types only define operator* and operator/ against
 * their own value_type, not against an arbitrary double or float that
 * happens to be numerically compatible. Generic numeric code that must
 * scale both plain arithmetic values and glm types through the same
 * formula needs this resolved once rather than special-cased per call site.
 */
template <typename T>
struct scalar_of {
    using type = T;
};

template <GlmType T>
struct scalar_of<T> {
    using type = glm_component_type<T>;
};

template <typename T>
using scalar_t = typename scalar_of<T>::type;

} // namespace MayaFlux
