#include "ExportCollector.hpp"

#include <clang/AST/Attr.h>
#include <clang/AST/GlobalDecl.h>
#include <clang/AST/Mangle.h>
#include <clang/Basic/ABI.h>
#include <clang/Basic/TargetInfo.h>
#include <clang/Basic/Visibility.h>

namespace MayaFlux::Reflect::Tool {

namespace {

    constexpr const char* unit_id = "unit";

    std::string canonical_text(llvm::StringRef file)
    {
        llvm::SmallString<256> resolved;
        if (llvm::sys::fs::real_path(file, resolved)) {
            return std::filesystem::path(file.str()).generic_string();
        }
        return std::filesystem::path(resolved.str().str()).generic_string();
    }

    std::string access_of(const clang::NamedDecl* declaration)
    {
        switch (declaration->getAccess()) {
        case clang::AS_public:
            return "public";
        case clang::AS_protected:
            return "protected";
        case clang::AS_private:
            return "private";
        case clang::AS_none:
            break;
        }
        return "none";
    }

    class Visitor : public clang::RecursiveASTVisitor<Visitor> {
    public:
        Visitor(clang::ASTContext& context, const std::vector<std::string>& roots, std::vector<ExpectedSymbol>& expected)
            : m_context(context)
            , m_roots(roots)
            , m_expected(expected)
            , m_mangler(context.createMangleContext())
            , m_microsoft(context.getTargetInfo().getCXXABI().isMicrosoft())
            , m_coff(context.getTargetInfo().getTriple().isOSBinFormatCOFF())
        {
        }

        [[nodiscard]] bool shouldVisitTemplateInstantiations() const { return true; }

        bool VisitFunctionDecl(clang::FunctionDecl* function)
        {
            if (!wants(function) || !in_roots(function) || !m_seen.insert(function->getCanonicalDecl()).second) {
                return true;
            }

            ExpectedSymbol symbol;
            if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(function)) {
                symbol.names.push_back(mangle(clang::GlobalDecl(constructor, clang::Ctor_Complete)));
                if (!m_microsoft) {
                    symbol.names.push_back(mangle(clang::GlobalDecl(constructor, clang::Ctor_Base)));
                }
            } else if (const auto* destructor = llvm::dyn_cast<clang::CXXDestructorDecl>(function)) {
                const bool separate_complete = !m_microsoft || destructor->getParent()->getNumVBases() != 0;
                symbol.names.push_back(mangle(clang::GlobalDecl(destructor,
                    separate_complete ? clang::Dtor_Complete : clang::Dtor_Base)));
                if (!m_microsoft) {
                    symbol.names.push_back(mangle(clang::GlobalDecl(destructor, clang::Dtor_Base)));
                }
            } else {
                symbol.names.push_back(mangle(clang::GlobalDecl(function)));
            }
            symbol.declaration = function->getQualifiedNameAsString() + " " + function->getType().getAsString();
            symbol.location = function->getLocation().printToString(m_context.getSourceManager());
            symbol.access = access_of(function);
            m_expected.push_back(std::move(symbol));
            return true;
        }

        bool VisitVarDecl(clang::VarDecl* variable)
        {
            if (!wants(variable) || !in_roots(variable) || !m_seen.insert(variable->getCanonicalDecl()).second) {
                return true;
            }

            ExpectedSymbol symbol;
            symbol.names.push_back(mangle(clang::GlobalDecl(variable)));
            symbol.declaration = variable->getQualifiedNameAsString() + " " + variable->getType().getAsString();
            symbol.location = variable->getLocation().printToString(m_context.getSourceManager());
            symbol.access = access_of(variable);
            m_expected.push_back(std::move(symbol));
            return true;
        }

    private:
        [[nodiscard]] bool exported(const clang::NamedDecl* declaration) const
        {
            if (m_coff) {
                return declaration->hasAttr<clang::DLLExportAttr>();
            }
            return declaration->getVisibility() == clang::DefaultVisibility;
        }

        [[nodiscard]] static clang::TemplateSpecializationKind kind_of(const clang::FunctionDecl* function)
        {
            clang::TemplateSpecializationKind kind = function->getTemplateSpecializationKind();
            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function);
            const auto* owner = method == nullptr ? nullptr : llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(method->getParent());
            if (owner == nullptr) {
                return kind;
            }
            const clang::TemplateSpecializationKind parent = owner->getSpecializationKind();
            if (parent == clang::TSK_ExplicitInstantiationDeclaration || parent == clang::TSK_ExplicitInstantiationDefinition) {
                return parent;
            }
            if (parent == clang::TSK_ImplicitInstantiation && kind == clang::TSK_Undeclared) {
                return parent;
            }
            return kind;
        }

