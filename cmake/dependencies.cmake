include(GNUInstallDirs)

if(WIN32)
    message(STATUS "=== Windows Dependency Detection ===")

    find_package(Vulkan 1.4 REQUIRED)

    find_package(eigen3 CONFIG REQUIRED)
    find_package(glm CONFIG REQUIRED)
    find_package(hidapi CONFIG REQUIRED)
    if(DEFINED hidapi_VERSION AND hidapi_VERSION VERSION_LESS 0.15.0)
        message(FATAL_ERROR "HIDAPI 0.15.0 or newer is required, found ${hidapi_VERSION}")
    endif()
    find_package(asio CONFIG REQUIRED)
    find_package(assimp CONFIG REQUIRED)
    find_package(Alembic CONFIG REQUIRED)
    find_package(freetype CONFIG REQUIRED)
    find_package(utf8proc CONFIG REQUIRED)
    find_package(nlohmann_json CONFIG REQUIRED)
    find_package(pugixml CONFIG REQUIRED)
    find_package(zstd CONFIG REQUIRED)
    find_package(miniz CONFIG REQUIRED)

    cmake_path(CONVERT "$ENV{LLVM_DEV_DIR}" TO_CMAKE_PATH_LIST _llvm_hint NORMALIZE)
    cmake_path(CONVERT "$ENV{Clang_DEV_DIR}" TO_CMAKE_PATH_LIST _clang_hint NORMALIZE)
    set(_mayaflux_runtime "${CMAKE_MSVC_RUNTIME_LIBRARY}")
    if(NOT TARGET zstd::libzstd_static)
        add_library(zstd::libzstd_static INTERFACE IMPORTED)
        set_target_properties(zstd::libzstd_static PROPERTIES
            INTERFACE_LINK_LIBRARIES zstd::libzstd_shared)
    endif()
    find_package(LLVM CONFIG REQUIRED HINTS "${_llvm_hint}")
    find_package(Clang CONFIG REQUIRED HINTS "${_clang_hint}")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "${_mayaflux_runtime}")
    unset(_mayaflux_runtime)

    cmake_path(CONVERT "$ENV{FFMPEG_ROOT}" TO_CMAKE_PATH_LIST _ffmpeg_root NORMALIZE)
    foreach(component avcodec avformat avutil swresample swscale avdevice)
        add_library(FFmpeg::${component} UNKNOWN IMPORTED)
        set_target_properties(FFmpeg::${component} PROPERTIES
            IMPORTED_LOCATION "${_ffmpeg_root}/lib/${component}.lib"
            INTERFACE_INCLUDE_DIRECTORIES "${_ffmpeg_root}/include")
    endforeach()

    set(MAYAFLUX_EIGEN_INCLUDE ${eigen3_INCLUDE_DIRS})
else()
    message(STATUS "=== UNIX Dependency Detection ===")

    find_package(PkgConfig REQUIRED)

    if(APPLE)
        find_package(Vulkan 1.4 REQUIRED)
        pkg_check_modules(HIDAPI REQUIRED IMPORTED_TARGET hidapi>=0.15.0)
    else()
        pkg_check_modules(Vulkan REQUIRED IMPORTED_TARGET vulkan>=1.4)
        pkg_search_module(HIDAPI REQUIRED IMPORTED_TARGET
            hidapi-hidraw>=0.15.0 hidapi-libusb>=0.15.0 hidapi>=0.15.0)
        pkg_check_modules(Fontconfig REQUIRED IMPORTED_TARGET fontconfig)

        add_compile_definitions(PIPEWIRE_BACKEND)
        pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)

        pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET
                        wayland-client)

        pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
        pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)

        find_program(WaylandScanner_EXECUTABLE NAMES wayland-scanner REQUIRED)
        pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)

        pkg_check_modules(DBUS REQUIRED dbus-1)

        find_package(TBB REQUIRED)
    endif()

    find_package(LLVM CONFIG REQUIRED)
    find_package(Clang CONFIG REQUIRED)
    find_package(Alembic CONFIG REQUIRED)
    find_package(glm REQUIRED)
    find_package(Freetype REQUIRED)

    pkg_check_modules(Eigen REQUIRED IMPORTED_TARGET eigen3)
    pkg_check_modules(Asio REQUIRED IMPORTED_TARGET asio)
    pkg_check_modules(Assimp REQUIRED IMPORTED_TARGET assimp)

    pkg_check_modules(LIBAVCODEC REQUIRED IMPORTED_TARGET libavcodec)
    pkg_check_modules(LIBAVFORMAT REQUIRED IMPORTED_TARGET libavformat)
    pkg_check_modules(LIBAVUTIL REQUIRED IMPORTED_TARGET libavutil)
    pkg_check_modules(LIBSWRESAMPLE REQUIRED IMPORTED_TARGET libswresample)
    pkg_check_modules(LIBSWSCALE REQUIRED IMPORTED_TARGET libswscale)
    pkg_check_modules(LIBAVDEVICE REQUIRED IMPORTED_TARGET libavdevice)
    pkg_check_modules(UTF8PROC REQUIRED IMPORTED_TARGET libutf8proc)
    pkg_check_modules(nlohmann_json REQUIRED IMPORTED_TARGET nlohmann_json)
    pkg_check_modules(PUGIXML REQUIRED IMPORTED_TARGET pugixml)
    pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)
    pkg_check_modules(MINIZ REQUIRED IMPORTED_TARGET miniz)

    set(MAYAFLUX_EIGEN_INCLUDE ${Eigen_INCLUDE_DIRS})
    list(GET FREETYPE_INCLUDE_DIRS 0 MAYAFLUX_FREETYPE_INCLUDE)
