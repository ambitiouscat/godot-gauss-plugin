include_guard(GLOBAL)

function(
    gdspatial_read_ownership_contract
    manifest_path
    out_contract_id
    out_process_owner_id
    out_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial Core ownership contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" ownership_json)
    string(JSON schema_version GET "${ownership_json}" schema_version)
    string(JSON contract_id GET "${ownership_json}" contract_id)
    string(JSON status GET "${ownership_json}" status)
    string(JSON public_classdb_api GET "${ownership_json}" public_classdb_api)
    string(JSON process_owner_id GET "${ownership_json}" process_owner_id)
    string(JSON process_instances GET "${ownership_json}" cardinality process_per_binary)
    string(JSON device_instances GET "${ownership_json}" cardinality device_domain_per_rendering_device)
    string(JSON world_instances GET "${ownership_json}" cardinality world_runtime_per_world_and_device)
    string(JSON cesium_instances GET "${ownership_json}" cardinality cesium_tileset_per_tileset_instance)
    string(JSON composite_instances GET "${ownership_json}" cardinality composite_prepare_owner_per_tileset_instance)
    string(JSON selection_authority GET "${ownership_json}" selection_authority)
    string(JSON decoded_lru_owner GET "${ownership_json}" decoded_tile_lru_owner)
    string(JSON test_target GET "${ownership_json}" test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-ownership-contract-v1")
        message(FATAL_ERROR "Unsupported Spatial Core ownership schema '${schema_version}'.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract" OR public_classdb_api)
        message(FATAL_ERROR "Spatial ownership must remain an internal technical-preview contract.")
    endif()
    if(NOT process_owner_id EQUAL 1 OR NOT process_instances EQUAL 1 OR
       NOT device_instances EQUAL 1 OR NOT world_instances EQUAL 1 OR
       NOT cesium_instances EQUAL 1 OR NOT composite_instances EQUAL 1)
        message(FATAL_ERROR "Spatial ownership cardinalities must remain exactly one per declared owner key.")
    endif()
    if(NOT selection_authority STREQUAL "cesium_native" OR
       NOT decoded_lru_owner STREQUAL "cesium_native")
        message(FATAL_ERROR "Core must not create a second selection tree or decoded-tile LRU.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_process_owner_id}" "${process_owner_id}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
endfunction()
