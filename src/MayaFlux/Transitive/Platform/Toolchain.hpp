#pragma once

#include "Acquisition.hpp"
#include "Process.hpp"

#include "MayaFlux/Transitive/Memory/FlatMap.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

#ifdef MAYAFLUX_PLATFORM_MACOS
#include <mach-o/dyld.h>
#endif

#ifdef MAYAFLUX_PLATFORM_LINUX
#include <link.h>
#endif

namespace MayaFlux::Platform {

namespace fs = std::filesystem;

/**
 * @brief File name of the precompiled MayaFlux headers a project's build places beside its executable.
 */
inline constexpr std::string_view interpreter_pch_name = "lila.pch";

#ifdef MAYAFLUX_PLATFORM_MACOS
inline Acquired<std::filesystem::path> resolve_homebrew_prefix()
{
    std::string reported = exec_command("brew --prefix 2>/dev/null");
    trim_output(reported);
    if (!reported.empty() && detail::path_is_directory(reported)) {
        return std::filesystem::path(reported);
    }

    const std::filesystem::path standard = "/opt/homebrew";
    if (detail::path_is_directory(standard)) {
        return standard;
    }

    return std::unexpected(AcquireFailure {
        .reason = AcquireFailure::Reason::Missing,
        .request = "brew --prefix",
        .tried = { standard } });
}

inline Acquired<std::filesystem::path> homebrew_prefix()
{
    static const Acquired<std::filesystem::path> prefix = resolve_homebrew_prefix();
    return prefix;
}
#endif

/**
 * @brief Fixed places this platform's tools, SDKs, libraries and headers are looked for, in order.
 */
struct PlatformCandidates {
    std::vector<std::string> library_dirs;
    std::vector<std::string> include_dirs;
    std::vector<std::string> vswhere_paths;
    std::vector<std::string> windows_kits_roots;
    std::vector<std::string> macos_sdk_paths;
};

inline const PlatformCandidates& platform_candidates()
{
#if defined(MAYAFLUX_PLATFORM_WINDOWS)
    static const PlatformCandidates table {
        .vswhere_paths = {
            "C:\\Program Files (x86)\\Microsoft Visual Studio\\Installer\\vswhere.exe",
            "C:\\Program Files\\Microsoft Visual Studio\\Installer\\vswhere.exe" },
        .windows_kits_roots = {
            "C:\\Program Files (x86)\\Windows Kits\\10",
            "C:\\Program Files\\Windows Kits\\10" },
    };
#elif defined(MAYAFLUX_PLATFORM_MACOS)
    static const PlatformCandidates table {
        .library_dirs = { "/usr/local/lib", "/usr/lib", "/lib", "/usr/local/lib64", "/usr/lib64", "/lib64" },
        .include_dirs = { "/usr/include", "/usr/local/include" },
        .macos_sdk_paths = {
            "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk",
            "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk" },
    };
#else
    static const PlatformCandidates table {
        .library_dirs = { "/usr/local/lib", "/usr/lib", "/lib", "/usr/local/lib64", "/usr/lib64", "/lib64" },
        .include_dirs = { "/usr/include", "/usr/local/include" },
    };
#endif
    return table;
}

inline std::vector<std::string> dependency_fallbacks(std::string_view leaf)
{
    std::vector<std::string> paths;
#ifdef MAYAFLUX_PLATFORM_MACOS
    if (const auto prefix = homebrew_prefix()) {
        paths.push_back((*prefix / "include" / leaf).string());
    }
#endif
    for (const auto& dir : platform_candidates().include_dirs) {
        paths.push_back((fs::path(dir) / leaf).string());
    }
    return paths;
}

/**
 * @brief Where a named dependency's include directory may be, tried as the vendored root, the
 *        configured hint, the fallback paths, then each system include with each suffix.
 *
 * A candidate counts only if marker_file exists in it, when one is named.
 */
struct DependencyHint {
    std::string vendored_root;
    std::string_view env_hint;
    std::vector<std::string> fallback_paths;
    std::vector<std::string_view> aliases;
    std::string_view marker_file;
    std::vector<std::string_view> system_include_suffixes;
};

inline const std::vector<DependencyHint>& dependency_hints()
{
    static const std::vector<DependencyHint> hints = {
        { .env_hint = Config::EIGEN_HINT,
            .fallback_paths = dependency_fallbacks("eigen3"),
            .aliases = { "eigen", "Eigen" } },
        { .env_hint = Config::FREETYPE_HINT,
            .fallback_paths = dependency_fallbacks("freetype2"),
            .aliases = { "freetype2", "freetype" } },
        { .vendored_root = (fs::path(Config::SOURCE_DIR) / "third_party/magic_enum").string(),
            .env_hint = Config::MAGIC_ENUM_HINT,
            .aliases = { "magic_enum" },
            .marker_file = "magic_enum.hpp",
            .system_include_suffixes = { "", "MayaFlux/thirdparty/magic_enum", "magic_enum" } },
    };
    return hints;
}

inline const DependencyHint* find_dependency_hint(std::string_view name)
{
    for (const auto& hint : dependency_hints()) {
        if (std::ranges::contains(hint.aliases, name)) {
            return &hint;
        }
    }
    return nullptr;
}

namespace detail {

