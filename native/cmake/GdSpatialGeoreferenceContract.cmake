include_guard(GLOBAL)

function(
    gdspatial_read_georeference_contract
    manifest_path
    out_contract_id
    out_max_binding_path_bytes
    out_max_height_m
    out_max_local_origin_m
    out_test_target
    out_oracle_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial georeference contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" georef_json)
    string(JSON schema_version GET "${georef_json}" schema_version)
    string(JSON contract_id GET "${georef_json}" contract_id)
    string(JSON status GET "${georef_json}" status)
    string(JSON public_classdb_api GET "${georef_json}" public_classdb_api)
    string(JSON mutation_thread GET "${georef_json}" mutation_thread)
    string(JSON path_required GET "${georef_json}" binding georeference_path_required)
    string(JSON parent_inference GET "${georef_json}" binding parent_inference)
    string(JSON max_path GET "${georef_json}" binding max_binding_path_bytes)
    string(JSON geodetic GET "${georef_json}" coordinates geodetic)
    string(JSON ecef GET "${georef_json}" coordinates ecef)
    string(JSON units GET "${georef_json}" coordinates units)
    string(JSON handedness GET "${georef_json}" coordinates handedness)
    string(JSON axes GET "${georef_json}" coordinates godot_axes)
    string(JSON matrix_order GET "${georef_json}" coordinates matrix_order)
    string(JSON max_height GET "${georef_json}" coordinates max_abs_ellipsoidal_height_m)
    string(JSON max_origin GET "${georef_json}" coordinates max_abs_local_origin_m)
    string(JSON composition_order GET "${georef_json}" composition order)
    string(JSON one_tile GET "${georef_json}" composition resolved_content_requires_one_tile_transform)
    string(JSON reject_duplicate GET "${georef_json}" composition duplicate_tile_content_rtc_or_georeference_application_rejected)
    string(JSON complete_world GET "${georef_json}" composition feature_receives_geospatially_complete_world_transform)
    string(JSON anchor_frame GET "${georef_json}" anchors authoritative_frame)
    string(JSON mutates_anchor GET "${georef_json}" anchors origin_rebase_mutates_authoritative_anchor)
    string(JSON rebase_event GET "${georef_json}" anchors origin_rebase_event_required)
    string(JSON visible_motion GET "${georef_json}" anchors visible_local_motion)
    string(JSON reference GET "${georef_json}" oracle independent_reference)
    string(JSON test_target GET "${georef_json}" test_target)
    string(JSON oracle_test_target GET "${georef_json}" cesium_oracle_test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-georeference-contract-v1")
        message(FATAL_ERROR "Unsupported Spatial georeference schema '${schema_version}'.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract" OR public_classdb_api)
        message(FATAL_ERROR "Spatial georeference must remain internal until the public ABI gate closes.")
    endif()
    if(NOT mutation_thread STREQUAL "godot_main_thread" OR
       NOT path_required OR parent_inference)
        message(FATAL_ERROR "Georeference binding must remain explicit and main-thread-only.")
    endif()
    if(NOT geodetic STREQUAL "WGS84_longitude_latitude_ellipsoidal_height" OR
       NOT ecef STREQUAL "WGS84_Earth_centered_Earth_fixed" OR
       NOT units STREQUAL "meters" OR NOT handedness STREQUAL "right" OR
       NOT axes STREQUAL "X=east,Y=up,Z=-north" OR
       NOT matrix_order STREQUAL "column_major")
        message(FATAL_ERROR "DG-3 coordinate convention changed without review.")
    endif()
    if(NOT composition_order STREQUAL "georeference_to_world * ecef_to_rebased_local * resolved_content_to_ecef" OR
       NOT one_tile OR NOT reject_duplicate OR NOT complete_world)
        message(FATAL_ERROR "Single geospatial transform composition changed without review.")
    endif()
    if(NOT anchor_frame STREQUAL "ECEF" OR mutates_anchor OR
       NOT rebase_event OR NOT visible_motion STREQUAL "negative_rebase_delta")
        message(FATAL_ERROR "Origin rebase must preserve authoritative ECEF anchors.")
    endif()
    if(NOT reference STREQUAL "pinned_CesiumGeospatial_WGS84")
        message(FATAL_ERROR "Independent georeference oracle changed without review.")
    endif()
    if(max_path LESS_EQUAL 0 OR max_height LESS_EQUAL 0 OR max_origin LESS_EQUAL 0)
        message(FATAL_ERROR "Georeference bounds must remain positive.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_max_binding_path_bytes}" "${max_path}" PARENT_SCOPE)
    set("${out_max_height_m}" "${max_height}" PARENT_SCOPE)
    set("${out_max_local_origin_m}" "${max_origin}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
    set("${out_oracle_test_target}" "${oracle_test_target}" PARENT_SCOPE)
endfunction()
