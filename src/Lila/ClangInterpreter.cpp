#include "ClangInterpreter.hpp"

#include "Commentator.hpp"
#include "JitExceptions.hpp"

#include "MayaFlux/Transitive/Platform/HostEnvironment.hpp"

#ifdef MAYAFLUX_COMPILER_MSVC
#pragma warning(push)
#pragma warning(disable : 4291) // no matching operator delete found
#pragma warning(disable : 4805) // unsafe mix of type 'unsigned int' and type 'bool' in operation
#endif

#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>

#include <llvm/Support/TargetSelect.h>
#include <llvm/TargetParser/Host.h>

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTMutationListener.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Type.h>
#include <clang/Basic/FileManager.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/Version.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Interpreter/IncrementalExecutor.h>
#include <clang/Interpreter/Interpreter.h>
#include <clang/Interpreter/Value.h>
#include <clang/Sema/Sema.h>

#ifdef MAYAFLUX_PLATFORM_WINDOWS
#include <llvm/ExecutionEngine/Orc/AbsoluteSymbols.h>
#include <llvm/ExecutionEngine/Orc/ExecutionUtils.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <typeinfo>
#endif

#ifdef MAYAFLUX_PLATFORM_LINUX
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/ReplaceConstant.h>

#include <dlfcn.h>
#include <link.h>
#endif

#ifdef MAYAFLUX_PLATFORM_MACOS
#include <llvm/IR/Constants.h>
#include <llvm/IR/Module.h>

#include <dlfcn.h>
#endif

#ifdef MAYAFLUX_COMPILER_MSVC
#pragma warning(pop)
#endif

#include "MayaFlux/Transitive/Parallel/Dispatch.hpp"

#include <fstream>

namespace Lila {

#ifdef MAYAFLUX_PLATFORM_WINDOWS
extern "C" extern __declspec(thread) int _Init_thread_epoch;

namespace {

    /**
     * @brief The calling thread's static initialization epoch, for JIT code.
     */
    int current_init_thread_epoch()
    {
        return _Init_thread_epoch;
    }

    /**
     * @brief Makes function local statics read the runtime's own epoch.
     *
     * The JIT emulates thread local storage, so it would give the module a copy
     * of the epoch that the runtime never advances.
     */
    void read_runtime_init_epoch(llvm::Module& module)
    {
        auto* epoch = module.getNamedGlobal("_Init_thread_epoch");
        if (!epoch) {
            return;
        }

        std::vector<llvm::LoadInst*> loads;
        for (auto& function : module) {
            for (auto& block : function) {
                for (auto& instruction : block) {
                    auto* load = llvm::dyn_cast<llvm::LoadInst>(&instruction);
                    if (!load) {
                        continue;
                    }
                    llvm::Value* source = load->getPointerOperand();
                    if (auto* address = llvm::dyn_cast<llvm::IntrinsicInst>(source);
                        address && address->getIntrinsicID() == llvm::Intrinsic::threadlocal_address) {
                        source = address->getArgOperand(0);
                    }
                    if (source == epoch) {
                        loads.push_back(load);
                    }
                }
            }
        }

        auto read = module.getOrInsertFunction("lila_init_thread_epoch",
            llvm::Type::getInt32Ty(module.getContext()));

        for (auto* load : loads) {
            llvm::IRBuilder<> builder(load);
            auto* address = llvm::dyn_cast<llvm::IntrinsicInst>(load->getPointerOperand());
            load->replaceAllUsesWith(builder.CreateCall(read));
            load->eraseFromParent();
            if (address && address->use_empty()) {
                address->eraseFromParent();
            }
        }

        if (epoch->use_empty()) {
            epoch->eraseFromParent();
        }
    }

    /**
     * @brief The allocator the rest of the process uses, for JIT code's operator new and delete.
     *
     * LLVM's libraries replace malloc inside this DLL with their own, so this
     * DLL's operators would hand out memory the host cannot free, and free the
     * host's memory as their own. Everything built against the dynamic runtime
     * shares ucrtbase's heap.
     */
    struct ProcessHeap {
        void* (*allocate)(std::size_t) {};
        void (*release)(void*) {};
        void* (*allocate_aligned)(std::size_t, std::size_t) {};
        void (*release_aligned)(void*) {};
    };

    const ProcessHeap& process_heap()
    {
        static const ProcessHeap heap = [] {
            const HMODULE runtime = LoadLibraryW(L"ucrtbase.dll");
            ProcessHeap found;
            found.allocate = reinterpret_cast<decltype(found.allocate)>(GetProcAddress(runtime, "malloc"));
            found.release = reinterpret_cast<decltype(found.release)>(GetProcAddress(runtime, "free"));
            found.allocate_aligned = reinterpret_cast<decltype(found.allocate_aligned)>(GetProcAddress(runtime, "_aligned_malloc"));
            found.release_aligned = reinterpret_cast<decltype(found.release_aligned)>(GetProcAddress(runtime, "_aligned_free"));
            return found;
        }();
        return heap;
    }

    void* jit_new(std::size_t size)
    {
        if (void* memory = process_heap().allocate(size ? size : 1)) {
            return memory;
        }
        throw std::bad_alloc();
    }

    void* jit_new_nothrow(std::size_t size, const std::nothrow_t&) noexcept
    {
        return process_heap().allocate(size ? size : 1);
    }

    void* jit_new_aligned(std::size_t size, std::align_val_t alignment)
    {
        if (void* memory = process_heap().allocate_aligned(size ? size : 1, static_cast<std::size_t>(alignment))) {
            return memory;
        }
        throw std::bad_alloc();
    }

