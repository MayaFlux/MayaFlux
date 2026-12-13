#pragma once

namespace MayaFlux::Reflect::Tool {

/**
 * @struct ExpectedSymbol
 * @brief A declaration whose definition the library must supply, and the names the library may export it under.
 *
 * A constructor or destructor lists its complete and its base object variants, of which the library needs one.
 * access is public, protected or private for a member and none for anything else, since only a public member
 * can be called from live code directly.
 */
struct ExpectedSymbol {
    std::vector<std::string> names;
    std::string declaration;
    std::string location;
    std::string access;
};

/**
 * @class ExportCollector
 * @brief Lists every declaration in the scanned headers that live code can only resolve from the library, with its mangled name.
 *
 * A declaration counts when it sits in a header under the roots, has external linkage, is exported under the
 * scan's own rules (default visibility, or dllexport on COFF), is not a template or a member of one, and is not
 * defined in the headers: non inline functions, extern variables, static data members without an initializer,
 * explicit specializations, and the members of explicit instantiation declarations. Names are mangled for the
 * scan's target, so they are the names Clang asks the library for when it compiles the same headers.
 *
 * Attach it to a MatchFinder, run the finder, then read expected().
 */
class ExportCollector : public clang::ast_matchers::MatchFinder::MatchCallback {
public:
    /** @param roots Directories, canonical, whose headers hold the declarations to list. */
    explicit ExportCollector(const std::vector<std::filesystem::path>& roots);

    /** @brief Registers the matcher for the translation unit on @p finder. */
    void attach(clang::ast_matchers::MatchFinder& finder);

    void run(const clang::ast_matchers::MatchFinder::MatchResult& result) override;

    /** @brief The declarations found, ordered by location, each once. */
    [[nodiscard]] const std::vector<ExpectedSymbol>& expected() const noexcept { return m_expected; }

private:
    std::vector<std::string> m_roots;
    std::vector<ExpectedSymbol> m_expected;
};

}
