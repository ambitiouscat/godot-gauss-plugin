include_guard(GLOBAL)

function(
    gdspatial_read_gaussian_bridge_contract
    manifest_path
    out_bridge_id
    out_addon_root
    out_render_manager
    out_asset_loader
    out_compositor_effect
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Gaussian bridge manifest is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" bridge_manifest_json)
    string(JSON schema_version GET "${bridge_manifest_json}" schema_version)
    string(JSON bridge_id GET "${bridge_manifest_json}" bridge_id)
    string(JSON renderer_owner GET "${bridge_manifest_json}" renderer_owner)
    string(JSON addon_root GET "${bridge_manifest_json}" addon_root)
    string(JSON render_manager GET "${bridge_manifest_json}" runtime_entrypoints render_manager)
    string(JSON asset_loader GET "${bridge_manifest_json}" runtime_entrypoints asset_loader)
    string(JSON compositor_effect GET "${bridge_manifest_json}" runtime_entrypoints compositor_effect)

    if(NOT schema_version STREQUAL "gdspatial-gaussian-gdscript-renderer-bridge-v1")
        message(FATAL_ERROR "Unsupported Gaussian bridge schema '${schema_version}'.")
    endif()
    if(NOT renderer_owner STREQUAL "gdscript_glsl_authoritative")
        message(
            FATAL_ERROR
            "Gaussian bridge must keep addons/gdgs GDScript/GLSL authoritative; found '${renderer_owner}'."
        )
    endif()
    if(NOT addon_root STREQUAL "addons/gdgs")
        message(
            FATAL_ERROR
            "Gaussian bridge addon_root must remain 'addons/gdgs' during the skeleton change; found '${addon_root}'."
        )
    endif()

    get_filename_component(native_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    get_filename_component(repository_root "${native_root}/.." ABSOLUTE)
    string(JSON required_asset_count LENGTH "${bridge_manifest_json}" required_assets)
    if(required_asset_count LESS 1)
        message(FATAL_ERROR "Gaussian bridge manifest must name its authoritative GDScript/GLSL assets.")
    endif()

    math(EXPR required_asset_last "${required_asset_count} - 1")
    foreach(asset_index RANGE 0 ${required_asset_last})
        string(JSON relative_asset GET "${bridge_manifest_json}" required_assets ${asset_index})
        if(IS_ABSOLUTE "${relative_asset}" OR relative_asset MATCHES "(^|[/\\])\\.\\.([/\\]|$)")
            message(FATAL_ERROR "Gaussian bridge asset must be repository-relative: ${relative_asset}")
        endif()
        if(NOT EXISTS "${repository_root}/${relative_asset}")
            message(FATAL_ERROR "Gaussian bridge asset is missing: ${relative_asset}")
        endif()
    endforeach()

    foreach(entrypoint_path IN ITEMS "${render_manager}" "${asset_loader}" "${compositor_effect}")
        if(NOT entrypoint_path MATCHES "^addons/gdgs/")
            message(FATAL_ERROR "Gaussian bridge entrypoint escaped addons/gdgs: ${entrypoint_path}")
        endif()
    endforeach()

    set("${out_bridge_id}" "${bridge_id}" PARENT_SCOPE)
    set("${out_addon_root}" "${addon_root}" PARENT_SCOPE)
    set("${out_render_manager}" "${render_manager}" PARENT_SCOPE)
    set("${out_asset_loader}" "${asset_loader}" PARENT_SCOPE)
    set("${out_compositor_effect}" "${compositor_effect}" PARENT_SCOPE)
endfunction()