    void* jit_new_aligned_nothrow(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
    {
        return process_heap().allocate_aligned(size ? size : 1, static_cast<std::size_t>(alignment));
    }

    void jit_delete(void* memory) noexcept { process_heap().release(memory); }
    void jit_delete_sized(void* memory, std::size_t) noexcept { process_heap().release(memory); }
    void jit_delete_nothrow(void* memory, const std::nothrow_t&) noexcept { process_heap().release(memory); }
    void jit_delete_aligned(void* memory, std::align_val_t) noexcept { process_heap().release_aligned(memory); }
    void jit_delete_aligned_sized(void* memory, std::size_t, std::align_val_t) noexcept { process_heap().release_aligned(memory); }
    void jit_delete_aligned_nothrow(void* memory, std::align_val_t, const std::nothrow_t&) noexcept { process_heap().release_aligned(memory); }

    llvm::Error define_runtime_symbols(llvm::orc::LLJIT& jit)
    {
        if (auto defined = JitExceptions::define_symbols(jit)) {
            return defined;
        }

        llvm::orc::SymbolMap symbols;

        const auto add = [&jit, &symbols](const char* name, auto* address) {
            symbols[jit.getExecutionSession().intern(name)] = llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(address), llvm::JITSymbolFlags::Exported);
        };

        void* type_info_vftable = *reinterpret_cast<void* const*>(&typeid(int));

        jit.getIRTransformLayer().setTransform(
            [](llvm::orc::ThreadSafeModule module, llvm::orc::MaterializationResponsibility&)
                -> llvm::Expected<llvm::orc::ThreadSafeModule> {
                module.withModuleDo([](llvm::Module& contents) {
                    JitExceptions::prepare_module(contents);
                    read_runtime_init_epoch(contents);
                });
                return std::move(module);
            });

        add("lila_init_thread_epoch", &current_init_thread_epoch);
        add("??_7type_info@@6B@", type_info_vftable);
        add("??2@YAPEAX_K@Z", &jit_new);
        add("??_U@YAPEAX_K@Z", &jit_new);
        add("??2@YAPEAX_KAEBUnothrow_t@std@@@Z", &jit_new_nothrow);
        add("??_U@YAPEAX_KAEBUnothrow_t@std@@@Z", &jit_new_nothrow);
        add("??2@YAPEAX_KW4align_val_t@std@@@Z", &jit_new_aligned);
        add("??_U@YAPEAX_KW4align_val_t@std@@@Z", &jit_new_aligned);
        add("??2@YAPEAX_KW4align_val_t@std@@AEBUnothrow_t@1@@Z", &jit_new_aligned_nothrow);
        add("??_U@YAPEAX_KW4align_val_t@std@@AEBUnothrow_t@1@@Z", &jit_new_aligned_nothrow);
        add("??3@YAXPEAX@Z", &jit_delete);
        add("??_V@YAXPEAX@Z", &jit_delete);
        add("??3@YAXPEAX_K@Z", &jit_delete_sized);
        add("??_V@YAXPEAX_K@Z", &jit_delete_sized);
        add("??3@YAXPEAXAEBUnothrow_t@std@@@Z", &jit_delete_nothrow);
        add("??_V@YAXPEAXAEBUnothrow_t@std@@@Z", &jit_delete_nothrow);
        add("??3@YAXPEAXW4align_val_t@std@@@Z", &jit_delete_aligned);
        add("??_V@YAXPEAXW4align_val_t@std@@@Z", &jit_delete_aligned);
        add("??3@YAXPEAX_KW4align_val_t@std@@@Z", &jit_delete_aligned_sized);
        add("??_V@YAXPEAX_KW4align_val_t@std@@@Z", &jit_delete_aligned_sized);
        add("??3@YAXPEAXW4align_val_t@std@@AEBUnothrow_t@1@@Z", &jit_delete_aligned_nothrow);
        add("??_V@YAXPEAXW4align_val_t@std@@AEBUnothrow_t@1@@Z", &jit_delete_aligned_nothrow);
        add("?_Facet_Register@std@@YAXPEAV_Facet_base@1@@Z", &std::_Facet_Register);

        if (auto defined = jit.getMainJITDylib().define(llvm::orc::absoluteSymbols(std::move(symbols)))) {
            return defined;
        }

        auto generator = llvm::orc::DynamicLibrarySearchGenerator::Load(
            "ucrtbase.dll", jit.getDataLayout().getGlobalPrefix());
        if (!generator) {
            return generator.takeError();
        }
        jit.getMainJITDylib().addGenerator(std::move(*generator));

        return llvm::Error::success();
    }
}
#endif

#if defined(MAYAFLUX_PLATFORM_LINUX) || defined(MAYAFLUX_PLATFORM_MACOS)
namespace {

#ifdef MAYAFLUX_PLATFORM_LINUX
    /**
     * @brief Where a thread local variable lives, as the dynamic loader's `tls_index`.
     */
    struct ThreadLocalIndex {
        std::size_t module {};
        std::size_t offset {};
    };

