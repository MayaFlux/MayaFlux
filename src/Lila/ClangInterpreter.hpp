#pragma once

namespace clang {
class Interpreter;
class CompilerInstance;
}

namespace Lila {

/**
 * @class ClangInterpreter
 * @brief Embedded Clang interpreter for live code evaluation in MayaFlux
 *
 * The ClangInterpreter class provides an interface for compiling and executing C++ code snippets
 * at runtime using Clang's incremental interpreter. It is the core engine behind Lila's live coding
 * capabilities, enabling real-time code evaluation, symbol lookup, and dynamic integration of user code.
 *
 * ## Core Responsibilities
 * - Initialize and manage the Clang interpreter instance
 * - Evaluate code snippets and files, returning results and errors
 * - Track and expose defined symbols for runtime introspection
 * - Allow configuration of include paths, compile flags, and target triple
 * - Provide error reporting and reset functionality
 *
 * ## Usage Flow
 * 1. Construct a ClangInterpreter instance
 * 2. Call initialize() to set up the interpreter
 * 3. Use eval() or eval_file() to execute code
 * 4. Query symbols or errors as needed
 * 5. Optionally configure include paths, flags, or target triple before initialization
 * 6. Call shutdown() or reset() to clean up
 *
 * This class is intended for internal use by Lila and is not exposed to end users directly.
 */
class LILA_API ClangInterpreter {
public:
    /**
     * @brief Constructs a ClangInterpreter instance
     */
    ClangInterpreter();

    /**
     * @brief Destructor; shuts down the interpreter if active
     */
    ~ClangInterpreter();

    ClangInterpreter(const ClangInterpreter&) = delete;
    ClangInterpreter& operator=(const ClangInterpreter&) = delete;
    ClangInterpreter(ClangInterpreter&&) noexcept;
    ClangInterpreter& operator=(ClangInterpreter&&) noexcept;

    /**
     * @brief Initialize the Clang interpreter.
     *
     * @param skip_host_library_load If true, do not call LoadDynamicLibrary
     *        on MayaFluxLib. Pass true when the host process has already
     *        loaded MayaFluxLib (attach scenario). Pass false for
     *        standalone use (lila_server).
     * @return true on success.
     */
    bool initialize(bool skip_host_library_load = false);

    /**
     * @brief Shuts down the interpreter and releases resources.
     *
     * Memory the JIT mapped is never unmapped, on Windows and macOS. Objects made by evaluated
     * code, such as a `shared_ptr` held by the live arena, carry control blocks and deleters in
     * that memory and are destroyed at process exit, after this runs. On macOS the interpreter
     * itself is left allocated for this reason.
     */
    void shutdown();

    /**
     * @brief Runs the static destructors of evaluated code.
     *
     * Call it while the process is running normally and before the interpreter is released. The code that holds
     * them is still mapped afterwards. It does nothing a second time. It must not run from
     * a static destructor, since running a destructor can need the JIT to compile.
     */
    void finalize();

    /**
     * @struct EvalResult
     * @brief Result of code evaluation
     *
     * Contains success status, output, error message, and optional symbol address.
     */
    struct EvalResult {
        bool success = false; ///< True if evaluation succeeded
        std::string output; ///< Output from code execution
        std::string error; ///< Error message if evaluation failed
        void* symbol_address = nullptr; ///< Address of defined symbol (if applicable)
    };

    /**
     * @brief Evaluates a code snippet
     * @param code C++ code to execute
     * @return EvalResult containing success, output, and error info
     */
    EvalResult eval(const std::string& code);

    /**
     * @brief Evaluates a code file by including it, with what it holds now
     *
     * One that has not changed since it was read is included as it was, so its include guard or
     * pragma once applies. One that has is read again. Files it includes in turn are not.
     *
     * @param filepath Path to the file to execute
     * @return EvalResult containing success, output, and error info
     */
    EvalResult eval_file(const std::string& filepath);

    /**
     * @brief Gets the address of a symbol defined in the interpreter
     * @param name Symbol name
     * @return Pointer to symbol, or nullptr if not found
     */
    void* get_symbol_address(const std::string& name);

    /**
     * @brief Gets a list of all defined symbols
     * @return Vector of symbol names
     */
    std::vector<std::string> get_defined_symbols();

    /**
     * @brief Adds an include path for code evaluation
     * @param path Directory to add to the include search path
     */
    void add_include_path(const std::string& path);

    /**
     * @brief Load a shared library into the JIT symbol table.
     * @param path Full path to the shared library.
     * @return true if loaded. On failure get_last_error() holds the reason.
     */
    bool load_library(const std::string& path);

    /**
     * @brief Adds a compile flag for code evaluation
     * @param flag Compiler flag to add
     */
    void add_compile_flag(const std::string& flag);

    /**
     * @brief Sets the target triple for code generation
     * @param triple Target triple string
     */
    void set_target_triple(const std::string& triple);

    /**
     * @brief Resets the interpreter, clearing all state
     */
    void reset();

    /**
     * @brief Gets the last error message
     * @return String containing the last error
     */
    [[nodiscard]] std::string get_last_error() const { return m_last_error; }

private:
    struct Impl; ///< Internal implementation details
    std::unique_ptr<Impl> m_impl;
    std::string m_last_error;

    bool verify_library_version();

    /**
     * @brief Removes the last input after it compiled but failed to link.
     *
     * Its declarations would otherwise stay taken, and its queued initializer
     * would fail the next input. The flush input absorbs that initializer.
     */
    void roll_back_failed_unit();

    /**
     * @brief Gives code generation the instantiations of the input that just failed.
     *
     * The frontend keeps them as defined, but their code was discarded with the
     * input, so later inputs that use them would not link.
     */
    void hand_over_instantiations();

    /**
     * @brief Gives code generation every instantiation there is.
     *
     * For what the frontend instantiated without reporting it. It reads the
     * whole precompiled header, which takes seconds the first time, so it runs
     * only when a link fails after an earlier input has failed.
     */
    void hand_over_every_instantiation();
    bool setup_compiler_instance();
    bool create_interpreter();
    std::string preprocess_code(const std::string& code);
    void extract_symbols_from_code(const std::string& code);
    void detect_system_includes();

    /** @brief The name to include a file by, so that the interpreter sees what it holds now. */
    std::string include_name(const std::string& filepath);
};

} // namespace Lila
