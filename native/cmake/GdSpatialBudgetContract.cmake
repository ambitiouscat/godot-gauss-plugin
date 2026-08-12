include_guard(GLOBAL)

function(
    gdspatial_read_budget_contract
    manifest_path
    out_contract_id
    out_coordinator_test_target
    out_cesium_adapter_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial Core budget contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" budget_json)
    string(JSON schema_version GET "${budget_json}" schema_version)
    string(JSON contract_id GET "${budget_json}" contract_id)
    string(JSON status GET "${budget_json}" status)
    string(JSON public_classdb_api GET "${budget_json}" public_classdb_api)
    string(JSON hierarchy_0 GET "${budget_json}" hierarchy 0)
    string(JSON hierarchy_1 GET "${budget_json}" hierarchy 1)
    string(JSON hierarchy_2 GET "${budget_json}" hierarchy 2)
    string(JSON hierarchy_3 GET "${budget_json}" hierarchy 3)
    string(JSON state_0 GET "${budget_json}" accounting_states 0)
    string(JSON state_1 GET "${budget_json}" accounting_states 1)
    string(JSON state_2 GET "${budget_json}" accounting_states 2)
    string(JSON state_3 GET "${budget_json}" accounting_states 3)
    string(JSON state_4 GET "${budget_json}" accounting_states 4)
    string(JSON cesium_field_0 GET "${budget_json}" cesium_translation supported_fields 0)
    string(JSON cesium_field_1 GET "${budget_json}" cesium_translation supported_fields 1)
    string(JSON cesium_owner GET "${budget_json}" cesium_translation selection_and_tile_cpu_lifecycle_owner)
    string(JSON core_may_evict GET "${budget_json}" cesium_translation core_may_evict_required_tile)
    string(JSON core_may_free GET "${budget_json}" cesium_translation core_may_free_feature_allocation_without_owner_retirement)
    string(JSON gpu_identity_contract GET "${budget_json}" physical_gpu_sharing identity_contract)
    string(JSON gpu_charge_scope GET "${budget_json}" physical_gpu_sharing charge_scope)
    string(JSON worlds_hold_references GET "${budget_json}" physical_gpu_sharing worlds_hold_references_only)
    string(JSON denial_0 GET "${budget_json}" stable_denials 0)
    string(JSON denial_1 GET "${budget_json}" stable_denials 1)
    string(JSON denial_2 GET "${budget_json}" stable_denials 2)
    string(JSON coordinator_test_target GET "${budget_json}" test_targets 0)
    string(JSON adapter_test_target GET "${budget_json}" test_targets 1)
    string(JSON trace_schema GET "${budget_json}" trace_schema)

    if(NOT schema_version STREQUAL "gdspatial-spatial-budget-contract-v1")
        message(FATAL_ERROR "Unsupported Spatial Core budget schema '${schema_version}'.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract" OR public_classdb_api)
        message(FATAL_ERROR "Spatial budgets must remain an internal technical-preview contract.")
    endif()
    if(NOT hierarchy_0 STREQUAL "process_request_raw" OR
       NOT hierarchy_1 STREQUAL "rendering_device_physical_gpu_staging" OR
       NOT hierarchy_2 STREQUAL "world_decoded_transition" OR
       NOT hierarchy_3 STREQUAL "view_workspace")
        message(FATAL_ERROR "Spatial budget ownership hierarchy changed without review.")
    endif()
    if(NOT state_0 STREQUAL "configured" OR NOT state_1 STREQUAL "reserved" OR
       NOT state_2 STREQUAL "committed" OR NOT state_3 STREQUAL "pending_retirement" OR
       NOT state_4 STREQUAL "peak")
        message(FATAL_ERROR "Spatial budget accounting states changed without review.")
    endif()
    if(NOT cesium_field_0 STREQUAL "maximumCachedBytes" OR
       NOT cesium_field_1 STREQUAL "maximumSimultaneousTileLoads" OR
       NOT cesium_owner STREQUAL "cesium_native" OR core_may_evict OR core_may_free)
        message(FATAL_ERROR "Core must translate supported Cesium options without taking tile lifecycle authority.")
    endif()
    if(NOT gpu_identity_contract STREQUAL "gdspatial.spatial_core.cache_identity.internal.v1" OR
       NOT gpu_charge_scope STREQUAL "once_per_rendering_device_and_identity" OR
       NOT worlds_hold_references)
        message(FATAL_ERROR "Shared physical GPU accounting changed without review.")
    endif()
    if(NOT denial_0 STREQUAL "THROTTLED" OR NOT denial_1 STREQUAL "FEATURE_DENIED" OR
       NOT denial_2 STREQUAL "BUDGET_EXCEEDED")
        message(FATAL_ERROR "Stable budget denials changed without review.")
    endif()
    if(NOT trace_schema STREQUAL "gdspatial-budget-trace-v1")
        message(FATAL_ERROR "Spatial budget trace schema changed without review.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_coordinator_test_target}" "${coordinator_test_target}" PARENT_SCOPE)
    set("${out_cesium_adapter_test_target}" "${adapter_test_target}" PARENT_SCOPE)
endfunction()
