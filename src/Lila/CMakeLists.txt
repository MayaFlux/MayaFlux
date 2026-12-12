# add_definitions(${CLANG_DEFINITIONS})

set(LILA_SOURCES
    Lila.cpp
    ClangInterpreter.cpp
    JitExceptions.cpp
    Listener.cpp
)

set(LILA_HEADERS
    ClangInterpreter.hpp
    Commentator.hpp
    Lila.hpp
    Address.hpp
    EvalReport.hpp
    JitExceptions.hpp
    Listener.hpp
    Result.hpp
)

add_library(Lila SHARED ${LILA_SOURCES} ${LILA_HEADERS})

if(WIN32)
    include(${CMAKE_SOURCE_DIR}/cmake/jit_crt_exports.cmake)
    file(GLOB _jit_builtins "${LLVM_DIR}/../../clang/*/lib/windows/clang_rt.builtins-x86_64.lib")
    list(GET _jit_builtins 0 _jit_builtins)

    mayaflux_write_jit_crt_exports(${CMAKE_CURRENT_BINARY_DIR}/lila_crt_exports.def "${_jit_builtins}")

    target_link_libraries(Lila PRIVATE "${_jit_builtins}")
    target_sources(Lila PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/lila_crt_exports.def)
    target_compile_definitions(Lila PRIVATE LILA_EXPORTS MAYAFLUX_EXPORTS)

    set_target_properties(Lila PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        MSVC_RUNTIME_LIBRARY MultiThreaded
    )
endif()

target_include_directories(Lila PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${LLVM_INCLUDE_DIRS}
    ${CLANG_INCLUDE_DIRS}
)

target_link_libraries(Lila PUBLIC Transitive_Free)
target_include_directories(Lila PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

if(CLANG_DEFINITIONS)
    target_compile_definitions(Lila PRIVATE ${CLANG_DEFINITIONS})
endif()

separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
target_compile_definitions(Lila PUBLIC ${LLVM_DEFINITIONS_LIST} ASIO_STANDALONE)

set_target_properties(Lila PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
)

if(UNIX)
    execute_process(
        COMMAND llvm-config --ldflags
        OUTPUT_VARIABLE LLVM_LDFLAGS
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )

    execute_process(
        COMMAND llvm-config --libs core orcjit native irreader support
        OUTPUT_VARIABLE LLVM_LIBS
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )

    execute_process(
        COMMAND llvm-config --system-libs
        OUTPUT_VARIABLE LLVM_SYSTEM_LIBS
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )

    target_link_libraries(Lila PUBLIC
        ${LLVM_LDFLAGS}
        ${LLVM_LIBS}
        ${LLVM_SYSTEM_LIBS}
        PkgConfig::Asio
    )
    target_link_libraries(Lila PRIVATE clang-cpp)
else()
    target_link_libraries(Lila PRIVATE
        LLVMSupport
        LLVMCore
        LLVMOrcJIT
        LLVMIRReader
        LLVMExecutionEngine
        LLVMRuntimeDyld
        LLVMTarget
        LLVMX86CodeGen
        LLVMMC
        LLVMBitReader
        LLVMAsmParser
        LLVMTransformUtils
        clangAST
        clangBasic
        clangCodeGen
        clangDriver
        clangFrontend
        clangLex
        clangParse
        clangSema
        clangSerialization
        clangInterpreter
        ws2_32
        legacy_stdio_definitions
    )
    target_link_libraries(Lila PUBLIC asio::asio)
    target_link_options(Lila PRIVATE
        /DEFAULTLIB:vcruntime.lib
        /DEFAULTLIB:msvcrt.lib
    )
endif()

if(APPLE)
    target_link_libraries(Lila PRIVATE "-framework CoreFoundation")
endif()
