include_guard(GLOBAL)

function(
    gdspatial_read_readiness_contract
    manifest_path
    out_contract_id
    out_completion_primitive
    out_test_target
    out_work_ledger_id
    out_work_drain_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial readiness contract does not exist: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" manifest_json)
    string(JSON schema_version GET "${manifest_json}" schema_version)
    string(JSON contract_id GET "${manifest_json}" contract_id)
    string(JSON status GET "${manifest_json}" status)
    string(JSON public_classdb_api GET "${manifest_json}" public_classdb_api)
    string(JSON explicit_load_required GET "${manifest_json}" explicit_load_required)
    string(JSON selection_authority GET "${manifest_json}" selection_authority)
    string(JSON completion_primitive GET "${manifest_json}" gpu_completion_primitive)
    string(JSON arbitrary_frame_delay GET "${manifest_json}" arbitrary_frame_delay_is_completion)
    string(JSON test_target GET "${manifest_json}" test_target)
    string(JSON work_ledger_id GET "${manifest_json}" work_ledger id)
    string(JSON work_ledger_owns_threads GET "${manifest_json}" work_ledger owns_threads)
    string(JSON work_ledger_owns_payload_state GET "${manifest_json}" work_ledger owns_payload_state)
    string(JSON work_drain_test_target GET "${manifest_json}" work_drain_test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-readiness-contract-v1")
        message(FATAL_ERROR "Unsupported spatial readiness schema '${schema_version}'")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract")
        message(FATAL_ERROR "Spatial readiness contract escaped its internal preview boundary")
    endif()
    if(public_classdb_api)
        message(FATAL_ERROR "Spatial readiness contract must not freeze public ClassDB API")
    endif()
    if(NOT explicit_load_required)
        message(FATAL_ERROR "Spatial tilesets must require an explicit load request")
    endif()
    if(NOT selection_authority STREQUAL "cesium_native_current_selected_set")
        message(FATAL_ERROR "Cesium Native must remain the selected-set authority")
    endif()
    if(arbitrary_frame_delay)
        message(FATAL_ERROR "An arbitrary frame delay cannot establish render readiness")
    endif()
    if(work_ledger_owns_threads OR work_ledger_owns_payload_state)
        message(FATAL_ERROR "The Core work ledger must not own threads or payload state")
    endif()

    set(${out_contract_id} "${contract_id}" PARENT_SCOPE)
    set(${out_completion_primitive} "${completion_primitive}" PARENT_SCOPE)
    set(${out_test_target} "${test_target}" PARENT_SCOPE)
    set(${out_work_ledger_id} "${work_ledger_id}" PARENT_SCOPE)
    set(${out_work_drain_test_target} "${work_drain_test_target}" PARENT_SCOPE)
endfunction()