    template <typename T, typename Compute>
    T memoize_nonempty(Memory::SnapshotCell<T>& cell, Compute&& compute)
    {
        if (auto view = cell.read(); view && !view->empty()) {
            return *view;
        }
        T value = std::forward<Compute>(compute)();
        if (!value.empty()) {
            cell.publish(value);
        }
        return value;
    }

}

/**
 * @brief One thing found, or missed, while the interpreter flags were assembled.
 *
 * Reported rather than logged so the caller chooses where it goes.
 */
struct InterpreterFlagNote {
    enum class Level : std::uint8_t {
        Debug,
        Warn
    };

    Level level;
    std::string text;
};

/**
 * @brief The ordered compile flags for the MayaFlux headers, and what was found while building them.
 */
struct InterpreterFlags {
    std::vector<std::string> flags;
    std::vector<InterpreterFlagNote> notes;
    /** @brief The resource directory the flags name, empty when none belongs to the interpreter's clang. */
    std::filesystem::path resource_dir;
};

/**
 * @brief Host toolchain and dependency discovery.
 *
 * Every function returns by value. Results that cost a process spawn or a
 * filesystem walk are remembered per module in a SnapshotCell, and only a
 * non-empty answer is remembered, so a lookup that missed is retried on the
 * next call. An empty result means nothing was found.
 */
class SystemConfig {
public:
    /** @brief The clang resource directory, from `clang -print-resource-dir`, or empty. */
    static std::string get_clang_resource_dir();

    /** @brief The system include directories, in search order. */
    static std::vector<std::string> get_system_includes();

    /** @brief The existing system library directories, in search order. */
    static std::vector<std::string> get_system_libraries();

    /**
     * @brief The absolute path of a shared library, or empty.
     *
     * A non-empty prefix is searched first, under its lib, lib64 and bin. Then the
     * system library directories are searched directly. An empty prefix means no
     * prefix, never the working directory. Names must be plain file names.
     */
    static std::string find_dep_library(const std::string& library_name, const std::string& prefix = "");

    /** @brief The include directory of a named dependency, or empty. */
    static std::string get_dep_includes(const std::string& library_name);

    /**
     * @brief The flags the interpreter, and any precompiled header it reads, compile the MayaFlux headers with.
     *
     * One list for both, so they cannot disagree: a precompiled header is only readable by a compiler
     * given the same language and target flags. The language and target flags come from Config. The
     * rest are found on this machine: the clang resource directory, the system and dependency include
     * directories and, on macOS, the SDK.
     *
     * The resource directory is find_interpreter_resource_dir(). When none belongs to @p clang_major, the one of the
     * `clang` on PATH is used with a warning, and resource_dir stays empty. The builtin headers of a `clang` on PATH
     * that is not the interpreter's are left out of the system include directories.
     *
     * @param include_paths Extra include directories, added after the discovered ones.
     * @param clang_major CLANG_VERSION_MAJOR of the clang the caller was compiled against.
     * @return The flags in order with what was found while building them, or why pch.h could not be found.
     */
    static Acquired<InterpreterFlags> interpreter_flags(const std::vector<std::string>& include_paths, unsigned clang_major);

    /**
     * @brief The resource directory of the clang that runs the interpreter in this process.
     *
     * Found at run time in the running process, never taken from the machine that built it. First beside the
     * libclang-cpp image this process has loaded: clang/<major>, ../lib/clang/<major> or ../lib64/clang/<major>
     * under its directory. Then the resource directory of the `clang` on PATH, only when its major is
     * @p clang_major. A candidate counts only when it holds include/stddef.h. Windows links clang statically, so
     * there only the `clang` on PATH is tried.
     *
     * @param clang_major CLANG_VERSION_MAJOR of the clang the caller was compiled against.
     * @return The directory, or the reason none matched with every path tried.
     */
    static Acquired<std::filesystem::path> find_interpreter_resource_dir(unsigned clang_major);

