cmake_minimum_required(VERSION 3.24)

project(
    gdspatial_native
    VERSION 0.1.0
    LANGUAGES CXX
)

# CMake 4.x can mojibake the Simplified-Chinese MSVC /showIncludes prefix
# during compiler detection. Ninja then records every object with zero header
# dependencies, which permits stale ABI consumers after a header-only edit.
# Correct only that known broken probe result; English and other localized
# toolchains retain the prefix CMake detected for them.
if(
    MSVC
    AND CMAKE_GENERATOR MATCHES "^Ninja"
    AND CMAKE_CXX_CL_SHOWINCLUDES_PREFIX STREQUAL
        "娉ㄦ剰: 鍖呭惈鏂囦欢:  "
)
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
    set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(GdSpatialEdition)
include(GdSpatialDependencies)
include(GdSpatialGaussianBridge)
include(GdSpatialCoreContract)
include(GdSpatialCoreOnlyIntegrationContract)
include(GdSpatialRollbackContract)
include(GdSpatialAccessorContract)
include(GdSpatialAccessorRouterContract)
include(GdSpatialCacheIdentityContract)
include(GdSpatialBudgetContract)
include(GdSpatialOwnershipContract)
include(GdSpatialProcessServicesContract)
include(GdSpatialViewContextContract)
include(GdSpatialGeoreferenceContract)
include(GdSpatialCreditAggregationContract)
include(GdSpatialTelemetryContract)
include(GdSpatialReadinessContract)
include(GdSpatialTilesetProfile)
include(GdSpatialTilesetInstanceContract)
include(GdSpatialFeatureLifecycleConformance)

set(
    GDSPATIAL_EDITION
    ""
    CACHE STRING
    "Release composition: gaussian, 3d_tiles, or complete"
)
set_property(CACHE GDSPATIAL_EDITION PROPERTY STRINGS gaussian 3d_tiles complete)

option(
    GDSPATIAL_CONTRACT_ONLY
    "Configure the target graph without product dependencies; generated targets are intentionally not buildable"
    OFF
)
mark_as_advanced(GDSPATIAL_CONTRACT_ONLY)

option(
    GDSPATIAL_BUILD_SKELETON_TESTS
    "Build dependency-light native skeleton contract tests"
    OFF
)
mark_as_advanced(GDSPATIAL_BUILD_SKELETON_TESTS)

# Diagnostic only, never a shipping configuration.
#
# Applied to first-party targets alone, deliberately: the sanitizer runtime
# replaces malloc process-wide, so allocations made by uninstrumented
# dependencies still get redzones, while instrumenting Cesium Native and
# godot-cpp as well would turn a few-minute rebuild into a very long one for no
# extra coverage of gdspatial's own accesses.
set(GDSPATIAL_SANITIZE
    ""
    CACHE STRING
    "Semicolon or comma separated sanitizer list applied to first-party targets (e.g. address;undefined). Diagnostic builds only."
)
mark_as_advanced(GDSPATIAL_SANITIZE)

gdspatial_reject_direct_feature_flags()
gdspatial_resolve_edition(
    "${GDSPATIAL_EDITION}"
    GDSPATIAL_HAS_GAUSSIAN
    GDSPATIAL_HAS_MESH_3D_TILES
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(
        gdspatial_reproducible_path_root
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_BINARY_DIR}"
        "${GDSPATIAL_GODOT_CPP_SOURCE_DIR}"
        "${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR}"
    )
        if(NOT "${gdspatial_reproducible_path_root}" STREQUAL "")
            add_compile_options(
                "SHELL:-ffile-prefix-map=${gdspatial_reproducible_path_root}=."
                "SHELL:-fmacro-prefix-map=${gdspatial_reproducible_path_root}=."
            )
        endif()
    endforeach()
    unset(gdspatial_reproducible_path_root)
endif()

# Every Linux static dependency is composed into one shared GDExtension.
# Set PIC before adding godot-cpp and Cesium Native so this reaches their
# static-library object files as well as GDSpatial's own targets.
if(UNIX AND NOT APPLE)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

gdspatial_configure_dependencies(
    GDSPATIAL_GODOT_CPP_TARGET
    GDSPATIAL_CESIUM_CORE_TARGETS
    GDSPATIAL_CESIUM_GAUSSIAN_TARGETS
    GDSPATIAL_CESIUM_MESH_TARGETS
    GDSPATIAL_SPZ_TARGET
    GDSPATIAL_CESIUM_DEPENDENCY_MODE
)

set(
    GDSPATIAL_CORE_CAPABILITY_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-streaming-core-capability.json"
)
gdspatial_read_core_contract(
    "${GDSPATIAL_CORE_CAPABILITY_MANIFEST}"
    GDSPATIAL_CORE_CAPABILITY_ID
    GDSPATIAL_CORE_PROCESS_SERVICE_ID
    GDSPATIAL_CORE_TARGET_NAME
    GDSPATIAL_CORE_REGISTRATION_INSTANCES
    GDSPATIAL_CORE_ONLY_TEST_TARGET_NAME
    GDSPATIAL_CORE_PUBLIC_CLASSDB_ABI_FROZEN
    GDSPATIAL_CORE_HTTP_IMPLEMENTATION_ALLOWED
)

set(
    GDSPATIAL_CORE_ONLY_INTEGRATION_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-only-integration-contract.json"
)
gdspatial_read_core_only_integration_contract(
    "${GDSPATIAL_CORE_ONLY_INTEGRATION_CONTRACT_MANIFEST}"
    GDSPATIAL_CORE_ONLY_INTEGRATION_ID
    GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME
    GDSPATIAL_CORE_ONLY_INTEGRATION_CTEST_NAME
)

set(
    GDSPATIAL_ROLLBACK_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-rollback-contract.json"
)
gdspatial_read_rollback_contract(
    "${GDSPATIAL_ROLLBACK_CONTRACT_MANIFEST}"
    GDSPATIAL_ROLLBACK_CONTRACT_ID
    GDSPATIAL_DEFAULT_ARTIFACT_REVISION
    GDSPATIAL_MAX_ARTIFACT_REVISION_BYTES
)
set(
    GDSPATIAL_ARTIFACT_REVISION
    "${GDSPATIAL_DEFAULT_ARTIFACT_REVISION}"
    CACHE STRING
    "Restart-only whole-Edition artifact revision"
)
string(LENGTH "${GDSPATIAL_ARTIFACT_REVISION}" GDSPATIAL_ARTIFACT_REVISION_BYTES)
if(GDSPATIAL_ARTIFACT_REVISION_BYTES LESS 1 OR
   GDSPATIAL_ARTIFACT_REVISION_BYTES GREATER GDSPATIAL_MAX_ARTIFACT_REVISION_BYTES OR
   NOT GDSPATIAL_ARTIFACT_REVISION MATCHES "^[A-Za-z0-9._-]+$")
    message(FATAL_ERROR "GDSPATIAL_ARTIFACT_REVISION must be 1-64 safe ASCII bytes.")
endif()

set(
    GDSPATIAL_PROCESS_SERVICES_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-process-services-contract.json"
)
gdspatial_read_process_services_contract(
    "${GDSPATIAL_PROCESS_SERVICES_CONTRACT_MANIFEST}"
    "${GDSPATIAL_CORE_PROCESS_SERVICE_ID}"
    GDSPATIAL_PROCESS_SERVICES_CONTRACT_ID
    GDSPATIAL_PROCESS_SERVICES_TEST_TARGET_NAME
)

set(
    GDSPATIAL_VIEW_CONTEXT_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-view-context-contract.json"
)
gdspatial_read_view_context_contract(
    "${GDSPATIAL_VIEW_CONTEXT_CONTRACT_MANIFEST}"
    GDSPATIAL_VIEW_CONTEXT_ID
    GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT
    GDSPATIAL_VIEW_CONTEXT_TEST_TARGET_NAME
)

set(
    GDSPATIAL_GEOREFERENCE_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-georeference-contract.json"
)
gdspatial_read_georeference_contract(
    "${GDSPATIAL_GEOREFERENCE_CONTRACT_MANIFEST}"
    GDSPATIAL_GEOREFERENCE_ID
    GDSPATIAL_GEOREFERENCE_MAX_BINDING_PATH_BYTES
    GDSPATIAL_GEOREFERENCE_MAX_HEIGHT_M
    GDSPATIAL_GEOREFERENCE_MAX_LOCAL_ORIGIN_M
    GDSPATIAL_GEOREFERENCE_TEST_TARGET_NAME
    GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET_NAME
)

set(
    GDSPATIAL_CREDIT_AGGREGATION_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-credit-aggregation-contract.json"
)
gdspatial_read_credit_aggregation_contract(
    "${GDSPATIAL_CREDIT_AGGREGATION_CONTRACT_MANIFEST}"
    GDSPATIAL_CREDIT_AGGREGATION_ID
    GDSPATIAL_CREDIT_MAX_MARKUP_BYTES
    GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER
    GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS
    GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES
    GDSPATIAL_CREDIT_MAX_PENDING_EVENTS
    GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET_NAME
    GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET_NAME
)

set(
    GDSPATIAL_TELEMETRY_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-telemetry-contract.json"
)
gdspatial_read_telemetry_contract(
    "${GDSPATIAL_TELEMETRY_CONTRACT_MANIFEST}"
    GDSPATIAL_TELEMETRY_ID
    GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS
    GDSPATIAL_TELEMETRY_MAX_TIMING_NS
    GDSPATIAL_TELEMETRY_TEST_TARGET_NAME
)

set(
    GDSPATIAL_ACCESSOR_POLICY_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-accessor-policy-v1.json"
)
gdspatial_read_accessor_contract(
    "${GDSPATIAL_ACCESSOR_POLICY_MANIFEST}"
    GDSPATIAL_ACCESSOR_THREAT_MODEL_ID
    GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES
    GDSPATIAL_HTTP_MAX_RESPONSE_HEADER_BYTES
    GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES
    GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES
    GDSPATIAL_HTTP_CONNECT_TIMEOUT_MS
    GDSPATIAL_HTTP_IDLE_TIMEOUT_MS
    GDSPATIAL_HTTP_TOTAL_TIMEOUT_MS
    GDSPATIAL_HTTP_MAX_RETRIES
    GDSPATIAL_HTTP_MAX_REDIRECTS
    GDSPATIAL_MAX_DECOMPRESSED_BYTES_PER_CONTENT
    GDSPATIAL_MAX_COMPRESSION_RATIO
)

set(
    GDSPATIAL_ACCESSOR_ROUTER_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-accessor-router-contract.json"
)
gdspatial_read_accessor_router_contract(
    "${GDSPATIAL_ACCESSOR_ROUTER_CONTRACT_MANIFEST}"
    GDSPATIAL_ASSET_ACCESSOR_ROUTER_ID
    GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET_NAME
)
math(
    EXPR GDSPATIAL_HTTP_RAW_CACHE_MAX_BYTES
    "${GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES} / 4"
)
set(GDSPATIAL_HTTP_RAW_CACHE_MAX_ENTRIES 256)
set(GDSPATIAL_HTTP_RAW_CACHE_MAX_FRESHNESS_SECONDS 300)

set(
    GDSPATIAL_CACHE_IDENTITY_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-cache-identity-contract.json"
)
gdspatial_read_cache_identity_contract(
    "${GDSPATIAL_CACHE_IDENTITY_CONTRACT_MANIFEST}"
    GDSPATIAL_CACHE_IDENTITY_CONTRACT_ID
    GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES
    GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES
    GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION
    GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT
    GDSPATIAL_CACHE_IDENTITY_TEST_TARGET_NAME
)

set(
    GDSPATIAL_BUDGET_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-budget-contract.json"
)
gdspatial_read_budget_contract(
    "${GDSPATIAL_BUDGET_CONTRACT_MANIFEST}"
    GDSPATIAL_BUDGET_CONTRACT_ID
    GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET_NAME
    GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET_NAME
)

set(
    GDSPATIAL_OWNERSHIP_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-ownership-contract.json"
)
gdspatial_read_ownership_contract(
    "${GDSPATIAL_OWNERSHIP_CONTRACT_MANIFEST}"
    GDSPATIAL_OWNERSHIP_CONTRACT_ID
    GDSPATIAL_PROCESS_OWNER_ID
    GDSPATIAL_OWNERSHIP_TEST_TARGET_NAME
)

set(
    GDSPATIAL_READINESS_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-readiness-contract.json"
)
gdspatial_read_readiness_contract(
    "${GDSPATIAL_READINESS_CONTRACT_MANIFEST}"
    GDSPATIAL_READINESS_CONTRACT_ID
    GDSPATIAL_GPU_COMPLETION_PRIMITIVE
    GDSPATIAL_READINESS_TEST_TARGET_NAME
    GDSPATIAL_TILESET_WORK_LEDGER_ID
    GDSPATIAL_WORK_DRAIN_TEST_TARGET_NAME
)

set(
    GDSPATIAL_TILESET_PROFILE_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/core-tileset-profile-v1.json"
)
gdspatial_read_tileset_profile(
    "${GDSPATIAL_TILESET_PROFILE_MANIFEST}"
    GDSPATIAL_TILESET_PROFILE_ID
    GDSPATIAL_TILESET_PROFILE_ASSET_VERSION
    GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_DEPTH
    GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_COUNT
    GDSPATIAL_TILESET_PROFILE_MAX_JSON_BYTES
    GDSPATIAL_TILESET_PROFILE_MAX_URI_BYTES
    GDSPATIAL_TILESET_PROFILE_MAX_JSON_DEPTH
    GDSPATIAL_TILESET_PROFILE_MAX_JSON_NODES
    GDSPATIAL_TILESET_PROFILE_MAX_EXPLICIT_TILE_COUNT
)

set(
    GDSPATIAL_TILESET_INSTANCE_CONTRACT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-tileset-instance-contract.json"
)
gdspatial_read_tileset_instance_contract(
    "${GDSPATIAL_TILESET_INSTANCE_CONTRACT_MANIFEST}"
    GDSPATIAL_TILESET_INSTANCE_ID
    GDSPATIAL_TILESET_INSTANCE_TEST_TARGET_NAME
)

set(
    GDSPATIAL_FEATURE_LIFECYCLE_POLICY_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/contracts/spatial-core-feature-lifecycle-policy-v1.json"
)
gdspatial_read_feature_lifecycle_conformance(
    "${GDSPATIAL_FEATURE_LIFECYCLE_POLICY_MANIFEST}"
    GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_ID
    GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET_NAME
)

