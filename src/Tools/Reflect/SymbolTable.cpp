#include "SymbolTable.hpp"

#include <llvm/Object/Binary.h>
#include <llvm/Object/COFF.h>
#include <llvm/Object/ELFObjectFile.h>
#include <llvm/Object/ObjectFile.h>

namespace MayaFlux::Reflect::Tool {

namespace {

    bool failed(llvm::Error result)
    {
        if (result) {
            llvm::consumeError(std::move(result));
            return true;
        }
        return false;
    }

    bool failed(std::error_code result)
    {
        return static_cast<bool>(result);
    }

    void add_symbol(const llvm::object::SymbolRef& symbol, bool strip_underscore, std::unordered_set<std::string>& names)
    {
        auto flags = symbol.getFlags();
        if (!flags) {
            llvm::consumeError(flags.takeError());
            return;
        }
        constexpr uint32_t global_or_weak = llvm::object::SymbolRef::SF_Global | llvm::object::SymbolRef::SF_Weak;
        if ((*flags & llvm::object::SymbolRef::SF_Undefined) != 0 || (*flags & global_or_weak) == 0) {
            return;
        }

        auto name = symbol.getName();
        if (!name) {
            llvm::consumeError(name.takeError());
            return;
        }
        std::string text = name->str();
        if (strip_underscore && text.starts_with('_')) {
            text.erase(0, 1);
        }
        names.insert(std::move(text));
    }

}

bool read_exports(const std::filesystem::path& path, std::unordered_set<std::string>& names, std::string& error)
{
    auto binary = llvm::object::createBinary(path.string());
    if (!binary) {
        error = "cannot read " + path.string() + ": " + llvm::toString(binary.takeError());
        return false;
    }

    const auto* object = llvm::dyn_cast<llvm::object::ObjectFile>(binary->getBinary());
    if (object == nullptr) {
        error = path.string() + " is not a single object file";
        return false;
    }

    if (const auto* coff = llvm::dyn_cast<llvm::object::COFFObjectFile>(object)) {
        for (const llvm::object::ExportDirectoryEntryRef& entry : coff->export_directories()) {
            llvm::StringRef name;
            if (!failed(entry.getSymbolName(name)) && !name.empty()) {
                names.insert(name.str());
            }
        }
        return true;
    }

    if (const auto* elf = llvm::dyn_cast<llvm::object::ELFObjectFileBase>(object)) {
        for (const llvm::object::ELFSymbolRef& symbol : elf->getDynamicSymbolIterators()) {
            add_symbol(symbol, false, names);
        }
        return true;
    }

    const bool strip_underscore = object->isMachO();
    for (const llvm::object::SymbolRef& symbol : object->symbols()) {
        add_symbol(symbol, strip_underscore, names);
    }
    return true;
}

}
