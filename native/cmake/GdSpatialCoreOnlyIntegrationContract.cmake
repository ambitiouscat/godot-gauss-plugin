include_guard(GLOBAL)

function(
    gdspatial_read_core_only_integration_contract
    manifest_path
    out_contract_id
    out_test_target
    out_ctest_name
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Core-only integration contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" integration_json)
    string(JSON schema_version GET "${integration_json}" schema_version)
    string(JSON contract_id GET "${integration_json}" contract_id)
    string(JSON status GET "${integration_json}" status)
    string(JSON public_api GET "${integration_json}" public_classdb_api)
    string(JSON headless GET "${integration_json}" execution headless)
    string(JSON linked_target GET "${integration_json}" execution linked_targets 0)
    string(JSON linked_target_count LENGTH "${integration_json}" execution linked_targets)
    string(JSON feature_target_count LENGTH "${integration_json}" execution compiled_feature_targets)
    string(JSON missing_gaussian GET "${integration_json}" missing_feature content_kinds 0)
    string(JSON missing_mesh GET "${integration_json}" missing_feature content_kinds 1)
    string(JSON missing_result GET "${integration_json}" missing_feature result)
    string(JSON missing_ready GET "${integration_json}" missing_feature render_ready_allowed)
    string(JSON ancestor_retained GET "${integration_json}" missing_feature ancestor_retained)
    string(JSON completion_trigger GET "${integration_json}" fake_adapter_completion upload_completion)
    string(JSON early_ready GET "${integration_json}" fake_adapter_completion decode_or_submission_implies_ready)
    string(JSON stale_result GET "${integration_json}" fake_adapter_completion stale_completion_result)
    string(JSON matching_required GET "${integration_json}" fake_adapter_completion matching_owner_and_generation_required)
    string(JSON frame_required GET "${integration_json}" fake_adapter_completion frame_boundary_required)
    string(JSON replace_retained GET "${integration_json}" fake_adapter_completion replace_retains_ancestor_while_incomplete)
    string(JSON add_retained GET "${integration_json}" fake_adapter_completion add_retains_parent_after_child_ready)
    string(JSON test_target GET "${integration_json}" test_target)
    string(JSON ctest_name GET "${integration_json}" ctest_name)

    if(NOT schema_version STREQUAL "gdspatial-spatial-core-only-integration-contract-v1" OR
       NOT status STREQUAL "technical_preview_internal_contract" OR public_api)
        message(FATAL_ERROR "Core-only integration identity/status changed.")
    endif()
    if(NOT headless OR NOT linked_target_count EQUAL 1 OR
       NOT linked_target STREQUAL "gdspatial_core" OR
       NOT feature_target_count EQUAL 0)
        message(FATAL_ERROR "Core-only integration acquired a runtime or feature dependency.")
    endif()
    if(NOT missing_gaussian STREQUAL "gaussian" OR
       NOT missing_mesh STREQUAL "mesh_3d_tiles" OR
       NOT missing_result STREQUAL "MISSING_FEATURE" OR missing_ready OR
       NOT ancestor_retained)
        message(FATAL_ERROR "Core-only missing-feature behavior changed.")
    endif()
    if(NOT completion_trigger STREQUAL "explicit_test_trigger" OR early_ready OR
       NOT stale_result STREQUAL "STALE_GENERATION" OR
       NOT matching_required OR NOT frame_required OR
       NOT replace_retained OR NOT add_retained)
        message(FATAL_ERROR "Core-only fake-adapter completion behavior changed.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
    set("${out_ctest_name}" "${ctest_name}" PARENT_SCOPE)
endfunction()
