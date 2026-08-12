include_guard(GLOBAL)

function(
    gdspatial_read_rollback_contract
    manifest_path
    out_contract_id
    out_default_revision
    out_max_revision_bytes
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial Core rollback contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" rollback_json)
    string(JSON schema_version GET "${rollback_json}" schema_version)
    string(JSON contract_id GET "${rollback_json}" contract_id)
    string(JSON status GET "${rollback_json}" status)
    string(JSON public_api GET "${rollback_json}" public_classdb_api)
    string(JSON stop_before_replace GET "${rollback_json}" process_policy stop_before_replace)
    string(JSON in_process_replace GET "${rollback_json}" process_policy in_process_native_replace_allowed)
    string(JSON fresh_process GET "${rollback_json}" process_policy fresh_process_required_after_replace)
    string(JSON replacement_unit GET "${rollback_json}" replacement unit)
    string(JSON stale_policy GET "${rollback_json}" replacement stale_file_policy)
    string(JSON retained_previous GET "${rollback_json}" replacement retained_previous_package_outside_project)
    string(JSON rewrite_scenes GET "${rollback_json}" preservation rewrite_scene_files)
    string(JSON rewrite_caches GET "${rollback_json}" preservation delete_or_rewrite_cache_files)
    string(JSON bootstrap_count GET "${rollback_json}" fresh_process_assertions bootstrap_instances)
    string(JSON core_count GET "${rollback_json}" fresh_process_assertions core_instances)
    string(JSON cesium_count GET "${rollback_json}" fresh_process_assertions cesium_process_owners)
    string(JSON descriptor_count GET "${rollback_json}" fresh_process_assertions gdextension_descriptors)
    string(JSON default_revision GET "${rollback_json}" artifact_revision default)
    string(JSON max_revision_bytes GET "${rollback_json}" artifact_revision max_bytes)
    string(JSON allowed_pattern GET "${rollback_json}" artifact_revision allowed_pattern)

    if(NOT schema_version STREQUAL "gdspatial-spatial-core-rollback-contract-v1" OR
       NOT status STREQUAL "technical_preview_internal_contract" OR public_api)
        message(FATAL_ERROR "Spatial Core rollback identity/status changed.")
    endif()
    if(NOT stop_before_replace OR in_process_replace OR NOT fresh_process)
        message(FATAL_ERROR "Spatial Core rollback process boundary changed.")
    endif()
    if(NOT replacement_unit STREQUAL "whole_edition_addon_directory_and_native_artifact" OR
       NOT stale_policy STREQUAL "absent_from_replacement_allowlist" OR
       NOT retained_previous)
        message(FATAL_ERROR "Spatial Core rollback replacement boundary changed.")
    endif()
    if(rewrite_scenes OR rewrite_caches)
        message(FATAL_ERROR "Spatial Core rollback may not mutate scenes or caches.")
    endif()
    if(NOT bootstrap_count EQUAL 1 OR NOT core_count EQUAL 1 OR
       NOT cesium_count EQUAL 1 OR NOT descriptor_count EQUAL 1)
        message(FATAL_ERROR "Spatial Core rollback fresh-process cardinality changed.")
    endif()
    if(NOT default_revision STREQUAL "development" OR
       NOT max_revision_bytes EQUAL 64 OR
       NOT allowed_pattern STREQUAL "^[A-Za-z0-9._-]+$")
        message(FATAL_ERROR "Spatial Core artifact revision contract changed.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_default_revision}" "${default_revision}" PARENT_SCOPE)
    set("${out_max_revision_bytes}" "${max_revision_bytes}" PARENT_SCOPE)
endfunction()
