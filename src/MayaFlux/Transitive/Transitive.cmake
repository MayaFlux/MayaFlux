include_guard(GLOBAL)

add_library(Transitive INTERFACE)

target_link_libraries(Transitive INTERFACE Transitive_Free glm::glm)

target_precompile_headers(Transitive INTERFACE ${CMAKE_SOURCE_DIR}/cmake/pch.h)

if(WIN32)
    target_link_libraries(Transitive INTERFACE magic_enum nlohmann_json::nlohmann_json)
else()
    target_link_libraries(Transitive INTERFACE magic_enum PkgConfig::nlohmann_json)
endif()

add_library(Transitive_Free INTERFACE)

target_sources(Transitive_Free INTERFACE
    FILE_SET HEADERS
    BASE_DIRS ${CMAKE_CURRENT_LIST_DIR}/../..
    FILES
        ${CMAKE_CURRENT_LIST_DIR}/Facet/Access.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Facet/Facets.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/FlatMap.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/Intake.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/NameTable.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/PendingQueue.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/RingBuffer.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/SeqLock.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/SnapshotCell.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/SnapshotMap.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Memory/SweepList.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Parallel/AsyncGroup.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Parallel/Dispatch.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Platform/Acquisition.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Platform/HostEnvironment.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Platform/Process.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Platform/SerialPorts.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Platform/Toolchain.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Platform/UnixSocket.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Protocol/BinaryBuffer.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Protocol/BitField.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Protocol/Framing.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Protocol/HostPort.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Reflect/CallTrail.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Reflect/Describe.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Reflect/DescribedBinding.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Reflect/FunctionCall.describe.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Reflect/FunctionCall.hpp
        ${CMAKE_CURRENT_LIST_DIR}/Reflect/TypeInfo.hpp
)

target_precompile_headers(Transitive_Free INTERFACE ${CMAKE_SOURCE_DIR}/cmake/pch_minimal.h)

add_library(MayaFluxArena SHARED
    ${CMAKE_CURRENT_LIST_DIR}/Memory/LiveArena.cpp
    ${CMAKE_CURRENT_LIST_DIR}/Memory/LiveArena.hpp
    ${CMAKE_CURRENT_LIST_DIR}/Memory/Identity.cpp
    ${CMAKE_CURRENT_LIST_DIR}/Memory/Identity.hpp
    ${CMAKE_CURRENT_LIST_DIR}/Memory/Persist.cpp
    ${CMAKE_CURRENT_LIST_DIR}/Memory/Persist.hpp
    ${CMAKE_CURRENT_LIST_DIR}/Parallel/Notifier.hpp
)

set_target_properties(MayaFluxArena PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

target_link_libraries(MayaFluxArena PUBLIC Transitive_Free)

if(WIN32)
    target_sources(MayaFluxArena PRIVATE ${CMAKE_CURRENT_LIST_DIR}/Parallel/Notifier.cpp)
    target_compile_options(MayaFluxArena PRIVATE /MD)
    target_compile_definitions(MayaFluxArena PRIVATE MAYAFLUX_ARENA_EXPORTS)
endif()
