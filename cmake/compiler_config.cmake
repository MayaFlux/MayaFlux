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