        [[nodiscard]] bool wants(const clang::FunctionDecl* function) const
        {
            if (function->isImplicit() || function->isDeleted() || function->isPureVirtual()
                || function->getBuiltinID() != 0 || function->isTemplated()
                || function->getDescribedFunctionTemplate() != nullptr
                || !function->isExternallyVisible() || !exported(function)) {
                return false;
            }

            switch (kind_of(function)) {
            case clang::TSK_ImplicitInstantiation:
            case clang::TSK_ExplicitInstantiationDefinition:
                return false;
            case clang::TSK_ExplicitInstantiationDeclaration:
                return true;
            case clang::TSK_Undeclared:
            case clang::TSK_ExplicitSpecialization:
                return !function->isInlined() && !function->isDefined();
            }
            return false;
        }

        [[nodiscard]] bool wants(const clang::VarDecl* variable) const
        {
            if (variable->isImplicit() || variable->isTemplated() || variable->isStaticLocal()
                || !variable->hasGlobalStorage() || variable->isInline() || variable->isConstexpr()
                || !variable->isExternallyVisible() || !exported(variable)) {
                return false;
            }

            const clang::TemplateSpecializationKind kind = variable->getTemplateSpecializationKind();
            if (kind == clang::TSK_ImplicitInstantiation || kind == clang::TSK_ExplicitInstantiationDefinition) {
                return false;
            }
            if (kind == clang::TSK_ExplicitInstantiationDeclaration) {
                return true;
            }
            if (variable->isThisDeclarationADefinition(m_context) != clang::VarDecl::DeclarationOnly) {
                return false;
            }
            return !(variable->isStaticDataMember() && variable->hasInit());
        }

        [[nodiscard]] bool in_roots(const clang::Decl* declaration)
        {
            const clang::SourceManager& manager = m_context.getSourceManager();
            const clang::SourceLocation location = manager.getExpansionLoc(declaration->getLocation());
            if (location.isInvalid() || manager.isInSystemHeader(location)) {
                return false;
            }

            const clang::FileID file = manager.getFileID(location);
            if (const auto found = m_files.find(file); found != m_files.end()) {
                return found->second;
            }

            bool inside = false;
            const llvm::StringRef name = manager.getFilename(location);
            if (!name.empty()) {
                const std::string path = canonical_text(name);
                inside = std::ranges::any_of(m_roots, [&path](const std::string& root) { return path.starts_with(root); });
            }
            m_files.emplace(file, inside);
            return inside;
        }

        [[nodiscard]] std::string mangle(clang::GlobalDecl declaration)
        {
            std::string name;
            llvm::raw_string_ostream stream(name);
            m_mangler->mangleName(declaration, stream);
            stream.flush();
            return name;
        }

        clang::ASTContext& m_context;
        const std::vector<std::string>& m_roots;
        std::vector<ExpectedSymbol>& m_expected;
        std::unique_ptr<clang::MangleContext> m_mangler;
        bool m_microsoft;
        bool m_coff;
        std::set<const clang::Decl*> m_seen;
        std::map<clang::FileID, bool> m_files;
    };

}

ExportCollector::ExportCollector(const std::vector<std::filesystem::path>& roots)
{
    for (const auto& root : roots) {
        std::string text = root.generic_string();
        if (!text.ends_with('/')) {
            text += '/';
        }
        m_roots.push_back(std::move(text));
    }
}

void ExportCollector::attach(clang::ast_matchers::MatchFinder& finder)
{
    finder.addMatcher(clang::ast_matchers::translationUnitDecl().bind(unit_id), this);
}

void ExportCollector::run(const clang::ast_matchers::MatchFinder::MatchResult& result)
{
    const auto* unit = result.Nodes.getNodeAs<clang::TranslationUnitDecl>(unit_id);
    if (unit == nullptr || result.Context == nullptr) {
        return;
    }

    Visitor visitor(*result.Context, m_roots, m_expected);
    visitor.TraverseDecl(const_cast<clang::TranslationUnitDecl*>(unit));

    std::ranges::stable_sort(m_expected, [](const ExpectedSymbol& left, const ExpectedSymbol& right) {
        return left.location < right.location;
    });
}

}
