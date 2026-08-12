cmake_minimum_required(VERSION 3.20)

project(gdgs_composite_prepare_smoke LANGUAGES CXX)

set(GDGS_CESIUM_NATIVE_DIR "" CACHE PATH "Path to the pinned cesium-native checkout")
set(GDGS_VCPKG_INSTALLED_TRIPLET_DIR "" CACHE PATH "Existing offline vcpkg installed triplet")
set(GDGS_GODOT_CPP_DIR "" CACHE PATH "Path to the pinned godot-cpp checkout")
set(GDGS_GODOT_CPP_LIBRARY "" CACHE FILEPATH "Path to the validated godot-cpp static library")
set(GDGS_GODOT_CPP_GENERATED_INCLUDE "" CACHE PATH "Path to godot-cpp generated headers for the candidate host")

if(NOT IS_DIRECTORY "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesSelection")
    message(FATAL_ERROR "GDGS_CESIUM_NATIVE_DIR must point to the pinned cesium-native checkout")
endif()
if(NOT IS_DIRECTORY "${GDGS_VCPKG_INSTALLED_TRIPLET_DIR}/include")
    message(FATAL_ERROR "GDGS_VCPKG_INSTALLED_TRIPLET_DIR must point to an existing installed triplet")
endif()
if(NOT IS_DIRECTORY "${GDGS_GODOT_CPP_DIR}/include" OR
   NOT EXISTS "${GDGS_GODOT_CPP_LIBRARY}" OR
   NOT IS_DIRECTORY "${GDGS_GODOT_CPP_GENERATED_INCLUDE}/godot_cpp")
    message(FATAL_ERROR "Validated godot-cpp checkout, library, and generated headers are required")
endif()

list(PREPEND CMAKE_PREFIX_PATH "${GDGS_VCPKG_INSTALLED_TRIPLET_DIR}")
find_package(Async++ CONFIG REQUIRED)
find_package(ada CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)

