#pragma once

#ifdef MAYAFLUX_PLATFORM_WINDOWS

namespace llvm {
class Error;
namespace orc {
    class LLJIT;
    class LLJITBuilder;
}
}

namespace Lila {

/**
 * @class JitExceptions
 * @brief Fills the gap in LLVM that stops exceptions crossing JIT code on Windows.
 *
 * On Linux and macOS, LLJIT links with JITLink and registers unwind tables
 * itself, so there is nothing to add there. On Windows it links with
 * RuntimeDyld and registers nothing. Windows unwinds a frame through a table
 * registered for its address range, and names the frame's handler and the parts
 * of a thrown type as 32 bit offsets from the start of that code. Objects are
 * placed so those offsets resolve, their tables are registered, their handler
 * jumps are made executable and a throw entry point that knows their base is
 * supplied.
 *
 * Both calls are needed, on the builder of every Windows interpreter.
 */
class JitExceptions {
public:
    /**
     * @brief Makes the builder link objects into the unwindable region.
     */
    static void configure(llvm::orc::LLJITBuilder& builder);

    /**
     * @brief Defines what compiled code needs to throw, in the JIT's main library.
     *
     * Call once the LLJIT exists and before anything is looked up in it.
     */
    [[nodiscard]] static llvm::Error define_symbols(llvm::orc::LLJIT& jit);
};

} // namespace Lila

#endif
