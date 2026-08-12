include_guard(GLOBAL)

function(
    gdspatial_read_core_contract
    manifest_path
    out_capability_id
    out_process_service_id
    out_core_target
    out_registration_instances
    out_core_only_test_target
    out_public_abi_frozen
    out_http_implementation_allowed
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial Core capability manifest is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" core_manifest_json)
    string(JSON schema_version GET "${core_manifest_json}" schema_version)
    string(JSON capability_id GET "${core_manifest_json}" capability_id)
    string(JSON status GET "${core_manifest_json}" status)
    string(JSON dg2b_state GET "${core_manifest_json}" entry_state dg2b)
    string(JSON public_abi_frozen GET "${core_manifest_json}" entry_state public_classdb_abi_frozen)
    string(JSON http_allowed GET "${core_manifest_json}" entry_state http_implementation_allowed)
    string(JSON core_target GET "${core_manifest_json}" registration target)
    string(JSON registration_instances GET "${core_manifest_json}" registration instances_per_edition_binary)
    string(JSON process_service_id GET "${core_manifest_json}" registration process_service_id)
    string(JSON core_only_test_target GET "${core_manifest_json}" registration core_only_test_target)
    string(JSON selection_owner GET "${core_manifest_json}" authority tile_selection_and_refinement)

    if(NOT schema_version STREQUAL "gdspatial-spatial-core-capability-v1")
        message(FATAL_ERROR "Unsupported Spatial Core capability schema '${schema_version}'.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract")
        message(FATAL_ERROR "Spatial Core capability must remain an internal technical-preview contract.")
    endif()
    if(NOT dg2b_state STREQUAL "public_source_imported")
        message(FATAL_ERROR "Spatial Core entry requires the public source baseline.")
    endif()
    if(NOT public_abi_frozen)
        message(FATAL_ERROR "The frozen GDSpatial public ClassDB ABI policy is missing.")
    endif()
    if(NOT http_allowed)
        message(FATAL_ERROR "The accessor policy must authorize bounded HTTP implementation.")
    endif()
    if(NOT core_target STREQUAL "gdspatial_core" OR NOT registration_instances EQUAL 1)
        message(FATAL_ERROR "Each Edition binary must compose exactly one gdspatial_core target.")
    endif()
    if(NOT selection_owner STREQUAL "cesium_native")
        message(FATAL_ERROR "Cesium Native must remain the sole tile selection/refinement authority.")
    endif()

    set("${out_capability_id}" "${capability_id}" PARENT_SCOPE)
    set("${out_process_service_id}" "${process_service_id}" PARENT_SCOPE)
    set("${out_core_target}" "${core_target}" PARENT_SCOPE)
    set("${out_registration_instances}" "${registration_instances}" PARENT_SCOPE)
    set("${out_core_only_test_target}" "${core_only_test_target}" PARENT_SCOPE)
    set("${out_public_abi_frozen}" "${public_abi_frozen}" PARENT_SCOPE)
    set("${out_http_implementation_allowed}" "${http_allowed}" PARENT_SCOPE)
endfunction()
