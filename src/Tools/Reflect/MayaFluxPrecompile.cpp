#include "MayaFlux/Transitive/Platform/HostEnvironment.hpp"

#include <clang/Basic/Version.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendActions.h>
#include <clang/Frontend/Utils.h>
#include <llvm/ADT/IntrusiveRefCntPtr.h>
#include <llvm/Support/InitLLVM.h>

namespace {

struct Options {
    std::filesystem::path output;
    std::filesystem::path depfile;
    std::string depfile_target;
    std::vector<std::string> include_paths;
    bool verbose { false };
};

constexpr std::string_view k_usage = "usage: mayaflux_precompile --output <file.pch> [--depfile <file> --depfile-target <target>] [--include <dir>]... [--verbose]";

int fail(const std::string& message)
{
    std::cerr << message << '\n';
    return 1;
}

std::optional<Options> parse(int argc, char** argv, std::string& error)
{
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value = [&]() -> const char* {
            return index + 1 < argc ? argv[++index] : nullptr;
        };

        if (argument == "--verbose") {
            options.verbose = true;
            continue;
        }

        const char* given = nullptr;
        if (argument == "--output" || argument == "--depfile" || argument == "--depfile-target" || argument == "--include") {
            given = value();
            if (!given) {
                error = std::string(argument) + " needs a value";
                return std::nullopt;
            }
        }

        if (argument == "--output") {
            options.output = given;
        } else if (argument == "--depfile") {
            options.depfile = given;
        } else if (argument == "--depfile-target") {
            options.depfile_target = given;
        } else if (argument == "--include") {
            options.include_paths.emplace_back(given);
        } else {
            error = "unknown argument " + std::string(argument);
            return std::nullopt;
        }
    }

    if (options.output.empty()) {
        error = "--output is required";
        return std::nullopt;
    }
    if (options.depfile.empty() != options.depfile_target.empty()) {
        error = "--depfile and --depfile-target go together";
        return std::nullopt;
    }
    return options;
}

/**
 * @brief Write @p text to @p path unless the file already holds exactly that.
 *
 * The precompiled header records the prelude it was built from, so rewriting an unchanged
 * prelude would change its modification time and make clang reject the header.
 */
