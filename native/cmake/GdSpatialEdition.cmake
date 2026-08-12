include_guard(GLOBAL)

set(
    _GDSPATIAL_DIRECT_FEATURE_FLAGS
    WITH_GAUSSIAN
    WITH_MESH_3D_TILES
    GDSPATIAL_WITH_GAUSSIAN
    GDSPATIAL_WITH_MESH_3D_TILES
)

function(gdspatial_reject_direct_feature_flags)
    foreach(flag_name IN LISTS _GDSPATIAL_DIRECT_FEATURE_FLAGS)
        get_property(flag_in_cache CACHE "${flag_name}" PROPERTY TYPE SET)
        if(flag_in_cache OR DEFINED ${flag_name})
            message(
                FATAL_ERROR
                "Direct feature flag '${flag_name}' is not supported. Set exactly one GDSPATIAL_EDITION=gaussian|3d_tiles|complete; feature definitions are derived internally."
            )
        endif()
    endforeach()
endfunction()

function(gdspatial_resolve_edition edition out_gaussian out_mesh_3d_tiles)
    set(allowed_editions gaussian 3d_tiles complete)

    if("${edition}" STREQUAL "")
        message(
            FATAL_ERROR
            "GDSPATIAL_EDITION is required. Choose exactly one of: gaussian, 3d_tiles, complete."
        )
    endif()

    list(FIND allowed_editions "${edition}" edition_index)
    if(edition_index EQUAL -1)
        message(
            FATAL_ERROR
            "Unknown GDSPATIAL_EDITION='${edition}'. Allowed values are: gaussian, 3d_tiles, complete."
        )
    endif()

    if("${edition}" STREQUAL "gaussian")
        set(has_gaussian ON)
        set(has_mesh_3d_tiles OFF)
    elseif("${edition}" STREQUAL "3d_tiles")
        set(has_gaussian OFF)
        set(has_mesh_3d_tiles ON)
    else()
        set(has_gaussian ON)
        set(has_mesh_3d_tiles ON)
    endif()

    set("${out_gaussian}" "${has_gaussian}" PARENT_SCOPE)
    set("${out_mesh_3d_tiles}" "${has_mesh_3d_tiles}" PARENT_SCOPE)
endfunction()