function(gdspatial_configure_native_target target_name)
    set_target_properties(
        "${target_name}"
        PROPERTIES
            CXX_STANDARD 20
            CXX_STANDARD_REQUIRED YES
            CXX_EXTENSIONS NO
            POSITION_INDEPENDENT_CODE YES
    )

    if(MSVC)
        target_compile_options("${target_name}" PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(
            "${target_name}"
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
        )
    endif()

    if(NOT GDSPATIAL_SANITIZE STREQUAL "")
        if(MSVC)
            message(FATAL_ERROR
                "GDSPATIAL_SANITIZE is only wired for GCC/Clang; MSVC needs /fsanitize handled separately."
            )
        endif()
        string(REPLACE "," ";" _gdspatial_sanitizers "${GDSPATIAL_SANITIZE}")
        string(REPLACE ";" "," _gdspatial_sanitizer_list "${_gdspatial_sanitizers}")
        # Frame pointers are what make the sanitizer's stack traces usable; a
        # report without them names the allocation but not the writer.
        target_compile_options(
            "${target_name}"
            PRIVATE
                "-fsanitize=${_gdspatial_sanitizer_list}"
                -fno-omit-frame-pointer
                -g
        )
        # The sanitizer runtime must stay a shared library so it can be
        # LD_PRELOADed into a stock, uninstrumented Godot; a statically linked
        # sanitizer inside a dlopened GDExtension aborts with "ASan runtime does
        # not come first". GCC already links it dynamically here and rejects
        # Clang's -shared-libasan outright, so the flag is only added for Clang.
        target_link_options(
            "${target_name}"
            PRIVATE
                "-fsanitize=${_gdspatial_sanitizer_list}"
                "$<$<CXX_COMPILER_ID:Clang,AppleClang>:-shared-libasan>"
        )
    endif()
endfunction()

add_library(gdspatial_build_config INTERFACE)
add_library(gdspatial::build_config ALIAS gdspatial_build_config)
target_compile_definitions(
    gdspatial_build_config
    INTERFACE
        GDSPATIAL_EDITION_NAME="${GDSPATIAL_EDITION}"
        GDSPATIAL_WITH_GAUSSIAN=$<BOOL:${GDSPATIAL_HAS_GAUSSIAN}>
        GDSPATIAL_WITH_MESH_3D_TILES=$<BOOL:${GDSPATIAL_HAS_MESH_3D_TILES}>
        GDSPATIAL_CONTRACT_ONLY=$<BOOL:${GDSPATIAL_CONTRACT_ONLY}>
)

add_library(
    gdspatial_core
    STATIC
        include/gdspatial/core/build_composition.h
        include/gdspatial/core/bootstrap_lifecycle.h
        include/gdspatial/core/cesium_process_owner.h
        include/gdspatial/core/cesium_selected_set_adapter.h
        include/gdspatial/core/core_tileset_profile_admission.h
        include/gdspatial/core/feature_descriptor.h
        include/gdspatial/core/godot_buffer_completion_ingress.h
        include/gdspatial/core/godot_http_asset_accessor.h
        include/gdspatial/core/godot_res_asset_accessor.h
        include/gdspatial/core/godot_spatial_process_runtime.h
        include/gdspatial/core/godot_worker_task_processor.h
        include/gdspatial/core/gdspatial_anchor_3d.h
        include/gdspatial/core/gdspatial_georeference_3d.h
        include/gdspatial/core/gdspatial_public_api.h
        include/gdspatial/core/gdspatial_tileset_3d.h
        include/gdspatial/core/gdspatial_view_3d.h
        include/gdspatial/core/spatial_cache_identity.h
        include/gdspatial/core/spatial_asset_accessor_router.h
        include/gdspatial/core/spatial_asset_range_accessor.h
        include/gdspatial/core/spatial_budget_coordinator.h
        include/gdspatial/core/spatial_cesium_budget_adapter.h
        include/gdspatial/core/spatial_composite_prepare_renderer_resources.h
        include/gdspatial/core/spatial_decompression_guard.h
        include/gdspatial/core/spatial_feature_prepare_contract.h
        include/gdspatial/core/spatial_feature_prepare_registry.h
        include/gdspatial/core/spatial_raw_byte_budget.h
        include/gdspatial/core/spatial_resource_uri.h
        include/gdspatial/core/spatial_core_contract.h
        include/gdspatial/core/spatial_ownership_registry.h
        include/gdspatial/core/spatial_process_services.h
        include/gdspatial/core/spatial_tileset_lifecycle.h
        include/gdspatial/core/spatial_tileset_instance.h
        include/gdspatial/core/spatial_tileset_work_ledger.h
        include/gdspatial/core/spatial_view_context.h
        include/gdspatial/core/spatial_georeference.h
        include/gdspatial/core/spatial_georeference_3d.h
        include/gdspatial/core/spatial_tileset_3d.h
        include/gdspatial/core/spatial_process_services_3d.h
        include/gdspatial/core/spatial_world_runtime_3d.h
        include/gdspatial/core/spatial_view_context_3d.h
        include/gdspatial/core/spatial_credit_aggregator.h
        include/gdspatial/core/spatial_cesium_credit_bridge.h
        include/gdspatial/core/spatial_telemetry.h
        src/core/bootstrap_lifecycle.cpp
        src/core/build_composition.cpp
        src/core/cesium_process_owner.cpp
        src/core/spatial_cache_identity.cpp
        src/core/spatial_budget_coordinator.cpp
        src/core/spatial_decompression_guard.cpp
        src/core/spatial_raw_byte_budget.cpp
        src/core/spatial_resource_uri.cpp
        src/core/spatial_core_contract.cpp
        src/core/spatial_ownership_registry.cpp
        src/core/spatial_tileset_lifecycle.cpp
        src/core/spatial_tileset_work_ledger.cpp
        src/core/spatial_view_context.cpp
        src/core/spatial_georeference.cpp
        src/core/spatial_credit_aggregator.cpp
        src/core/spatial_asset_range_accessor.cpp
        src/core/spatial_telemetry.cpp
)
if(NOT GDSPATIAL_CONTRACT_ONLY)
    target_sources(
        gdspatial_core
        PRIVATE
            include/gdspatial/core/spatial_feature_prepare_adapter.h
            src/core/cesium_selected_set_adapter.cpp
            src/core/core_tileset_profile_admission.cpp
            src/core/godot_buffer_completion_ingress.cpp
            src/core/godot_http_asset_accessor.cpp
            src/core/godot_res_asset_accessor.cpp
            src/core/godot_spatial_process_runtime.cpp
            src/core/godot_worker_task_processor.cpp
            src/core/gdspatial_anchor_3d.cpp
            src/core/gdspatial_georeference_3d.cpp
            src/core/gdspatial_public_api.cpp
            src/core/gdspatial_tileset_3d.cpp
            src/core/gdspatial_view_3d.cpp
            src/core/spatial_cesium_budget_adapter.cpp
            src/core/spatial_composite_prepare_renderer_resources.cpp
            src/core/spatial_feature_prepare_adapter.cpp
            src/core/spatial_feature_prepare_registry.cpp
            src/core/spatial_asset_accessor_router.cpp
            src/core/spatial_process_services.cpp
            src/core/spatial_tileset_instance.cpp
            src/core/spatial_cesium_credit_bridge.cpp
    )
endif()
add_library(gdspatial::core ALIAS gdspatial_core)
gdspatial_configure_native_target(gdspatial_core)
target_include_directories(
    gdspatial_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(
    gdspatial_core
    PUBLIC
        gdspatial::build_config
        ${GDSPATIAL_GODOT_CPP_TARGET}
    PRIVATE
        ${GDSPATIAL_CESIUM_CORE_TARGETS}
)
if(NOT GDSPATIAL_CONTRACT_ONLY)
    if(NOT TARGET CURL::libcurl)
        message(FATAL_ERROR "The pinned Cesium Native graph did not provide CURL::libcurl.")
    endif()
    target_link_libraries(gdspatial_core PRIVATE CURL::libcurl)
endif()
target_compile_definitions(
    gdspatial_core
    PRIVATE
        GDSPATIAL_CORE_CAPABILITY_ID="${GDSPATIAL_CORE_CAPABILITY_ID}"
        GDSPATIAL_CORE_PROCESS_SERVICE_ID="${GDSPATIAL_CORE_PROCESS_SERVICE_ID}"
        GDSPATIAL_VIEW_CONTEXT_ID="${GDSPATIAL_VIEW_CONTEXT_ID}"
        GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT=${GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT}
        GDSPATIAL_GEOREFERENCE_ID="${GDSPATIAL_GEOREFERENCE_ID}"
        GDSPATIAL_GEOREFERENCE_MAX_BINDING_PATH_BYTES=${GDSPATIAL_GEOREFERENCE_MAX_BINDING_PATH_BYTES}
        GDSPATIAL_GEOREFERENCE_MAX_HEIGHT_M=${GDSPATIAL_GEOREFERENCE_MAX_HEIGHT_M}
        GDSPATIAL_GEOREFERENCE_MAX_LOCAL_ORIGIN_M=${GDSPATIAL_GEOREFERENCE_MAX_LOCAL_ORIGIN_M}
        GDSPATIAL_CREDIT_AGGREGATION_ID="${GDSPATIAL_CREDIT_AGGREGATION_ID}"
        GDSPATIAL_CREDIT_MAX_MARKUP_BYTES=${GDSPATIAL_CREDIT_MAX_MARKUP_BYTES}
        GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER=${GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER}
        GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS=${GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS}
        GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES=${GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES}
        GDSPATIAL_CREDIT_MAX_PENDING_EVENTS=${GDSPATIAL_CREDIT_MAX_PENDING_EVENTS}
        GDSPATIAL_TELEMETRY_ID="${GDSPATIAL_TELEMETRY_ID}"
        GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS=${GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS}
        GDSPATIAL_TELEMETRY_MAX_TIMING_NS=${GDSPATIAL_TELEMETRY_MAX_TIMING_NS}
        GDSPATIAL_CORE_REGISTRATION_INSTANCES=${GDSPATIAL_CORE_REGISTRATION_INSTANCES}
        GDSPATIAL_CORE_PUBLIC_CLASSDB_ABI_FROZEN=$<BOOL:${GDSPATIAL_CORE_PUBLIC_CLASSDB_ABI_FROZEN}>
        GDSPATIAL_CORE_HTTP_IMPLEMENTATION_ALLOWED=$<BOOL:${GDSPATIAL_CORE_HTTP_IMPLEMENTATION_ALLOWED}>
        GDSPATIAL_ASSET_ACCESSOR_ROUTER_ID="${GDSPATIAL_ASSET_ACCESSOR_ROUTER_ID}"
        GDSPATIAL_OWNERSHIP_CONTRACT_ID="${GDSPATIAL_OWNERSHIP_CONTRACT_ID}"
        GDSPATIAL_PROCESS_OWNER_ID=${GDSPATIAL_PROCESS_OWNER_ID}
        GDSPATIAL_READINESS_CONTRACT_ID="${GDSPATIAL_READINESS_CONTRACT_ID}"
        GDSPATIAL_GPU_COMPLETION_PRIMITIVE="${GDSPATIAL_GPU_COMPLETION_PRIMITIVE}"
        GDSPATIAL_TILESET_WORK_LEDGER_ID="${GDSPATIAL_TILESET_WORK_LEDGER_ID}"
        GDSPATIAL_TILESET_INSTANCE_ID="${GDSPATIAL_TILESET_INSTANCE_ID}"
        GDSPATIAL_TILESET_PROFILE_ID="${GDSPATIAL_TILESET_PROFILE_ID}"
        GDSPATIAL_TILESET_PROFILE_ASSET_VERSION="${GDSPATIAL_TILESET_PROFILE_ASSET_VERSION}"
        GDSPATIAL_TILESET_PROFILE_MAX_JSON_BYTES=${GDSPATIAL_TILESET_PROFILE_MAX_JSON_BYTES}
        GDSPATIAL_TILESET_PROFILE_MAX_URI_BYTES=${GDSPATIAL_TILESET_PROFILE_MAX_URI_BYTES}
        GDSPATIAL_TILESET_PROFILE_MAX_JSON_DEPTH=${GDSPATIAL_TILESET_PROFILE_MAX_JSON_DEPTH}
        GDSPATIAL_TILESET_PROFILE_MAX_JSON_NODES=${GDSPATIAL_TILESET_PROFILE_MAX_JSON_NODES}
        GDSPATIAL_TILESET_PROFILE_MAX_EXPLICIT_TILE_COUNT=${GDSPATIAL_TILESET_PROFILE_MAX_EXPLICIT_TILE_COUNT}
        GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_DEPTH=${GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_DEPTH}
        GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_COUNT=${GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_COUNT}
        GDSPATIAL_ACCESSOR_THREAT_MODEL_ID="${GDSPATIAL_ACCESSOR_THREAT_MODEL_ID}"
        GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES=${GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES}
        GDSPATIAL_HTTP_MAX_RESPONSE_HEADER_BYTES=${GDSPATIAL_HTTP_MAX_RESPONSE_HEADER_BYTES}
        GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES=${GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES}
        GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES=${GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES}
        GDSPATIAL_HTTP_CONNECT_TIMEOUT_MS=${GDSPATIAL_HTTP_CONNECT_TIMEOUT_MS}
        GDSPATIAL_HTTP_IDLE_TIMEOUT_MS=${GDSPATIAL_HTTP_IDLE_TIMEOUT_MS}
        GDSPATIAL_HTTP_TOTAL_TIMEOUT_MS=${GDSPATIAL_HTTP_TOTAL_TIMEOUT_MS}
        GDSPATIAL_HTTP_MAX_RETRIES=${GDSPATIAL_HTTP_MAX_RETRIES}
        GDSPATIAL_HTTP_MAX_REDIRECTS=${GDSPATIAL_HTTP_MAX_REDIRECTS}
        GDSPATIAL_CACHE_IDENTITY_CONTRACT_ID="${GDSPATIAL_CACHE_IDENTITY_CONTRACT_ID}"
        GDSPATIAL_BUDGET_CONTRACT_ID="${GDSPATIAL_BUDGET_CONTRACT_ID}"
        GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES=${GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES}
        GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES=${GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES}
        GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION=${GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION}
        GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT=${GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT}
        GDSPATIAL_DECOMPRESSION_GUARD_ID="gdspatial.core.decompression_guard.internal.v1"
        GDSPATIAL_MAX_DECOMPRESSED_BYTES_PER_CONTENT=${GDSPATIAL_MAX_DECOMPRESSED_BYTES_PER_CONTENT}
        GDSPATIAL_MAX_COMPRESSION_RATIO=${GDSPATIAL_MAX_COMPRESSION_RATIO}
)
if(GDSPATIAL_BUILD_SKELETON_TESTS)
    target_compile_definitions(
        gdspatial_core
        PUBLIC
            GDSPATIAL_HTTP_TEST_HOOKS=1
            GDSPATIAL_RES_TEST_HOOKS=1
    )
endif()

set(GDSPATIAL_FEATURE_TARGETS "")
set(GDSPATIAL_GAUSSIAN_BRIDGE_TARGETS "")
set(GDSPATIAL_GAUSSIAN_RENDERER_TARGETS "")
set(GDSPATIAL_GAUSSIAN_BRIDGE_ID "none")
set(GDSPATIAL_GAUSSIAN_ADDON_ROOT "none")

if(GDSPATIAL_HAS_GAUSSIAN)
    # The public profile is part of Core's GDSpatialTileset3D surface only in
    # Gaussian-capable Editions. Keeping the source conditional prevents the
    # Mesh-only DLL from linking or registering a Gaussian public type.
    target_sources(
        gdspatial_core
        PRIVATE
            include/gdspatial/gaussian/gaussian_occlusion_policy.h
            include/gdspatial/gaussian/gaussian_occlusion_proxy_pool.h
            include/gdspatial/gaussian/gaussian_occlusion_query_encoder.h
            include/gdspatial/gaussian/gaussian_occlusion_render_registry.h
            include/gdspatial/gaussian/gaussian_occlusion_runtime_bridge.h
            include/gdspatial/gaussian/gdspatial_gaussian_occlusion_profile.h
            include/gdspatial/gaussian/gdspatial_gaussian_streaming_profile.h
            src/features/gaussian/gaussian_occlusion_policy.cpp
            src/features/gaussian/gaussian_occlusion_proxy_pool.cpp
            src/features/gaussian/gaussian_occlusion_query_encoder.cpp
            src/features/gaussian/gaussian_occlusion_render_registry.cpp
            src/features/gaussian/gaussian_occlusion_runtime_bridge.cpp
            src/features/gaussian/gdspatial_gaussian_occlusion_profile.cpp
            src/features/gaussian/gdspatial_gaussian_streaming_profile.cpp
    )

    add_library(
        gdspatial_gaussian_renderer
        STATIC
            include/gdspatial/gaussian/gaussian_device_arena.h
            include/gdspatial/gaussian/gaussian_page_descriptor.h
            include/gdspatial/gaussian/gaussian_readiness_tracker.h
            include/gdspatial/gaussian/gaussian_renderer_budget.h
            include/gdspatial/gaussian/gaussian_renderer_lifecycle.h
            include/gdspatial/gaussian/gaussian_transition_budget.h
            include/gdspatial/gaussian/gaussian_upload_queue.h
            src/features/gaussian/gaussian_device_arena.cpp
            src/features/gaussian/gaussian_page_descriptor.cpp
            src/features/gaussian/gaussian_readiness_tracker.cpp
            src/features/gaussian/gaussian_renderer_budget.cpp
            src/features/gaussian/gaussian_renderer_lifecycle.cpp
            src/features/gaussian/gaussian_transition_budget.cpp
            src/features/gaussian/gaussian_upload_queue.cpp
    )
    add_library(
        gdspatial::gaussian_renderer
        ALIAS
        gdspatial_gaussian_renderer
    )
    gdspatial_configure_native_target(gdspatial_gaussian_renderer)
    target_include_directories(
        gdspatial_gaussian_renderer
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    list(
        APPEND
        GDSPATIAL_GAUSSIAN_RENDERER_TARGETS
        gdspatial_gaussian_renderer
    )

    set(
        GDSPATIAL_GAUSSIAN_BRIDGE_MANIFEST
        "${CMAKE_CURRENT_SOURCE_DIR}/contracts/gaussian-gdscript-renderer-bridge.json"
    )
    gdspatial_read_gaussian_bridge_contract(
        "${GDSPATIAL_GAUSSIAN_BRIDGE_MANIFEST}"
        GDSPATIAL_GAUSSIAN_BRIDGE_ID
        GDSPATIAL_GAUSSIAN_ADDON_ROOT
        GDSPATIAL_GAUSSIAN_RENDER_MANAGER_SCRIPT
        GDSPATIAL_GAUSSIAN_ASSET_LOADER_SCRIPT
        GDSPATIAL_GAUSSIAN_COMPOSITOR_EFFECT_SCRIPT
    )

    set(
        GDSPATIAL_GAUSSIAN_GDSCRIPT_BRIDGE_SOURCES
        include/gdspatial/gaussian/gdscript_renderer_bridge.h
        src/features/gaussian/gdscript_renderer_bridge.cpp
    )
    if(NOT GDSPATIAL_CONTRACT_ONLY)
        list(
            APPEND
            GDSPATIAL_GAUSSIAN_GDSCRIPT_BRIDGE_SOURCES
            include/gdspatial/gaussian/godot_gaussian_page_source_resource.h
            include/gdspatial/gaussian/godot_gaussian_renderer_runtime.h
            src/features/gaussian/godot_gaussian_page_source_resource.cpp
            src/features/gaussian/godot_gaussian_renderer_runtime.cpp
        )
    endif()
    add_library(
        gdspatial_gaussian_gdscript_bridge
        STATIC
            ${GDSPATIAL_GAUSSIAN_GDSCRIPT_BRIDGE_SOURCES}
    )
    add_library(
        gdspatial::gaussian_gdscript_bridge
        ALIAS
        gdspatial_gaussian_gdscript_bridge
    )
    gdspatial_configure_native_target(gdspatial_gaussian_gdscript_bridge)
    target_include_directories(
        gdspatial_gaussian_gdscript_bridge
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    target_compile_definitions(
        gdspatial_gaussian_gdscript_bridge
        PRIVATE
            GDSPATIAL_GAUSSIAN_BRIDGE_ID="${GDSPATIAL_GAUSSIAN_BRIDGE_ID}"
            GDSPATIAL_GAUSSIAN_ADDON_ROOT="res://${GDSPATIAL_GAUSSIAN_ADDON_ROOT}"
            GDSPATIAL_GAUSSIAN_RENDER_MANAGER_SCRIPT="res://${GDSPATIAL_GAUSSIAN_RENDER_MANAGER_SCRIPT}"
            GDSPATIAL_GAUSSIAN_ASSET_LOADER_SCRIPT="res://${GDSPATIAL_GAUSSIAN_ASSET_LOADER_SCRIPT}"
            GDSPATIAL_GAUSSIAN_COMPOSITOR_EFFECT_SCRIPT="res://${GDSPATIAL_GAUSSIAN_COMPOSITOR_EFFECT_SCRIPT}"
    )
    target_link_libraries(
        gdspatial_gaussian_gdscript_bridge
        PRIVATE
            gdspatial::core
            gdspatial::gaussian_renderer
            ${GDSPATIAL_CESIUM_CORE_TARGETS}
            $<$<NOT:$<BOOL:${GDSPATIAL_CONTRACT_ONLY}>>:${GDSPATIAL_GODOT_CPP_TARGET}>
    )

    add_library(
        gdspatial_gaussian_feature
        STATIC
            include/gdspatial/gaussian/legacy_ldg_tileset_normalizer.h
            include/gdspatial/gaussian/legacy_ldg_asset_accessor.h
            include/gdspatial/gaussian/legacy_ldg_content_identity.h
            include/gdspatial/gaussian/legacy_ldg_feature_route.h
            include/gdspatial/gaussian/legacy_ldg_gaussian_payload.h
            include/gdspatial/gaussian/legacy_ldg_godot_bridge.h
            include/gdspatial/gaussian/legacy_ldg_ply_converter.h
            src/features/feature_factories.h
            src/features/gaussian/gaussian_feature.cpp
    )
    add_library(gdspatial::gaussian_feature ALIAS gdspatial_gaussian_feature)
    gdspatial_configure_native_target(gdspatial_gaussian_feature)
    target_include_directories(
        gdspatial_gaussian_feature
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        gdspatial_gaussian_feature
        PRIVATE
            gdspatial::core
            gdspatial::gaussian_gdscript_bridge
            gdspatial::gaussian_renderer
            ${GDSPATIAL_CESIUM_CORE_TARGETS}
            ${GDSPATIAL_CESIUM_GAUSSIAN_TARGETS}
    )
    if(NOT GDSPATIAL_CONTRACT_ONLY)
        if(NOT TARGET RapidJSON)
            find_package(RapidJSON CONFIG REQUIRED)
        endif()
        add_library(
            gdspatial_hierarchical_gaussian_sidecar
            STATIC
                include/gdspatial/gaussian/hierarchical_gaussian_chunk_contract.h
                include/gdspatial/gaussian/hierarchical_gaussian_sidecar.h
                src/features/gaussian/hierarchical_gaussian_sidecar.cpp
        )
        add_library(
            gdspatial::hierarchical_gaussian_sidecar
            ALIAS
            gdspatial_hierarchical_gaussian_sidecar
        )
        gdspatial_configure_native_target(
            gdspatial_hierarchical_gaussian_sidecar
        )
        target_include_directories(
            gdspatial_hierarchical_gaussian_sidecar
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        )
          target_link_libraries(
              gdspatial_hierarchical_gaussian_sidecar
              PRIVATE
                  picosha2::picosha2
                  RapidJSON
        )
        target_link_libraries(
            gdspatial_gaussian_feature
            PRIVATE
                gdspatial::hierarchical_gaussian_sidecar
        )
        add_library(
            gdspatial_hierarchical_gaussian_cut_scheduler
            STATIC
                include/gdspatial/gaussian/hierarchical_gaussian_cut_scheduler.h
                src/features/gaussian/hierarchical_gaussian_cut_scheduler.cpp
        )
        add_library(
            gdspatial::hierarchical_gaussian_cut_scheduler
            ALIAS
            gdspatial_hierarchical_gaussian_cut_scheduler
        )
        gdspatial_configure_native_target(
            gdspatial_hierarchical_gaussian_cut_scheduler
        )
        target_include_directories(
            gdspatial_hierarchical_gaussian_cut_scheduler
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        )
        target_link_libraries(
            gdspatial_gaussian_feature
            PRIVATE
                gdspatial::hierarchical_gaussian_cut_scheduler
        )
        target_sources(
            gdspatial_gaussian_feature
            PRIVATE
                src/features/gaussian/graphdeco_ply_decode_base.cpp
                src/features/gaussian/graphdeco_ply_decode_base.h
                src/features/gaussian/legacy_ldg_asset_accessor.cpp
                src/features/gaussian/legacy_ldg_content_identity.cpp
                src/features/gaussian/legacy_ldg_feature_adapter.cpp
                src/features/gaussian/legacy_ldg_gaussian_payload.cpp
                src/features/gaussian/legacy_ldg_godot_bridge.cpp
                src/features/gaussian/legacy_ldg_ply_converter.cpp
                src/features/gaussian/legacy_ldg_tileset_normalizer.cpp
        )
        if(NOT TARGET picosha2::picosha2)
            message(FATAL_ERROR
                "The pinned Cesium Native graph did not provide picosha2::picosha2."
            )
        endif()
        target_link_libraries(
            gdspatial_gaussian_feature
            PRIVATE
                picosha2::picosha2
                RapidJSON
        )

        # Offline v4 artifact construction is intentionally isolated from the
        # Godot/Cesium runtime. The thin CLI and focused tests consume this
        # pure target so packaging tools cannot acquire a second tileset,
        # request, cache, or cancellation authority by dependency accident.
        add_library(
            gdspatial_legacy_ldg_chunk_builder_core
            STATIC
                include/gdspatial/gaussian/hierarchical_gaussian_chunk_contract.h
                include/gdspatial/gaussian/legacy_ldg_chunk_builder.h
                src/features/gaussian/legacy_ldg_chunk_builder.cpp
        )
        add_library(
            gdspatial::legacy_ldg_chunk_builder_core
            ALIAS
            gdspatial_legacy_ldg_chunk_builder_core
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_chunk_builder_core
        )
        target_include_directories(
            gdspatial_legacy_ldg_chunk_builder_core
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        )
          target_link_libraries(
              gdspatial_legacy_ldg_chunk_builder_core
              PRIVATE
                  gdspatial::hierarchical_gaussian_sidecar
                  picosha2::picosha2
                  RapidJSON
        )

        add_executable(
            gdspatial_legacy_ldg_chunk_builder
            tools/legacy_ldg_chunk_builder_main.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_chunk_builder
        )
        target_link_libraries(
            gdspatial_legacy_ldg_chunk_builder
            PRIVATE
                gdspatial::legacy_ldg_chunk_builder_core
        )
    endif()
    list(APPEND GDSPATIAL_FEATURE_TARGETS gdspatial_gaussian_feature)
    list(APPEND GDSPATIAL_GAUSSIAN_BRIDGE_TARGETS gdspatial_gaussian_gdscript_bridge)
endif()

if(GDSPATIAL_HAS_MESH_3D_TILES)
    set(
        GDSPATIAL_MESH_3D_TILES_FEATURE_SOURCES
        include/gdspatial/mesh/mesh_profile_v1.h
        include/gdspatial/mesh/mesh_resource_budget.h
        src/features/feature_factories.h
        src/features/mesh_3d_tiles/mesh_3d_tiles_feature.cpp
    )
    if(NOT GDSPATIAL_CONTRACT_ONLY)
        list(
            APPEND
            GDSPATIAL_MESH_3D_TILES_FEATURE_SOURCES
            src/features/mesh_3d_tiles/mesh_godot_resources.cpp
            src/features/mesh_3d_tiles/mesh_godot_resources.h
            src/features/mesh_3d_tiles/mesh_content_identity.cpp
            src/features/mesh_3d_tiles/mesh_content_identity.h
            src/features/mesh_3d_tiles/mesh_3d_tiles_feature_adapter.cpp
            src/features/mesh_3d_tiles/mesh_profile_v1.cpp
            src/features/mesh_3d_tiles/mesh_resource_budget.cpp
        )
    endif()
    add_library(
        gdspatial_mesh_3d_tiles_feature
        STATIC
            ${GDSPATIAL_MESH_3D_TILES_FEATURE_SOURCES}
    )
    add_library(gdspatial::mesh_3d_tiles_feature ALIAS gdspatial_mesh_3d_tiles_feature)
    gdspatial_configure_native_target(gdspatial_mesh_3d_tiles_feature)
    target_include_directories(
        gdspatial_mesh_3d_tiles_feature
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        gdspatial_mesh_3d_tiles_feature
        PRIVATE
            gdspatial::core
            ${GDSPATIAL_CESIUM_MESH_TARGETS}
    )
    if(GDSPATIAL_BUILD_SKELETON_TESTS AND NOT GDSPATIAL_CONTRACT_ONLY)
        target_compile_definitions(
            gdspatial_mesh_3d_tiles_feature
            PRIVATE
                GDSPATIAL_MESH_TEST_HOOKS=1
        )
    endif()
    list(APPEND GDSPATIAL_FEATURE_TARGETS gdspatial_mesh_3d_tiles_feature)
endif()

add_library(
    gdspatial_extension_bootstrap
    SHARED
        src/bootstrap/edition_skeleton_probe.cpp
        src/bootstrap/edition_skeleton_probe.h
        src/bootstrap/extension_bootstrap.cpp
)
add_library(gdspatial::extension_bootstrap ALIAS gdspatial_extension_bootstrap)
gdspatial_configure_native_target(gdspatial_extension_bootstrap)
target_include_directories(
    gdspatial_extension_bootstrap
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(
    gdspatial_extension_bootstrap
    PRIVATE
        gdspatial::core
        ${GDSPATIAL_FEATURE_TARGETS}
        ${GDSPATIAL_GODOT_CPP_TARGET}
)
target_compile_definitions(
    gdspatial_extension_bootstrap
    PRIVATE
        GDSPATIAL_ARTIFACT_REVISION="${GDSPATIAL_ARTIFACT_REVISION}"
)
if(
    GDSPATIAL_BUILD_SKELETON_TESTS
    AND GDSPATIAL_HAS_GAUSSIAN
    AND NOT GDSPATIAL_CONTRACT_ONLY
)
    # This macro changes the ClassDB type's layout and method surface. Keep
    # every translation unit that includes the runtime type on one definition
    # to avoid an ODR/ABI mismatch between registration and implementation.
    foreach(
        GDSPATIAL_GAUSSIAN_TEST_HOOK_TARGET
        IN ITEMS
            gdspatial_gaussian_gdscript_bridge
            gdspatial_extension_bootstrap
    )
        target_compile_definitions(
            ${GDSPATIAL_GAUSSIAN_TEST_HOOK_TARGET}
            PRIVATE
                GDSPATIAL_GAUSSIAN_TEST_HOOKS=1
        )
    endforeach()
    # The converter hook does not alter a public type layout, but it must be
    # present in the same skeleton-test build as the runtime-only probes.
    target_compile_definitions(
        gdspatial_gaussian_feature
        PRIVATE
            GDSPATIAL_GAUSSIAN_TEST_HOOKS=1
    )
endif()
set_target_properties(
    gdspatial_extension_bootstrap
    PROPERTIES
        OUTPUT_NAME "gdspatial_${GDSPATIAL_EDITION}"
        PREFIX ""
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
)
if(UNIX AND NOT APPLE AND GDSPATIAL_SANITIZE STREQUAL "")
    target_link_options(
        gdspatial_extension_bootstrap
        PRIVATE
            -static-libgcc
            -static-libstdc++
            "LINKER:--exclude-libs,ALL"
            "LINKER:--build-id=none"
            "LINKER:-z,defs"
            "LINKER:-z,relro"
            "LINKER:-z,now"
    )
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_custom_command(
        TARGET gdspatial_extension_bootstrap
        POST_BUILD
        COMMAND
            "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/normalize_linux_elf.py"
            --binary "$<TARGET_FILE:gdspatial_extension_bootstrap>"
            --dependency-root "${VCPKG_INSTALLED_DIR}/.."
        COMMENT
            "Normalizing approved Linux dependency paths in the Edition ELF"
        VERBATIM
    )
elseif(UNIX AND NOT APPLE)
    # A sanitizer build is incompatible with the shipping hardening, in two ways
    # that would each fail the link rather than degrade it:
    #
    #   -z defs rejects undefined symbols, but the ASan interface is resolved at
    #   run time from an LD_PRELOADed runtime, so __asan_* would be undefined.
    #
    #   The path normalizer requires no absolute build path to survive into the
    #   artifact, and a sanitizer build keeps -g precisely so the report can name
    #   a source line - the debug info is the point.
    #
    # Both guards protect shipped artifacts, and this one is never shipped, so
    # they are skipped loudly rather than weakened for everyone.
    message(WARNING
        "GDSPATIAL_SANITIZE=${GDSPATIAL_SANITIZE}: skipping Linux link hardening and ELF path normalization. This artifact is diagnostic only and MUST NOT be published."
    )
endif()

set(GDSPATIAL_SKELETON_TEST_TARGET "")
set(GDSPATIAL_CORE_ONLY_TEST_TARGET "")
set(GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET "")
set(GDSPATIAL_OWNERSHIP_TEST_TARGET "")
set(GDSPATIAL_READINESS_TEST_TARGET "")
set(GDSPATIAL_WORK_DRAIN_TEST_TARGET "")
set(GDSPATIAL_PROFILE_ADMISSION_TEST_TARGET "")
set(GDSPATIAL_PCK_ACCESSOR_TEST_TARGET "")
set(GDSPATIAL_HTTP_ACCESSOR_TEST_TARGET "")
set(GDSPATIAL_SELECTION_TRACE_TEST_TARGET "")
set(GDSPATIAL_LIFECYCLE_TOPOLOGY_TEST_TARGET "")
set(GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET "")
set(GDSPATIAL_CACHE_IDENTITY_TEST_TARGET "")
set(GDSPATIAL_DECOMPRESSION_GUARD_TEST_TARGET "")
set(GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET "")
set(GDSPATIAL_VIEW_CONTEXT_TEST_TARGET "")
set(GDSPATIAL_GEOREFERENCE_TEST_TARGET "")
set(GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET "")
set(GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET "")
set(GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET "")
set(GDSPATIAL_TELEMETRY_TEST_TARGET "")
set(GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET "")
set(GDSPATIAL_TILESET_INSTANCE_TEST_TARGET "")
set(GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_ATTRIBUTE_VIEW_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_RESIDENCY_PROTOTYPE_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_TRANSITION_BUDGET_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_RENDERER_BUDGET_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_DEVICE_ARENA_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_PAGE_DESCRIPTOR_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_PAGE_CHURN_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_ARENA_FRAGMENTATION_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_UPLOAD_QUEUE_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_READINESS_TRACKER_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_QUARANTINE_REUSE_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_CANCELLATION_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_LIFECYCLE_SHUTDOWN_TEST_TARGET "")
set(GDSPATIAL_GAUSSIAN_TRANSITION_ADMISSION_TEST_TARGET "")
if(GDSPATIAL_BUILD_SKELETON_TESTS)
    enable_testing()
    find_package(Threads REQUIRED)
    add_executable(
        gdspatial_gaussian_page_compositor_spike_test
        tests/gaussian_page_compositor_spike_test.cpp
    )
    gdspatial_configure_native_target(
        gdspatial_gaussian_page_compositor_spike_test
    )
    add_test(
        NAME gdspatial_gaussian_page_compositor_spike
        COMMAND gdspatial_gaussian_page_compositor_spike_test
    )

    add_executable(
        gdspatial_hierarchical_range_limiter_test
        tests/hierarchical_range_limiter_test.cpp
    )
    gdspatial_configure_native_target(
        gdspatial_hierarchical_range_limiter_test
    )
    target_include_directories(
        gdspatial_hierarchical_range_limiter_test
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        gdspatial_hierarchical_range_limiter_test
        PRIVATE
            Threads::Threads
    )
    add_test(
        NAME gdspatial_hierarchical_range_limiter
        COMMAND gdspatial_hierarchical_range_limiter_test
    )

    if(TARGET gdspatial_gaussian_feature AND NOT GDSPATIAL_CONTRACT_ONLY)
        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/native/legacy_ldg_streaming/fixtures/profile/positive-locked-mini.json"
            GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE
        )
        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/../../gauss-test/ldg_plys/tileSet.json"
            GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET
        )
        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/native/legacy_ldg_streaming/fixtures/legacy-ldg-v1-trace.json"
            GDSPATIAL_LEGACY_LDG_SELECTION_TRACE
        )
        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/native/legacy_ldg_streaming/fixtures/legacy-ldg-v1-accessor.json"
            GDSPATIAL_LEGACY_LDG_ACCESSOR_SCRIPT
        )
        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/../../gauss-test/ldg_plys"
            GDSPATIAL_LEGACY_LDG_CONTROLLED_ASSET_ROOT
        )
        add_executable(
            gdspatial_legacy_ldg_normalizer_test
            tests/legacy_ldg_tileset_normalizer_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_normalizer_test
        )
        target_compile_definitions(
            gdspatial_legacy_ldg_normalizer_test
            PRIVATE
                GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE="${GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE}"
                GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET="${GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET}"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_normalizer_test
            PRIVATE
                gdspatial::gaussian_feature
                gdspatial::core
                Cesium3DTilesReader
                RapidJSON
        )
        add_test(
            NAME gdspatial_legacy_ldg_normalizer
            COMMAND gdspatial_legacy_ldg_normalizer_test
        )

        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/native/legacy_ldg_streaming/fixtures/profile"
            GDSPATIAL_LEGACY_LDG_PROFILE_FIXTURE_ROOT
        )
        add_executable(
            gdspatial_legacy_ldg_profile_abuse_test
            tests/legacy_ldg_profile_abuse_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_profile_abuse_test
        )
        target_compile_definitions(
            gdspatial_legacy_ldg_profile_abuse_test
            PRIVATE
                GDSPATIAL_LEGACY_LDG_PROFILE_FIXTURE_ROOT="${GDSPATIAL_LEGACY_LDG_PROFILE_FIXTURE_ROOT}"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_profile_abuse_test
            PRIVATE
                gdspatial::gaussian_feature
                RapidJSON
        )
        add_test(
            NAME gdspatial_legacy_ldg_profile_abuse
            COMMAND gdspatial_legacy_ldg_profile_abuse_test
        )

        add_executable(
            gdspatial_legacy_ldg_trace_probe_test
            tests/legacy_ldg_trace_probe_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_trace_probe_test
        )
        target_compile_definitions(
            gdspatial_legacy_ldg_trace_probe_test
            PRIVATE
                GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET="${GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET}"
                GDSPATIAL_LEGACY_LDG_SELECTION_TRACE="${GDSPATIAL_LEGACY_LDG_SELECTION_TRACE}"
                GDSPATIAL_LEGACY_LDG_ACCESSOR_SCRIPT="${GDSPATIAL_LEGACY_LDG_ACCESSOR_SCRIPT}"
                GDSPATIAL_LEGACY_LDG_CONTROLLED_ASSET_ROOT="${GDSPATIAL_LEGACY_LDG_CONTROLLED_ASSET_ROOT}"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_trace_probe_test
            PRIVATE
                gdspatial::gaussian_feature
                gdspatial::core
                Cesium3DTilesSelection
                Cesium3DTilesContent
                CesiumAsync
                CesiumGeospatial
                CesiumUtility
                RapidJSON
        )
        add_test(
            NAME gdspatial_legacy_ldg_trace_probe
            COMMAND gdspatial_legacy_ldg_trace_probe_test
        )

        add_executable(
            gdspatial_legacy_ldg_ply_converter_test
            tests/legacy_ldg_ply_converter_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_ply_converter_test
        )
        target_include_directories(
            gdspatial_legacy_ldg_ply_converter_test
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_ply_converter_test
            PRIVATE
                gdspatial::gaussian_feature
                gdspatial::legacy_ldg_chunk_builder_core
                Cesium3DTilesContent
                CesiumAsync
                CesiumGeometry
                CesiumGltf
                CesiumGltfReader
        )
        add_test(
            NAME gdspatial_legacy_ldg_ply_converter
            COMMAND gdspatial_legacy_ldg_ply_converter_test
        )

        add_executable(
            gdspatial_legacy_ldg_chunk_builder_test
            tests/legacy_ldg_chunk_builder_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_chunk_builder_test
        )
        target_link_libraries(
            gdspatial_legacy_ldg_chunk_builder_test
            PRIVATE
                gdspatial::legacy_ldg_chunk_builder_core
                gdspatial::hierarchical_gaussian_sidecar
                RapidJSON
        )
        add_test(
            NAME gdspatial_legacy_ldg_chunk_builder
            COMMAND gdspatial_legacy_ldg_chunk_builder_test
        )

        add_executable(
            gdspatial_hierarchical_gaussian_cut_scheduler_test
            tests/hierarchical_gaussian_cut_scheduler_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_hierarchical_gaussian_cut_scheduler_test
        )
        target_link_libraries(
            gdspatial_hierarchical_gaussian_cut_scheduler_test
            PRIVATE
                gdspatial::hierarchical_gaussian_cut_scheduler
        )
        add_test(
            NAME gdspatial_hierarchical_gaussian_cut_scheduler
            COMMAND gdspatial_hierarchical_gaussian_cut_scheduler_test
        )

        add_executable(
            gdspatial_legacy_ldg_compact_payload_test
            tests/legacy_ldg_compact_payload_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_compact_payload_test
        )
        target_link_libraries(
            gdspatial_legacy_ldg_compact_payload_test
            PRIVATE
                gdspatial::gaussian_feature
                CesiumGltf
        )
        add_test(
            NAME gdspatial_legacy_ldg_compact_payload
            COMMAND gdspatial_legacy_ldg_compact_payload_test
        )

        add_executable(
            gdspatial_legacy_ldg_asset_accessor_test
            tests/legacy_ldg_asset_accessor_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_asset_accessor_test
        )
        target_compile_definitions(
            gdspatial_legacy_ldg_asset_accessor_test
            PRIVATE
                GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE="${GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE}"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_asset_accessor_test
            PRIVATE
                gdspatial::gaussian_feature
                CesiumAsync
        )
        add_test(
            NAME gdspatial_legacy_ldg_asset_accessor
            COMMAND gdspatial_legacy_ldg_asset_accessor_test
        )

        add_executable(
            gdspatial_hierarchical_ldg_asset_accessor_test
            tests/hierarchical_ldg_asset_accessor_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_hierarchical_ldg_asset_accessor_test
        )
        target_compile_definitions(
            gdspatial_hierarchical_ldg_asset_accessor_test
            PRIVATE
                GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE="${GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE}"
        )
        target_link_libraries(
            gdspatial_hierarchical_ldg_asset_accessor_test
            PRIVATE
                gdspatial::gaussian_feature
                gdspatial::legacy_ldg_chunk_builder_core
                gdspatial::core
                CesiumAsync
        )
        add_test(
            NAME gdspatial_hierarchical_ldg_asset_accessor
            COMMAND gdspatial_hierarchical_ldg_asset_accessor_test
        )

        add_executable(
            gdspatial_legacy_ldg_feature_adapter_test
            tests/legacy_ldg_feature_adapter_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_feature_adapter_test
        )
        target_compile_definitions(
            gdspatial_legacy_ldg_feature_adapter_test
            PRIVATE
                GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE="${GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE}"
        )
        target_include_directories(
            gdspatial_legacy_ldg_feature_adapter_test
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_feature_adapter_test
            PRIVATE
                gdspatial::gaussian_feature
                gdspatial::core
                Cesium3DTilesSelection
                CesiumAsync
                CesiumGeospatial
        )
        add_test(
            NAME gdspatial_legacy_ldg_feature_adapter
            COMMAND gdspatial_legacy_ldg_feature_adapter_test
        )

        add_executable(
            gdspatial_gaussian_occlusion_proxy_pool_spike_test
            tests/gaussian_occlusion_proxy_pool_spike_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_occlusion_proxy_pool_spike_test
        )
        target_link_libraries(
            gdspatial_gaussian_occlusion_proxy_pool_spike_test
            PRIVATE
                Cesium3DTilesSelection
        )
        add_test(
            NAME gdspatial_gaussian_occlusion_proxy_pool_spike
            COMMAND gdspatial_gaussian_occlusion_proxy_pool_spike_test
        )

        add_executable(
            gdspatial_gaussian_occlusion_proxy_pool_test
            tests/gaussian_occlusion_proxy_pool_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_occlusion_proxy_pool_test
        )
        target_link_libraries(
            gdspatial_gaussian_occlusion_proxy_pool_test
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
                CesiumGeometry
        )
        add_test(
            NAME gdspatial_gaussian_occlusion_proxy_pool
            COMMAND gdspatial_gaussian_occlusion_proxy_pool_test
        )

        if(GDSPATIAL_HAS_GAUSSIAN)
            add_executable(
                gdspatial_gaussian_occlusion_runtime_bridge_test
                tests/gaussian_occlusion_runtime_bridge_test.cpp
            )
            gdspatial_configure_native_target(
                gdspatial_gaussian_occlusion_runtime_bridge_test
            )
            target_link_libraries(
                gdspatial_gaussian_occlusion_runtime_bridge_test
                PRIVATE
                    gdspatial::core
                    Cesium3DTilesSelection
                    CesiumGeometry
            )
            add_test(
                NAME gdspatial_gaussian_occlusion_runtime_bridge
                COMMAND gdspatial_gaussian_occlusion_runtime_bridge_test
            )

            add_executable(
                gdspatial_gaussian_occlusion_query_encoder_test
                tests/gaussian_occlusion_query_encoder_test.cpp
            )
            gdspatial_configure_native_target(
                gdspatial_gaussian_occlusion_query_encoder_test
            )
            target_link_libraries(
                gdspatial_gaussian_occlusion_query_encoder_test
                PRIVATE
                    gdspatial::core
                    Cesium3DTilesSelection
                    CesiumGeometry
            )
            add_test(
                NAME gdspatial_gaussian_occlusion_query_encoder
                COMMAND gdspatial_gaussian_occlusion_query_encoder_test
            )

            add_executable(
                gdspatial_gaussian_occlusion_render_registry_test
                tests/gaussian_occlusion_render_registry_test.cpp
            )
            gdspatial_configure_native_target(
                gdspatial_gaussian_occlusion_render_registry_test
            )
            target_link_libraries(
                gdspatial_gaussian_occlusion_render_registry_test
                PRIVATE
                    gdspatial::core
                    Cesium3DTilesSelection
                    CesiumGeometry
            )
            add_test(
                NAME gdspatial_gaussian_occlusion_render_registry
                COMMAND gdspatial_gaussian_occlusion_render_registry_test
            )
        endif()

        add_executable(
            gdspatial_gaussian_occlusion_policy_test
            tests/gaussian_occlusion_policy_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_occlusion_policy_test
        )
        target_link_libraries(
            gdspatial_gaussian_occlusion_policy_test
            PRIVATE
                gdspatial::core
        )
        add_test(
            NAME gdspatial_gaussian_occlusion_policy
            COMMAND gdspatial_gaussian_occlusion_policy_test
        )

        add_executable(
            gdspatial_gaussian_occlusion_delayed_refinement_spike_test
            tests/gaussian_occlusion_delayed_refinement_spike_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_occlusion_delayed_refinement_spike_test
        )
        target_link_libraries(
            gdspatial_gaussian_occlusion_delayed_refinement_spike_test
            PRIVATE
                Cesium3DTilesSelection
                CesiumAsync
                CesiumGeometry
                CesiumGeospatial
                CesiumUtility
        )
        add_test(
            NAME gdspatial_gaussian_occlusion_delayed_refinement_spike
            COMMAND gdspatial_gaussian_occlusion_delayed_refinement_spike_test
        )

        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/src/features/gaussian/legacy_ldg_publication_groups.h"
            GDSPATIAL_PUBLICATION_GROUPS_HEADER
        )
        add_executable(
            gdspatial_legacy_ldg_publication_groups_test
            tests/legacy_ldg_publication_groups_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_publication_groups_test
        )
        target_compile_definitions(
            gdspatial_legacy_ldg_publication_groups_test
            PRIVATE
                GDSPATIAL_PUBLICATION_GROUPS_HEADER="${GDSPATIAL_PUBLICATION_GROUPS_HEADER}"
        )
        target_include_directories(
            gdspatial_legacy_ldg_publication_groups_test
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_publication_groups_test
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
        )
        add_test(
            NAME gdspatial_legacy_ldg_publication_groups
            COMMAND gdspatial_legacy_ldg_publication_groups_test
        )

        add_executable(
            gdspatial_legacy_ldg_page_ready_frontier_test
            tests/legacy_ldg_page_ready_frontier_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_legacy_ldg_page_ready_frontier_test
        )
        target_include_directories(
            gdspatial_legacy_ldg_page_ready_frontier_test
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src"
        )
        target_link_libraries(
            gdspatial_legacy_ldg_page_ready_frontier_test
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
        )
        add_test(
            NAME gdspatial_legacy_ldg_page_ready_frontier
            COMMAND gdspatial_legacy_ldg_page_ready_frontier_test
        )
    endif()
    if(TARGET gdspatial_gaussian_renderer)
        add_executable(
            gdspatial_gaussian_renderer_budget_test
            tests/gaussian_renderer_budget_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_renderer_budget_test
        )
        target_link_libraries(
            gdspatial_gaussian_renderer_budget_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_renderer_budget
            COMMAND gdspatial_gaussian_renderer_budget_test
        )
        set(
            GDSPATIAL_GAUSSIAN_RENDERER_BUDGET_TEST_TARGET
            "gdspatial_gaussian_renderer_budget_test"
        )
        add_executable(
            gdspatial_gaussian_device_arena_test
            tests/gaussian_device_arena_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_device_arena_test
        )
        target_link_libraries(
            gdspatial_gaussian_device_arena_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_device_arena
            COMMAND gdspatial_gaussian_device_arena_test
        )
        set(
            GDSPATIAL_GAUSSIAN_DEVICE_ARENA_TEST_TARGET
            "gdspatial_gaussian_device_arena_test"
        )
        add_executable(
            gdspatial_gaussian_page_descriptor_test
            tests/gaussian_page_descriptor_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_page_descriptor_test
        )
        target_link_libraries(
            gdspatial_gaussian_page_descriptor_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_page_descriptor
            COMMAND gdspatial_gaussian_page_descriptor_test
        )
        set(
            GDSPATIAL_GAUSSIAN_PAGE_DESCRIPTOR_TEST_TARGET
            "gdspatial_gaussian_page_descriptor_test"
        )
        add_executable(
            gdspatial_gaussian_page_churn_test
            tests/gaussian_page_churn_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_page_churn_test
        )
        target_link_libraries(
            gdspatial_gaussian_page_churn_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_page_churn
            COMMAND gdspatial_gaussian_page_churn_test
        )
        set(
            GDSPATIAL_GAUSSIAN_PAGE_CHURN_TEST_TARGET
            "gdspatial_gaussian_page_churn_test"
        )
        add_executable(
            gdspatial_gaussian_arena_fragmentation_test
            tests/gaussian_arena_fragmentation_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_arena_fragmentation_test
        )
        target_link_libraries(
            gdspatial_gaussian_arena_fragmentation_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_arena_fragmentation
            COMMAND gdspatial_gaussian_arena_fragmentation_test
        )
        set(
            GDSPATIAL_GAUSSIAN_ARENA_FRAGMENTATION_TEST_TARGET
            "gdspatial_gaussian_arena_fragmentation_test"
        )
        add_executable(
            gdspatial_gaussian_upload_queue_test
            tests/gaussian_upload_queue_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_upload_queue_test
        )
        target_link_libraries(
            gdspatial_gaussian_upload_queue_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_upload_queue
            COMMAND gdspatial_gaussian_upload_queue_test
        )
        set(
            GDSPATIAL_GAUSSIAN_UPLOAD_QUEUE_TEST_TARGET
            "gdspatial_gaussian_upload_queue_test"
        )
        add_executable(
            gdspatial_gaussian_readiness_tracker_test
            tests/gaussian_readiness_tracker_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_readiness_tracker_test
        )
        target_link_libraries(
            gdspatial_gaussian_readiness_tracker_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_readiness_tracker
            COMMAND gdspatial_gaussian_readiness_tracker_test
        )
        set(
            GDSPATIAL_GAUSSIAN_READINESS_TRACKER_TEST_TARGET
            "gdspatial_gaussian_readiness_tracker_test"
        )
        add_executable(
            gdspatial_gaussian_quarantine_reuse_test
            tests/gaussian_quarantine_reuse_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_quarantine_reuse_test
        )
        target_link_libraries(
            gdspatial_gaussian_quarantine_reuse_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_quarantine_reuse
            COMMAND gdspatial_gaussian_quarantine_reuse_test
        )
        set(
            GDSPATIAL_GAUSSIAN_QUARANTINE_REUSE_TEST_TARGET
            "gdspatial_gaussian_quarantine_reuse_test"
        )
        add_executable(
            gdspatial_gaussian_cancellation_test
            tests/gaussian_cancellation_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_cancellation_test
        )
        target_link_libraries(
            gdspatial_gaussian_cancellation_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_cancellation
            COMMAND gdspatial_gaussian_cancellation_test
        )
        set(
            GDSPATIAL_GAUSSIAN_CANCELLATION_TEST_TARGET
            "gdspatial_gaussian_cancellation_test"
        )
        add_executable(
            gdspatial_gaussian_lifecycle_shutdown_test
            tests/gaussian_lifecycle_shutdown_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_lifecycle_shutdown_test
        )
        target_link_libraries(
            gdspatial_gaussian_lifecycle_shutdown_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_lifecycle_shutdown
            COMMAND gdspatial_gaussian_lifecycle_shutdown_test
        )
        set(
            GDSPATIAL_GAUSSIAN_LIFECYCLE_SHUTDOWN_TEST_TARGET
            "gdspatial_gaussian_lifecycle_shutdown_test"
        )
        add_executable(
            gdspatial_gaussian_transition_admission_test
            tests/gaussian_transition_budget_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_transition_admission_test
        )
        target_link_libraries(
            gdspatial_gaussian_transition_admission_test
            PRIVATE
                gdspatial::gaussian_renderer
        )
        add_test(
            NAME gdspatial_gaussian_transition_admission
            COMMAND gdspatial_gaussian_transition_admission_test
        )
        set(
            GDSPATIAL_GAUSSIAN_TRANSITION_ADMISSION_TEST_TARGET
            "gdspatial_gaussian_transition_admission_test"
        )
    endif()

    add_library(
        gdspatial_gaussian_attribute_view_spike
        STATIC
            include/gdspatial/experimental/gaussian_attribute_view.h
            src/experimental/gaussian_attribute_view.cpp
    )
    gdspatial_configure_native_target(
        gdspatial_gaussian_attribute_view_spike
    )
    target_include_directories(
        gdspatial_gaussian_attribute_view_spike
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    add_executable(
        gdspatial_gaussian_attribute_view_test
        tests/gaussian_attribute_view_test.cpp
    )
    gdspatial_configure_native_target(
        gdspatial_gaussian_attribute_view_test
    )
    target_link_libraries(
        gdspatial_gaussian_attribute_view_test
        PRIVATE
            gdspatial_gaussian_attribute_view_spike
    )
    get_target_property(
        GDSPATIAL_GAUSSIAN_ATTRIBUTE_VIEW_TEST_LINK_LIBRARIES
        gdspatial_gaussian_attribute_view_test
        LINK_LIBRARIES
    )
    if(
        NOT GDSPATIAL_GAUSSIAN_ATTRIBUTE_VIEW_TEST_LINK_LIBRARIES
        STREQUAL
        "gdspatial_gaussian_attribute_view_spike"
    )
        message(
            FATAL_ERROR
            "GaussianAttributeView test must link only its spike library."
        )
    endif()
    add_test(
        NAME gdspatial_gaussian_attribute_view
        COMMAND gdspatial_gaussian_attribute_view_test
    )
    set(
        GDSPATIAL_GAUSSIAN_ATTRIBUTE_VIEW_TEST_TARGET
        "gdspatial_gaussian_attribute_view_test"
    )

    add_library(
        gdspatial_gaussian_residency_prototype_spike
        STATIC
            include/gdspatial/experimental/gaussian_residency_prototype.h
            include/gdspatial/experimental/gaussian_transition_budget_prototype.h
            src/experimental/gaussian_residency_prototype.cpp
            src/experimental/gaussian_transition_budget_prototype.cpp
    )
    gdspatial_configure_native_target(
        gdspatial_gaussian_residency_prototype_spike
    )
    target_include_directories(
        gdspatial_gaussian_residency_prototype_spike
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    add_executable(
        gdspatial_gaussian_residency_prototype_test
        tests/gaussian_residency_prototype_test.cpp
    )
    gdspatial_configure_native_target(
        gdspatial_gaussian_residency_prototype_test
    )
    target_link_libraries(
        gdspatial_gaussian_residency_prototype_test
        PRIVATE
            gdspatial_gaussian_residency_prototype_spike
    )
    get_target_property(
        GDSPATIAL_GAUSSIAN_RESIDENCY_PROTOTYPE_TEST_LINK_LIBRARIES
        gdspatial_gaussian_residency_prototype_test
        LINK_LIBRARIES
    )
    if(
        NOT GDSPATIAL_GAUSSIAN_RESIDENCY_PROTOTYPE_TEST_LINK_LIBRARIES
        STREQUAL
        "gdspatial_gaussian_residency_prototype_spike"
    )
        message(
            FATAL_ERROR
            "Gaussian residency prototype test must link only its spike library."
        )
    endif()
    add_test(
        NAME gdspatial_gaussian_residency_prototype
        COMMAND gdspatial_gaussian_residency_prototype_test
    )
    set(
        GDSPATIAL_GAUSSIAN_RESIDENCY_PROTOTYPE_TEST_TARGET
        "gdspatial_gaussian_residency_prototype_test"
    )

    add_executable(
        gdspatial_gaussian_transition_budget_test
        tests/gaussian_transition_budget_prototype_test.cpp
    )
    gdspatial_configure_native_target(
        gdspatial_gaussian_transition_budget_test
    )
    target_link_libraries(
        gdspatial_gaussian_transition_budget_test
        PRIVATE
            gdspatial_gaussian_residency_prototype_spike
    )
    get_target_property(
        GDSPATIAL_GAUSSIAN_TRANSITION_BUDGET_TEST_LINK_LIBRARIES
        gdspatial_gaussian_transition_budget_test
        LINK_LIBRARIES
    )
    if(
        NOT GDSPATIAL_GAUSSIAN_TRANSITION_BUDGET_TEST_LINK_LIBRARIES
        STREQUAL
        "gdspatial_gaussian_residency_prototype_spike"
    )
        message(
            FATAL_ERROR
            "Gaussian transition budget test must link only its spike library."
        )
    endif()
    add_test(
        NAME gdspatial_gaussian_transition_budget
        COMMAND gdspatial_gaussian_transition_budget_test
    )
    set(
        GDSPATIAL_GAUSSIAN_TRANSITION_BUDGET_TEST_TARGET
        "gdspatial_gaussian_transition_budget_test"
    )

    add_executable(
        gdspatial_lifecycle_contract_test
        tests/lifecycle_contract_test.cpp
    )
    gdspatial_configure_native_target(gdspatial_lifecycle_contract_test)
    target_link_libraries(
        gdspatial_lifecycle_contract_test
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_lifecycle_contract
        COMMAND gdspatial_lifecycle_contract_test
    )
    set(GDSPATIAL_SKELETON_TEST_TARGET "gdspatial_lifecycle_contract_test")

    if(NOT GDSPATIAL_CONTRACT_ONLY)
        add_executable(
            gdspatial_gaussian_quality_governor_test
            tests/gaussian_quality_governor_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_quality_governor_test
        )
        target_include_directories(
            gdspatial_gaussian_quality_governor_test
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src"
        )
        target_link_libraries(
            gdspatial_gaussian_quality_governor_test
            PRIVATE
                Cesium3DTilesSelection
                CesiumGeospatial
        )
        add_test(
            NAME gdspatial_gaussian_quality_governor
            COMMAND gdspatial_gaussian_quality_governor_test
        )
    endif()

    add_executable(
        "${GDSPATIAL_CORE_ONLY_TEST_TARGET_NAME}"
        tests/core_capability_contract_test.cpp
    )
    gdspatial_configure_native_target("${GDSPATIAL_CORE_ONLY_TEST_TARGET_NAME}")
    target_link_libraries(
        "${GDSPATIAL_CORE_ONLY_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_core_capability_contract
        COMMAND "${GDSPATIAL_CORE_ONLY_TEST_TARGET_NAME}"
    )
    set(GDSPATIAL_CORE_ONLY_TEST_TARGET "${GDSPATIAL_CORE_ONLY_TEST_TARGET_NAME}")

    add_executable(
        "${GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME}"
        tests/core_only_integration_test.cpp
    )
    gdspatial_configure_native_target(
        "${GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME}"
    )
    target_link_libraries(
        "${GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    get_target_property(
        GDSPATIAL_CORE_ONLY_INTEGRATION_LINK_LIBRARIES
        "${GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME}"
        LINK_LIBRARIES
    )
    if(NOT GDSPATIAL_CORE_ONLY_INTEGRATION_LINK_LIBRARIES STREQUAL "gdspatial::core")
        message(FATAL_ERROR "Core-only integration must link exactly gdspatial::core.")
    endif()
    add_test(
        NAME "${GDSPATIAL_CORE_ONLY_INTEGRATION_CTEST_NAME}"
        COMMAND "${GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME}"
    )
    set(
        GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET
        "${GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME}"
    )

    add_executable(
        "${GDSPATIAL_CACHE_IDENTITY_TEST_TARGET_NAME}"
        tests/spatial_cache_identity_contract_test.cpp
    )
    gdspatial_configure_native_target("${GDSPATIAL_CACHE_IDENTITY_TEST_TARGET_NAME}")
    target_link_libraries(
        "${GDSPATIAL_CACHE_IDENTITY_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_cache_identity_contract
        COMMAND "${GDSPATIAL_CACHE_IDENTITY_TEST_TARGET_NAME}"
    )
    set(
        GDSPATIAL_CACHE_IDENTITY_TEST_TARGET
        "${GDSPATIAL_CACHE_IDENTITY_TEST_TARGET_NAME}"
    )

    add_executable(
        gdspatial_decompression_guard_test
        tests/spatial_decompression_guard_test.cpp
    )
    gdspatial_configure_native_target(gdspatial_decompression_guard_test)
    target_link_libraries(
        gdspatial_decompression_guard_test
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_decompression_guard
        COMMAND gdspatial_decompression_guard_test
    )
    set(
        GDSPATIAL_DECOMPRESSION_GUARD_TEST_TARGET
        "gdspatial_decompression_guard_test"
    )

    add_executable(
        "${GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET_NAME}"
        tests/spatial_budget_coordinator_test.cpp
    )
    gdspatial_configure_native_target(
        "${GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET_NAME}"
    )
    target_link_libraries(
        "${GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_budget_coordinator
        COMMAND "${GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET_NAME}"
    )
    set(
        GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET
        "${GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET_NAME}"
    )

    add_executable(
        "${GDSPATIAL_VIEW_CONTEXT_TEST_TARGET_NAME}"
        tests/spatial_view_context_test.cpp
    )
    gdspatial_configure_native_target(
        "${GDSPATIAL_VIEW_CONTEXT_TEST_TARGET_NAME}"
    )
    target_link_libraries(
        "${GDSPATIAL_VIEW_CONTEXT_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_view_context
        COMMAND "${GDSPATIAL_VIEW_CONTEXT_TEST_TARGET_NAME}"
    )
    set(
        GDSPATIAL_VIEW_CONTEXT_TEST_TARGET
        "${GDSPATIAL_VIEW_CONTEXT_TEST_TARGET_NAME}"
    )

    add_executable(
        "${GDSPATIAL_GEOREFERENCE_TEST_TARGET_NAME}"
        tests/spatial_georeference_test.cpp
    )
    gdspatial_configure_native_target(
        "${GDSPATIAL_GEOREFERENCE_TEST_TARGET_NAME}"
    )
    target_link_libraries(
        "${GDSPATIAL_GEOREFERENCE_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_georeference
        COMMAND "${GDSPATIAL_GEOREFERENCE_TEST_TARGET_NAME}"
    )
    set(
        GDSPATIAL_GEOREFERENCE_TEST_TARGET
        "${GDSPATIAL_GEOREFERENCE_TEST_TARGET_NAME}"
    )

    add_executable(
        "${GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET_NAME}"
        tests/spatial_credit_aggregator_test.cpp
    )
    gdspatial_configure_native_target(
        "${GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET_NAME}"
    )
    target_link_libraries(
        "${GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_credit_aggregator
        COMMAND "${GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET_NAME}"
    )
    set(
        GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET
        "${GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET_NAME}"
    )

    add_executable(
        "${GDSPATIAL_TELEMETRY_TEST_TARGET_NAME}"
        tests/spatial_telemetry_test.cpp
    )
    gdspatial_configure_native_target(
        "${GDSPATIAL_TELEMETRY_TEST_TARGET_NAME}"
    )
    target_link_libraries(
        "${GDSPATIAL_TELEMETRY_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
            Threads::Threads
    )
    add_test(
        NAME gdspatial_telemetry
        COMMAND "${GDSPATIAL_TELEMETRY_TEST_TARGET_NAME}"
    )
    set(
        GDSPATIAL_TELEMETRY_TEST_TARGET
        "${GDSPATIAL_TELEMETRY_TEST_TARGET_NAME}"
    )

    add_executable(
        "${GDSPATIAL_OWNERSHIP_TEST_TARGET_NAME}"
        tests/spatial_ownership_contract_test.cpp
    )
    gdspatial_configure_native_target("${GDSPATIAL_OWNERSHIP_TEST_TARGET_NAME}")
    target_link_libraries(
        "${GDSPATIAL_OWNERSHIP_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_ownership_contract
        COMMAND "${GDSPATIAL_OWNERSHIP_TEST_TARGET_NAME}"
    )
    set(GDSPATIAL_OWNERSHIP_TEST_TARGET "${GDSPATIAL_OWNERSHIP_TEST_TARGET_NAME}")

    add_executable(
        "${GDSPATIAL_READINESS_TEST_TARGET_NAME}"
        tests/spatial_tileset_readiness_contract_test.cpp
    )
    gdspatial_configure_native_target("${GDSPATIAL_READINESS_TEST_TARGET_NAME}")
    target_link_libraries(
        "${GDSPATIAL_READINESS_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
    )
    add_test(
        NAME gdspatial_tileset_readiness_contract
        COMMAND "${GDSPATIAL_READINESS_TEST_TARGET_NAME}"
    )
    set(GDSPATIAL_READINESS_TEST_TARGET "${GDSPATIAL_READINESS_TEST_TARGET_NAME}")

    add_executable(
        "${GDSPATIAL_WORK_DRAIN_TEST_TARGET_NAME}"
        tests/spatial_tileset_work_ledger_test.cpp
    )
    gdspatial_configure_native_target("${GDSPATIAL_WORK_DRAIN_TEST_TARGET_NAME}")
    target_link_libraries(
        "${GDSPATIAL_WORK_DRAIN_TEST_TARGET_NAME}"
        PRIVATE
            gdspatial::core
            Threads::Threads
    )
    add_test(
        NAME gdspatial_tileset_work_drain_contract
        COMMAND "${GDSPATIAL_WORK_DRAIN_TEST_TARGET_NAME}"
    )
    set(GDSPATIAL_WORK_DRAIN_TEST_TARGET "${GDSPATIAL_WORK_DRAIN_TEST_TARGET_NAME}")

    if(NOT GDSPATIAL_CONTRACT_ONLY)
        if(GDSPATIAL_HAS_MESH_3D_TILES)
            add_executable(
                gdspatial_mesh_feature_prepare_registry_test
                tests/mesh_feature_prepare_registry_test.cpp
            )
            gdspatial_configure_native_target(
                gdspatial_mesh_feature_prepare_registry_test
            )
            target_include_directories(
                gdspatial_mesh_feature_prepare_registry_test
                PRIVATE
                    "${CMAKE_CURRENT_SOURCE_DIR}/src"
            )
            target_link_libraries(
                gdspatial_mesh_feature_prepare_registry_test
                PRIVATE
                    gdspatial::core
                    gdspatial::mesh_3d_tiles_feature
                    ${GDSPATIAL_CESIUM_MESH_TARGETS}
            )
            add_test(
                NAME gdspatial_mesh_feature_prepare_registry
                COMMAND gdspatial_mesh_feature_prepare_registry_test
            )

            add_executable(
                gdspatial_mesh_profile_v1_test
                tests/mesh_profile_v1_test.cpp
            )
            gdspatial_configure_native_target(
                gdspatial_mesh_profile_v1_test
            )
            target_compile_definitions(
                gdspatial_mesh_profile_v1_test
                PRIVATE
                    GDSPATIAL_MESH_FIXTURE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/mesh-profile-v1"
            )
            target_link_libraries(
                gdspatial_mesh_profile_v1_test
                PRIVATE
                    gdspatial::mesh_3d_tiles_feature
                    CesiumGltfReader
                    ${GDSPATIAL_CESIUM_MESH_TARGETS}
            )
            add_test(
                NAME gdspatial_mesh_profile_v1
                COMMAND gdspatial_mesh_profile_v1_test
            )

            add_executable(
                gdspatial_mesh_resource_contract_test
                tests/mesh_resource_contract_test.cpp
            )
            gdspatial_configure_native_target(
                gdspatial_mesh_resource_contract_test
            )
            target_include_directories(
                gdspatial_mesh_resource_contract_test
                PRIVATE
                    "${CMAKE_CURRENT_SOURCE_DIR}/src"
            )
            target_link_libraries(
                gdspatial_mesh_resource_contract_test
                PRIVATE
                    gdspatial::core
                    gdspatial::mesh_3d_tiles_feature
                    ${GDSPATIAL_CESIUM_MESH_TARGETS}
            )
            add_test(
                NAME gdspatial_mesh_resource_contract
                COMMAND gdspatial_mesh_resource_contract_test
            )
        endif()

        add_executable(
            "${GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET_NAME}"
            tests/spatial_georeference_cesium_oracle_test.cpp
        )
        gdspatial_configure_native_target(
            "${GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET_NAME}"
        )
        target_link_libraries(
            "${GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET_NAME}"
            PRIVATE
                gdspatial::core
                CesiumGeospatial
                CesiumUtility
        )
        add_test(
            NAME gdspatial_georeference_cesium_oracle
            COMMAND "${GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET_NAME}"
        )
        set(
            GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET
            "${GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET_NAME}"
        )

        add_executable(
            "${GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET_NAME}"
            tests/spatial_cesium_credit_bridge_test.cpp
        )
        gdspatial_configure_native_target(
            "${GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET_NAME}"
        )
        target_link_libraries(
            "${GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET_NAME}"
            PRIVATE
                gdspatial::core
                CesiumUtility
        )
        add_test(
            NAME gdspatial_cesium_credit_bridge
            COMMAND "${GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET_NAME}"
        )
        set(
            GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET
            "${GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET_NAME}"
        )

        add_executable(
            "${GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET_NAME}"
            tests/spatial_cesium_budget_adapter_test.cpp
        )
        gdspatial_configure_native_target(
            "${GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET_NAME}"
        )
        target_link_libraries(
            "${GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET_NAME}"
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
        )
        add_test(
            NAME gdspatial_cesium_budget_adapter
            COMMAND "${GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET_NAME}"
        )
        set(
            GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET
            "${GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET_NAME}"
        )

        add_executable(
            "${GDSPATIAL_TILESET_INSTANCE_TEST_TARGET_NAME}"
            tests/spatial_tileset_instance_test.cpp
        )
        gdspatial_configure_native_target(
            "${GDSPATIAL_TILESET_INSTANCE_TEST_TARGET_NAME}"
        )
        target_link_libraries(
            "${GDSPATIAL_TILESET_INSTANCE_TEST_TARGET_NAME}"
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
                CesiumAsync
                CesiumUtility
        )
        add_test(
            NAME gdspatial_tileset_instance
            COMMAND "${GDSPATIAL_TILESET_INSTANCE_TEST_TARGET_NAME}"
        )
        set(
            GDSPATIAL_TILESET_INSTANCE_TEST_TARGET
            "${GDSPATIAL_TILESET_INSTANCE_TEST_TARGET_NAME}"
        )

        add_executable(
            "${GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET_NAME}"
            tests/spatial_asset_accessor_router_test.cpp
        )
        gdspatial_configure_native_target(
            "${GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET_NAME}"
        )
        target_link_libraries(
            "${GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET_NAME}"
            PRIVATE
                gdspatial::core
                CesiumAsync
        )
        add_test(
            NAME gdspatial_asset_accessor_router
            COMMAND "${GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET_NAME}"
        )
        set(
            GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET
            "${GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET_NAME}"
        )

        add_executable(
            "${GDSPATIAL_PROCESS_SERVICES_TEST_TARGET_NAME}"
            tests/spatial_process_services_test.cpp
        )
        gdspatial_configure_native_target(
            "${GDSPATIAL_PROCESS_SERVICES_TEST_TARGET_NAME}"
        )
        target_link_libraries(
            "${GDSPATIAL_PROCESS_SERVICES_TEST_TARGET_NAME}"
            PRIVATE
                gdspatial::core
                CesiumAsync
                CesiumUtility
        )
        add_test(
            NAME gdspatial_process_services
            COMMAND "${GDSPATIAL_PROCESS_SERVICES_TEST_TARGET_NAME}"
        )
        set(
            GDSPATIAL_PROCESS_SERVICES_TEST_TARGET
            "${GDSPATIAL_PROCESS_SERVICES_TEST_TARGET_NAME}"
        )

        add_executable(
            gdspatial_cesium_selected_set_adapter_test
            tests/cesium_selected_set_adapter_test.cpp
        )
        gdspatial_configure_native_target(gdspatial_cesium_selected_set_adapter_test)
        target_link_libraries(
            gdspatial_cesium_selected_set_adapter_test
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
        )
        add_test(
            NAME gdspatial_cesium_selected_set_adapter
            COMMAND gdspatial_cesium_selected_set_adapter_test
        )

        file(
            TO_CMAKE_PATH
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/spatial/core_tileset_profile_v1"
            GDSPATIAL_PROFILE_FIXTURE_ROOT
        )
        add_executable(
            gdspatial_core_tileset_profile_admission_test
            tests/core_tileset_profile_admission_test.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_core_tileset_profile_admission_test
        )
        target_compile_definitions(
            gdspatial_core_tileset_profile_admission_test
            PRIVATE
                GDSPATIAL_PROFILE_FIXTURE_ROOT="${GDSPATIAL_PROFILE_FIXTURE_ROOT}"
        )
        target_link_libraries(
            gdspatial_core_tileset_profile_admission_test
            PRIVATE
                gdspatial::core
                Cesium3DTilesReader
        )
        add_test(
            NAME gdspatial_core_tileset_profile_admission
            COMMAND gdspatial_core_tileset_profile_admission_test
        )
        set(
            GDSPATIAL_PROFILE_ADMISSION_TEST_TARGET
            "gdspatial_core_tileset_profile_admission_test"
        )

        add_library(
            gdspatial_completion_ingress_smoke
            SHARED
                tests/godot_completion_ingress_smoke.cpp
        )
        gdspatial_configure_native_target(gdspatial_completion_ingress_smoke)
        target_link_libraries(
            gdspatial_completion_ingress_smoke
            PRIVATE
                gdspatial::core
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            gdspatial_completion_ingress_smoke
            PROPERTIES
                OUTPUT_NAME "gdspatial_completion_ingress_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )

        add_library(
            gdspatial_gaussian_completion_smoke
            SHARED
                tests/godot_gaussian_completion_smoke.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_gaussian_completion_smoke
        )
        target_link_libraries(
            gdspatial_gaussian_completion_smoke
            PRIVATE
                gdspatial::core
                gdspatial::gaussian_gdscript_bridge
                gdspatial::gaussian_feature
                gdspatial_gaussian_residency_prototype_spike
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            gdspatial_gaussian_completion_smoke
            PROPERTIES
                OUTPUT_NAME "gdspatial_gaussian_completion_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )

        add_library(
            gdspatial_pck_accessor_smoke
            SHARED
                tests/godot_pck_accessor_smoke.cpp
        )
        gdspatial_configure_native_target(gdspatial_pck_accessor_smoke)
        target_link_libraries(
            gdspatial_pck_accessor_smoke
            PRIVATE
                gdspatial::core
                CesiumAsync
                Cesium3DTilesReader
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            gdspatial_pck_accessor_smoke
            PROPERTIES
                OUTPUT_NAME "gdspatial_pck_accessor_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )
        set(GDSPATIAL_PCK_ACCESSOR_TEST_TARGET "gdspatial_pck_accessor_smoke")

        add_library(
            gdspatial_http_accessor_smoke
            SHARED
                tests/godot_http_accessor_smoke.cpp
        )
        gdspatial_configure_native_target(gdspatial_http_accessor_smoke)
        target_link_libraries(
            gdspatial_http_accessor_smoke
            PRIVATE
                gdspatial::core
                CesiumAsync
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            gdspatial_http_accessor_smoke
            PROPERTIES
                OUTPUT_NAME "gdspatial_http_accessor_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )
        set(GDSPATIAL_HTTP_ACCESSOR_TEST_TARGET "gdspatial_http_accessor_smoke")

        add_library(
            gdspatial_selection_trace_smoke
            SHARED
                tests/godot_selection_trace_smoke.cpp
        )
        gdspatial_configure_native_target(gdspatial_selection_trace_smoke)
        target_link_libraries(
            gdspatial_selection_trace_smoke
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
                Cesium3DTilesContent
                CesiumAsync
                CesiumGeospatial
                CesiumUtility
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            gdspatial_selection_trace_smoke
            PROPERTIES
                OUTPUT_NAME "gdspatial_selection_trace_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )
        set(
            GDSPATIAL_SELECTION_TRACE_TEST_TARGET
            "gdspatial_selection_trace_smoke"
        )

        add_library(
            gdspatial_lifecycle_topology_smoke
            SHARED
                tests/godot_lifecycle_topology_smoke.cpp
        )
        gdspatial_configure_native_target(
            gdspatial_lifecycle_topology_smoke
        )
        target_link_libraries(
            gdspatial_lifecycle_topology_smoke
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
                CesiumAsync
                CesiumUtility
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            gdspatial_lifecycle_topology_smoke
            PROPERTIES
                OUTPUT_NAME "gdspatial_lifecycle_topology_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )
        set(
            GDSPATIAL_LIFECYCLE_TOPOLOGY_TEST_TARGET
            "gdspatial_lifecycle_topology_smoke"
        )

        add_library(
            "${GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET_NAME}"
            SHARED
                tests/godot_feature_lifecycle_conformance_smoke.cpp
        )
        gdspatial_configure_native_target(
            "${GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET_NAME}"
        )
        target_link_libraries(
            "${GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET_NAME}"
            PRIVATE
                gdspatial::core
                Cesium3DTilesSelection
                Cesium3DTilesContent
                CesiumAsync
                CesiumGeospatial
                CesiumUtility
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            "${GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET_NAME}"
            PROPERTIES
                OUTPUT_NAME
                    "gdspatial_feature_lifecycle_conformance_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )
        set(
            GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET
            "${GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET_NAME}"
        )

        add_library(
            gdspatial_process_services_smoke
            SHARED
                tests/godot_process_services_smoke.cpp
        )
        gdspatial_configure_native_target(gdspatial_process_services_smoke)
        target_link_libraries(
            gdspatial_process_services_smoke
            PRIVATE
                gdspatial::core
                CesiumAsync
                ${GDSPATIAL_GODOT_CPP_TARGET}
        )
        set_target_properties(
            gdspatial_process_services_smoke
            PROPERTIES
                OUTPUT_NAME "gdspatial_process_services_smoke"
                PREFIX ""
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES
        )
        set(
            GDSPATIAL_PROCESS_SERVICES_SMOKE_TARGET
            "gdspatial_process_services_smoke"
        )
    endif()
endif()

string(JOIN "," GDSPATIAL_FEATURE_TARGETS_CSV ${GDSPATIAL_FEATURE_TARGETS})
string(JOIN "," GDSPATIAL_GAUSSIAN_BRIDGE_TARGETS_CSV ${GDSPATIAL_GAUSSIAN_BRIDGE_TARGETS})
string(JOIN "," GDSPATIAL_GAUSSIAN_RENDERER_TARGETS_CSV ${GDSPATIAL_GAUSSIAN_RENDERER_TARGETS})
string(JOIN "," GDSPATIAL_CESIUM_CORE_TARGETS_CSV ${GDSPATIAL_CESIUM_CORE_TARGETS})
string(JOIN "," GDSPATIAL_CESIUM_GAUSSIAN_TARGETS_CSV ${GDSPATIAL_CESIUM_GAUSSIAN_TARGETS})
string(JOIN "," GDSPATIAL_CESIUM_MESH_TARGETS_CSV ${GDSPATIAL_CESIUM_MESH_TARGETS})

file(
    WRITE
    "${CMAKE_CURRENT_BINARY_DIR}/gdspatial-target-graph.txt"
    "edition=${GDSPATIAL_EDITION}\n"
    "with_gaussian=${GDSPATIAL_HAS_GAUSSIAN}\n"
    "with_mesh_3d_tiles=${GDSPATIAL_HAS_MESH_3D_TILES}\n"
    "contract_only=${GDSPATIAL_CONTRACT_ONLY}\n"
    "core_contract_id=${GDSPATIAL_CORE_CAPABILITY_ID}\n"
    "core_targets=${GDSPATIAL_CORE_TARGET_NAME}\n"
    "core_instances=${GDSPATIAL_CORE_REGISTRATION_INSTANCES}\n"
    "core_process_service_id=${GDSPATIAL_CORE_PROCESS_SERVICE_ID}\n"
    "process_services_contract_id=${GDSPATIAL_PROCESS_SERVICES_CONTRACT_ID}\n"
    "process_services_instances_per_process=1\n"
    "process_services_device_budget_domains=one_per_rendering_device\n"
    "process_services_world_runtime_identity=world3d_plus_rendering_device\n"
    "process_services_mutation_thread=godot_main_thread\n"
    "process_services_source_routes=res,https\n"
    "process_services_credit_aggregation=one_process_aggregator_over_one_cesium_credit_system\n"
    "process_services_telemetry=one_process_concurrent_numeric_enum_aggregator\n"
    "process_services_owns_feature_device_allocations=OFF\n"
    "process_services_test_target=${GDSPATIAL_PROCESS_SERVICES_TEST_TARGET}\n"
    "process_services_godot_smoke_target=${GDSPATIAL_PROCESS_SERVICES_SMOKE_TARGET}\n"
    "process_services_worker_backend=godot_worker_thread_pool_native_task\n"
    "process_services_runtime_ids=rendering_device_object_id,world3d_object_id,scenario_rid,space_rid\n"
    "view_context_id=${GDSPATIAL_VIEW_CONTEXT_ID}\n"
    "view_context_registration=explicit_camera_and_viewport\n"
    "view_context_sources=runtime_camera,editor_camera\n"
    "view_context_no_view_state=NO_VALID_VIEW\n"
    "view_context_default_camera_fallback=OFF\n"
    "view_context_workspace_sharing=OFF\n"
    "view_context_selected_set_sharing=OFF\n"
    "view_context_max_selected_content=${GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT}\n"
    "view_context_test_target=${GDSPATIAL_VIEW_CONTEXT_TEST_TARGET}\n"
    "georeference_id=${GDSPATIAL_GEOREFERENCE_ID}\n"
    "georeference_binding=explicit_georeference_path\n"
    "georeference_parent_inference=OFF\n"
    "georeference_frames=WGS84_geodetic,ECEF,Godot_EastUpSouth\n"
    "georeference_units=meters\n"
    "georeference_matrix_order=column_major\n"
    "georeference_composition=georeference_to_world * ecef_to_rebased_local * resolved_content_to_ecef\n"
    "georeference_anchor_frame=ECEF\n"
    "georeference_rebase_mutates_anchor=OFF\n"
    "georeference_test_target=${GDSPATIAL_GEOREFERENCE_TEST_TARGET}\n"
    "georeference_oracle_test_target=${GDSPATIAL_GEOREFERENCE_ORACLE_TEST_TARGET}\n"
    "provisional_scene_binding_id=gdspatial.core.edition_skeleton_scene_binding.internal.v1\n"
    "provisional_scene_binding_class=EditionSkeletonSceneBindingProbe\n"
    "provisional_scene_binding_public_classdb_api=OFF\n"
    "provisional_scene_binding_final_names_frozen=OFF\n"
    "provisional_scene_binding_automatic_binding=OFF\n"
    "provisional_scene_binding_parent_inference=OFF\n"
    "provisional_scene_binding_content_io=OFF\n"
    "provisional_scene_binding_source_node=OFF\n"
    "provisional_scene_binding_windows_runner=tests/native/edition_skeleton/run_windows_edition_matrix.ps1\n"
    "credit_aggregation_id=${GDSPATIAL_CREDIT_AGGREGATION_ID}\n"
    "credit_aggregation_scope=process\n"
    "credit_aggregation_identity=exact_utf8_attribution_markup\n"
    "credit_aggregation_show_on_screen_merge=logical_or\n"
    "credit_aggregation_markup_execution=OFF\n"
    "credit_aggregation_owner_kind=tileset\n"
    "credit_aggregation_atomic_owner_replace=ON\n"
    "credit_aggregation_shared_survival=until_final_owner_removal\n"
    "credit_aggregation_cesium_systems_per_process=1\n"
    "credit_aggregation_upstream_reference_mutation=OFF\n"
    "credit_aggregation_max_markup_bytes=${GDSPATIAL_CREDIT_MAX_MARKUP_BYTES}\n"
    "credit_aggregation_max_credits_per_owner=${GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER}\n"
    "credit_aggregation_max_registered_owners=${GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS}\n"
    "credit_aggregation_max_total_references=${GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES}\n"
    "credit_aggregation_max_pending_events=${GDSPATIAL_CREDIT_MAX_PENDING_EVENTS}\n"
    "credit_aggregation_test_target=${GDSPATIAL_CREDIT_AGGREGATOR_TEST_TARGET}\n"
    "credit_aggregation_cesium_bridge_test_target=${GDSPATIAL_CESIUM_CREDIT_BRIDGE_TEST_TARGET}\n"
    "telemetry_id=${GDSPATIAL_TELEMETRY_ID}\n"
    "telemetry_scope=process\n"
    "telemetry_producers=concurrent_numeric_enum_only\n"
    "telemetry_payload_fields=fixed_enums_and_uint64_only\n"
    "telemetry_arbitrary_text=OFF\n"
    "telemetry_uri_header_query_secret_fields=OFF\n"
    "telemetry_domains=ownership,request,cache,tile_state,budget,cancellation,retry,timing,error\n"
    "telemetry_composition=ownership_registry,accessor_snapshots,budget_coordinators,registered_producers\n"
    "telemetry_duplicate_accounting=OFF\n"
    "telemetry_timing_unit=nanoseconds\n"
    "telemetry_max_recent_errors=${GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS}\n"
    "telemetry_max_timing_ns=${GDSPATIAL_TELEMETRY_MAX_TIMING_NS}\n"
    "telemetry_error_retention=bounded_drop_oldest_with_counter\n"
    "telemetry_test_target=${GDSPATIAL_TELEMETRY_TEST_TARGET}\n"
    "core_public_classdb_abi_frozen=ON\n"
    "core_http_implementation_allowed=${GDSPATIAL_CORE_HTTP_IMPLEMENTATION_ALLOWED}\n"
    "core_only_test_target=${GDSPATIAL_CORE_ONLY_TEST_TARGET}\n"
    "core_only_integration_id=${GDSPATIAL_CORE_ONLY_INTEGRATION_ID}\n"
    "core_only_integration_headless=ON\n"
    "core_only_integration_link_targets=gdspatial_core\n"
    "core_only_integration_feature_targets=none\n"
    "core_only_integration_missing_feature=MISSING_FEATURE\n"
    "core_only_integration_missing_render_ready=OFF\n"
    "core_only_integration_completion_trigger=explicit_test_trigger\n"
    "core_only_integration_stale_completion=STALE_GENERATION\n"
    "core_only_integration_frame_boundary=ON\n"
    "core_only_integration_test_target=${GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET}\n"
    "rollback_contract_id=${GDSPATIAL_ROLLBACK_CONTRACT_ID}\n"
    "rollback_process_policy=stop_replace_restart\n"
    "rollback_replacement_unit=whole_edition_addon_directory_and_native_artifact\n"
    "rollback_in_process_native_replace=OFF\n"
    "rollback_scene_cache_mutation=OFF\n"
    "rollback_required_process_owners=bootstrap:1,core:1,cesium:1\n"
    "artifact_revision=${GDSPATIAL_ARTIFACT_REVISION}\n"
    "accessor_router_id=${GDSPATIAL_ASSET_ACCESSOR_ROUTER_ID}\n"
    "accessor_router_production_schemes=res,https\n"
    "accessor_router_loopback_http_policy=delegated_to_reviewed_remote_backend\n"
    "accessor_router_request_forwarding=method_url_headers_payload_unchanged\n"
    "accessor_router_owns_raw_cache=OFF\n"
    "accessor_router_owns_credentials=OFF\n"
    "accessor_router_owns_transport_policy=OFF\n"
    "accessor_router_test_target=${GDSPATIAL_ASSET_ACCESSOR_ROUTER_TEST_TARGET}\n"
    "ownership_contract_id=${GDSPATIAL_OWNERSHIP_CONTRACT_ID}\n"
    "ownership_process_owner_id=${GDSPATIAL_PROCESS_OWNER_ID}\n"
    "ownership_test_target=${GDSPATIAL_OWNERSHIP_TEST_TARGET}\n"
    "readiness_contract_id=${GDSPATIAL_READINESS_CONTRACT_ID}\n"
    "readiness_completion_primitive=${GDSPATIAL_GPU_COMPLETION_PRIMITIVE}\n"
    "readiness_test_target=${GDSPATIAL_READINESS_TEST_TARGET}\n"
    "tileset_work_ledger_id=${GDSPATIAL_TILESET_WORK_LEDGER_ID}\n"
    "tileset_work_drain_test_target=${GDSPATIAL_WORK_DRAIN_TEST_TARGET}\n"
    "tileset_profile_id=${GDSPATIAL_TILESET_PROFILE_ID}\n"
    "tileset_profile_asset_version=${GDSPATIAL_TILESET_PROFILE_ASSET_VERSION}\n"
    "tileset_profile_max_external_depth=${GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_DEPTH}\n"
    "tileset_profile_max_external_count=${GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_COUNT}\n"
    "tileset_profile_max_json_bytes=${GDSPATIAL_TILESET_PROFILE_MAX_JSON_BYTES}\n"
    "tileset_profile_max_uri_bytes=${GDSPATIAL_TILESET_PROFILE_MAX_URI_BYTES}\n"
    "tileset_profile_max_json_depth=${GDSPATIAL_TILESET_PROFILE_MAX_JSON_DEPTH}\n"
    "tileset_profile_max_json_nodes=${GDSPATIAL_TILESET_PROFILE_MAX_JSON_NODES}\n"
    "tileset_profile_max_explicit_tile_count=${GDSPATIAL_TILESET_PROFILE_MAX_EXPLICIT_TILE_COUNT}\n"
    "tileset_profile_admission_id=gdspatial.core.tileset_profile_admission.internal.v1\n"
    "tileset_profile_admission_parser=Cesium3DTilesReader::TilesetReader\n"
    "tileset_profile_admission_performs_resource_access=OFF\n"
    "tileset_profile_admission_test_target=${GDSPATIAL_PROFILE_ADMISSION_TEST_TARGET}\n"
    "selection_trace_id=gdspatial.core.selection_trace.internal.v1\n"
    "selection_trace_authority=Cesium3DTilesSelection::Tileset::updateViewGroupOffline\n"
    "selection_trace_transports=res,https\n"
    "selection_trace_renderer_adapter=test_only_renderer_neutral\n"
    "selection_trace_public_classdb_api=OFF\n"
    "selection_trace_test_target=${GDSPATIAL_SELECTION_TRACE_TEST_TARGET}\n"
    "lifecycle_topology_id=gdspatial.core.lifecycle_topology.internal.v1\n"
    "lifecycle_topology_cycles=100\n"
    "lifecycle_topology_worlds=2\n"
    "lifecycle_topology_tilesets_per_world=2\n"
    "lifecycle_topology_views_per_world=2\n"
    "lifecycle_topology_renderer_adapter=test_only_renderer_neutral\n"
    "lifecycle_topology_public_classdb_api=OFF\n"
    "lifecycle_topology_test_target=${GDSPATIAL_LIFECYCLE_TOPOLOGY_TEST_TARGET}\n"
    "feature_lifecycle_conformance_id=${GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_ID}\n"
    "feature_lifecycle_conformance_tasks=2.2,2.4,2.5\n"
    "feature_lifecycle_conformance_adapter=test_only_renderer_neutral\n"
    "feature_lifecycle_conformance_owner=SpatialTilesetInstance_single_composite\n"
    "feature_lifecycle_conformance_production_registration=OFF\n"
    "feature_lifecycle_conformance_public_classdb_api=OFF\n"
    "feature_lifecycle_conformance_test_target=${GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET}\n"
    "gaussian_attribute_view_contract_id=gdspatial.gaussian.attribute_view.spike.v1\n"
    "gaussian_attribute_view_status=experimental_spike_only\n"
    "gaussian_attribute_view_public_classdb_api=OFF\n"
    "gaussian_attribute_view_edition_linkage=OFF\n"
    "gaussian_attribute_view_test_target=${GDSPATIAL_GAUSSIAN_ATTRIBUTE_VIEW_TEST_TARGET}\n"
    "gaussian_residency_prototype_status=experimental_spike_only\n"
    "gaussian_residency_prototype_public_classdb_api=OFF\n"
    "gaussian_residency_prototype_edition_linkage=OFF\n"
    "gaussian_residency_prototype_gpu_completion=CPU_ORACLE_ONLY\n"
    "gaussian_residency_prototype_test_target=${GDSPATIAL_GAUSSIAN_RESIDENCY_PROTOTYPE_TEST_TARGET}\n"
    "gaussian_transition_budget_status=experimental_spike_only\n"
    "gaussian_transition_budget_public_classdb_api=OFF\n"
    "gaussian_transition_budget_edition_linkage=OFF\n"
    "gaussian_transition_budget_accounting=mutually_exclusive_stage_ledger\n"
    "gaussian_transition_budget_reserve=ceiling_not_physical_bytes\n"
    "gaussian_transition_budget_test_target=${GDSPATIAL_GAUSSIAN_TRANSITION_BUDGET_TEST_TARGET}\n"
    "gaussian_transition_budget_production_status=production_selected_set_task_5_1\n"
    "gaussian_transition_budget_production_public_classdb_api=OFF\n"
    "gaussian_transition_budget_production_entry=GDSpatialGaussianRuntimeInternal\n"
    "gaussian_transition_budget_production_target=${GDSPATIAL_GAUSSIAN_RENDERER_TARGETS_CSV}\n"
    "gaussian_transition_budget_production_test_target=${GDSPATIAL_GAUSSIAN_TRANSITION_ADMISSION_TEST_TARGET}\n"
    "gaussian_transition_budget_selected_set_wiring=WIRED_TASK_5_1\n"
    "gaussian_renderer_budget_contract_id=gdspatial.gaussian.multitile_budget.reference_high.v1\n"
    "gaussian_renderer_budget_status=frozen_technical_policy\n"
    "gaussian_renderer_budget_total_device_bytes=6442450944\n"
    "gaussian_renderer_budget_resident_bytes=3221225472\n"
    "gaussian_renderer_budget_staging_bytes=268435456\n"
    "gaussian_renderer_budget_upload_bytes_per_frame=67108864\n"
    "gaussian_renderer_budget_pairs_per_view=8388608\n"
    "gaussian_renderer_budget_workspace_bytes_per_view=536870912\n"
    "gaussian_renderer_budget_transition_reserve_bytes=1073741824\n"
    "gaussian_renderer_budget_quarantined_bytes=536870912\n"
    "gaussian_renderer_budget_maximum_page_bytes=268435456\n"
    "gaussian_renderer_budget_maximum_active_views=2\n"
    "gaussian_renderer_budget_fragmentation_ratio_scaled=500000\n"
    "gaussian_renderer_budget_auto=OFF\n"
    "gaussian_renderer_budget_unknown_fields=REJECT\n"
    "gaussian_renderer_budget_target=${GDSPATIAL_GAUSSIAN_RENDERER_TARGETS_CSV}\n"
    "gaussian_renderer_budget_test_target=${GDSPATIAL_GAUSSIAN_RENDERER_BUDGET_TEST_TARGET}\n"
    "gaussian_device_arena_id=gdspatial.gaussian.device_arena.internal.v1\n"
    "gaussian_device_arena_status=production_task_2_1\n"
    "gaussian_device_arena_scope=one_per_rendering_device\n"
    "gaussian_device_arena_public_classdb_api=OFF\n"
    "gaussian_device_arena_page_allocation=size_class_rounded_deterministic_best_fit\n"
    "gaussian_device_arena_relocation=OFF\n"
    "gaussian_device_arena_compaction=OFF\n"
    "gaussian_device_arena_offset_reuse=quarantined_until_submission_watermark\n"
    "gaussian_device_arena_test_target=${GDSPATIAL_GAUSSIAN_DEVICE_ARENA_TEST_TARGET}\n"
    "gaussian_page_churn_test_target=${GDSPATIAL_GAUSSIAN_PAGE_CHURN_TEST_TARGET}\n"
    "gaussian_arena_fragmentation_test_target=${GDSPATIAL_GAUSSIAN_ARENA_FRAGMENTATION_TEST_TARGET}\n"
    "gaussian_upload_queue_id=gdspatial.gaussian.upload_queue.internal.v1\n"
    "gaussian_upload_queue_status=production_task_3_1\n"
    "gaussian_upload_queue_ordering=v1_v2_fifo_sliced_per_frame_cap;v3_strict_tier_fair_page_slices\n"
    "gaussian_upload_queue_v3_priority=current_frontier_missing_base,covered_replacement_base,current_frontier_enhancement,approved_ancestor_preload\n"
    "gaussian_upload_queue_v3_tier_fairness=least_recently_served_then_oldest_enqueue\n"
    "gaussian_upload_queue_v3_cross_tier_aging=observed_not_promoted\n"
    "gaussian_upload_queue_counters=staging,queued,submitted,completed,priority_queue_age,priority_starved_frames,priority_updates\n"
    "gaussian_upload_queue_partial_cancel=OFF\n"
    "gaussian_upload_queue_test_target=${GDSPATIAL_GAUSSIAN_UPLOAD_QUEUE_TEST_TARGET}\n"
    "gaussian_readiness_tracker_id=gdspatial.gaussian.readiness_tracker.internal.v1\n"
    "gaussian_readiness_tracker_status=production_task_3_2\n"
    "gaussian_readiness_tracker_message_fields=owner_id,owner_generation,layout_version,submission_id\n"
    "gaussian_readiness_tracker_publication=matching_generation_gpu_completion_only\n"
    "gaussian_readiness_tracker_stale_republish=OFF\n"
    "gaussian_readiness_tracker_test_target=${GDSPATIAL_GAUSSIAN_READINESS_TRACKER_TEST_TARGET}\n"
    "gaussian_quarantine_reuse_test_target=${GDSPATIAL_GAUSSIAN_QUARANTINE_REUSE_TEST_TARGET}\n"
    "gaussian_upload_queue_submitted_cancel=mark_and_reclaim_at_completion\n"
    "gaussian_cancellation_test_target=${GDSPATIAL_GAUSSIAN_CANCELLATION_TEST_TARGET}\n"
    "gaussian_renderer_lifecycle_id=gdspatial.gaussian.renderer_lifecycle.internal.v1\n"
    "gaussian_renderer_lifecycle_status=production_task_3_5\n"
    "gaussian_renderer_lifecycle_shutdown_order=reject_admission,invalidate_owners,drain_resolve,retire_after_completion,destroy\n"
    "gaussian_renderer_lifecycle_test_target=${GDSPATIAL_GAUSSIAN_LIFECYCLE_SHUTDOWN_TEST_TARGET}\n"
    "gaussian_page_descriptor_id=gdspatial.gaussian.page_descriptor.internal.v1\n"
    "gaussian_page_descriptor_status=production_task_2_2\n"
    "gaussian_page_descriptor_schema_version=1\n"
    "gaussian_page_descriptor_accepted_versions=layout_1_shader_1\n"
    "gaussian_page_descriptor_legacy_v1_stride_public_cross_module_abi=OFF\n"
    "gaussian_page_descriptor_unknown_version_rejection=BEFORE_GPU_ALLOCATION\n"
    "gaussian_page_descriptor_v2_policy=NEW_EXPLICIT_LAYOUT_AND_SHADER_VERSION_ONLY\n"
    "gaussian_page_descriptor_test_target=${GDSPATIAL_GAUSSIAN_PAGE_DESCRIPTOR_TEST_TARGET}\n"
    "gaussian_completion_smoke_status=experimental_spike_only\n"
    "gaussian_completion_smoke_public_classdb_api=OFF\n"
    "gaussian_completion_smoke_edition_linkage=OFF\n"
    "gaussian_completion_smoke_primitive=RenderingDevice.buffer_get_data_async/frame_fence\n"
    "gaussian_completion_smoke_blocking_sync=OFF\n"
    "accessor_threat_model_id=${GDSPATIAL_ACCESSOR_THREAT_MODEL_ID}\n"
    "accessor_threat_model_decision=frozen_technical_policy\n"
    "res_accessor_id=gdspatial.core.godot_res_asset_accessor.internal.v1\n"
    "res_accessor_scheme=res\n"
    "res_accessor_read_api=godot::FileAccess virtual filesystem\n"
    "res_accessor_os_path_fallback=OFF\n"
    "res_accessor_max_uri_bytes=${GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES}\n"
    "res_accessor_max_single_content_bytes=${GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES}\n"
    "res_accessor_max_process_inflight_raw_bytes=${GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES}\n"
    "res_accessor_test_target=${GDSPATIAL_PCK_ACCESSOR_TEST_TARGET}\n"
    "https_accessor_id=gdspatial.core.godot_http_asset_accessor.internal.v1\n"
    "https_accessor_backend=libcurl via pinned Cesium Native dependency graph\n"
    "https_accessor_production_scheme=https\n"
    "https_accessor_development_scheme=http_loopback_explicit_opt_in\n"
    "https_accessor_origin_allowlist_required=ON\n"
    "https_accessor_tls_peer_verification_required=ON\n"
    "https_accessor_https_to_http_downgrade=OFF\n"
    "https_accessor_logical_cancel_blocks_publication=ON\n"
    "https_accessor_decode_cancel_owner=feature\n"
    "https_accessor_transport_abort_supported=OFF\n"
    "https_accessor_max_response_header_bytes=${GDSPATIAL_HTTP_MAX_RESPONSE_HEADER_BYTES}\n"
    "https_accessor_connect_timeout_ms=${GDSPATIAL_HTTP_CONNECT_TIMEOUT_MS}\n"
    "https_accessor_idle_timeout_ms=${GDSPATIAL_HTTP_IDLE_TIMEOUT_MS}\n"
    "https_accessor_total_timeout_ms=${GDSPATIAL_HTTP_TOTAL_TIMEOUT_MS}\n"
    "https_accessor_max_retries=${GDSPATIAL_HTTP_MAX_RETRIES}\n"
    "https_accessor_max_redirects=${GDSPATIAL_HTTP_MAX_REDIRECTS}\n"
    "https_accessor_raw_cache_mode=credential_partitioned_bounded_memory\n"
    "https_accessor_raw_cache_max_bytes=${GDSPATIAL_HTTP_RAW_CACHE_MAX_BYTES}\n"
    "https_accessor_raw_cache_max_entries=${GDSPATIAL_HTTP_RAW_CACHE_MAX_ENTRIES}\n"
    "https_accessor_raw_cache_max_freshness_seconds=${GDSPATIAL_HTTP_RAW_CACHE_MAX_FRESHNESS_SECONDS}\n"
    "https_accessor_raw_cache_identity=canonical_final_uri_redacted,method,representation,credential_partition,content_encoding,relevant_vary_values,etag\n"
    "https_accessor_raw_cache_coalescing=ON\n"
    "https_accessor_persistent_cache=OFF\n"
    "https_accessor_test_target=${GDSPATIAL_HTTP_ACCESSOR_TEST_TARGET}\n"
    "cache_identity_contract_id=${GDSPATIAL_CACHE_IDENTITY_CONTRACT_ID}\n"
    "cache_identity_key_encoding=exact_length_prefixed_components\n"
    "cache_identity_max_component_bytes=${GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES}\n"
    "cache_identity_max_key_bytes=${GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES}\n"
    "cache_identity_max_viewport_dimension=${GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION}\n"
    "cache_identity_max_subview_count=${GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT}\n"
    "cache_identity_decoded_lru_owner=cesium_native\n"
    "cache_identity_gpu_allocation_owner=registered_feature_adapter\n"
    "cache_identity_gpu_charge_scope=once_per_rendering_device\n"
    "cache_identity_workspace_owner=explicit_view_context\n"
    "cache_identity_test_target=${GDSPATIAL_CACHE_IDENTITY_TEST_TARGET}\n"
    "budget_contract_id=${GDSPATIAL_BUDGET_CONTRACT_ID}\n"
    "budget_hierarchy=process_request_raw,rendering_device_physical_gpu_staging,world_decoded_transition,view_workspace\n"
    "budget_accounting_states=configured,reserved,committed,pending_retirement,peak\n"
    "budget_cesium_option_fields=maximumCachedBytes,maximumSimultaneousTileLoads\n"
    "budget_cesium_tile_lifecycle_owner=cesium_native\n"
    "budget_core_eviction=OFF\n"
    "budget_gpu_charge_scope=once_per_rendering_device_and_identity\n"
    "budget_stable_denials=THROTTLED,FEATURE_DENIED,BUDGET_EXCEEDED\n"
    "budget_trace_schema=gdspatial-budget-trace-v1\n"
    "budget_coordinator_test_target=${GDSPATIAL_BUDGET_COORDINATOR_TEST_TARGET}\n"
    "budget_cesium_adapter_test_target=${GDSPATIAL_CESIUM_BUDGET_ADAPTER_TEST_TARGET}\n"
    "tileset_instance_id=${GDSPATIAL_TILESET_INSTANCE_ID}\n"
    "tileset_instance_explicit_load_only=ON\n"
    "tileset_instance_root_schemes=res,https\n"
    "tileset_instance_process_services=injected_async_system,asset_accessor,credit_system,credit_bridge\n"
    "tileset_instance_cesium_owner_count=1\n"
    "tileset_instance_composite_owner_count=1\n"
    "tileset_instance_public_classdb_api=OFF\n"
    "tileset_instance_missing_feature=FAIL_CLOSED\n"
    "tileset_instance_test_target=${GDSPATIAL_TILESET_INSTANCE_TEST_TARGET}\n"
    "decompression_guard_id=gdspatial.core.decompression_guard.internal.v1\n"
    "decompression_max_compressed_bytes=${GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES}\n"
    "decompression_max_output_bytes=${GDSPATIAL_MAX_DECOMPRESSED_BYTES_PER_CONTENT}\n"
    "decompression_max_ratio=${GDSPATIAL_MAX_COMPRESSION_RATIO}\n"
    "decompression_guard_test_target=${GDSPATIAL_DECOMPRESSION_GUARD_TEST_TARGET}\n"
    "godot_completion_ingress_id=gdspatial.godot.buffer_completion_ingress.internal.v1\n"
    "godot_completion_ingress_primitive=RenderingDevice.buffer_get_data_async/frame_fence\n"
    "godot_completion_ingress_arbitrary_frame_delay=OFF\n"
    "static_targets=gdspatial_core,${GDSPATIAL_FEATURE_TARGETS_CSV}\n"
    "feature_targets=${GDSPATIAL_FEATURE_TARGETS_CSV}\n"
    "gaussian_bridge_targets=${GDSPATIAL_GAUSSIAN_BRIDGE_TARGETS_CSV}\n"
    "gaussian_renderer_targets=${GDSPATIAL_GAUSSIAN_RENDERER_TARGETS_CSV}\n"
    "gaussian_bridge_id=${GDSPATIAL_GAUSSIAN_BRIDGE_ID}\n"
    "gaussian_addon_root=${GDSPATIAL_GAUSSIAN_ADDON_ROOT}\n"
    "shared_targets=gdspatial_extension_bootstrap\n"
    "godot_cpp_target=${GDSPATIAL_GODOT_CPP_TARGET}\n"
    "cesium_dependency_mode=${GDSPATIAL_CESIUM_DEPENDENCY_MODE}\n"
    "cesium_core_targets=${GDSPATIAL_CESIUM_CORE_TARGETS_CSV}\n"
    "cesium_gaussian_targets=${GDSPATIAL_CESIUM_GAUSSIAN_TARGETS_CSV}\n"
    "cesium_mesh_targets=${GDSPATIAL_CESIUM_MESH_TARGETS_CSV}\n"
    "spz_target=${GDSPATIAL_SPZ_TARGET}\n"
    "spz_provenance=cesium_native_transitive\n"
    "skeleton_test_target=${GDSPATIAL_SKELETON_TEST_TARGET}\n"
)

message(
    STATUS
    "GDSpatial Edition '${GDSPATIAL_EDITION}': Gaussian=${GDSPATIAL_HAS_GAUSSIAN}, Mesh3DTiles=${GDSPATIAL_HAS_MESH_3D_TILES}, ContractOnly=${GDSPATIAL_CONTRACT_ONLY}"
)
