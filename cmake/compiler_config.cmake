option(MAYAFLUX_ENABLE_LTO "Enable link-time optimization" OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(MAYAFLUX_X86_AVX2_ENABLED OFF)

if(MAYAFLUX_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_supported OUTPUT error)

    if(ipo_supported)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
        message(STATUS "LTO enabled")
    else()
        message(WARNING "LTO is not supported: ${error}")
    endif()
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    find_program(CCACHE_PROGRAM ccache)
    if(CCACHE_PROGRAM)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            add_compile_options("SHELL:-Xclang -fno-pch-timestamp")
        endif()
        message(STATUS "ccache found: ${CCACHE_PROGRAM}")
    else()
        message(STATUS "ccache not found, building without cache")
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_program(MOLD_PROGRAM mold)
        if(MOLD_PROGRAM)
            add_link_options(-fuse-ld=mold)
            message(STATUS "mold linker found and enabled: ${MOLD_PROGRAM}")
        else()
            message(STATUS
                    "mold linker not found, falling back to default linker")
        endif()
    endif()

    add_compile_options(-pipe)

    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-fdiagnostics-color=always)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(-fcolor-diagnostics)
    endif()

    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        add_compile_options(-mavx -mavx2 -mfma)
        set(MAYAFLUX_X86_AVX2_ENABLED ON)
        message(STATUS
                "AVX, AVX2 and FMA support enabled for x86_64 architecture")
    endif()

elseif(MSVC)
    add_compile_options(/MP /bigobj)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        add_compile_options(/arch:AVX2)
        set(MAYAFLUX_X86_AVX2_ENABLED ON)
        message(STATUS
                "AVX, AVX2 and FMA support enabled for x86_64 architecture")
    endif()
endif()

function(mayaflux_jit_flag_list name)
    set(_items "")
    foreach(_flag IN LISTS ARGN)
        list(APPEND _items "\"${_flag}\"")
    endforeach()
    list(LENGTH _items _count)
    list(JOIN _items ", " _joined)
    set(MAYAFLUX_JIT_${name}_FLAGS "${_joined}" PARENT_SCOPE)
    set(MAYAFLUX_JIT_${name}_COUNT "${_count}" PARENT_SCOPE)
endfunction()

set(MAYAFLUX_MACOS_LLVM_TOOLCHAIN OFF)
if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    get_filename_component(_llvm_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(MAYAFLUX_LLVM_PREFIX "${_llvm_bin}" DIRECTORY)
    set(MAYAFLUX_LLVM_LIBCXX_INCLUDE "${MAYAFLUX_LLVM_PREFIX}/include/c++/v1")
    set(MAYAFLUX_LLVM_LIBCXX_LIB "${MAYAFLUX_LLVM_PREFIX}/lib/c++")
    if(NOT EXISTS "${MAYAFLUX_LLVM_LIBCXX_INCLUDE}/__config"
       OR NOT EXISTS "${MAYAFLUX_LLVM_LIBCXX_LIB}/libc++.dylib")
        message(FATAL_ERROR
            "${CMAKE_CXX_COMPILER} has no libc++ under ${MAYAFLUX_LLVM_PREFIX}. "
            "Use Homebrew LLVM (brew install llvm) and point CXX at its clang++.")
    endif()
    set(MAYAFLUX_MACOS_LLVM_TOOLCHAIN ON)
    add_compile_options(-nostdinc++ "SHELL:-isystem ${MAYAFLUX_LLVM_LIBCXX_INCLUDE}")
    add_link_options("-L${MAYAFLUX_LLVM_LIBCXX_LIB}" "-Wl,-rpath,${MAYAFLUX_LLVM_LIBCXX_LIB}")
    message(STATUS "macOS toolchain: LLVM clang with its own libc++ from ${MAYAFLUX_LLVM_PREFIX}")
elseif(APPLE)
    message(STATUS "macOS toolchain: ${CMAKE_CXX_COMPILER_ID} with the system libc++")
endif()

set(_jit_base -std=c++23)
if(MAYAFLUX_X86_AVX2_ENABLED)
    list(APPEND _jit_base -mavx -mavx2 -mfma)
endif()
if(UNIX AND NOT APPLE)
    list(APPEND _jit_base -mcmodel=large -fPIC -fPIE)
endif()

set(_jit_macos "")
if(APPLE)
    list(APPEND _jit_macos -fexperimental-library)
    if(MAYAFLUX_MACOS_LLVM_TOOLCHAIN)
        list(APPEND _jit_macos -nostdinc++ -isystem "${MAYAFLUX_LLVM_LIBCXX_INCLUDE}")
    endif()
endif()

set(_jit_windows "")
if(WIN32)
    list(APPEND _jit_windows
        -fno-function-sections
        -fno-data-sections
        -fno-unique-section-names
        -D_CRT_SECURE_NO_WARNINGS)
endif()

mayaflux_jit_flag_list(BASE ${_jit_base})
mayaflux_jit_flag_list(MACOS ${_jit_macos})
mayaflux_jit_flag_list(WINDOWS ${_jit_windows})
