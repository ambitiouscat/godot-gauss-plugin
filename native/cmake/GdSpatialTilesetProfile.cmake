include_guard(GLOBAL)

function(
    gdspatial_read_tileset_profile
    manifest_path
    out_profile_id
    out_asset_version
    out_max_external_depth
    out_max_external_count
    out_max_json_bytes
    out_max_uri_bytes
    out_max_json_depth
    out_max_json_nodes
    out_max_explicit_tile_count
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Core tileset profile does not exist: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" profile_json)
    string(JSON schema_version GET "${profile_json}" schema_version)
    string(JSON profile_id GET "${profile_json}" profile_id)
    string(JSON status GET "${profile_json}" status)
    string(JSON asset_version GET "${profile_json}" standard asset_version)
    string(JSON selection_authority GET "${profile_json}" authority selection_refinement_and_tile_cpu_lifecycle)
    string(JSON second_selection_tree GET "${profile_json}" authority second_selection_tree_allowed)
    string(JSON second_decoded_lru GET "${profile_json}" authority second_decoded_tile_lru_allowed)
    string(JSON tree_kind GET "${profile_json}" required_profile tree)
    string(JSON contents_per_tile GET "${profile_json}" required_profile contents_per_tile)
    string(JSON external_cycles_allowed GET "${profile_json}" required_profile external_cycles_allowed)
    string(JSON max_external_depth GET "${profile_json}" hard_limits max_external_tileset_depth)
    string(JSON max_external_count GET "${profile_json}" hard_limits max_external_tileset_count)
    string(JSON max_json_bytes GET "${profile_json}" hard_limits max_tileset_json_bytes)
    string(JSON max_uri_bytes GET "${profile_json}" hard_limits max_uri_bytes)
    string(JSON max_json_depth GET "${profile_json}" hard_limits max_json_depth)
    string(JSON max_json_nodes GET "${profile_json}" hard_limits max_json_nodes)
    string(JSON max_explicit_tile_count GET "${profile_json}" hard_limits max_explicit_tile_count)

    if(NOT schema_version STREQUAL "gdspatial-core-tileset-profile-contract-v1")
        message(FATAL_ERROR "Unsupported Core tileset profile schema '${schema_version}'.")
    endif()
    if(NOT profile_id STREQUAL "core-tileset-profile-v1" OR
       NOT status STREQUAL "frozen_internal_contract")
        message(FATAL_ERROR "Core tileset profile identity/status changed without review.")
    endif()
    if(NOT asset_version STREQUAL "1.1" OR NOT tree_kind STREQUAL "explicit")
        message(FATAL_ERROR "Core v1 must remain an explicit 3D Tiles 1.1 profile.")
    endif()
    if(NOT selection_authority STREQUAL "cesium_native" OR
       second_selection_tree OR second_decoded_lru)
        message(FATAL_ERROR "Core profile must keep Cesium authoritative without duplicate state.")
    endif()
    if(NOT contents_per_tile EQUAL 1 OR external_cycles_allowed)
        message(FATAL_ERROR "Core v1 requires one content per tile and rejects external cycles.")
    endif()
    if(NOT max_external_depth EQUAL 8 OR NOT max_external_count EQUAL 256)
        message(FATAL_ERROR "Core v1 external-tileset limits changed without threat-model review.")
    endif()
    if(NOT max_json_bytes EQUAL 16777216 OR NOT max_uri_bytes EQUAL 8192 OR
       NOT max_json_depth EQUAL 64 OR NOT max_json_nodes EQUAL 1000000 OR
       NOT max_explicit_tile_count EQUAL 1000000)
        message(FATAL_ERROR "Core v1 JSON, URI, or explicit-tree limits changed without review.")
    endif()

    set("${out_profile_id}" "${profile_id}" PARENT_SCOPE)
    set("${out_asset_version}" "${asset_version}" PARENT_SCOPE)
    set("${out_max_external_depth}" "${max_external_depth}" PARENT_SCOPE)
    set("${out_max_external_count}" "${max_external_count}" PARENT_SCOPE)
    set("${out_max_json_bytes}" "${max_json_bytes}" PARENT_SCOPE)
    set("${out_max_uri_bytes}" "${max_uri_bytes}" PARENT_SCOPE)
    set("${out_max_json_depth}" "${max_json_depth}" PARENT_SCOPE)
    set("${out_max_json_nodes}" "${max_json_nodes}" PARENT_SCOPE)
    set("${out_max_explicit_tile_count}" "${max_explicit_tile_count}" PARENT_SCOPE)
endfunction()
