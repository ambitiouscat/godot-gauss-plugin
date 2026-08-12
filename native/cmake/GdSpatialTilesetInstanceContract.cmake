include_guard(GLOBAL)

function(
    gdspatial_read_tileset_instance_contract
    manifest_path
    out_contract_id
    out_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial tileset instance contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" instance_json)
    string(JSON schema_version GET "${instance_json}" schema_version)
    string(JSON contract_id GET "${instance_json}" contract_id)
    string(JSON status GET "${instance_json}" status)
    string(JSON public_classdb_api GET "${instance_json}" public_classdb_api)
    string(JSON load_entry GET "${instance_json}" load_entry)
    string(JSON root_scheme_0 GET "${instance_json}" accepted_root_schemes 0)
    string(JSON root_scheme_1 GET "${instance_json}" accepted_root_schemes 1)
    string(JSON service_0 GET "${instance_json}" injected_process_services 0)
    string(JSON service_1 GET "${instance_json}" injected_process_services 1)
    string(JSON service_2 GET "${instance_json}" injected_process_services 2)
    string(JSON service_3 GET "${instance_json}" injected_process_services 3)
    string(JSON tileset_count GET "${instance_json}" cardinality cesium_tileset_per_instance)
    string(JSON composite_count GET "${instance_json}" cardinality composite_prepare_owner_per_instance)
    string(JSON owns_process GET "${instance_json}" authority process_services_owned_by_instance)
    string(JSON owns_refinement GET "${instance_json}" authority refinement_algorithm_owned_by_core)
    string(JSON owns_decoded_lru GET "${instance_json}" authority decoded_tile_lru_owned_by_core)
    string(JSON destruction_order GET "${instance_json}" authority cesium_async_destruction_precedes_owner_release)
    string(JSON missing_feature GET "${instance_json}" feature_policy missing_feature)
    string(JSON raster_policy GET "${instance_json}" feature_policy raster_overlays)
    string(JSON test_target GET "${instance_json}" test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-tileset-instance-contract-v1")
        message(FATAL_ERROR "Unsupported Spatial tileset instance schema '${schema_version}'.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract" OR public_classdb_api)
        message(FATAL_ERROR "Spatial tileset instance must remain internal until the public ABI gate closes.")
    endif()
    if(NOT load_entry STREQUAL "explicit_request_load_only" OR
       NOT root_scheme_0 STREQUAL "res" OR NOT root_scheme_1 STREQUAL "https")
        message(FATAL_ERROR "Spatial tileset root admission changed without review.")
    endif()
    if(NOT service_0 STREQUAL "async_system" OR
       NOT service_1 STREQUAL "asset_accessor" OR
       NOT service_2 STREQUAL "credit_system" OR
       NOT service_3 STREQUAL "credit_bridge")
        message(FATAL_ERROR "Spatial tileset instance must consume injected process services.")
    endif()
    if(NOT tileset_count EQUAL 1 OR NOT composite_count EQUAL 1)
        message(FATAL_ERROR "Spatial tileset instance cardinality must remain exactly one-to-one.")
    endif()
    if(owns_process OR owns_refinement OR owns_decoded_lru OR NOT destruction_order)
        message(FATAL_ERROR "Spatial tileset instance acquired duplicate authority or unsafe destruction order.")
    endif()
    if(NOT missing_feature STREQUAL "fail_closed" OR NOT raster_policy STREQUAL "deferred")
        message(FATAL_ERROR "Spatial tileset feature fallback policy changed without review.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
endfunction()