    /** @brief The directory of the running executable, or empty when it cannot be found. */
    static std::filesystem::path executable_directory();

    /**
     * @brief The precompiled MayaFlux headers beside the running executable.
     *
     * A project's build places them there. They are only readable by the compiler that built them
     * and only while the headers they cover are unchanged.
     *
     * @return The file, or nothing when the build did not produce one.
     */
    static std::optional<std::filesystem::path> find_interpreter_pch();

#ifndef MAYAFLUX_PLATFORM_WINDOWS
    /**
     * @brief The ORC runtime archive for a target, under the clang resource directory.
     *
     * compiler-rt installs it as lib/<triple>/liborc_rt.a, or in the older layout as
     * lib/linux/liborc_rt-<arch>.a or lib/darwin/liborc_rt_osx.a.
     *
     * @param resource_dir The interpreter's resource directory, InterpreterFlags::resource_dir.
     * @param target_triple The triple the JIT compiles for.
     * @return The archive, or the reason it was not found with every path tried.
     */
    static Acquired<std::filesystem::path> find_orc_runtime(const std::filesystem::path& resource_dir, std::string_view target_triple);
#endif // MAYAFLUX_PLATFORM_WINDOWS

    static std::string resolve_dependency_include(const DependencyHint& hint);

#ifdef MAYAFLUX_PLATFORM_MACOS
    static std::string get_macos_sdk_path();
#endif // MAYAFLUX_PLATFORM_MACOS

private:
    static std::vector<std::string> get_clang_includes();

    /** @brief The directory of the libclang-cpp image loaded into this process, or nothing. */
    static std::optional<std::filesystem::path> loaded_clang_library_directory();

    static std::vector<std::string> parse_clang_search_paths(const std::string& output);

    static std::string find_latest_sdk_version(const fs::path& base);

#ifdef MAYAFLUX_PLATFORM_WINDOWS

    static std::string find_latest_vs_installation();

    static std::string find_latest_msvc_version(const fs::path& msvc_base);

    static std::vector<std::string> get_msvc_includes();

    static std::vector<std::string> get_msvc_libraries();

    static std::vector<std::string> get_windows_sdk_includes();

    static std::vector<std::string> get_windows_sdk_libraries();