    /**
     * @brief Finds the module and the offset inside its thread local block of a variable the process exports.
     *
     * Asks the loader once, on the calling thread. The address it returns is
     * this thread's copy, so it is matched against each module's block for
     * this thread to get the pair that names the variable on every thread.
     *
     * @return The index, or nothing when the process does not export the
     *         variable or no module's block holds the address.
     */
    std::optional<ThreadLocalIndex> locate_thread_local(const std::string& name)
    {
        const void* address = dlsym(RTLD_DEFAULT, name.c_str());
        if (!address) {
            return std::nullopt;
        }

        struct Search {
            const char* address {};
            std::optional<ThreadLocalIndex> found;
        } search { static_cast<const char*>(address), std::nullopt };

        dl_iterate_phdr(
            [](dl_phdr_info* info, std::size_t, void* data) -> int {
                auto& search = *static_cast<Search*>(data);
                if (info->dlpi_tls_modid == 0 || !info->dlpi_tls_data) {
                    return 0;
                }
                std::size_t size = 0;
                for (int i = 0; i < info->dlpi_phnum; ++i) {
                    if (info->dlpi_phdr[i].p_type == PT_TLS) {
                        size = info->dlpi_phdr[i].p_memsz;
                    }
                }
                const auto* begin = static_cast<const char*>(info->dlpi_tls_data);
                if (search.address >= begin && search.address < begin + size) {
                    search.found = ThreadLocalIndex { info->dlpi_tls_modid, static_cast<std::size_t>(search.address - begin) };
                    return 1;
                }
                return 0;
            },
            &search);

        return search.found;
    }

    /**
     * @brief Makes thread local variables of the process's own libraries reachable from JIT code.
     *
     * The JIT emulates thread local storage, so a variable it only declares is
     * looked up as emulated, and a library's own variable is a native one. For
     * every such variable that the process exports, the loader is asked once,
     * here, which module holds it and where, and each access in the JIT code
     * is a call to the loader's `__tls_get_addr` with that pair. The call is
     * made by address, because the name belongs to the ORC runtime inside the
     * JIT. No access takes the
     * loader's lock, so one on the audio thread never waits for a library
     * being loaded. A variable an earlier input defined is not exported by
     * the process, so it stays as it is.
     */
    void route_external_thread_locals(llvm::Module& module)
    {
        std::vector<std::pair<llvm::GlobalVariable*, ThreadLocalIndex>> external;
        for (auto& global : module.globals()) {
            if (global.isThreadLocal() && global.isDeclaration()) {
                if (const auto index = locate_thread_local(global.getName().str())) {
                    external.emplace_back(&global, *index);
                }
            }
        }
        if (external.empty()) {
            return;
        }

        void* tls_get_addr = dlsym(RTLD_DEFAULT, "__tls_get_addr");
        if (!tls_get_addr) {
            return;
        }

        llvm::LLVMContext& context = module.getContext();
        auto* pointer = llvm::PointerType::getUnqual(context);
        auto* word = module.getDataLayout().getIntPtrType(context);
        auto* index_type = llvm::StructType::get(context, { word, word });
        auto* lookup_type = llvm::FunctionType::get(pointer, { pointer }, false);
        auto* lookup = llvm::ConstantExpr::getIntToPtr(
            llvm::ConstantInt::get(word, reinterpret_cast<std::uintptr_t>(tls_get_addr)), pointer);

        for (const auto& [global, where] : external) {
            llvm::convertUsersOfConstantsToInstructions(global);

            auto* index = new llvm::GlobalVariable(module, index_type, true, llvm::GlobalValue::PrivateLinkage,
                llvm::ConstantStruct::get(index_type, { llvm::ConstantInt::get(word, where.module), llvm::ConstantInt::get(word, where.offset) }));

            const auto address_before = [&](llvm::Instruction* position) {
                llvm::IRBuilder<> builder(position);
                return builder.CreateCall(lookup_type, lookup, { index });
            };

            std::vector<llvm::Instruction*> users;
            for (auto* user : global->users()) {
                if (auto* instruction = llvm::dyn_cast<llvm::Instruction>(user)) {
                    users.push_back(instruction);
                }
            }

            for (auto* user : users) {
                if (auto* phi = llvm::dyn_cast<llvm::PHINode>(user)) {
                    for (unsigned i = 0; i < phi->getNumIncomingValues(); ++i) {
                        if (phi->getIncomingValue(i) == global) {
                            phi->setIncomingValue(i, address_before(phi->getIncomingBlock(i)->getTerminator()));
                        }
                    }
                } else if (auto* access = llvm::dyn_cast<llvm::IntrinsicInst>(user);
                    access && access->getIntrinsicID() == llvm::Intrinsic::threadlocal_address) {
                    access->replaceAllUsesWith(address_before(access));
                    access->eraseFromParent();
                } else {
                    user->replaceUsesOfWith(global, address_before(user));
                }
            }
        }
    }

#endif

