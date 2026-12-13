#include "Build.hpp"
#include "ExportCollector.hpp"
#include "Scan.hpp"
#include "SymbolTable.hpp"

#ifndef MAYAFLUX_REFLECT_RESOURCE_DIR
#define MAYAFLUX_REFLECT_RESOURCE_DIR ""
#endif

namespace {

using namespace MayaFlux::Reflect::Tool;

int fail(const std::string& message)
{
    std::cerr << message << '\n';
    return 1;
}

bool canonical_roots(const std::vector<std::string>& given, std::vector<std::filesystem::path>& roots, std::string& error)
{
    std::vector<std::filesystem::path> wanted;
    for (const auto& root : given) {
        wanted.emplace_back(root);
    }
    if (wanted.empty()) {
        wanted.emplace_back(std::filesystem::is_directory("src/MayaFlux") ? "src/MayaFlux" : "src");
    }

    for (const auto& root : wanted) {
        std::error_code code;
        const auto canonical = std::filesystem::canonical(root, code);
        if (code) {
            error = "cannot read root " + root.string();
            return false;
        }
        roots.push_back(canonical);
    }
    return true;
}

}

int main(int argc, const char** argv)
{
    llvm::cl::OptionCategory category("mayaflux-exports options");
    llvm::cl::list<std::string> roots("root",
        llvm::cl::desc("Directory whose headers hold the declarations to check "
                       "(default: src/MayaFlux when it exists, else src)"),
        llvm::cl::value_desc("path"), llvm::cl::cat(category));
    llvm::cl::list<std::string> headers("header",
        llvm::cl::desc("Header the scan includes, as live code does (default: MayaFlux.hpp in the first root)"),
        llvm::cl::value_desc("file"), llvm::cl::cat(category));
    llvm::cl::list<std::string> libraries("library",
        llvm::cl::desc("Shared library whose exports are read; repeat for every library the headers declare symbols of"),
        llvm::cl::value_desc("file"), llvm::cl::cat(category));
    llvm::cl::opt<std::string> build_path("p",
        llvm::cl::desc("Directory holding compile_commands.json"),
        llvm::cl::value_desc("dir"), llvm::cl::init("build"), llvm::cl::cat(category));
    llvm::cl::opt<std::string> translation_unit("translation-unit",
        llvm::cl::desc("Source file whose compile command is borrowed for the scan"),
        llvm::cl::value_desc("file"), llvm::cl::cat(category));
    llvm::cl::opt<std::string> resource_dir("resource-dir",
        llvm::cl::desc("Clang resource directory holding the builtin headers (default: the baked one, else clang's own)"),
        llvm::cl::value_desc("dir"), llvm::cl::init(MAYAFLUX_REFLECT_RESOURCE_DIR), llvm::cl::cat(category));
    llvm::cl::list<std::string> extra_args("extra-arg",
        llvm::cl::desc("Extra Clang argument added to the scan"),
        llvm::cl::value_desc("argument"), llvm::cl::cat(category));
    llvm::cl::opt<std::string> prefix_header("prefix-header",
        llvm::cl::desc("Header the scan force-includes in place of the generated cmake_pch.hxx of the borrowed command"),
        llvm::cl::value_desc("file"), llvm::cl::cat(category));
    llvm::cl::opt<bool> list("list",
        llvm::cl::desc("Print the symbols the headers need, without reading any library"),
        llvm::cl::cat(category));

    llvm::cl::HideUnrelatedOptions(category);
    llvm::cl::ParseCommandLineOptions(argc, argv,
        "Checks that the libraries export every symbol that live code compiling the public headers asks them for.\n"
        "Exit 1 when a declaration has no exported symbol, or the scan fails.\n");

    std::string error;
    std::vector<std::filesystem::path> root_paths;
    if (!canonical_roots(std::vector<std::string>(roots.begin(), roots.end()), root_paths, error)) {
        return fail(error);
    }

    std::vector<std::filesystem::path> header_paths;
    for (const auto& header : headers) {
        std::error_code code;
        const auto canonical = std::filesystem::canonical(header, code);
        if (code) {
            return fail("cannot read header " + header);
        }
        header_paths.push_back(canonical);
    }
    if (header_paths.empty()) {
        std::error_code code;
        const auto umbrella = std::filesystem::canonical(root_paths.front() / "MayaFlux.hpp", code);
        if (code) {
            return fail("no --header given and " + (root_paths.front() / "MayaFlux.hpp").string() + " does not exist");
        }
        header_paths.push_back(umbrella);
    }

    if (!list && libraries.empty()) {
        return fail("--library is required unless --list is given");
    }

    ScanInput input;
    input.build_path = build_path.getValue();
    input.translation_unit = translation_unit.getValue();
    input.roots = root_paths;
    input.headers = header_paths;
    input.resource_dir = resolve_resource_dir(resource_dir.getValue());
    input.extra_args.assign(extra_args.begin(), extra_args.end());
    input.prefix_header = prefix_header.getValue();

    ExportCollector collector(root_paths);
    if (!scan(input, [&collector](clang::ast_matchers::MatchFinder& finder) { collector.attach(finder); }, error)) {
        return fail(error);
    }
    if (collector.expected().empty()) {
        return fail("no declaration in the scanned headers needs a library symbol");
    }

    if (list) {
        for (const auto& symbol : collector.expected()) {
            std::cout << symbol.names.front() << '\n';
        }
        return 0;
    }

    std::unordered_set<std::string> exported;
    for (const auto& library : libraries) {
        if (!read_exports(library, exported, error)) {
            return fail(error);
        }
    }

    std::size_t missing = 0;
    for (const auto& symbol : collector.expected()) {
        const bool found = std::ranges::any_of(symbol.names, [&exported](const std::string& name) {
            return exported.contains(name);
        });
        if (found) {
            continue;
        }
        ++missing;
        std::cerr << symbol.location << ": [" << symbol.access << "] " << symbol.declaration << '\n'
                  << "    " << symbol.names.front() << '\n';
    }

    if (missing == 0) {
        std::cout << "All " << collector.expected().size() << " declarations that live code resolves from the library are exported ("
                  << libraries.size() << " libraries, " << exported.size() << " symbols)\n";
        return 0;
    }
    std::cout << missing << " of " << collector.expected().size() << " declarations have no exported symbol\n";
    return 1;
}