    static std::vector<std::string> probe_sdk_paths(const std::string& subpath,
        const std::vector<std::string>& subdirs,
        const std::string& arch = "");

#else
    static std::vector<std::string> get_unix_library_paths();
#ifdef MAYAFLUX_PLATFORM_MACOS
    static std::string get_xcode_system_includes();
#endif // MAYAFLUX_PLATFORM_MACOS

#endif // MAYAFLUX_PLATFORM_WINDOWS
};

inline std::string SystemConfig::get_clang_resource_dir()
{
    static Memory::SnapshotCell<std::string> cache;

    return detail::memoize_nonempty(cache, [] {
        auto result = exec_command("clang -print-resource-dir");
        trim_output(result);

        if (!result.empty()
            && (result.find("error:") == std::string::npos)
            && (result.find("clang") != std::string::npos
                || result.find("lib") != std::string::npos
                || fs::exists(result))) {
            return result;
        }
        return std::string {};
    });
}

inline std::vector<std::string> SystemConfig::get_system_includes()
{
    static Memory::SnapshotCell<std::vector<std::string>> cache;

    return detail::memoize_nonempty(cache, [] {
        std::vector<std::string> includes;

#ifdef MAYAFLUX_PLATFORM_WINDOWS
        auto msvc_includes = get_msvc_includes();
        includes.insert(includes.end(), msvc_includes.begin(), msvc_includes.end());

        auto sdk_includes = get_windows_sdk_includes();
        includes.insert(includes.end(), sdk_includes.begin(), sdk_includes.end());
#endif // MAYAFLUX_PLATFORM_WINDOWS

        auto clang_includes = get_clang_includes();
        includes.insert(includes.end(), clang_includes.begin(), clang_includes.end());

#ifdef MAYAFLUX_PLATFORM_MACOS
        std::string xcode_includes = SystemConfig::get_xcode_system_includes();
        if (!xcode_includes.empty()) {
            includes.push_back(xcode_includes);
        }

        if (const auto prefix = homebrew_prefix(); prefix && fs::exists(*prefix / "include")) {
            includes.push_back((*prefix / "include").string());
        }
#endif // MAYAFLUX_PLATFORM_MACOS

        return includes;
    });
}

inline std::vector<std::string> SystemConfig::get_system_libraries()
{
    static Memory::SnapshotCell<std::vector<std::string>> cache;

    return detail::memoize_nonempty(cache, [] {
        std::vector<std::string> lib_paths;

#ifdef MAYAFLUX_PLATFORM_WINDOWS
        auto msvc_libs = get_msvc_libraries();
        lib_paths.insert(lib_paths.end(), msvc_libs.begin(), msvc_libs.end());

        auto sdk_libs = get_windows_sdk_libraries();
        lib_paths.insert(lib_paths.end(), sdk_libs.begin(), sdk_libs.end());
#else
        auto system_libs = get_unix_library_paths();
        lib_paths.insert(lib_paths.end(), system_libs.begin(), system_libs.end());
#endif

        return lib_paths;
    });
}

inline std::string SystemConfig::find_dep_library(const std::string& library_name, const std::string& prefix)
{
    if (!prefix.empty()) {
        if (const auto found = acquire_library(LibraryFromPrefix { .prefix = prefix, .base_name = library_name })) {
            return found->path.string();
        }
    }

    std::vector<fs::path> directories;
    for (const auto& directory : get_system_libraries()) {
        directories.emplace_back(directory);
    }

    if (const auto found = acquire_library(LibraryFromDirectories { .directories = std::move(directories), .base_name = library_name })) {
        return found->path.string();
    }

    return {};
}

inline std::string SystemConfig::get_dep_includes(const std::string& library_name)
{
    static Memory::SnapshotCell<Memory::FlatMap<std::string, std::string>> cache;

    if (const auto view = cache.read()) {
        if (const auto hit = view->find(library_name); hit != view->end()) {
            return hit->second;
        }
    }

    std::string result;
    if (const auto* hint = find_dependency_hint(library_name)) {
        result = resolve_dependency_include(*hint);
    }

    if (!result.empty()) {
        cache.update([&](Memory::FlatMap<std::string, std::string>& entries) {
            entries.insert_or_assign(library_name, result);
        });
    }

    return result;
}

inline std::string SystemConfig::resolve_dependency_include(const DependencyHint& hint)
{
    const auto is_hit = [&hint](const fs::path& dir) {
        return fs::exists(hint.marker_file.empty() ? dir : dir / hint.marker_file);
    };

    if (!hint.vendored_root.empty() && is_hit(fs::path(hint.vendored_root))) {
        return hint.vendored_root;
    }

    if (!hint.env_hint.empty() && is_hit(fs::path(hint.env_hint))) {
        return std::string(hint.env_hint);
    }

    for (const auto& path : hint.fallback_paths) {
        if (is_hit(fs::path(path))) {
            return path;
        }
    }

    for (const auto& include : get_system_includes()) {
        for (const auto& suffix : hint.system_include_suffixes) {
            const fs::path candidate = suffix.empty()
                ? fs::path(include)
                : fs::path(include) / suffix;
            if (is_hit(candidate)) {
                return candidate.string();
            }
        }
    }

    return {};
}

inline Acquired<InterpreterFlags> SystemConfig::interpreter_flags(const std::vector<std::string>& include_paths, unsigned clang_major)
{
    using Level = InterpreterFlagNote::Level;

    InterpreterFlags result;
    const auto note = [&result](Level level, std::string text) {
        result.notes.push_back({ .level = level, .text = std::move(text) });
    };

    for (const auto flag : Config::JIT_BASE_FLAGS) {
        result.flags.emplace_back(flag);
    }

    std::string pch_dir;
    const auto runtime = acquire_header_root(Config::RUNTIME_DATA_DIR, "pch.h");
    if (runtime) {
        pch_dir = std::string(Config::RUNTIME_DATA_DIR);
        note(Level::Debug, std::string("Using installed PCH from: ") + std::string(Config::PCH_RUNTIME_PATH));
    } else {
        const auto source = acquire_header_root(fs::path(Config::SOURCE_DIR) / "cmake", "pch.h");
        if (!source) {
            auto tried = runtime.error().tried;
            tried.insert(tried.end(), source.error().tried.begin(), source.error().tried.end());
            return std::unexpected(AcquireFailure {
                .reason = AcquireFailure::Reason::Missing,
                .request = "pch.h",
                .tried = std::move(tried) });
        }
        pch_dir = std::string(Config::SOURCE_DIR) + "/cmake";
        note(Level::Debug, std::string("Using source PCH from: ") + std::string(Config::PCH_SOURCE_PATH));
    }

    result.flags.push_back("-I" + pch_dir);

    const std::string path_resource_dir = get_clang_resource_dir();
    std::string foreign_builtins;
    if (const auto resource = find_interpreter_resource_dir(clang_major)) {
        result.resource_dir = *resource;
        result.flags.push_back("-resource-dir=" + resource->string());
        note(Level::Debug, "Using clang resource dir: " + resource->string());
        if (!path_resource_dir.empty() && fs::path(path_resource_dir).lexically_normal() != *resource) {
            foreign_builtins = (fs::path(path_resource_dir) / "include").lexically_normal().string();
        }
    } else {
        std::string tried;
        for (const auto& path : resource.error().tried) {
            tried += (tried.empty() ? "" : ", ") + path.string();
        }
        note(Level::Warn, "No clang resource directory belongs to clang " + std::to_string(clang_major)
                + (tried.empty() ? std::string {} : " (tried: " + tried + ")"));
        if (!path_resource_dir.empty()) {
            result.flags.push_back("-resource-dir=" + path_resource_dir);
            note(Level::Warn, "Using the resource directory of the clang on PATH, which is another clang: " + path_resource_dir);
        }
    }

    for (const auto& include : get_system_includes()) {
        if (!foreign_builtins.empty() && fs::path(include).lexically_normal().string() == foreign_builtins) {
            note(Level::Debug, "Left out the builtin headers of the clang on PATH: " + include);
            continue;
        }
        result.flags.push_back("-isystem" + include);
    }

#ifndef MAYAFLUX_PLATFORM_WINDOWS
    const std::string eigen_include = get_dep_includes("eigen");
    if (!eigen_include.empty()) {
        result.flags.push_back("-isystem" + eigen_include);
        note(Level::Debug, std::string("Added Eigen include path: ") + eigen_include);
    } else {
        note(Level::Warn, "Could not find Eigen include path - some features may not work");
    }

    const std::string freetype_include = get_dep_includes("freetype2");
    if (!freetype_include.empty()) {
        result.flags.push_back("-isystem" + freetype_include);
        note(Level::Debug, std::string("Added FreeType include path: ") + freetype_include);
    } else {
        note(Level::Warn, "Could not find FreeType include path - some features may not work");
    }
#endif

    const std::string magic_enum_include = get_dep_includes("magic_enum");
    if (!magic_enum_include.empty()) {
        result.flags.push_back("-I" + magic_enum_include);
        note(Level::Debug, std::string("Added magic_enum include path: ") + magic_enum_include);
    } else {
        note(Level::Warn, "Could not find magic_enum include path - some features may not work");
    }

#ifdef MAYAFLUX_PLATFORM_MACOS
    const std::string sdk_path = get_macos_sdk_path();
    if (!sdk_path.empty()) {
        result.flags.push_back("-isysroot" + sdk_path);
        note(Level::Debug, "Using macOS SDK: " + sdk_path);
    } else {
        note(Level::Warn, "Could not find macOS SDK - JIT may fail to find system headers");
    }
    for (const auto flag : Config::JIT_MACOS_FLAGS) {
        result.flags.emplace_back(flag);
    }
#endif

    for (const auto& path : include_paths) {
        result.flags.push_back("-I" + path);
    }

    for (const auto flag : Config::JIT_WINDOWS_FLAGS) {
        result.flags.emplace_back(flag);
    }

    return result;
}

inline std::filesystem::path SystemConfig::executable_directory()
{
    std::error_code ec;
#if defined(MAYAFLUX_PLATFORM_WINDOWS)
    char* program = nullptr;
    if (_get_pgmptr(&program) != 0 || program == nullptr) {
        return {};
    }
    return std::filesystem::path(program).parent_path();
#elif defined(MAYAFLUX_PLATFORM_MACOS)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return {};
    }
    const auto resolved = std::filesystem::weakly_canonical(buffer.c_str(), ec);
    return ec ? std::filesystem::path {} : resolved.parent_path();
#else
    const auto resolved = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path {} : resolved.parent_path();
#endif
}