    /**
     * @brief Binds the variables an inline function or template defines to the process's copy of them.
     *
     * Every image that compiles an inline function with a static local, or an
     * inline variable, emits its own copy, and the JIT does not unify its
     * copy with one the process already exports. So live code would see a
     * second, separate object where the library has one. Every use of such a
     * definition whose name the process exports is pointed at the process's
     * variable. The JIT has already claimed the module's symbols by the time
     * the module is transformed, so the definition stays and nothing uses it.
     * A static local's guard variable is a definition of the same kind and is
     * bound the same way, so the two stay together. A name the process does
     * not export keeps its uses. Thread local variables are left alone;
     * Linux routes them with route_external_thread_locals.
     */
    void reuse_process_variables(llvm::Module& module)
    {
        auto* word = module.getDataLayout().getIntPtrType(module.getContext());

        std::vector<std::pair<llvm::GlobalVariable*, void*>> shared;
        for (auto& global : module.globals()) {
            if (global.isDeclaration() || global.isThreadLocal() || !global.hasName() || global.getName().starts_with("llvm.")) {
                continue;
            }
            if (!global.hasLinkOnceODRLinkage() && !global.hasWeakODRLinkage()) {
                continue;
            }
            if (void* address = dlsym(RTLD_DEFAULT, global.getName().str().c_str())) {
                shared.emplace_back(&global, address);
            }
        }

        for (const auto& [global, address] : shared) {
            global->replaceAllUsesWith(llvm::ConstantExpr::getIntToPtr(
                llvm::ConstantInt::get(word, reinterpret_cast<std::uintptr_t>(address)), global->getType()));
        }
    }

#ifdef MAYAFLUX_PLATFORM_LINUX
    /**
     * @brief Makes the initializer of an inline variable run before the module's own initializer.
     *
     * Clang registers the dynamic initializer of an inline variable or a template static data member as
     * its own static constructor, tied to the variable, at the default priority. The module's own
     * constructor, which runs its top level statements, has the same priority, and the ORC runtime runs
     * equal priorities in no fixed order. So a statement could read the variable before it was
     * initialized. Giving the tied constructors the priority just before the default runs them first.
     */
    void order_inline_initializers(llvm::Module& module)
    {
        constexpr uint64_t default_priority = 65535;

        auto* constructors = module.getGlobalVariable("llvm.global_ctors");
        if (!constructors || !constructors->hasInitializer()) {
            return;
        }
        auto* list = llvm::dyn_cast<llvm::ConstantArray>(constructors->getInitializer());
        if (!list) {
            return;
        }

        std::vector<llvm::Constant*> entries;
        bool changed = false;
        for (llvm::Value* operand : list->operands()) {
            auto* entry = llvm::cast<llvm::ConstantStruct>(operand);
            auto* priority = llvm::cast<llvm::ConstantInt>(entry->getOperand(0));
            llvm::Constant* data = entry->getOperand(2);
            if (!data->isNullValue() && priority->getZExtValue() == default_priority) {
                entries.push_back(llvm::ConstantStruct::get(entry->getType(),
                    { llvm::ConstantInt::get(priority->getType(), default_priority - 1), entry->getOperand(1), data }));
                changed = true;
            } else {
                entries.push_back(entry);
            }
        }

        if (changed) {
            constructors->setInitializer(llvm::ConstantArray::get(list->getType(), entries));
        }
    }

#endif

    llvm::Error define_runtime_symbols(llvm::orc::LLJIT& jit)
    {
        jit.getIRTransformLayer().setTransform(
            [](llvm::orc::ThreadSafeModule module, llvm::orc::MaterializationResponsibility&)
                -> llvm::Expected<llvm::orc::ThreadSafeModule> {
                module.withModuleDo([](llvm::Module& contents) {
                    reuse_process_variables(contents);
#ifdef MAYAFLUX_PLATFORM_LINUX
                    route_external_thread_locals(contents);
                    order_inline_initializers(contents);
#endif
                });
                return std::move(module);
            });
        return llvm::Error::success();
    }
}
#endif

namespace {

    /**
     * @brief The executor Clang should build.
     *
     * Windows replaces Clang's default, to supply its runtime symbols and what
     * JitExceptions adds. Linux replaces it to reach the thread local
     * variables of the process's libraries. Linux and macOS replace it to bind
     * the variables of inline functions to the process's copy, and to set up
     * the ORC runtime's platform. All three keep the JIT it makes, to run
     * the destructors of evaluated code.
     *
     * @param created Receives the JIT once Clang has made it, so that the
     *        destructors of evaluated code can be run at shutdown.
     */
    std::unique_ptr<clang::IncrementalExecutorBuilder> make_executor_builder(llvm::orc::LLJIT*& created)
    {
        auto jit_builder = std::make_unique<llvm::orc::LLJITBuilder>();
        jit_builder->setNotifyCreatedCallback([&created](llvm::orc::LLJIT& jit) {
            created = &jit;
            return define_runtime_symbols(jit);
        });
#ifdef MAYAFLUX_PLATFORM_WINDOWS
        JitExceptions::configure(*jit_builder);
#endif

        auto builder = std::make_unique<clang::IncrementalExecutorBuilder>();
        builder->JITBuilder = std::move(jit_builder);
        return builder;
    }

    /**
     * @brief Whether precompiled headers were built by this compiler from the files as they are now.
     *
     * Clang does not fail cleanly on a precompiled header it rejects: it takes the process down. So
     * the header is checked against the record its builder wrote beside it, the compiler version and
     * the size and time of every file it covers, before it is ever handed to clang.
     */
    bool precompiled_headers_current(const std::filesystem::path& pch)
    {
        std::ifstream record(pch.string() + ".inputs", std::ios::binary);
        std::string line;
        if (!std::getline(record, line) || line != "clang " + clang::getClangFullRepositoryVersion()) {
            return false;
        }

        std::size_t checked = 0;
        while (std::getline(record, line)) {
            char* end = nullptr;
            const auto size = std::strtoull(line.c_str(), &end, 10);
            const auto ticks = std::strtoll(end, &end, 10);
            if (*end != ' ') {
                return false;
            }

            const std::filesystem::path input(end + 1);
            std::error_code code;
            if (std::filesystem::file_size(input, code) != size || code) {
                return false;
            }
            const auto modified = std::filesystem::last_write_time(input, code);
            if (code || modified.time_since_epoch().count() != ticks) {
                return false;
            }
            ++checked;
        }
        return checked > 0;
    }
}

struct ClangInterpreter::Impl {
    /** @brief The template specializations Clang made since the lists were last cleared. */
    struct Instantiations final : clang::ASTMutationListener {
        std::vector<clang::FunctionDecl*> functions;
        std::vector<clang::CXXRecordDecl*> classes;
        std::vector<clang::VarDecl*> variables;

        void VariableDefinitionInstantiated(const clang::VarDecl* variable) override
        {
            variables.push_back(const_cast<clang::VarDecl*>(variable));
        }

