#include "JitExceptions.hpp"

#ifdef MAYAFLUX_PLATFORM_WINDOWS
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

#ifdef MAYAFLUX_COMPILER_MSVC
#pragma warning(push)
#pragma warning(disable : 4291) // no matching operator delete found
#pragma warning(disable : 4805) // unsafe mix of type 'unsigned int' and type 'bool' in operation
#endif

#include <llvm/ExecutionEngine/Orc/AbsoluteSymbols.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h>
#include <llvm/ExecutionEngine/SectionMemoryManager.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/Memory.h>

#ifdef MAYAFLUX_COMPILER_MSVC
#pragma warning(pop)
#endif

#include <windows.h>

namespace Lila {

namespace {

    constexpr size_t k_region_size = size_t { 1 } << 30;
    constexpr size_t k_page_size = 4096;

    /**
     * @brief One reservation holding every JIT section, handed out in ascending order.
     *
     * RuntimeDyld takes the first section it sees of an object as the base of
     * its 32 bit offsets, so no later section may land below it. Addresses are
     * not reused. The reservation lasts as long as the process, like the code of
     * any interpreter that outlives its session.
     */
    class JitRegion final : public llvm::SectionMemoryManager::MemoryMapper {
    public:
        static JitRegion& instance()
        {
            static auto* s_region = new JitRegion();
            return *s_region;
        }

        llvm::sys::MemoryBlock allocateMappedMemory(llvm::SectionMemoryManager::AllocationPurpose,
            size_t bytes, const llvm::sys::MemoryBlock*, unsigned, std::error_code& error) override
        {
            const size_t rounded = (bytes + k_page_size - 1) & ~(k_page_size - 1);
            const size_t offset = m_used.fetch_add(rounded, std::memory_order_relaxed);

            if (!m_base || offset + rounded > k_region_size
                || !VirtualAlloc(m_base + offset, rounded, MEM_COMMIT, PAGE_READWRITE)) {
                error = std::make_error_code(std::errc::not_enough_memory);
                return {};
            }

            error = {};
            return { m_base + offset, rounded };
        }

        std::error_code protectMappedMemory(const llvm::sys::MemoryBlock& block, unsigned flags) override
        {
            return llvm::sys::Memory::protectMappedMemory(block, flags);
        }

        std::error_code releaseMappedMemory(llvm::sys::MemoryBlock& block) override
        {
            if (block.base() && !VirtualFree(block.base(), block.allocatedSize(), MEM_DECOMMIT)) {
                return { static_cast<int>(GetLastError()), std::system_category() };
            }
            block = {};
            return {};
        }

    private:
        JitRegion()
            : m_base(static_cast<uint8_t*>(VirtualAlloc(nullptr, k_region_size, MEM_RESERVE, PAGE_NOACCESS)))
        {
        }

        uint8_t* m_base {};
        std::atomic<size_t> m_used {};
    };

    /**
     * @brief Address range of one object's sections and the base its offsets use.
     */
    struct JitImage {
        uintptr_t base;
        uintptr_t end;
    };

    MayaFlux::Memory::SnapshotCell<std::vector<JitImage>>& jit_images()
    {
        static auto* s_images = new MayaFlux::Memory::SnapshotCell<std::vector<JitImage>>();
        return *s_images;
    }

    /**
     * @brief Memory manager for one object, which makes it unwindable.
     *
     * It registers the object's tables against its lowest section address, the
     * base RuntimeDyld resolves the object's offsets against. It also maps
     * .xdata as code: RuntimeDyld writes the jump to an outside exception handler
     * into the section that names it, and Windows calls it there.
     */
    class UnwindMemoryManager final : public llvm::SectionMemoryManager {
    public:
        UnwindMemoryManager()
            : llvm::SectionMemoryManager(&JitRegion::instance())
        {
        }

        UnwindMemoryManager(const UnwindMemoryManager&) = delete;
        UnwindMemoryManager& operator=(const UnwindMemoryManager&) = delete;

        ~UnwindMemoryManager() override
        {
            UnwindMemoryManager::deregisterEHFrames();
            if (m_base != UINTPTR_MAX) {
                jit_images().update([this](auto& images) {
                    std::erase_if(images, [this](const JitImage& image) { return image.base == m_base; });
                });
            }
        }

        uint8_t* allocateCodeSection(uintptr_t size, unsigned alignment, unsigned id, llvm::StringRef name) override
        {
            return note(llvm::SectionMemoryManager::allocateCodeSection(size, alignment, id, name), size);
        }

        uint8_t* allocateDataSection(uintptr_t size, unsigned alignment, unsigned id, llvm::StringRef name, bool read_only) override
        {
            if (name == ".xdata") {
                return note(llvm::SectionMemoryManager::allocateCodeSection(size, alignment, id, name), size);
            }

            auto* memory = note(llvm::SectionMemoryManager::allocateDataSection(size, alignment, id, name, read_only), size);
            if (memory && name == ".pdata") {
                m_pending.emplace_back(memory, size);
            }
            return memory;
        }

        void registerEHFrames(uint8_t*, uint64_t, size_t) override { }

        void deregisterEHFrames() override
        {
            for (auto* table : m_registered) {
                RtlDeleteFunctionTable(table);
            }
            m_registered.clear();
        }

