include_guard(GLOBAL)

set(
    _GDSPATIAL_FORBIDDEN_REFERENCE_MARKERS
    "/gaussian-reference/"
    "/digitalearth-dev/"
    "/3d-tiles-for-godot/"
)

function(gdspatial_assert_no_reference_marker value label)
    if("${value}" STREQUAL "" OR "${value}" MATCHES "-NOTFOUND$")
        return()
    endif()

    file(TO_CMAKE_PATH "${value}" normalized_value)
    string(TOLOWER "${normalized_value}" normalized_value_lower)
    set(value_with_guards "/${normalized_value_lower}/")

    foreach(forbidden_marker IN LISTS _GDSPATIAL_FORBIDDEN_REFERENCE_MARKERS)
        string(FIND "${value_with_guards}" "${forbidden_marker}" marker_index)
        if(NOT marker_index EQUAL -1)
            message(
                FATAL_ERROR
                "${label} contains a forbidden reference-checkout path: ${value}"
            )
        endif()
    endforeach()
endfunction()

function(gdspatial_assert_search_paths_clean)
    foreach(
        search_variable
        IN ITEMS
            CMAKE_PREFIX_PATH
            CMAKE_INCLUDE_PATH
            CMAKE_LIBRARY_PATH
            CMAKE_PROGRAM_PATH
            CMAKE_FIND_ROOT_PATH
            CMAKE_BUILD_RPATH
            CMAKE_INSTALL_RPATH
            CMAKE_RUNTIME_OUTPUT_DIRECTORY
            CMAKE_LIBRARY_OUTPUT_DIRECTORY
    )
        if(DEFINED ${search_variable})
            foreach(search_value IN LISTS ${search_variable})
                gdspatial_assert_no_reference_marker(
                    "${search_value}"
                    "${search_variable}"
                )
            endforeach()
        endif()
    endforeach()
endfunction()

function(gdspatial_audit_target_paths target_name)
    if(NOT TARGET "${target_name}")
        message(FATAL_ERROR "Cannot audit missing dependency target '${target_name}'.")
    endif()

    set(
        path_properties
        INTERFACE_INCLUDE_DIRECTORIES
        INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
        INTERFACE_LINK_DIRECTORIES
        INTERFACE_LINK_LIBRARIES
        IMPORTED_LOCATION
        IMPORTED_IMPLIB
    )

    get_target_property(imported_configurations "${target_name}" IMPORTED_CONFIGURATIONS)
    if(imported_configurations AND NOT imported_configurations MATCHES "-NOTFOUND$")
        foreach(imported_configuration IN LISTS imported_configurations)
            string(TOUPPER "${imported_configuration}" imported_configuration_upper)
            list(
                APPEND
                path_properties
                "IMPORTED_LOCATION_${imported_configuration_upper}"
                "IMPORTED_IMPLIB_${imported_configuration_upper}"
            )
        endforeach()
    endif()

    foreach(path_property IN LISTS path_properties)
        get_target_property(property_values "${target_name}" "${path_property}")
        if(property_values AND NOT property_values MATCHES "-NOTFOUND$")
            foreach(property_value IN LISTS property_values)
                gdspatial_assert_no_reference_marker(
                    "${property_value}"
                    "Target '${target_name}' property ${path_property}"
                )
            endforeach()
        endif()
    endforeach()
endfunction()

function(gdspatial_collect_target_closure out_targets)
    set(queue ${ARGN})
    set(visited "")

    get_property(build_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    get_property(imported_targets DIRECTORY PROPERTY IMPORTED_TARGETS)
    set(candidate_targets ${build_targets} ${imported_targets})
    list(REMOVE_DUPLICATES candidate_targets)

    while(queue)
        list(POP_FRONT queue current_target)
        if(NOT TARGET "${current_target}")
            continue()
        endif()
        if("${current_target}" IN_LIST visited)
            continue()
        endif()

        list(APPEND visited "${current_target}")
        gdspatial_audit_target_paths("${current_target}")

        get_target_property(link_items "${current_target}" INTERFACE_LINK_LIBRARIES)
        if(NOT link_items OR link_items MATCHES "-NOTFOUND$")
            continue()
        endif()

        foreach(link_item IN LISTS link_items)
            if(TARGET "${link_item}" AND NOT "${link_item}" IN_LIST visited)
                list(APPEND queue "${link_item}")
            elseif("${link_item}" MATCHES "^\\$<LINK_ONLY:([^>]+)>$")
                set(link_only_target "${CMAKE_MATCH_1}")
                if(TARGET "${link_only_target}" AND NOT "${link_only_target}" IN_LIST visited)
                    list(APPEND queue "${link_only_target}")
                endif()
            endif()
        endforeach()

        string(JOIN ";" joined_link_items ${link_items})
        foreach(candidate_target IN LISTS candidate_targets)
            string(FIND "${joined_link_items}" "${candidate_target}" candidate_index)
            if(NOT candidate_index EQUAL -1 AND NOT "${candidate_target}" IN_LIST visited)
                list(APPEND queue "${candidate_target}")
            endif()
        endforeach()
    endwhile()

    set("${out_targets}" "${visited}" PARENT_SCOPE)
endfunction()

function(gdspatial_validate_cesium_dependency_boundary out_spz_target)
    set(cesium_targets ${ARGN})
    set(expected_spz_target "spz::spz")

    gdspatial_assert_search_paths_clean()

    if(NOT TARGET "${expected_spz_target}")
        message(
            FATAL_ERROR
            "The approved Cesium dependency closure must export exactly '${expected_spz_target}'."
        )
    endif()

    gdspatial_collect_target_closure(audited_closure ${cesium_targets})
    if(NOT "${expected_spz_target}" IN_LIST audited_closure)
        message(
            FATAL_ERROR
            "CesiumGltfReader does not expose the approved transitive '${expected_spz_target}' target."
        )
    endif()

    foreach(closure_target IN LISTS audited_closure)
        string(TOLOWER "${closure_target}" closure_target_lower)
        if(closure_target_lower MATCHES "(^|::)spz($|::)" AND
           NOT closure_target STREQUAL "${expected_spz_target}")
            message(
                FATAL_ERROR
                "Unexpected SPZ target '${closure_target}' entered the Cesium link closure; only '${expected_spz_target}' is approved."
            )
        endif()
    endforeach()

    set("${out_spz_target}" "${expected_spz_target}" PARENT_SCOPE)
endfunction()