        void AddedCXXTemplateSpecialization(const clang::ClassTemplateDecl*, const clang::ClassTemplateSpecializationDecl* made) override
        {
            classes.push_back(const_cast<clang::ClassTemplateSpecializationDecl*>(made));
        }

        void AddedCXXTemplateSpecialization(const clang::FunctionTemplateDecl*, const clang::FunctionDecl* made) override
        {
            functions.push_back(const_cast<clang::FunctionDecl*>(made));
        }

        void FunctionDefinitionInstantiated(const clang::FunctionDecl* function) override
        {
            functions.push_back(const_cast<clang::FunctionDecl*>(function));
        }

        void InstantiationRequested(const clang::ValueDecl* value) override
        {
            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(value)) {
                functions.push_back(const_cast<clang::FunctionDecl*>(function));
            }
        }
    };

    Instantiations instantiated;
    std::unique_ptr<clang::Interpreter> interpreter;

    /** @brief The JIT inside the interpreter, which lives as long as the interpreter does. */
    llvm::orc::LLJIT* jit {};
    /** @brief The ORC runtime the JIT's platform was set up with, empty when it has none. */
    std::string orc_runtime;

    std::vector<std::string> include_paths;
    std::vector<std::string> compile_flags;
    std::vector<std::string> staged_flags;
    std::string target_triple;

    std::unordered_map<std::string, void*> symbol_table;
    int eval_counter = 0;
    bool has_failed_input = false;

    /** @brief A file read again after it changed, under a name of its own for each time. */
    struct Reread {
        std::string name;
        size_t prefix {}; ///< Length of the line put before its text
        unsigned times {};
    };
    std::unordered_map<std::string, Reread> reread;
};

ClangInterpreter::ClangInterpreter()
    : m_impl(std::make_unique<Impl>())
{
    m_impl->target_triple = llvm::sys::getDefaultTargetTriple();
}

ClangInterpreter::~ClangInterpreter()
{
    shutdown();
}

ClangInterpreter::ClangInterpreter(ClangInterpreter&&) noexcept = default;
ClangInterpreter& ClangInterpreter::operator=(ClangInterpreter&&) noexcept = default;

bool ClangInterpreter::initialize(bool skip_host_library_load)
{
    LILA_INFO(Emitter::INTERPRETER, "Initializing Clang interpreter");

#ifdef MAYAFLUX_PLATFORM_WINDOWS
    llvm::sys::DynamicLibrary::LoadLibraryPermanently("msvcp140.dll");
#endif

    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    llvm::InitializeNativeTargetAsmParser();

    auto assembled = MayaFlux::Platform::SystemConfig::interpreter_flags(m_impl->include_paths, CLANG_VERSION_MAJOR);
    if (!assembled) {
        m_last_error = "Cannot find pch.h in runtime or source locations";
        std::string separator = " (tried: ";
        for (const auto& path : assembled.error().tried) {
            m_last_error += separator + path.string();
            separator = ", ";
        }
        if (!assembled.error().tried.empty()) {
            m_last_error += ")";
        }
        LILA_ERROR(Emitter::INTERPRETER, m_last_error);
        return false;
    }

    for (const auto& note : assembled->notes) {
        if (note.level == MayaFlux::Platform::InterpreterFlagNote::Level::Warn) {
            LILA_WARN(Emitter::INTERPRETER, note.text);
        } else {
            LILA_DEBUG(Emitter::INTERPRETER, note.text);
        }
    }

    m_impl->compile_flags = std::move(assembled->flags);
    const std::filesystem::path resource_dir = assembled->resource_dir;

    if (const auto pch = MayaFlux::Platform::SystemConfig::find_interpreter_pch()) {
        if (!m_impl->staged_flags.empty()) {
            LILA_WARN(Emitter::INTERPRETER, "Compile flags were added, so the precompiled headers are not used");
        } else if (!precompiled_headers_current(*pch)) {
            LILA_WARN(Emitter::INTERPRETER, "Precompiled headers are out of date, parsing headers from source. Rebuild the project to refresh them: " + pch->string());
        } else {
            m_impl->compile_flags.emplace_back("-include-pch");
            m_impl->compile_flags.push_back(pch->string());
            LILA_DEBUG(Emitter::INTERPRETER, "Using precompiled headers: " + pch->string());
        }
    }

    m_impl->compile_flags.insert(m_impl->compile_flags.end(),
        m_impl->staged_flags.begin(), m_impl->staged_flags.end());

    std::vector<const char*> args;
    for (const auto& flag : m_impl->compile_flags) {
        args.push_back(flag.c_str());
    }

    const auto create = [&](bool with_runtime) -> llvm::Expected<std::unique_ptr<clang::Interpreter>> {
        m_impl->jit = nullptr;
        m_impl->orc_runtime.clear();
        auto executor = make_executor_builder(m_impl->jit);

        clang::IncrementalCompilerBuilder ICB;
        ICB.SetCompilerArgs(args);
#ifdef MAYAFLUX_PLATFORM_WINDOWS
        static_cast<void>(with_runtime);
#endif

        auto CI = ICB.CreateCpp();
        if (!CI) {
            return CI.takeError();
        }

#if defined(MAYAFLUX_PLATFORM_LINUX) || defined(MAYAFLUX_PLATFORM_MACOS)
        if (with_runtime) {
            const auto runtime = MayaFlux::Platform::SystemConfig::find_orc_runtime(resource_dir, llvm::sys::getDefaultTargetTriple());
            if (!runtime) {
                LILA_INFO(Emitter::INTERPRETER, resource_dir.empty()
                        ? "No clang resource directory belongs to this interpreter's clang, so the JIT keeps its generic platform"
                        : "No ORC runtime under the clang resource directory, so the JIT keeps its generic platform");
                for (const auto& path : runtime.error().tried) {
                    LILA_DEBUG(Emitter::INTERPRETER, "Tried " + path.string());
                }
            } else {
                m_impl->orc_runtime = runtime->string();
                executor->JITBuilder->setPlatformSetUp(llvm::orc::ExecutorNativePlatform(m_impl->orc_runtime));
#ifdef MAYAFLUX_PLATFORM_MACOS
                auto host = llvm::orc::JITTargetMachineBuilder::detectHost();
                if (!host) {
                    return host.takeError();
                }
                host->getOptions().EmulatedTLS = false;
                executor->JITBuilder->setJITTargetMachineBuilder(std::move(*host));
#endif
            }
        }
#endif
        return clang::Interpreter::create(std::move(*CI), std::move(executor));
    };

    auto interp = create(true);
    if (!interp && !m_impl->orc_runtime.empty()) {
        LILA_WARN(Emitter::INTERPRETER, "The interpreter could not start with the ORC runtime, so it starts without it: "
                + llvm::toString(interp.takeError()));
        interp = create(false);
    }
    if (!interp) {
        m_last_error = "Failed to create interpreter: " + llvm::toString(interp.takeError());
        LILA_ERROR(Emitter::INTERPRETER, m_last_error);
        return false;
    }

    if (!m_impl->orc_runtime.empty()) {
        LILA_INFO(Emitter::INTERPRETER, "Using the ORC runtime " + m_impl->orc_runtime);
    }

    m_impl->interpreter = std::move(*interp);

    auto& context = m_impl->interpreter->getCompilerInstance()->getASTContext();
    if (context.getASTMutationListener()) {
        LILA_WARN(Emitter::INTERPRETER, "Clang already has an AST listener, so a failed input may leave templates unlinkable");
    } else {
        context.setASTMutationListener(&m_impl->instantiated);
    }

    LILA_INFO(Emitter::INTERPRETER, "Clang interpreter created successfully");

    if (skip_host_library_load) {
        LILA_DEBUG(Emitter::INTERPRETER,
            "Skipping MayaFluxLib load: host process already resident");
    } else {
        const auto& lib_to_load = MayaFlux::Platform::SystemConfig::find_dep_library(
            "MayaFluxLib", std::string(MayaFlux::Config::INSTALL_PREFIX));

        LILA_DEBUG(Emitter::INTERPRETER, "Loading MayaFlux library: " + lib_to_load);

        if (auto err = m_impl->interpreter->LoadDynamicLibrary(lib_to_load.c_str())) {
            m_last_error = "Failed to load " + lib_to_load + ": "
                + llvm::toString(std::move(err));
            LILA_ERROR(Emitter::INTERPRETER, m_last_error);
            return false;
        }

        LILA_DEBUG(Emitter::INTERPRETER, "Loaded " + lib_to_load);
    }

    const char* header_include = "#include \"pch.h\"\n"
                                 "#include \"MayaFlux/MayaFlux.hpp\"\n";

    auto result = m_impl->interpreter->ParseAndExecute(header_include);

    if (result) {
        std::string warning = "Failed to load MayaFlux headers: " + llvm::toString(std::move(result));
        LILA_WARN(Emitter::INTERPRETER, warning);
    } else {
        LILA_INFO(Emitter::INTERPRETER, "MayaFlux headers loaded successfully");

        if (!verify_library_version()) {
            LILA_ERROR(Emitter::INTERPRETER, m_last_error);
            return false;
        }
    }

    return true;
}