inline std::optional<std::filesystem::path> SystemConfig::find_interpreter_pch()
{
    const auto directory = executable_directory();
    if (directory.empty()) {
        return std::nullopt;
    }
    auto candidate = directory / interpreter_pch_name;
    if (!detail::path_is_regular_file(candidate)) {
        return std::nullopt;
    }
    return candidate;
}

inline std::optional<std::filesystem::path> SystemConfig::loaded_clang_library_directory()
{
    const auto is_clang_library = [](const fs::path& image) {
        return image.filename().string().starts_with("libclang-cpp");
    };
#if defined(MAYAFLUX_PLATFORM_MACOS)
    for (uint32_t index = 0, count = _dyld_image_count(); index < count; ++index) {
        const char* name = _dyld_get_image_name(index);
        if (name != nullptr && is_clang_library(name)) {
            return fs::path(name).parent_path();
        }
    }
    return std::nullopt;
#elif defined(MAYAFLUX_PLATFORM_LINUX)
    struct Search {
        decltype(is_clang_library)& matches;
        std::optional<fs::path> found;
    } search { .matches = is_clang_library, .found = std::nullopt };
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* data) -> int {
            auto& state = *static_cast<Search*>(data);
            if (info->dlpi_name != nullptr && *info->dlpi_name != '\0' && state.matches(info->dlpi_name)) {
                state.found = fs::path(info->dlpi_name).parent_path();
                return 1;
            }
            return 0;
        },
        &search);
    return search.found;
