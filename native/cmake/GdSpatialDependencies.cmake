include_guard(GLOBAL)

include(GdSpatialDependencyAudit)

set(
    GDSPATIAL_GODOT_CPP_SOURCE_DIR
    ""
    CACHE PATH
    "Path to the approved, extracted godot-cpp production source"
)

set(
    GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR
    ""
    CACHE PATH
    "Optional path to the approved, extracted cesium-native production source"
)

function(gdspatial_assert_production_path path_value label)
    if(NOT IS_DIRECTORY "${path_value}")
        message(FATAL_ERROR "${label} does not exist or is not a directory: ${path_value}")
    endif()

    file(REAL_PATH "${path_value}" resolved_path)
    file(TO_CMAKE_PATH "${resolved_path}" normalized_path)
    string(TOLOWER "${normalized_path}" normalized_path_lower)

    gdspatial_assert_no_reference_marker("${normalized_path}" "${label}")
endfunction()

function(
    gdspatial_configure_dependencies
    out_godot_cpp_target
    out_cesium_core_targets
    out_cesium_gaussian_targets
    out_cesium_mesh_targets
    out_spz_target
    out_cesium_dependency_mode
)
    gdspatial_assert_search_paths_clean()

    if(GDSPATIAL_CONTRACT_ONLY)
        add_library(gdspatial_contract_godot_cpp INTERFACE)
        add_library(gdspatial_contract_cesium_async INTERFACE)
        add_library(gdspatial_contract_cesium_utility INTERFACE)
        add_library(gdspatial_contract_cesium_content INTERFACE)
        add_library(gdspatial_contract_cesium_gltf_reader INTERFACE)
        add_library(gdspatial_contract_cesium_selection INTERFACE)
        add_library(spz::spz INTERFACE IMPORTED GLOBAL)
        target_link_libraries(
            gdspatial_contract_cesium_gltf_reader
            INTERFACE
                spz::spz
        )

        set(godot_cpp_target gdspatial_contract_godot_cpp)
        set(cesium_dependency_mode contract)
        set(
            cesium_core_targets
            gdspatial_contract_cesium_async
            gdspatial_contract_cesium_utility
            gdspatial_contract_cesium_selection
        )
        set(
            cesium_gaussian_targets
            gdspatial_contract_cesium_content
            gdspatial_contract_cesium_gltf_reader
        )
        set(cesium_mesh_targets "")
    else()
        if("${GDSPATIAL_GODOT_CPP_SOURCE_DIR}" STREQUAL "")
            message(
                FATAL_ERROR
                "GDSPATIAL_GODOT_CPP_SOURCE_DIR is required for a buildable target graph. It must point to the approved extracted production input, not gaussian-reference."
            )
        endif()

        gdspatial_assert_production_path(
            "${GDSPATIAL_GODOT_CPP_SOURCE_DIR}"
            "GDSPATIAL_GODOT_CPP_SOURCE_DIR"
        )

        if(NOT EXISTS "${GDSPATIAL_GODOT_CPP_SOURCE_DIR}/CMakeLists.txt")
            message(
                FATAL_ERROR
                "GDSPATIAL_GODOT_CPP_SOURCE_DIR has no CMakeLists.txt: ${GDSPATIAL_GODOT_CPP_SOURCE_DIR}"
            )
        endif()

        add_subdirectory(
            "${GDSPATIAL_GODOT_CPP_SOURCE_DIR}"
            "${CMAKE_CURRENT_BINARY_DIR}/_deps/godot-cpp"
            EXCLUDE_FROM_ALL
        )
        if(NOT TARGET godot-cpp)
            message(FATAL_ERROR "The approved godot-cpp source did not define target 'godot-cpp'.")
        endif()

        if(NOT "${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR}" STREQUAL "")
            gdspatial_assert_production_path(
                "${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR}"
                "GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR"
            )
            if(NOT EXISTS "${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR}/CMakeLists.txt")
                message(
                    FATAL_ERROR
                    "GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR has no CMakeLists.txt: ${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR}"
                )
            endif()

            # DG-0 freezes these product settings. In particular, installation
            # stays disabled, so source composition is the buildable path that
            # does not invent an unapproved install/package variant.
            set(BUILD_SHARED_LIBS OFF)
            set(CESIUM_USE_EZVCPKG OFF)
            set(CESIUM_TESTS_ENABLED OFF)
            set(CESIUM_ENABLE_CLANG_TIDY OFF)
            set(CESIUM_ENABLE_CLANG_TIDY_ON_BUILD OFF)
            set(CESIUM_TRACING_ENABLED OFF)
            set(CESIUM_COVERAGE_ENABLED OFF)
            set(CESIUM_INSTALL_STATIC_LIBS OFF)
            set(CESIUM_INSTALL_HEADERS OFF)
            set(CESIUM_MSVC_STATIC_RUNTIME_ENABLED ON)
            set(CESIUM_DEBUG_TILE_UNLOADING OFF)
            set(CESIUM_CLANG_TIME_TRACE OFF)
            set(CESIUM_GLM_STRICT_ENABLED ON)
            set(CESIUM_DISABLE_CURL OFF)
            set(CESIUM_DISABLE_LIBJPEG_TURBO OFF)

            set(_gdspatial_previous_find_package_targets_global "${CMAKE_FIND_PACKAGE_TARGETS_GLOBAL}")
            set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL TRUE)
            add_subdirectory(
                "${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR}"
                "${CMAKE_CURRENT_BINARY_DIR}/_deps/cesium-native"
                EXCLUDE_FROM_ALL
            )
            set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL "${_gdspatial_previous_find_package_targets_global}")
            unset(_gdspatial_previous_find_package_targets_global)
            set(cesium_dependency_mode source)
        else()
            find_package(cesium-native CONFIG REQUIRED)
            if(DEFINED cesium-native_DIR)
                gdspatial_assert_production_path("${cesium-native_DIR}" "cesium-native_DIR")
            endif()
            set(cesium_dependency_mode package)
        endif()

        foreach(
            required_cesium_target
            CesiumAsync
            CesiumUtility
            Cesium3DTilesContent
            CesiumGltfReader
            Cesium3DTilesSelection
        )
            if(NOT TARGET "${required_cesium_target}")
                message(
                    FATAL_ERROR
                    "The approved cesium-native input does not define required target '${required_cesium_target}'."
                )
            endif()
        endforeach()

        set(godot_cpp_target godot-cpp)
        set(cesium_core_targets CesiumAsync CesiumUtility Cesium3DTilesSelection)
        set(cesium_gaussian_targets Cesium3DTilesContent CesiumGltfReader)
        set(
            cesium_mesh_targets
            CesiumAsync
            Cesium3DTilesSelection
            CesiumGltf
            CesiumImage
        )
    endif()

    gdspatial_validate_cesium_dependency_boundary(
        validated_spz_target
        ${cesium_core_targets}
        ${cesium_gaussian_targets}
        ${cesium_mesh_targets}
    )

    set("${out_godot_cpp_target}" "${godot_cpp_target}" PARENT_SCOPE)
    set("${out_cesium_core_targets}" "${cesium_core_targets}" PARENT_SCOPE)
    set("${out_cesium_gaussian_targets}" "${cesium_gaussian_targets}" PARENT_SCOPE)
    set("${out_cesium_mesh_targets}" "${cesium_mesh_targets}" PARENT_SCOPE)
    set("${out_spz_target}" "${validated_spz_target}" PARENT_SCOPE)
    set("${out_cesium_dependency_mode}" "${cesium_dependency_mode}" PARENT_SCOPE)
endfunction()