bool ClangInterpreter::verify_library_version()
{
    const auto declared = eval(R"(extern "C" const char* lila_header_version() { return MAYAFLUX_VERSION; })");
    if (!declared.success) {
        m_last_error = "Cannot read the MayaFlux version the interpreter's headers declare: " + declared.error;
        return false;
    }

    const auto header_version = reinterpret_cast<const char* (*)()>(get_symbol_address("lila_header_version"));
    if (!header_version) {
        m_last_error = "Cannot find the version function the interpreter just defined for the headers";
        return false;
    }

    const auto library_version = reinterpret_cast<const char* (*)()>(get_symbol_address("mayaflux_version"));
    if (!library_version) {
        m_last_error = "The loaded MayaFluxLib does not report its version, so it predates the headers the interpreter loaded";
        return false;
    }

    const std::string_view headers = header_version();
    const std::string_view library = library_version();

    if (headers != library) {
        m_last_error = "MayaFluxLib is version " + std::string(library)
            + " but the headers the interpreter loaded are version " + std::string(headers);
        return false;
    }

    LILA_INFO(Emitter::INTERPRETER, "MayaFluxLib and interpreter headers agree on version " + std::string(library));

    return true;
}

void ClangInterpreter::hand_over_instantiations()
{
    auto& compiler = *m_impl->interpreter->getCompilerInstance();
    auto& sema = compiler.getSema();
    auto& diagnostics = compiler.getDiagnostics();
    const bool suppressed = diagnostics.getSuppressAllDiagnostics();
    diagnostics.setSuppressAllDiagnostics(true);
    diagnostics.Reset(true);

    std::vector<clang::FunctionDecl*> functions;
    std::vector<clang::VarDecl*> variables;
    std::unordered_set<clang::FunctionDecl*> attempted;

    for (bool more = true; more;) {
        const size_t first = functions.size();
        std::ranges::move(std::exchange(m_impl->instantiated.functions, {}), std::back_inserter(functions));
        std::ranges::move(std::exchange(m_impl->instantiated.variables, {}), std::back_inserter(variables));
        for (auto* record : std::exchange(m_impl->instantiated.classes, {})) {
            for (auto* member : record->decls()) {
                if (auto* method = llvm::dyn_cast<clang::FunctionDecl>(member)) {
                    functions.push_back(method);
                } else if (auto* variable = llvm::dyn_cast<clang::VarDecl>(member); variable && variable->isStaticDataMember()) {
                    variables.push_back(variable);
                }
            }
        }

        for (size_t i = first; i < functions.size(); ++i) {
            auto* function = functions[i];
            if (!function->isDefined() && function->isImplicitlyInstantiable() && function->isReferenced()
                && attempted.insert(function).second) {
                sema.InstantiateFunctionDefinition(function->getPointOfInstantiation(), function, true, false, true);
            }
        }
        sema.PerformPendingInstantiations();

        more = !m_impl->instantiated.functions.empty() || !m_impl->instantiated.classes.empty()
            || !m_impl->instantiated.variables.empty();
    }

    auto& consumer = compiler.getASTConsumer();
    for (auto* function : functions) {
        if (auto* definition = function->getDefinition(); definition && !definition->isDependentContext()) {
            consumer.HandleTopLevelDecl(clang::DeclGroupRef(definition));
        }
    }
    for (auto* variable : variables) {
        if (auto* definition = variable->getDefinition(); definition && !definition->getDeclContext()->isDependentContext()) {
            consumer.HandleTopLevelDecl(clang::DeclGroupRef(definition));
        }
    }

    diagnostics.Reset(true);
    diagnostics.setSuppressAllDiagnostics(suppressed);
}