#else
    static_cast<void>(is_clang_library);
    return std::nullopt;
#endif
}

inline Acquired<std::filesystem::path> SystemConfig::find_interpreter_resource_dir(unsigned clang_major)
{
    const std::string major = std::to_string(clang_major);
    const auto holds_builtins = [](const fs::path& directory) {
        return detail::path_is_regular_file(directory / "include" / "stddef.h");
    };

    std::vector<fs::path> tried;
    if (const auto library = loaded_clang_library_directory()) {
        for (const auto& candidate : { *library / "clang" / major, *library / ".." / "lib" / "clang" / major,
                 *library / ".." / "lib64" / "clang" / major }) {
            auto normal = candidate.lexically_normal();
            if (holds_builtins(normal)) {
                return normal;
            }
            tried.push_back(std::move(normal));
        }
    }

    if (const std::string from_path = get_clang_resource_dir(); !from_path.empty()) {
        const fs::path directory = fs::path(from_path).lexically_normal();
        const std::string name = directory.filename().string();
        if (name.substr(0, name.find_first_not_of("0123456789")) == major && holds_builtins(directory)) {
            return directory;
        }
        tried.push_back(directory);
    }

    return std::unexpected(detail::make_failure(AcquireFailure::Reason::Missing,
        "clang " + major + " resource directory", std::move(tried)));
}

#ifndef MAYAFLUX_PLATFORM_WINDOWS
inline Acquired<std::filesystem::path> SystemConfig::find_orc_runtime(const std::filesystem::path& resource_dir, std::string_view target_triple)
{
    if (resource_dir.empty() || target_triple.empty()) {
        return std::unexpected(detail::make_failure(AcquireFailure::Reason::EmptyRequest, "liborc_rt"));
    }

    const fs::path lib = resource_dir / "lib";
#ifdef MAYAFLUX_PLATFORM_MACOS
    fs::path legacy = lib / "darwin" / "liborc_rt_osx.a";
#else
    const std::string arch(target_triple.substr(0, target_triple.find('-')));
    fs::path legacy = lib / "linux" / ("liborc_rt-" + arch + ".a");
#endif // MAYAFLUX_PLATFORM_MACOS

    std::vector<fs::path> tried { lib / std::string(target_triple) / "liborc_rt.a", std::move(legacy) };
    for (const auto& candidate : tried) {
        if (detail::path_is_regular_file(candidate)) {
            return candidate;
        }
    }
    return std::unexpected(detail::make_failure(AcquireFailure::Reason::Missing, "liborc_rt", std::move(tried)));
}
#endif // MAYAFLUX_PLATFORM_WINDOWS

inline std::vector<std::string> SystemConfig::get_clang_includes()
{
#ifdef MAYAFLUX_PLATFORM_WINDOWS
    const char* cmd = "echo. | clang -v -E -x c++ - 2>&1";
#else
    const char* cmd = "clang -v -E -x c++ - 2>&1 < /dev/null";
#endif

    auto clang_output = exec_command(cmd);
    return parse_clang_search_paths(clang_output);
}

inline std::vector<std::string> SystemConfig::parse_clang_search_paths(const std::string& output)
{
    std::vector<std::string> paths;
    bool in_search_paths = false;

    std::istringstream stream(output);
    std::string line;

    while (std::getline(stream, line)) {
        if (line.find("#include <...> search starts here:") != std::string::npos) {
            in_search_paths = true;
            continue;
        }
        if (line.find("End of search list.") != std::string::npos) {
            break;
        }
        if (in_search_paths) {
            auto start = line.find_first_not_of(" \t");
            if (start != std::string::npos) {
                auto end = line.find_last_not_of(" \t");
                std::string path = line.substr(start, end - start + 1);
                if (!path.empty()) {
                    paths.push_back(path);
                }
            }
        }
    }
    return paths;
}