set(GDGS_PLY_SMOKE_DIR "${CMAKE_CURRENT_LIST_DIR}/../ply_model_smoke")
set(GDGS_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
file(GLOB GDGS_CESIUM_JSON_READER_SOURCES CONFIGURE_DEPENDS
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumJsonReader/src/*.cpp"
)
set(GDGS_COMPOSITE_CORE_SOURCES
    src/composite_prepare_renderer_resources.cpp
    src/composite_prepare_renderer_resources.h
    src/render_ready_ticket.cpp
    src/render_ready_ticket.h
    src/test_gltf_shared_asset_stub.cpp
    src/test_gltf_reader_optional_stubs.cpp
    "${GDGS_PLY_SMOKE_DIR}/src/graphdeco_ply_to_gltf.h"
    "${GDGS_REPO_ROOT}/native/src/features/gaussian/graphdeco_ply_decode_base.cpp"
    "${GDGS_REPO_ROOT}/native/src/features/gaussian/graphdeco_ply_decode_base.h"
    "${GDGS_REPO_ROOT}/native/src/experimental/gaussian_attribute_view.cpp"
    "${GDGS_REPO_ROOT}/native/include/gdspatial/experimental/gaussian_attribute_view.h"
    "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesContent/src/GltfConverters.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/AsyncSystem.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/TaskScheduler.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/QueuedScheduler.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/ThreadPool.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/HttpHeaders.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/NetworkAssetDescriptor.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumGeospatial/src/Ellipsoid.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesSelection/src/TilesetMetadata.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/src/GltfReader.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/src/NamedObjectJsonHandler.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/src/NetworkImageAssetDescriptor.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/src/NetworkSchemaAssetDescriptor.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/generated/src/GeneratedJsonHandlers.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/generated/src/registerReaderExtensions.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesReader/generated/src/GeneratedJsonHandlers.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesReader/generated/src/registerReaderExtensions.cpp"
    ${GDGS_CESIUM_JSON_READER_SOURCES}
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumUtility/src/ErrorList.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumUtility/src/Hash.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumUtility/src/Uri.cpp"
)

set(GDGS_COMPOSITE_CORE_INCLUDES
        src
        "${GDGS_PLY_SMOKE_DIR}/src"
        "${GDGS_REPO_ROOT}/native/src"
        "${GDGS_REPO_ROOT}/native/include"
        "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTiles/include"
        "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTiles/generated/include"
        "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesReader/include"
        "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesReader/generated/include"
        "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesContent/include"
        "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesSelection/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGeometry/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGeospatial/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltf/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltf/generated/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfContent/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/generated/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/src"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/generated/src"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumImage/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumJsonReader/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumJsonReader/src"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumRasterOverlays/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumUtility/include"
        "${GDGS_VCPKG_INSTALLED_TRIPLET_DIR}/include"
)

add_library(gdgs_composite_prepare_core STATIC ${GDGS_COMPOSITE_CORE_SOURCES})
target_compile_features(gdgs_composite_prepare_core PUBLIC cxx_std_20)
target_compile_definitions(gdgs_composite_prepare_core PUBLIC NOMINMAX)
target_include_directories(
    gdgs_composite_prepare_core
    PUBLIC
        ${GDGS_COMPOSITE_CORE_INCLUDES}
)
target_link_libraries(
    gdgs_composite_prepare_core
    PUBLIC
        Async++
        ada::ada
        fmt::fmt
        glm::glm
        spdlog::spdlog
)
set_target_properties(gdgs_composite_prepare_core PROPERTIES CXX_EXTENSIONS OFF)
set_target_properties(
    gdgs_composite_prepare_core
    PROPERTIES
        POSITION_INDEPENDENT_CODE ON
)

add_executable(gdgs_composite_prepare_smoke src/main.cpp)
target_link_libraries(gdgs_composite_prepare_smoke PRIVATE gdgs_composite_prepare_core)
set_target_properties(
    gdgs_composite_prepare_smoke
    PROPERTIES
        CXX_EXTENSIONS OFF
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>"
        PDB_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>"
)
if(MSVC)
    set_property(TARGET gdgs_composite_prepare_core PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(gdgs_composite_prepare_core PRIVATE /W4 /permissive- /EHsc /Gy /MP /bigobj)
    set_property(TARGET gdgs_composite_prepare_smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(gdgs_composite_prepare_smoke PRIVATE /W4 /permissive- /EHsc /Gy /MP)
    target_link_options(gdgs_composite_prepare_smoke PRIVATE /OPT:REF)
endif()

set(GDGS_GLB_CONTROL_PROJECT_DIR "${CMAKE_CURRENT_BINARY_DIR}/glb_control_project")
file(MAKE_DIRECTORY "${GDGS_GLB_CONTROL_PROJECT_DIR}/fixtures")

add_library(
    gdgs_composite_bridge_smoke
    SHARED
        src/gdgs_composite_bridge_effect.cpp
        src/gdgs_composite_bridge_effect.h
        src/register_types.cpp
        src/register_types.h
)
target_compile_features(gdgs_composite_bridge_smoke PRIVATE cxx_std_20)
target_compile_definitions(
    gdgs_composite_bridge_smoke
    PRIVATE
        TYPED_METHOD_BIND
        NOMINMAX
        GDEXTENSION
        DEBUG_ENABLED
        THREADS_ENABLED
)
if(WIN32)
    target_compile_definitions(
        gdgs_composite_bridge_smoke
        PRIVATE
            WINDOWS_ENABLED
            _HAS_EXCEPTIONS=0
    )
    set(GDGS_COMPOSITE_PLATFORM_TAG "windows")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(
        gdgs_composite_bridge_smoke
        PRIVATE
            LINUXBSD_ENABLED
            UNIX_ENABLED
    )
    set(GDGS_COMPOSITE_PLATFORM_TAG "linux")
else()
    message(
        FATAL_ERROR
        "The composite prepare smoke supports only Windows and Linux"
    )
endif()
target_include_directories(
    gdgs_composite_bridge_smoke
    SYSTEM PRIVATE
        "${GDGS_GODOT_CPP_DIR}/include"
        "${GDGS_GODOT_CPP_DIR}/gdextension"
        "${GDGS_GODOT_CPP_GENERATED_INCLUDE}"
)
target_link_libraries(
    gdgs_composite_bridge_smoke
    PRIVATE
        gdgs_composite_prepare_core
        "${GDGS_GODOT_CPP_LIBRARY}"
)
set_target_properties(
    gdgs_composite_bridge_smoke
    PROPERTIES
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden
        POSITION_INDEPENDENT_CODE ON
        PREFIX ""
        OUTPUT_NAME
            "gdgs_composite_bridge_smoke.${GDGS_COMPOSITE_PLATFORM_TAG}.editor.x86_64"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${GDGS_GLB_CONTROL_PROJECT_DIR}/bin>"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${GDGS_GLB_CONTROL_PROJECT_DIR}/bin>"
        PDB_OUTPUT_DIRECTORY "$<1:${GDGS_GLB_CONTROL_PROJECT_DIR}/bin>"
)
if(MSVC)
    set_property(TARGET gdgs_composite_bridge_smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(gdgs_composite_bridge_smoke PRIVATE /W4 /permissive- /EHsc /MP)
    target_link_options(gdgs_composite_bridge_smoke PRIVATE /OPT:REF)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
        gdgs_composite_prepare_core
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
    target_compile_options(
        gdgs_composite_prepare_smoke
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
    target_compile_options(
        gdgs_composite_bridge_smoke
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

configure_file(project/project.godot "${GDGS_GLB_CONTROL_PROJECT_DIR}/project.godot" COPYONLY)
configure_file(project/glb_control.gd "${GDGS_GLB_CONTROL_PROJECT_DIR}/glb_control.gd" COPYONLY)
configure_file(project/lifetime_control.gd "${GDGS_GLB_CONTROL_PROJECT_DIR}/lifetime_control.gd" COPYONLY)
configure_file(project/supported_lifetime_control.gd "${GDGS_GLB_CONTROL_PROJECT_DIR}/supported_lifetime_control.gd" COPYONLY)
configure_file(project/glb_control.tscn "${GDGS_GLB_CONTROL_PROJECT_DIR}/glb_control.tscn" COPYONLY)
configure_file(project/gdgs_composite_bridge_smoke.gdextension "${GDGS_GLB_CONTROL_PROJECT_DIR}/gdgs_composite_bridge_smoke.gdextension" COPYONLY)
