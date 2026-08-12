include_guard(GLOBAL)

function(
    gdspatial_read_accessor_router_contract
    manifest_path
    out_contract_id
    out_test_target
)
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Spatial accessor router contract is missing: ${manifest_path}")
    endif()

    file(READ "${manifest_path}" router_json)
    string(JSON schema_version GET "${router_json}" schema_version)
    string(JSON contract_id GET "${router_json}" contract_id)
    string(JSON status GET "${router_json}" status)
    string(JSON public_classdb_api GET "${router_json}" public_classdb_api)
    string(JSON scheme_0 GET "${router_json}" production_schemes 0)
    string(JSON scheme_1 GET "${router_json}" production_schemes 1)
    string(JSON loopback_policy GET "${router_json}" loopback_http_policy)
    string(JSON forwarding GET "${router_json}" request_forwarding)
    string(JSON owns_raw GET "${router_json}" ownership raw_cache)
    string(JSON owns_credentials GET "${router_json}" ownership credentials)
    string(JSON owns_transport GET "${router_json}" ownership transport_security_policy)
    string(JSON owns_process GET "${router_json}" ownership process_services)
    string(JSON rejection_0 GET "${router_json}" stable_rejections 0)
    string(JSON rejection_1 GET "${router_json}" stable_rejections 1)
    string(JSON test_target GET "${router_json}" test_target)

    if(NOT schema_version STREQUAL "gdspatial-spatial-accessor-router-contract-v1")
        message(FATAL_ERROR "Unsupported Spatial accessor router schema '${schema_version}'.")
    endif()
    if(NOT status STREQUAL "technical_preview_internal_contract" OR public_classdb_api)
        message(FATAL_ERROR "Spatial accessor router must remain internal technical preview.")
    endif()
    if(NOT scheme_0 STREQUAL "res" OR NOT scheme_1 STREQUAL "https" OR
       NOT loopback_policy STREQUAL "delegated_to_reviewed_remote_backend")
        message(FATAL_ERROR "Spatial accessor routing policy changed without review.")
    endif()
    if(NOT forwarding STREQUAL "method_url_headers_payload_unchanged")
        message(FATAL_ERROR "Spatial accessor router may not rewrite backend requests.")
    endif()
    if(owns_raw OR owns_credentials OR owns_transport OR owns_process)
        message(FATAL_ERROR "Spatial accessor router acquired backend or process authority.")
    endif()
    if(NOT rejection_0 STREQUAL "GDSPATIAL_ROUTER_SCHEME_NOT_ALLOWED" OR
       NOT rejection_1 STREQUAL "GDSPATIAL_ROUTER_BACKEND_UNAVAILABLE")
        message(FATAL_ERROR "Spatial accessor router rejection categories changed.")
    endif()

    set("${out_contract_id}" "${contract_id}" PARENT_SCOPE)
    set("${out_test_target}" "${test_target}" PARENT_SCOPE)
endfunction()