inline std::string SystemConfig::find_latest_sdk_version(const fs::path& base)
{
    if (!fs::exists(base)) {
        return "";
    }

    std::string latest_version;
    for (const auto& entry : fs::directory_iterator(base)) {
        if (entry.is_directory()) {
            std::string name = entry.path().filename().string();
            if (!name.empty() && std::isdigit(name[0])) {
                if (latest_version.empty() || name > latest_version) {
                    latest_version = name;
                }
            }
        }
    }
    return latest_version;
}

#ifdef MAYAFLUX_PLATFORM_WINDOWS

inline bool is_vs_installation(const fs::path& candidate)
{
    std::error_code code;
    return !candidate.empty()
        && fs::is_directory(candidate, code)
        && fs::is_directory(candidate / "VC" / "Tools" / "MSVC", code);
}

inline std::string query_vswhere(const std::string& vswhere_command)
{
    const std::string command = vswhere_command
        + " -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>nul";
    std::string output = exec_command(command.c_str());
    trim_output(output);
    return is_vs_installation(fs::path(output)) ? output : std::string {};
}

inline std::string SystemConfig::find_latest_vs_installation()
{
    std::vector<std::string> commands { "vswhere" };

    for (const char* name : { "ProgramFiles(x86)", "ProgramFiles", "ProgramW6432" }) {
        const std::string root = safe_getenv(name);
        if (root.empty()) {
            continue;
        }
        const fs::path exe = fs::path(root) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
        std::error_code code;
        if (fs::is_regular_file(exe, code)) {
            commands.push_back("\"" + exe.string() + "\"");
        }
    }

    for (const auto& path : platform_candidates().vswhere_paths) {
        std::error_code code;
        if (fs::is_regular_file(path, code)) {
            commands.push_back("\"" + path + "\"");
        }
    }

    for (const auto& command : commands) {
        if (auto found = query_vswhere(command); !found.empty()) {
            return found;
        }
    }

    const std::string developer_prompt = safe_getenv("VSINSTALLDIR");
    if (is_vs_installation(fs::path(developer_prompt))) {
        return developer_prompt;
    }

    return "";
}

inline std::string SystemConfig::find_latest_msvc_version(const fs::path& msvc_base)
{
    if (!fs::exists(msvc_base)) {
        return "";
    }

    std::string latest_version;
    for (const auto& entry : fs::directory_iterator(msvc_base)) {
        if (entry.is_directory()) {
            std::string name = entry.path().filename().string();
            if (!name.empty() && std::isdigit(name[0])) {
                if (latest_version.empty() || name > latest_version) {
                    latest_version = name;
                }
            }
        }
    }
    return latest_version;
}

inline std::vector<std::string> SystemConfig::get_msvc_includes()
{
    std::vector<std::string> includes;

    std::string vs_path = find_latest_vs_installation();
    if (!vs_path.empty()) {
        fs::path msvc_base = fs::path(vs_path) / "VC" / "Tools" / "MSVC";
        std::string version = find_latest_msvc_version(msvc_base);

        if (!version.empty()) {
            fs::path include_path = msvc_base / version / "include";
            if (fs::exists(include_path)) {
                includes.push_back(include_path.string());
            }
        }
    }

    if (includes.empty()) {
        std::string vc_dir = safe_getenv("VCINSTALLDIR");
        if (!vc_dir.empty() && fs::exists(vc_dir)) {
            fs::path include_path = fs::path(vc_dir) / "include";
            if (fs::exists(include_path)) {
                includes.push_back(include_path.string());
            }
        }
    }

    return includes;
}

inline std::vector<std::string> SystemConfig::get_msvc_libraries()
{
    std::vector<std::string> lib_paths;

    std::string vs_path = find_latest_vs_installation();
    if (!vs_path.empty()) {
        fs::path msvc_base = fs::path(vs_path) / "VC" / "Tools" / "MSVC";
        std::string version = find_latest_msvc_version(msvc_base);

        if (!version.empty()) {
            fs::path lib_path = msvc_base / version / "lib" / "x64";
            if (fs::exists(lib_path)) {
                lib_paths.push_back(lib_path.string());
            }
        }
    }

    if (lib_paths.empty()) {
        std::string vc_dir = safe_getenv("VCINSTALLDIR");
        if (!vc_dir.empty() && fs::exists(vc_dir)) {
            fs::path lib_path = fs::path(vc_dir) / "lib" / "x64";
            if (fs::exists(lib_path)) {
                lib_paths.push_back(lib_path.string());
            }
        }
    }

    return lib_paths;
}

