cmake_minimum_required(VERSION 3.20)

project(gdgs_ply_model_smoke LANGUAGES CXX)

set(GDGS_CESIUM_NATIVE_DIR "" CACHE PATH "Path to the pinned cesium-native checkout")
set(GDGS_VCPKG_INSTALLED_TRIPLET_DIR "" CACHE PATH "Existing offline vcpkg installed triplet")

if(NOT IS_DIRECTORY "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesContent")
    message(FATAL_ERROR "GDGS_CESIUM_NATIVE_DIR must point to the pinned cesium-native checkout")
endif()
if(NOT IS_DIRECTORY "${GDGS_VCPKG_INSTALLED_TRIPLET_DIR}/include")
    message(FATAL_ERROR "GDGS_VCPKG_INSTALLED_TRIPLET_DIR must point to an existing installed triplet")
endif()

list(PREPEND CMAKE_PREFIX_PATH "${GDGS_VCPKG_INSTALLED_TRIPLET_DIR}")

find_package(Async++ CONFIG REQUIRED)
find_package(ada CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)

add_executable(
    gdgs_ply_model_smoke
    src/graphdeco_ply_to_gltf.h
    src/main.cpp
    src/test_gltf_shared_asset_stub.cpp
    "${CMAKE_CURRENT_LIST_DIR}/../../../native/src/features/gaussian/graphdeco_ply_decode_base.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../../native/src/features/gaussian/graphdeco_ply_decode_base.h"
    "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesContent/src/GltfConverters.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/AsyncSystem.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/TaskScheduler.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/QueuedScheduler.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/src/ThreadPool.cpp"
    "${GDGS_CESIUM_NATIVE_DIR}/CesiumUtility/src/Uri.cpp"
)

target_compile_features(gdgs_ply_model_smoke PRIVATE cxx_std_20)
target_compile_definitions(gdgs_ply_model_smoke PRIVATE NOMINMAX)
target_include_directories(
    gdgs_ply_model_smoke
    PRIVATE
        src
        "${CMAKE_CURRENT_LIST_DIR}/../../../native/src"
        "${GDGS_CESIUM_NATIVE_DIR}/Cesium3DTilesContent/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumAsync/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGeometry/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltf/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltf/generated/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfContent/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumGltfReader/generated/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumImage/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumJsonReader/include"
        "${GDGS_CESIUM_NATIVE_DIR}/CesiumUtility/include"
        "${GDGS_VCPKG_INSTALLED_TRIPLET_DIR}/include"
)
target_link_libraries(
    gdgs_ply_model_smoke
    PRIVATE
        Async++
        ada::ada
        fmt::fmt
        glm::glm
        spdlog::spdlog
)

set_target_properties(
    gdgs_ply_model_smoke
    PROPERTIES
        CXX_EXTENSIONS OFF
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>"
        PDB_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>"
)

if(MSVC)
    set_property(TARGET gdgs_ply_model_smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(gdgs_ply_model_smoke PRIVATE /W4 /permissive- /EHsc /Gy /MP)
    target_link_options(gdgs_ply_model_smoke PRIVATE /OPT:REF)
endif()
