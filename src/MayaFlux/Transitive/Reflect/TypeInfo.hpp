#pragma once

#include "Describe.hpp"

#if (defined(MAYAFLUX_COMPILER_CLANG) || defined(MAYAFLUX_COMPILER_GCC)) && !defined(MAYAFLUX_PLATFORM_WINDOWS)
#include <cxxabi.h>
#endif

namespace MayaFlux::Reflect {

/**
 * @brief Returns the fully qualified compile-time type name of @p T.
 *
 * Zero allocation. Returns a string_view into static storage valid for the
 * process lifetime.
 *
 * @tparam T Any type.
 */
template <typename T>
[[nodiscard]] constexpr std::string_view type_name() noexcept
{
#if defined(MAYAFLUX_COMPILER_CLANG)
    constexpr std::string_view fn = __PRETTY_FUNCTION__;
    constexpr auto s = fn.find("T = ") + 4;
    constexpr auto e = fn.rfind(']');
    return fn.substr(s, e - s);
#elif defined(MAYAFLUX_COMPILER_GCC)
    constexpr std::string_view fn = __PRETTY_FUNCTION__;
    constexpr auto s = fn.find("T = ") + 4;
    constexpr auto e = fn.find(';', s);
    return (e != std::string_view::npos) ? fn.substr(s, e - s) : fn.substr(s);
#elif defined(MAYAFLUX_COMPILER_MSVC)
    constexpr std::string_view fn = __FUNCSIG__;
    constexpr auto s = fn.find("type_name<") + 10;
    constexpr auto e = fn.rfind(">(");
    return (e != std::string_view::npos && e > s) ? fn.substr(s, e - s) : fn.substr(s);
#else
    return "unknown";
#endif
}

/**
 * @brief Returns the unqualified compile-time type name of @p T.
 *
 * Strips all namespace prefixes.
 *
 * @tparam T Any type.
 * @return e.g. "Phasor" for "MayaFlux::Nodes::Phasor".
 */
template <typename T>
[[nodiscard]] constexpr std::string_view short_type_name() noexcept
{
    return unqualified(type_name<T>());
}

/**
 * @brief The unqualified name of what precedes the first @p end in T's name.
 *
 * With '<' this is a template's own name without its arguments. short_type_name()
 * cuts at the last colon anywhere, which inside a qualified argument leaves the
 * tail of that argument.
 *
 * @return e.g. "vector" for std::vector<std::string>.
 */
template <typename T>
[[nodiscard]] constexpr std::string_view short_type_name(char end) noexcept
{
    constexpr std::string_view full = type_name<T>();
    return unqualified(full.substr(0, full.find(end)));
}

/**
 * @brief Returns the demangled fully qualified dynamic type name of @p obj.
 *
 * Allocates once per call via abi::__cxa_demangle on GCC/Clang. On MSVC
 * typeid().name() is already human-readable. Intended for display and
 * introspection paths, not hot loops.
 *
 * @param obj Any polymorphic object.
 */
template <typename T>
[[nodiscard]] inline std::string dynamic_type_name(const T& obj) noexcept
{
    const char* mangled = typeid(obj).name();
#if (defined(MAYAFLUX_COMPILER_CLANG) || defined(MAYAFLUX_COMPILER_GCC)) && !defined(MAYAFLUX_PLATFORM_WINDOWS)
    int status {};
    char* buf = abi::__cxa_demangle(mangled, nullptr, nullptr, &status);
    std::string result = (status == 0 && buf) ? buf : mangled;
    std::free(buf);
    return result;
#else
    return mangled;
#endif
}

/**
 * @brief Returns the unqualified dynamic type name of @p obj.
 * @param obj Any polymorphic object.
 * @return e.g. "Phasor".
 */
template <typename T>
[[nodiscard]] inline std::string short_dynamic_type_name(const T& obj) noexcept
{
    auto full = dynamic_type_name(obj);
    return std::string(unqualified(full));
}

/**
 * @brief The unqualified name of what precedes the first @p end in the dynamic type name of @p obj.
 *
 * As short_type_name(char): with '<' a template's own name without its arguments. The name
 * typeid gives on Windows starts with class or struct, which is left out here.
 *
 * @return e.g. "QuickProcess" for an object of MayaFlux::Buffers::QuickProcess<std::function<void()>>.
 */
template <typename T>
[[nodiscard]] inline std::string short_dynamic_type_name(const T& obj, char end) noexcept
{
    const auto full = dynamic_type_name(obj);
    const auto name = unqualified(std::string_view(full).substr(0, full.find(end)));
    return std::string(name.substr(name.rfind(' ') + 1));
}

/**
 * @brief Overload for shared_ptr: dereferences before querying dynamic type.
 * @param ptr shared_ptr to a polymorphic object.
 * @return Unqualified dynamic type name, or "null" if ptr is empty.
 */
template <typename T>
[[nodiscard]] inline std::string short_dynamic_type_name(const std::shared_ptr<T>& ptr) noexcept
{
    if (!ptr)
        return "null";
    return short_dynamic_type_name(*ptr);
}

} // namespace MayaFlux::Reflect