void ClangInterpreter::hand_over_every_instantiation()
{
    struct Collector : clang::RecursiveASTVisitor<Collector> {
        std::vector<clang::FunctionDecl*> found;

        bool shouldVisitTemplateInstantiations() const { return true; }
        bool shouldVisitImplicitCode() const { return true; }

        bool VisitFunctionDecl(clang::FunctionDecl* function)
        {
            if (function->isThisDeclarationADefinition() && !function->isDependentContext()
                && function->getTemplateSpecializationKind() == clang::TSK_ImplicitInstantiation) {
                found.push_back(function);
            }
            return true;
        }
    };

    auto& compiler = *m_impl->interpreter->getCompilerInstance();
    Collector collector;
    for (auto* unit : compiler.getASTContext().getTranslationUnitDecl()->redecls()) {
        collector.TraverseDecl(unit);
    }
    for (auto* function : collector.found) {
        compiler.getASTConsumer().HandleTopLevelDecl(clang::DeclGroupRef(function));
    }
}

void ClangInterpreter::roll_back_failed_unit()
{
    auto& interpreter = *m_impl->interpreter;

    if (auto undone = interpreter.Undo(1)) {
        LILA_ERROR(Emitter::INTERPRETER, "Cannot remove the failed input: " + llvm::toString(std::move(undone)));
        return;
    }

    const std::string flush = "int lila_flush_" + std::to_string(m_impl->eval_counter) + " = 0;";
    llvm::consumeError(interpreter.ParseAndExecute(flush));
    llvm::consumeError(interpreter.Undo(1));
}

ClangInterpreter::EvalResult ClangInterpreter::eval(const std::string& code)
{
    EvalResult result;

    if (!m_impl->interpreter) {
        result.error = "Interpreter not initialized";
        LILA_ERROR(Emitter::INTERPRETER, result.error);
        return result;
    }

    LILA_DEBUG(Emitter::INTERPRETER, "Evaluating code...");

    const auto attempt = [&](bool may_retry) -> bool {
        try {
            clang::Value value;
            m_impl->instantiated.functions.clear();
            m_impl->instantiated.classes.clear();
            m_impl->instantiated.variables.clear();
            auto eval_result = m_impl->interpreter->ParseAndExecute(code, &value);

            if (!eval_result) {
                result.success = true;
                if (value.isValid() && value.hasValue()) {
                    llvm::raw_string_ostream stream(result.output);
                    value.print(stream);
                    value.dump();
                }
                LILA_DEBUG(Emitter::INTERPRETER, "Code evaluation succeeded");
                return false;
            }

            const std::string reason = llvm::toString(std::move(eval_result));

            auto functions = std::exchange(m_impl->instantiated.functions, {});
            auto classes = std::exchange(m_impl->instantiated.classes, {});
            auto variables = std::exchange(m_impl->instantiated.variables, {});
            if (reason != "Parsing failed.") {
                roll_back_failed_unit();
            }
            m_impl->instantiated.functions = std::move(functions);
            m_impl->instantiated.classes = std::move(classes);
            m_impl->instantiated.variables = std::move(variables);
            hand_over_instantiations();

            if (reason != "Parsing failed." && may_retry && m_impl->has_failed_input) {
                hand_over_every_instantiation();
                return true;
            }
            m_impl->has_failed_input = true;
            result.error = "Execution failed: " + reason;
            LILA_ERROR(Emitter::INTERPRETER, result.error);
        } catch (const std::exception& e) {
            result.error = std::string("Execution threw: ") + e.what();
            LILA_ERROR(Emitter::INTERPRETER, result.error);
        } catch (...) {
            result.error = "Execution threw a non standard exception";
            LILA_ERROR(Emitter::INTERPRETER, result.error);
        }
        return false;
    };

    const auto run = [&] {
        if (attempt(true)) {
            attempt(false);
        }
    };

    MayaFlux::Parallel::dispatch_main_sync(run);

    m_impl->eval_counter++;
    return result;
}

