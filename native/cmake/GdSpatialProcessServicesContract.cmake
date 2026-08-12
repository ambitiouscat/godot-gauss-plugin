include_guard(GLOBAL)

function(
    gdspatial_read_process_services_contract
    manifest_path
    expected_process_service_id
    out_contract_id
    out_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial process-services contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" process_json)
    string(JSON schema_version GET "${process_json}" schema_version)
    string(JSON contract_id GET "${process_json}" contract_id)
    string(JSON status GET "${process_json}" status)
    string(JSON public_classdb_api GET "${process_json}" public_classdb_api)
    string(JSON mutation_thread GET "${process_json}" mutation_thread)
    string(JSON service_0 GET "${process_json}" process_services 0)
    string(JSON service_1 GET "${process_json}" process_services 1)
    string(JSON service_2 GET "${process_json}" process_services 2)
    string(JSON service_3 GET "${process_json}" process_services 3)
    string(JSON service_4 GET "${process_json}" process_services 4)
    string(JSON service_5 GET "${process_json}" process_services 5)
    string(JSON process_count GET "${process_json}" cardinality instances_per_edition_process)
    string(JSON device_count GET "${process_json}" cardinality budget_domains_per_rendering_device)
    string(JSON world_count GET "${process_json}" cardinality world_runtimes_per_world_and_device)
    string(JSON source_0 GET "${process_json}" source_routes 0)
    string(JSON source_1 GET "${process_json}" source_routes 1)
    string(JSON destroy_0 GET "${process_json}" destruction_order 0)
    string(JSON destroy_1 GET "${process_json}" destruction_order 1)
    string(JSON destroy_2 GET "${process_json}" destruction_order 2)
    string(JSON destroy_3 GET "${process_json}" destruction_order 3)
    string(JSON owns_selection GET "${process_json}" authority tileset_selection)
    string(JSON owns_allocations GET "${process_json}" authority feature_device_allocations)
    string(JSON owns_scene_tree GET "${process_json}" authority scene_tree)
    string(JSON owns_device_calls GET "${process_json}" authority rendering_device_calls)
    string(JSON test_target GET "${process_json}" test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-process-services-contract-v1")
        message(FATAL_ERROR "Unsupported Spatial process-services schema '${schema_version}'.")
    endif()
    if(NOT contract_id STREQUAL expected_process_service_id)
        message(FATAL_ERROR "Process-services identity diverged from the Core capability manifest.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract" OR public_classdb_api)
        message(FATAL_ERROR "Spatial process services must remain internal until the public ABI gate closes.")
    endif()
    if(NOT mutation_thread STREQUAL "godot_main_thread")
        message(FATAL_ERROR "Process/device/world ownership mutation must remain on the Godot main thread.")
    endif()
    if(NOT service_0 STREQUAL "async_system" OR
       NOT service_1 STREQUAL "credit_system" OR
       NOT service_2 STREQUAL "credit_aggregator" OR
       NOT service_3 STREQUAL "telemetry_aggregator" OR
       NOT service_4 STREQUAL "asset_accessor_policy" OR
       NOT service_5 STREQUAL "ownership_registry")
        message(FATAL_ERROR "Spatial process shared-service ownership changed without review.")
    endif()
    if(NOT process_count EQUAL 1 OR NOT device_count EQUAL 1 OR NOT world_count EQUAL 1)
        message(FATAL_ERROR "Spatial process/device/world cardinality changed without review.")
    endif()
    if(NOT source_0 STREQUAL "res" OR NOT source_1 STREQUAL "https")
        message(FATAL_ERROR "Spatial process source routes changed without review.")
    endif()
    if(NOT destroy_0 STREQUAL "tileset_and_view" OR
       NOT destroy_1 STREQUAL "world_runtime" OR
       NOT destroy_2 STREQUAL "rendering_device_domain" OR
       NOT destroy_3 STREQUAL "process_services")
        message(FATAL_ERROR "Spatial process reverse destruction order changed without review.")
    endif()
    if(owns_selection OR owns_allocations OR owns_scene_tree OR owns_device_calls)
        message(FATAL_ERROR "Spatial process services acquired feature or Godot runtime authority.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
endfunction()
