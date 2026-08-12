include_guard(GLOBAL)

function(
    gdspatial_read_telemetry_contract
    manifest_path
    out_contract_id
    out_max_recent_errors
    out_max_timing_ns
    out_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial telemetry contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" telemetry_json)
    string(JSON schema_version GET "${telemetry_json}" schema_version)
    string(JSON contract_id GET "${telemetry_json}" contract_id)
    string(JSON status GET "${telemetry_json}" status)
    string(JSON public_api GET "${telemetry_json}" public_classdb_api)
    string(JSON scope GET "${telemetry_json}" scope)
    string(JSON producers GET "${telemetry_json}" producer_threading)
    string(JSON snapshots GET "${telemetry_json}" snapshot_threading)
    string(JSON arbitrary_text GET "${telemetry_json}" payload_policy arbitrary_text_fields_allowed)
    string(JSON uri_fields GET "${telemetry_json}" payload_policy uri_fields_allowed)
    string(JSON header_fields GET "${telemetry_json}" payload_policy header_fields_allowed)
    string(JSON query_fields GET "${telemetry_json}" payload_policy query_fields_allowed)
    string(JSON authorization GET "${telemetry_json}" payload_policy authorization_values_allowed)
    string(JSON configured_secrets GET "${telemetry_json}" payload_policy configured_secret_values_allowed)
    string(JSON timing_unit GET "${telemetry_json}" timing_unit)
    string(JSON ownership_authority GET "${telemetry_json}" composition_authority ownership)
    string(JSON accessor_authority GET "${telemetry_json}" composition_authority request_cache_retry)
    string(JSON budget_authority GET "${telemetry_json}" composition_authority budget)
    string(JSON producer_authority GET "${telemetry_json}" composition_authority tile_state_cancellation_timing_error)
    string(JSON duplicate_accounting GET "${telemetry_json}" composition_authority duplicate_accounting_allowed)
    string(JSON max_errors GET "${telemetry_json}" limits max_recent_error_events)
    string(JSON max_timing GET "${telemetry_json}" limits max_single_timing_nanoseconds)
    string(JSON overflow GET "${telemetry_json}" overflow_policy)
    string(JSON retention GET "${telemetry_json}" error_retention_policy)
    string(JSON test_target GET "${telemetry_json}" test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-telemetry-contract-v1" OR
       NOT status STREQUAL "technical_preview_internal_contract" OR public_api)
        message(FATAL_ERROR "Spatial telemetry contract identity/status changed.")
    endif()
    if(NOT scope STREQUAL "process" OR
       NOT producers STREQUAL "concurrent_numeric_enum_only" OR
       NOT snapshots STREQUAL "concurrent_copy")
        message(FATAL_ERROR "Spatial telemetry scope/thread model changed.")
    endif()
    if(arbitrary_text OR uri_fields OR header_fields OR query_fields OR
       authorization OR configured_secrets)
        message(FATAL_ERROR "Spatial telemetry accepted a secret-bearing payload field.")
    endif()
    if(NOT timing_unit STREQUAL "nanoseconds" OR
       max_errors LESS_EQUAL 0 OR max_timing LESS_EQUAL 0)
        message(FATAL_ERROR "Spatial telemetry bounds/timing unit changed.")
    endif()
    if(NOT ownership_authority STREQUAL "process_ownership_registry" OR
       NOT accessor_authority STREQUAL "process_accessor_snapshots" OR
       NOT budget_authority STREQUAL "device_world_view_budget_coordinators" OR
       NOT producer_authority STREQUAL "registered_core_and_feature_producers" OR
       duplicate_accounting)
        message(FATAL_ERROR "Spatial telemetry composition authority changed.")
    endif()
    if(NOT overflow STREQUAL "reject_without_partial_mutation" OR
       NOT retention STREQUAL "bounded_drop_oldest_with_counter")
        message(FATAL_ERROR "Spatial telemetry failure/retention policy changed.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_max_recent_errors}" "${max_errors}" PARENT_SCOPE)
    set("${out_max_timing_ns}" "${max_timing}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
endfunction()
