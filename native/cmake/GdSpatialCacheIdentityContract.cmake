include_guard(GLOBAL)

function(
    gdspatial_read_cache_identity_contract
    manifest_path
    out_contract_id
    out_max_component_bytes
    out_max_key_bytes
    out_max_viewport_dimension
    out_max_subview_count
    out_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial Core cache identity contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" identity_json)
    string(JSON schema_version GET "${identity_json}" schema_version)
    string(JSON contract_id GET "${identity_json}" contract_id)
    string(JSON status GET "${identity_json}" status)
    string(JSON public_classdb_api GET "${identity_json}" public_classdb_api)
    string(JSON key_encoding GET "${identity_json}" key_encoding)
    string(JSON max_component_bytes GET "${identity_json}" limits max_component_bytes)
    string(JSON max_key_bytes GET "${identity_json}" limits max_key_bytes)
    string(JSON max_viewport_dimension GET "${identity_json}" limits max_viewport_dimension)
    string(JSON max_subview_count GET "${identity_json}" limits max_subview_count)
    string(JSON decoded_owner GET "${identity_json}" decoded_identity tile_cpu_lifecycle_owner)
    string(JSON second_decoded_lru GET "${identity_json}" decoded_identity core_retained_decoded_tile_lru)
    string(JSON gpu_owner GET "${identity_json}" gpu_accounting_identity allocation_owner)
    string(JSON gpu_charge_scope GET "${identity_json}" gpu_accounting_identity physical_charge_scope)
    string(JSON gpu_world_identity GET "${identity_json}" gpu_accounting_identity world_id_is_identity)
    string(JSON view_owner GET "${identity_json}" view_workspace_identity owner)
    string(JSON cross_view_sharing GET "${identity_json}" view_workspace_identity shareable_across_views)
    string(JSON standalone_unchanged GET "${identity_json}" standalone_gaussian_last_lease_eviction_unchanged)
    string(JSON test_target GET "${identity_json}" test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-cache-identity-contract-v1")
        message(FATAL_ERROR "Unsupported Spatial Core cache identity schema '${schema_version}'.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract" OR public_classdb_api)
        message(FATAL_ERROR "Spatial cache identities must remain an internal technical-preview contract.")
    endif()
    if(NOT key_encoding STREQUAL "exact_length_prefixed_components")
        message(FATAL_ERROR "Spatial cache identities require exact length-prefixed component equality.")
    endif()
    if(NOT decoded_owner STREQUAL "cesium_native" OR second_decoded_lru)
        message(FATAL_ERROR "Core must not create a second decoded-tile LRU.")
    endif()
    if(NOT gpu_owner STREQUAL "registered_feature_adapter" OR
       NOT gpu_charge_scope STREQUAL "once_per_rendering_device" OR gpu_world_identity)
        message(FATAL_ERROR "GPU identity must charge feature-owned allocations once per physical device.")
    endif()
    if(NOT view_owner STREQUAL "explicit_view_context" OR cross_view_sharing)
        message(FATAL_ERROR "Per-view workspace identity must remain explicit and non-shareable across views.")
    endif()
    if(NOT standalone_unchanged)
        message(FATAL_ERROR "The standalone Gaussian last-lease eviction contract changed silently.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_max_component_bytes}" "${max_component_bytes}" PARENT_SCOPE)
    set("${out_max_key_bytes}" "${max_key_bytes}" PARENT_SCOPE)
    set("${out_max_viewport_dimension}" "${max_viewport_dimension}" PARENT_SCOPE)
    set("${out_max_subview_count}" "${max_subview_count}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
endfunction()
