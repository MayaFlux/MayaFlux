add_subdirectory(MayaFlux)

add_subdirectory(Lila)

add_subdirectory(Tools/Reflect)

include(${CMAKE_SOURCE_DIR}/cmake/reflect.cmake)

add_subdirectory(Host)

add_executable(lila_server lila_server.cpp)
target_link_libraries(lila_server PRIVATE Lila)

set_target_properties(lila_server PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
)

if(WIN32)
    target_link_options(lila_server PRIVATE /STACK:16777216)
    set_target_properties(lila_server PROPERTIES
        VS_DEBUGGER_ENVIRONMENT "PATH=${CMAKE_BINARY_DIR}/bin;$ENV{PATH}"
    )
endif()

if(WIN32 AND MAYAFLUX_DEV)
    add_custom_command(TARGET lila_server POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:lila_server>
            $<TARGET_FILE_DIR:lila_server>
        COMMAND_EXPAND_LISTS
    )
endif()

if(NOT MAYAFLUX_BUILD_PROJECT)
    return()
endif()

option(MAYAFLUX_CONFIG_OVERRIDE
       "JSON config file takes precedence over settings()" OFF)

file(GLOB_RECURSE EXAMPLES
    "${CMAKE_CURRENT_SOURCE_DIR}/examples/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/examples/*.cpp"
)
if(EXAMPLES)
    list(APPEND USER_SOURCES ${EXAMPLES})
endif()

add_executable(project_launcher main.cpp ${HEADERS} ${USER_SOURCES})
set_target_properties(project_launcher PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

if(WIN32)
    target_link_options(project_launcher PRIVATE /STACK:16777216)
    add_custom_command(TARGET project_launcher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:project_launcher>
            $<TARGET_FILE_DIR:project_launcher>
        COMMAND_EXPAND_LISTS
    )
    add_custom_target(project_launcher_sync
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:MayaFluxLib>
            $<TARGET_FILE:MayaFluxHost>
            $<TARGET_FILE:Lila>
            ${CMAKE_BINARY_DIR}
        COMMENT "Refreshing project_launcher MayaFlux DLLs"
    )
    add_dependencies(project_launcher_sync MayaFluxLib MayaFluxHost Lila)
    add_dependencies(project_launcher project_launcher_sync)
    set_target_properties(project_launcher PROPERTIES
        VS_DEBUGGER_ENVIRONMENT "PATH=$<TARGET_FILE_DIR:MayaFluxLib>;$<TARGET_FILE_DIR:MayaFluxHost>;$<TARGET_FILE_DIR:Lila>;$ENV{FFMPEG_ROOT}/bin;$ENV{PATH}"
    )
    set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT project_launcher)
endif()

target_link_libraries(project_launcher PRIVATE MayaFluxLib MayaFluxHost)
target_compile_options(project_launcher PRIVATE
    $<$<CXX_COMPILER_ID:GNU>:-Wno-subobject-linkage>)

mayaflux_reflect_sources(project_launcher "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp" ${EXAMPLES} ${USER_SOURCES})
target_precompile_headers(project_launcher
    PUBLIC ${CMAKE_SOURCE_DIR}/cmake/pch.h)

if(TARGET compile_example_shaders)
    add_dependencies(project_launcher compile_example_shaders)
    target_compile_definitions(project_launcher PRIVATE
        MAYAFLUX_EXAMPLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/examples/shaders"
    )
endif()