inline std::vector<std::string> SystemConfig::get_windows_sdk_includes()
{
    std::vector<std::string> includes;

    std::string sdk_dir = safe_getenv("WindowsSdkDir");
    std::string sdk_ver = safe_getenv("WindowsSDKVersion");

    if (!sdk_dir.empty() && !sdk_ver.empty() && fs::exists(sdk_dir)) {
        fs::path base = fs::path(sdk_dir);
        std::string version = std::string(sdk_ver);
        if (!version.empty() && version.back() == '\\') {
            version.pop_back();
        }

        std::vector<std::string> subdirs = { "ucrt", "shared", "um", "winrt", "cppwinrt" };
        for (const auto& subdir : subdirs) {
            fs::path include_path = base / "Include" / version / subdir;
            if (fs::exists(include_path)) {
                includes.push_back(include_path.string());
            }
        }
    }

    if (includes.empty()) {
        includes = probe_sdk_paths("Include",
            std::vector<std::string> { "ucrt", "shared", "um", "winrt", "cppwinrt" });
    }

    return includes;
}

inline std::vector<std::string> SystemConfig::get_windows_sdk_libraries()
{
    std::vector<std::string> lib_paths;

    std::string sdk_dir = safe_getenv("WindowsSdkDir");
    std::string sdk_ver = safe_getenv("WindowsSDKVersion");

    if (!sdk_dir.empty() && !sdk_ver.empty() && fs::exists(sdk_dir)) {
        fs::path base = fs::path(sdk_dir);
        std::string version = std::string(sdk_ver);
        if (!version.empty() && version.back() == '\\') {
            version.pop_back();
        }

        std::vector<std::string> subdirs = { "ucrt", "um" };
        for (const auto& subdir : subdirs) {
            fs::path lib_path = base / "Lib" / version / subdir / "x64";
            if (fs::exists(lib_path)) {
                lib_paths.push_back(lib_path.string());
            }
        }
    }

    if (lib_paths.empty()) {
        lib_paths = probe_sdk_paths("Lib",
            std::vector<std::string> { "ucrt", "um" }, "x64");
    }

    return lib_paths;
}

inline std::vector<std::string> SystemConfig::probe_sdk_paths(const std::string& subpath,
    const std::vector<std::string>& subdirs,
    const std::string& arch)
{
    std::vector<std::string> paths;
    for (const auto& base_path : platform_candidates().windows_kits_roots) {
        if (fs::exists(base_path)) {
            fs::path search_dir = fs::path(base_path) / subpath;
            std::string version = find_latest_sdk_version(search_dir);

            if (!version.empty()) {
                for (const auto& subdir : subdirs) {
                    fs::path final_path = fs::path(base_path) / subpath / version / subdir;
                    if (!arch.empty()) {
                        final_path = final_path / arch;
                    }
                    if (fs::exists(final_path)) {
                        paths.push_back(final_path.string());
                    }
                }
                break;
            }
        }
    }

    return paths;
}

#else

inline std::vector<std::string> SystemConfig::get_unix_library_paths()
{
    std::vector<std::string> lib_paths;

    std::string ld_library_path = safe_getenv("LD_LIBRARY_PATH");
    if (!ld_library_path.empty()) {
        std::istringstream stream(ld_library_path);
        std::string path;
        while (std::getline(stream, path, ':')) {
            if (!path.empty() && fs::exists(path)) {
                lib_paths.push_back(path);
            }
        }
    }

#if defined(MAYAFLUX_PLATFORM_MACOS)
    if (const auto prefix = homebrew_prefix(); prefix && fs::exists(*prefix / "lib")) {
        lib_paths.push_back((*prefix / "lib").string());
    }
#endif

    for (const auto& path : platform_candidates().library_dirs) {
        if (fs::exists(path)) {
            lib_paths.push_back(path);
        }
    }

    return lib_paths;
}

#ifdef MAYAFLUX_PLATFORM_MACOS

inline std::string SystemConfig::get_macos_sdk_path()
{
    const char* cmd = "xcrun --show-sdk-path 2>/dev/null";
    std::string sdk_path = exec_command(cmd);
    trim_output(sdk_path);

    if (!sdk_path.empty() && fs::exists(sdk_path)) {
        return sdk_path;
    }

    for (const auto& path : platform_candidates().macos_sdk_paths) {
        if (fs::exists(path)) {
            return path;
        }
    }

    return "";
}

inline std::string SystemConfig::get_xcode_system_includes()
{
    std::string sdk_path = get_macos_sdk_path();
    if (sdk_path.empty()) {
        return "";
    }

    std::string include_path = sdk_path + "/usr/include";
    if (fs::exists(include_path)) {
        return include_path;
    }

    return "";
}

#endif // MAYAFLUX_PLATFORM_MACOS

#endif // MAYAFLUX_PLATFORM_WINDOWS

} // namespace MayaFlux::Platform