bool write_if_changed(const std::filesystem::path& path, const std::string& text)
{
    std::ifstream existing(path, std::ios::binary);
    if (existing) {
        const std::string current((std::istreambuf_iterator<char>(existing)), std::istreambuf_iterator<char>());
        if (current == text) {
            return true;
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
    return static_cast<bool>(file);
}

/**
 * @brief Retain Clang's depfile collector so the input record can use its unescaped paths.
 */
class GenerateRecordedPCHAction final : public clang::GeneratePCHAction {
public:
    explicit GenerateRecordedPCHAction(std::shared_ptr<clang::DependencyCollector>& dependencies)
        : m_dependencies(dependencies)
    {
    }

protected:
    bool BeginSourceFileAction(clang::CompilerInstance& instance) override
    {
        if (!clang::GeneratePCHAction::BeginSourceFileAction(instance)) {
            return false;
        }

        const auto& collectors = instance.getDependencyCollectors();
        if (collectors.size() != 1) {
            std::cerr << "expected one Clang dependency collector, found " << collectors.size() << '\n';
            return false;
        }

        m_dependencies = collectors.front();
        return true;
    }

private:
    std::shared_ptr<clang::DependencyCollector>& m_dependencies;
};

/**
 * @brief Record which compiler built the header and the size and time of every file it covers.
 *
 * Lila compares this against the files as they are before it hands the header to clang, because
 * clang does not fail cleanly on a header it rejects.
 */
bool write_input_record(const std::filesystem::path& record_path, const std::vector<std::filesystem::path>& inputs)
{
    std::ofstream record(record_path, std::ios::binary | std::ios::trunc);
    record << "clang " << clang::getClangFullRepositoryVersion() << '\n';
    for (const auto& input : inputs) {
        std::error_code code;
        const auto size = std::filesystem::file_size(input, code);
        if (code) {
            return false;
        }
        const auto modified = std::filesystem::last_write_time(input, code);
        if (code) {
            return false;
        }
#ifdef MAYAFLUX_PLATFORM_MACOS
        const auto raw_ticks = modified.time_since_epoch().count();
        const auto ticks = static_cast<long long>(raw_ticks);
        if (ticks != raw_ticks) {
            return false;
        }
#else
        const auto ticks = modified.time_since_epoch().count();
#endif
        record << size << ' ' << ticks << ' ' << input.string() << '\n';
    }
    return static_cast<bool>(record);
}

}

/**
 * @brief Build the precompiled header of pch.h and MayaFlux.hpp for the Lila interpreter.
 *
 * The flags come from SystemConfig::interpreter_flags, the same function the interpreter
 * calls, plus the incremental-extensions option the interpreter always adds. The compiler is
 * the one this tool is linked with, which is the one Lila embeds, so the header's exact
 * compiler version check passes.
 */
int main(int argc, char** argv)
{
    const llvm::InitLLVM llvm_runtime(argc, argv);

    std::string error;
    const auto options = parse(argc, argv, error);
    if (!options) {
        return fail(error + "\n" + std::string(k_usage));
    }

    auto assembled = MayaFlux::Platform::SystemConfig::interpreter_flags(options->include_paths, CLANG_VERSION_MAJOR);
    if (!assembled) {
        std::string message = "cannot find pch.h";
        for (const auto& path : assembled.error().tried) {
            message += "\n  tried " + path.string();
        }
        return fail(message);
    }
    for (const auto& note : assembled->notes) {
        if (note.level == MayaFlux::Platform::InterpreterFlagNote::Level::Warn) {
            std::cerr << "warning: " << note.text << '\n';
        }
    }

    std::error_code code;
    const std::filesystem::path output = std::filesystem::absolute(options->output, code);
    std::filesystem::create_directories(output.parent_path(), code);
    if (code) {
        return fail("cannot create " + output.parent_path().string() + ": " + code.message());
    }

    const std::filesystem::path prelude = output.parent_path() / (output.stem().string() + ".prelude.hpp");
    if (!write_if_changed(prelude, "#include \"pch.h\"\n#include \"MayaFlux/MayaFlux.hpp\"\n")) {
        return fail("cannot write " + prelude.string());
    }

    std::vector<std::string> command { "clang++" };
    command.insert(command.end(), assembled->flags.begin(), assembled->flags.end());
    command.insert(command.end(), { "-w", "-Xclang", "-fincremental-extensions", "-x", "c++-header", prelude.string(), "-o", output.string() });
    const bool own_depfile = options->depfile.empty();
    const std::filesystem::path depfile = own_depfile ? std::filesystem::path(output.string() + ".d") : options->depfile;
    const std::string depfile_target = own_depfile ? output.string() : options->depfile_target;
    command.insert(command.end(), { "-MD", "-MF", depfile.string(), "-MT", depfile_target });

    if (options->verbose) {
        for (const auto& argument : command) {
            std::cerr << argument << '\n';
        }
    }

    auto files = llvm::makeIntrusiveRefCnt<clang::FileManager>(clang::FileSystemOptions {});
    std::shared_ptr<clang::DependencyCollector> dependencies;
    clang::tooling::ToolInvocation invocation(
        command, std::make_unique<GenerateRecordedPCHAction>(dependencies), files.get());
    const std::filesystem::path record = output.string() + ".inputs";
    std::filesystem::remove(record, code);
    if (!invocation.run()) {
        std::filesystem::remove(output, code);
        return fail("precompiled header generation failed");
    }

    std::vector<std::filesystem::path> inputs;
    for (const auto& filename : dependencies->getDependencies()) {
        inputs.emplace_back(filename);
    }
    const bool recorded = !inputs.empty() && write_input_record(record, inputs);
    if (own_depfile) {
        std::filesystem::remove(depfile, code);
    }
    if (!recorded) {
        std::filesystem::remove(output, code);
        std::filesystem::remove(record, code);
        return fail("cannot record the files the precompiled header covers");
    }
    return 0;
}