ClangInterpreter::EvalResult ClangInterpreter::eval_file(const std::string& filepath)
{
    EvalResult result;

    if (!std::filesystem::exists(filepath)) {
        result.error = "File does not exist: " + filepath;
        LILA_ERROR(Emitter::INTERPRETER, result.error);
        return result;
    }

    LILA_INFO(Emitter::INTERPRETER, std::string("Evaluating file: ") + filepath);

    std::string name = filepath;
    if (m_impl->interpreter) {
        MayaFlux::Parallel::dispatch_main_sync([&] { name = include_name(filepath); });
    }
    return eval("#include \"" + name + "\"\n");
}

std::string ClangInterpreter::include_name(const std::string& filepath)
{
    std::ifstream in(filepath, std::ios::binary);
    if (!in) {
        return filepath;
    }
    const std::string text { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };

    auto& compiler = *m_impl->interpreter->getCompilerInstance();
    auto& files = compiler.getFileManager();
    auto& sources = compiler.getSourceManager();

    const auto known = m_impl->reread.find(filepath);
    const std::string current = known == m_impl->reread.end() ? filepath : known->second.name;
    const size_t prefix = known == m_impl->reread.end() ? 0 : known->second.prefix;

    if (const auto entry = files.getOptionalFileRef(current)) {
        if (const auto held = sources.getMemoryBufferForFileOrNone(*entry);
            held && held->getBuffer().drop_front(prefix) == llvm::StringRef(text)) {
            return current;
        }
    }

    auto& next = m_impl->reread[filepath];
    const std::string line = "#line 1 \"" + filepath + "\"\n";
    next.name = filepath + "#" + std::to_string(++next.times);
    next.prefix = line.size();

    auto buffer = llvm::MemoryBuffer::getMemBufferCopy(line + text, next.name);
    const auto entry = files.getVirtualFileRef(next.name, static_cast<off_t>(buffer->getBufferSize()), 0);
    sources.overrideFileContents(entry, std::move(buffer));
    return next.name;
}

void* ClangInterpreter::get_symbol_address(const std::string& name)
{
    if (!m_impl->interpreter) {
        LILA_WARN(Emitter::INTERPRETER, "Cannot get symbol: interpreter not initialized");
        return nullptr;
    }

    auto symbol = m_impl->interpreter->getSymbolAddress(name);
    if (symbol) {
        LILA_DEBUG(Emitter::INTERPRETER, std::string("Found symbol: ") + name);
        return reinterpret_cast<void*>(symbol->getValue());
    }

    LILA_WARN(Emitter::INTERPRETER, std::string("Symbol not found: ") + name);
    return nullptr;
}

std::vector<std::string> ClangInterpreter::get_defined_symbols()
{
    std::vector<std::string> symbols;
    for (const auto& pair : m_impl->symbol_table) {
        symbols.push_back(pair.first);
    }
    return symbols;
}

void ClangInterpreter::add_include_path(const std::string& path)
{
    if (std::filesystem::exists(path)) {
        m_impl->include_paths.push_back(path);
        LILA_DEBUG(Emitter::INTERPRETER, std::string("Added include path: ") + path);
    } else {
        LILA_WARN(Emitter::INTERPRETER,
            std::string("Include path does not exist: ") + path);
    }
}

bool ClangInterpreter::load_library(const std::string& path)
{
    if (!m_impl->interpreter) {
        m_last_error = "Cannot load library: interpreter not initialized: " + path;
        LILA_WARN(Emitter::INTERPRETER, m_last_error);
        return false;
    }
    if (auto err = m_impl->interpreter->LoadDynamicLibrary(path.c_str())) {
        m_last_error = "Failed to load " + path + ": " + llvm::toString(std::move(err));
        LILA_ERROR(Emitter::INTERPRETER, m_last_error);
        return false;
    }
    LILA_DEBUG(Emitter::INTERPRETER, std::string("Loaded library: ") + path);
    return true;
}

void ClangInterpreter::add_compile_flag(const std::string& flag)
{
    m_impl->staged_flags.push_back(flag);
    LILA_DEBUG(Emitter::INTERPRETER, std::string("Added compile flag: ") + flag);
}

void ClangInterpreter::set_target_triple(const std::string& triple)
{
    m_impl->target_triple = triple;
    LILA_INFO(Emitter::INTERPRETER, std::string("Target triple set to: ") + triple);
}

void ClangInterpreter::reset()
{
    LILA_INFO(Emitter::INTERPRETER, "Resetting interpreter");
    shutdown();
    m_impl = std::make_unique<Impl>();
}

void ClangInterpreter::finalize()
{
    llvm::orc::LLJIT* jit = std::exchange(m_impl->jit, nullptr);
    if (jit == nullptr) {
        return;
    }

    const auto run_destructors = [jit] {
        try {
            if (auto failure = jit->deinitialize(jit->getMainJITDylib())) {
                LILA_WARN(Emitter::INTERPRETER, "Static destructors of evaluated code did not all run: "
                        + llvm::toString(std::move(failure)));
            }
        } catch (const std::exception& e) {
            LILA_WARN(Emitter::INTERPRETER, std::string("A static destructor of evaluated code threw: ") + e.what());
        } catch (...) {
            LILA_WARN(Emitter::INTERPRETER, "A static destructor of evaluated code threw");
        }
    };
    MayaFlux::Parallel::dispatch_main_sync(run_destructors);
}

void ClangInterpreter::shutdown()
{
    if (m_impl->interpreter) {
        LILA_INFO(Emitter::INTERPRETER, "Shutting down interpreter");
#if defined(MAYAFLUX_PLATFORM_MACOS) || defined(MAYAFLUX_PLATFORM_LINUX)
        std::ignore = m_impl->interpreter.release();
#else
        m_impl->interpreter.reset();
#endif
    }
}

} // namespace Lila