        bool finalizeMemory(std::string* error) override
        {
            const bool failed = llvm::SectionMemoryManager::finalizeMemory(error);
            if (failed || m_base == UINTPTR_MAX) {
                return failed;
            }

            jit_images().update([this](auto& images) { images.push_back({ m_base, m_end }); });

            for (const auto& [memory, size] : m_pending) {
                auto* table = reinterpret_cast<PRUNTIME_FUNCTION>(memory);
                auto count = static_cast<DWORD>(size / sizeof(RUNTIME_FUNCTION));
                while (count > 0 && table[count - 1].EndAddress == 0) {
                    --count;
                }
                if (count > 0 && RtlAddFunctionTable(table, count, m_base)) {
                    m_registered.push_back(table);
                }
            }
            m_pending.clear();
            return false;
        }

    private:
        uint8_t* note(uint8_t* memory, uintptr_t size)
        {
            if (memory) {
                m_base = std::min(m_base, reinterpret_cast<uintptr_t>(memory));
                m_end = std::max(m_end, reinterpret_cast<uintptr_t>(memory) + size);
            }
            return memory;
        }

        uintptr_t m_base { UINTPTR_MAX };
        uintptr_t m_end {};
        std::vector<std::pair<uint8_t*, uintptr_t>> m_pending;
        std::vector<PRUNTIME_FUNCTION> m_registered;
    };

    /**
     * @brief True for the exception and type data Windows names by 32 bit offset.
     */
    bool is_named_by_offset(llvm::StringRef name)
    {
        return name.starts_with("??_R") || name.starts_with("_TI")
            || name.starts_with("_CTA") || name.starts_with("_CT??");
    }

    /**
     * @brief Gives a module its own copy of the data it names by offset.
     *
     * Such data is often already defined by an earlier input. RuntimeDyld sends
     * a reference to another object's symbol through a jump stub, which only
     * works for functions, so the unwinder would read the stub as the data.
     * Windows matches types by name, so copies are equivalent. The original
     * definition stays, because the module has promised its symbol.
     */
    void keep_offset_data_local(llvm::Module& module)
    {
        std::vector<llvm::GlobalVariable*> shared;
        for (auto& global : module.globals()) {
            if (!global.isDeclaration() && !global.hasLocalLinkage() && is_named_by_offset(global.getName())) {
                shared.push_back(&global);
            }
        }

        for (auto* original : shared) {
            auto* local = new llvm::GlobalVariable(module, original->getValueType(), original->isConstant(),
                llvm::GlobalValue::InternalLinkage, original->getInitializer(), original->getName() + ".local");
            local->copyAttributesFrom(original);
            local->setLinkage(llvm::GlobalValue::InternalLinkage);
            local->setVisibility(llvm::GlobalValue::DefaultVisibility);
            local->setDSOLocal(true);
            original->replaceAllUsesWith(local);
            original->setLinkage(llvm::GlobalValue::WeakODRLinkage);
        }
    }

    /**
     * @brief _CxxThrowException for JIT code.
     *
     * The runtime's own finds the base of the throw information through the
     * loader, which knows nothing of JIT memory. A rethrow passes two nulls and
     * needs no base.
     */
    [[noreturn]] void __stdcall jit_throw(void* object, void* throw_info)
    {
        const auto address = reinterpret_cast<uintptr_t>(throw_info);
        void* base = nullptr;

        if (const auto images = jit_images().read()) {
            for (const auto& image : *images) {
                if (address >= image.base && address < image.end) {
                    base = reinterpret_cast<void*>(image.base);
                    break;
                }
            }
        }
        if (!base && throw_info) {
            RtlPcToFileHeader(throw_info, &base);
        }

        const std::array<ULONG_PTR, 4> parameters {
            0x19930520,
            reinterpret_cast<ULONG_PTR>(object),
            reinterpret_cast<ULONG_PTR>(throw_info),
            reinterpret_cast<ULONG_PTR>(base)
        };
        RaiseException(0xE06D7363, EXCEPTION_NONCONTINUABLE, static_cast<DWORD>(parameters.size()), parameters.data());
        std::abort();
    }

} // namespace

void JitExceptions::configure(llvm::orc::LLJITBuilder& builder)
{
    builder.setObjectLinkingLayerCreator(
        [](llvm::orc::ExecutionSession& session) -> llvm::Expected<std::unique_ptr<llvm::orc::ObjectLayer>> {
            auto layer = std::make_unique<llvm::orc::RTDyldObjectLinkingLayer>(session,
                [](const llvm::MemoryBuffer&) { return std::make_unique<UnwindMemoryManager>(); });
            layer->setOverrideObjectFlagsWithResponsibilityFlags(true);
            layer->setAutoClaimResponsibilityForObjectSymbols(true);
            return layer;
        });
}

llvm::Error JitExceptions::define_symbols(llvm::orc::LLJIT& jit)
{
    llvm::orc::SymbolMap symbols;

    const auto add = [&jit, &symbols](const char* name, auto* address) {
        symbols[jit.getExecutionSession().intern(name)] = llvm::orc::ExecutorSymbolDef(
            llvm::orc::ExecutorAddr::fromPtr(address),
            llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable);
    };

    add("_CxxThrowException", &jit_throw);

    jit.getIRTransformLayer().setTransform(
        [](llvm::orc::ThreadSafeModule module, llvm::orc::MaterializationResponsibility&)
            -> llvm::Expected<llvm::orc::ThreadSafeModule> {
            module.withModuleDo(keep_offset_data_local);
            return std::move(module);
        });

    return jit.getMainJITDylib().define(llvm::orc::absoluteSymbols(std::move(symbols)));
}

} // namespace Lila

#endif
