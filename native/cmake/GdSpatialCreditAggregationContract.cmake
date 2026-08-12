include_guard(GLOBAL)

function(
    gdspatial_read_credit_aggregation_contract
    manifest_path
    out_contract_id
    out_max_markup_bytes
    out_max_credits_per_owner
    out_max_registered_owners
    out_max_total_references
    out_max_pending_events
    out_test_target
    out_bridge_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial credit aggregation contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" credit_json)
    string(JSON schema_version GET "${credit_json}" schema_version)
    string(JSON contract_id GET "${credit_json}" contract_id)
    string(JSON status GET "${credit_json}" status)
    string(JSON public_api GET "${credit_json}" public_classdb_api)
    string(JSON scope GET "${credit_json}" scope)
    string(JSON mutation_thread GET "${credit_json}" mutation_thread)
    string(JSON identity GET "${credit_json}" identity field)
    string(JSON merge GET "${credit_json}" identity show_on_screen_merge)
    string(JSON execute_markup GET "${credit_json}" identity markup_execution_allowed)
    string(JSON max_markup GET "${credit_json}" limits max_markup_bytes)
    string(JSON max_per_owner GET "${credit_json}" limits max_credits_per_owner)
    string(JSON max_owners GET "${credit_json}" limits max_registered_owners)
    string(JSON max_references GET "${credit_json}" limits max_total_owner_credit_references)
    string(JSON max_events GET "${credit_json}" limits max_pending_events)
    string(JSON owner_kind GET "${credit_json}" lifecycle owner_kind)
    string(JSON atomic_replace GET "${credit_json}" lifecycle replace_owner_set_atomic)
    string(JSON shared_survives GET "${credit_json}" lifecycle shared_credit_survives_until_final_owner_removal)
    string(JSON shutdown_order GET "${credit_json}" lifecycle shutdown_order)
    string(JSON cesium_instances GET "${credit_json}" cesium_bridge credit_system_instances_per_process)
    string(JSON source_binding GET "${credit_json}" cesium_bridge source_binding)
    string(JSON filtering GET "${credit_json}" cesium_bridge snapshot_filtering)
    string(JSON mutates_upstream GET "${credit_json}" cesium_bridge upstream_reference_mutation)
    string(JSON test_target GET "${credit_json}" test_target)
    string(JSON bridge_test_target GET "${credit_json}" cesium_bridge_test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-credit-aggregation-contract-v1" OR
       NOT status STREQUAL "technical_preview_internal_contract" OR public_api)
        message(FATAL_ERROR "Spatial credit aggregation contract identity/status changed.")
    endif()
    if(NOT scope STREQUAL "process" OR
       NOT mutation_thread STREQUAL "godot_main_thread")
        message(FATAL_ERROR "Credit aggregation must remain process-scoped and main-thread-only.")
    endif()
    if(NOT identity STREQUAL "exact_utf8_attribution_markup" OR
       NOT merge STREQUAL "logical_or" OR execute_markup)
        message(FATAL_ERROR "Credit identity/presentation policy changed without review.")
    endif()
    if(max_markup LESS_EQUAL 0 OR max_per_owner LESS_EQUAL 0 OR
       max_owners LESS_EQUAL 0 OR max_references LESS max_per_owner OR
       max_events LESS_EQUAL 0)
        message(FATAL_ERROR "Credit aggregation limits are invalid.")
    endif()
    if(NOT owner_kind STREQUAL "tileset" OR NOT atomic_replace OR
       NOT shared_survives OR
       NOT shutdown_order STREQUAL "tileset_sources_before_process_aggregator")
        message(FATAL_ERROR "Credit owner/refcount lifecycle changed without review.")
    endif()
    if(NOT cesium_instances EQUAL 1 OR
       NOT source_binding STREQUAL "explicit_tileset_owner_to_CreditSource" OR
       NOT filtering STREQUAL "None" OR mutates_upstream)
        message(FATAL_ERROR "Cesium credit bridge authority changed without review.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_max_markup_bytes}" "${max_markup}" PARENT_SCOPE)
    set("${out_max_credits_per_owner}" "${max_per_owner}" PARENT_SCOPE)
    set("${out_max_registered_owners}" "${max_owners}" PARENT_SCOPE)
    set("${out_max_total_references}" "${max_references}" PARENT_SCOPE)
    set("${out_max_pending_events}" "${max_events}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
    set("${out_bridge_test_target}" "${bridge_test_target}" PARENT_SCOPE)
endfunction()
