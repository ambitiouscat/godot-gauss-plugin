cmake_minimum_required(VERSION 3.20)

project(gdgs_bridge_smoke LANGUAGES CXX)

set(GDGS_GODOT_CPP_DIR "" CACHE PATH "Path to the pinned godot-cpp checkout")
set(GDGS_CUSTOM_API_FILE "" CACHE FILEPATH "Path to extension_api.json dumped by the candidate Godot host")

if(NOT IS_DIRECTORY "${GDGS_GODOT_CPP_DIR}")
    message(FATAL_ERROR "GDGS_GODOT_CPP_DIR must point to the pinned godot-cpp checkout")
endif()
if(NOT EXISTS "${GDGS_CUSTOM_API_FILE}")
    message(FATAL_ERROR "GDGS_CUSTOM_API_FILE must point to the candidate host extension_api.json")
endif()

# Freeze the candidate before godot-cpp creates its target.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "DG-2A uses the static MSVC CRT" FORCE)
endif()
set(GODOTCPP_TARGET "editor" CACHE STRING "Godot host target" FORCE)
set(GODOTCPP_PRECISION "single" CACHE STRING "Godot host precision" FORCE)
set(GODOTCPP_USE_STATIC_CPP ON CACHE BOOL "Use the static C++ runtime where supported" FORCE)
set(GODOTCPP_CUSTOM_API_FILE "${GDGS_CUSTOM_API_FILE}" CACHE FILEPATH "Candidate Godot extension API" FORCE)
set(GODOTCPP_GDEXTENSION_DIR "${GDGS_GODOT_CPP_DIR}/gdextension" CACHE PATH "Pinned GDExtension interface JSON" FORCE)
set(GODOTCPP_ENABLE_TESTING OFF CACHE BOOL "Do not build upstream integration tests" FORCE)
set(GODOTCPP_WARNING_AS_ERROR OFF CACHE BOOL "Keep third-party warnings non-fatal" FORCE)

add_subdirectory("${GDGS_GODOT_CPP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/godot-cpp" EXCLUDE_FROM_ALL)

add_library(gdgs_bridge_smoke SHARED)
target_sources(
    gdgs_bridge_smoke
    PRIVATE
        src/gdgs_bridge_smoke.cpp
        src/gdgs_bridge_smoke.h
        src/legacy_ldg_tileset_normalizer.cpp
        src/legacy_ldg_tileset_normalizer.h
        src/register_types.cpp
        src/register_types.h
)
target_link_libraries(gdgs_bridge_smoke PRIVATE godot-cpp)
target_compile_features(gdgs_bridge_smoke PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(gdgs_bridge_smoke PRIVATE /W4 /permissive- /EHsc /MP)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(gdgs_bridge_smoke PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(WIN32)
    set(GDGS_BRIDGE_PLATFORM_TAG "windows")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(GDGS_BRIDGE_PLATFORM_TAG "linux")
else()
    message(FATAL_ERROR "The DG-2A bridge smoke supports only Windows and Linux candidates")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    set(GDGS_BRIDGE_ARCH_TAG "x86_64")
else()
    message(FATAL_ERROR "The DG-2A bridge smoke currently requires an x86_64 host")
endif()

set(GDGS_RUNTIME_PROJECT_DIR "${CMAKE_CURRENT_BINARY_DIR}/runtime_project")
file(MAKE_DIRECTORY "${GDGS_RUNTIME_PROJECT_DIR}/bin")
configure_file(project/project.godot "${GDGS_RUNTIME_PROJECT_DIR}/project.godot" COPYONLY)
configure_file(project/smoke.gd "${GDGS_RUNTIME_PROJECT_DIR}/smoke.gd" COPYONLY)
configure_file(project/smoke.tscn "${GDGS_RUNTIME_PROJECT_DIR}/smoke.tscn" COPYONLY)
configure_file(project/ldg_normalizer_smoke.gd "${GDGS_RUNTIME_PROJECT_DIR}/ldg_normalizer_smoke.gd" COPYONLY)
configure_file(project/ldg_normalizer_smoke.tscn "${GDGS_RUNTIME_PROJECT_DIR}/ldg_normalizer_smoke.tscn" COPYONLY)
configure_file(project/gdgs_bridge_smoke.gdextension "${GDGS_RUNTIME_PROJECT_DIR}/gdgs_bridge_smoke.gdextension" COPYONLY)
file(COPY fixtures DESTINATION "${GDGS_RUNTIME_PROJECT_DIR}")

set_target_properties(
    gdgs_bridge_smoke
    PROPERTIES
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden
        POSITION_INDEPENDENT_CODE ON
        PREFIX ""
        OUTPUT_NAME "gdgs_bridge_smoke.${GDGS_BRIDGE_PLATFORM_TAG}.editor.${GDGS_BRIDGE_ARCH_TAG}"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${GDGS_RUNTIME_PROJECT_DIR}/bin>"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${GDGS_RUNTIME_PROJECT_DIR}/bin>"
        PDB_OUTPUT_DIRECTORY "$<1:${GDGS_RUNTIME_PROJECT_DIR}/bin>"
)