endif()

add_library(tinyexr SHARED ${CMAKE_SOURCE_DIR}/third_party/tinyexr/tinyexr.cc)
set_target_properties(tinyexr PROPERTIES
    OUTPUT_NAME MayaFlux_tinyexr
    SOVERSION 0
    WINDOWS_EXPORT_ALL_SYMBOLS ON
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/src/MayaFlux
)
if(WIN32)
    set_target_properties(tinyexr PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
endif()
target_include_directories(tinyexr PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/third_party/tinyexr>
    $<INSTALL_INTERFACE:include/MayaFlux/thirdparty/tinyexr>
)

file(GLOB TINYVDB_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/third_party/tinyvdb/*.c
    ${CMAKE_SOURCE_DIR}/third_party/tinyvdb/*.cc
)
list(FILTER TINYVDB_SOURCES EXCLUDE REGEX "tinyvdb_gpu(_compute)?\\.c$")
list(FILTER TINYVDB_SOURCES EXCLUDE REGEX "tinyvdb_io\\.cc$")

add_library(tinyvdb SHARED ${TINYVDB_SOURCES})
set_target_properties(tinyvdb PROPERTIES
    OUTPUT_NAME MayaFlux_tinyvdb
    SOVERSION 0
    C_STANDARD 11
    CXX_STANDARD 17
    WINDOWS_EXPORT_ALL_SYMBOLS ON
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/src/MayaFlux
)
if(WIN32)
    # The export list is read from the object files, which hold no symbols under /GL.
    set_target_properties(tinyvdb PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
endif()
if(UNIX AND NOT APPLE)
    target_link_libraries(tinyvdb PRIVATE m)
endif()
target_compile_definitions(tinyvdb PRIVATE TVDB_NO_MMAP)
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(tinyvdb PRIVATE $<$<COMPILE_LANGUAGE:C>:/experimental:c11atomics>)
endif()
target_include_directories(tinyvdb PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/third_party/tinyvdb>
    $<INSTALL_INTERFACE:include/MayaFlux/thirdparty/tinyvdb>
)
if(WIN32)
    target_link_libraries(tinyexr PUBLIC miniz::miniz)
    target_link_libraries(tinyvdb PUBLIC miniz::miniz)
else()
    target_link_libraries(tinyexr PUBLIC PkgConfig::MINIZ)
    target_link_libraries(tinyvdb PUBLIC PkgConfig::MINIZ)
endif()

add_library(basisu_transcoder STATIC
    ${CMAKE_SOURCE_DIR}/third_party/basisu/transcoder/basisu_transcoder.cpp
)
set_target_properties(basisu_transcoder PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 17
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_compile_definitions(basisu_transcoder PUBLIC
    BASISD_SUPPORT_KTX2=1
    BASISD_SUPPORT_KTX2_ZSTD=1
)
target_compile_options(basisu_transcoder PRIVATE
    $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-fno-strict-aliasing>
)
target_include_directories(basisu_transcoder SYSTEM PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/third_party/basisu/transcoder>
)
if(WIN32)
    target_link_libraries(basisu_transcoder PRIVATE
        $<IF:$<TARGET_EXISTS:zstd::libzstd_shared>,zstd::libzstd_shared,zstd::libzstd_static>)
else()
    target_link_libraries(basisu_transcoder PRIVATE PkgConfig::ZSTD)
endif()

add_library(magic_enum INTERFACE)
target_include_directories(magic_enum INTERFACE
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/third_party/magic_enum>
    $<INSTALL_INTERFACE:include/MayaFlux/thirdparty/magic_enum>
)

add_library(dlpack INTERFACE)
target_include_directories(dlpack INTERFACE
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/third_party/dlpack>
    $<INSTALL_INTERFACE:include/MayaFlux/thirdparty/dlpack>
)
