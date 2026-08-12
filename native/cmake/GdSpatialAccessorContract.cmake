include_guard(GLOBAL)

function(
    gdspatial_read_accessor_contract
    policy_path
    out_policy_id
    out_max_uri_bytes
    out_max_response_header_bytes
    out_max_single_content_bytes
    out_max_process_inflight_raw_bytes
    out_connect_timeout_ms
    out_idle_timeout_ms
    out_total_timeout_ms
    out_max_retries
    out_max_redirects
    out_max_decompressed_bytes
    out_max_compression_ratio
)
    if(NOT EXISTS "${policy_path}")
        message(FATAL_ERROR "Spatial Core accessor policy is missing: ${policy_path}")
    endif()

    file(READ "${policy_path}" policy_json)
    string(JSON schema GET "${policy_json}" schema_version)
    string(JSON policy_id GET "${policy_json}" policy_id)
    string(JSON status GET "${policy_json}" status)
    string(JSON pck_allowed GET "${policy_json}" implementation_scope pck_accessor_implementation_allowed)
    string(JSON http_allowed GET "${policy_json}" implementation_scope http_implementation_allowed)
    string(JSON max_uri_bytes GET "${policy_json}" uri_and_pck_policy max_uri_bytes)
    string(JSON os_fallback GET "${policy_json}" uri_and_pck_policy res_to_os_path_fallback_allowed)
    string(JSON max_response_header_bytes GET "${policy_json}" resource_limits max_response_header_bytes)
    string(JSON max_single_content_bytes GET "${policy_json}" resource_limits max_single_content_response_bytes)
    string(JSON max_process_inflight_raw_bytes GET "${policy_json}" resource_limits max_process_inflight_raw_bytes)
    string(JSON max_decompressed_bytes GET "${policy_json}" resource_limits max_decompressed_bytes_per_content)
    string(JSON max_compression_ratio GET "${policy_json}" resource_limits max_compression_ratio)
    string(JSON connect_timeout_ms GET "${policy_json}" timeouts_and_retries connect_timeout_ms)
    string(JSON idle_timeout_ms GET "${policy_json}" timeouts_and_retries idle_timeout_ms)
    string(JSON total_timeout_ms GET "${policy_json}" timeouts_and_retries total_timeout_ms)
    string(JSON max_retries GET "${policy_json}" timeouts_and_retries max_retries)
    string(JSON max_redirects GET "${policy_json}" origin_policy max_redirects)

    if(NOT schema STREQUAL "gdspatial-spatial-core-accessor-policy-v1" OR
       NOT policy_id STREQUAL "spatial-core-accessor-threat-model-v1" OR
       NOT status STREQUAL "frozen_technical_policy" OR
       NOT pck_allowed OR NOT http_allowed OR os_fallback)
        message(FATAL_ERROR "Accessor policy identity or fail-closed implementation scope changed.")
    endif()
    if(NOT max_uri_bytes EQUAL 8192 OR
       NOT max_response_header_bytes EQUAL 65536 OR
       NOT max_single_content_bytes EQUAL 536870912 OR
       NOT max_process_inflight_raw_bytes EQUAL 1073741824 OR os_fallback)
        message(FATAL_ERROR "Accessor PCK policy limits changed.")
    endif()
    if(NOT max_decompressed_bytes EQUAL 2147483648 OR
       NOT max_compression_ratio EQUAL 200)
        message(FATAL_ERROR "Accessor decompression policy limits changed.")
    endif()
    if(NOT connect_timeout_ms EQUAL 10000 OR
       NOT idle_timeout_ms EQUAL 30000 OR
       NOT total_timeout_ms EQUAL 120000 OR
       NOT max_retries EQUAL 2 OR NOT max_redirects EQUAL 5)
        message(FATAL_ERROR "Accessor HTTP timeout, retry, or redirect policy limits changed.")
    endif()

    set("${out_policy_id}" "${policy_id}" PARENT_SCOPE)
    set("${out_max_uri_bytes}" "${max_uri_bytes}" PARENT_SCOPE)
    set("${out_max_response_header_bytes}" "${max_response_header_bytes}" PARENT_SCOPE)
    set("${out_max_single_content_bytes}" "${max_single_content_bytes}" PARENT_SCOPE)
    set("${out_max_process_inflight_raw_bytes}" "${max_process_inflight_raw_bytes}" PARENT_SCOPE)
    set("${out_connect_timeout_ms}" "${connect_timeout_ms}" PARENT_SCOPE)
    set("${out_idle_timeout_ms}" "${idle_timeout_ms}" PARENT_SCOPE)
    set("${out_total_timeout_ms}" "${total_timeout_ms}" PARENT_SCOPE)
    set("${out_max_retries}" "${max_retries}" PARENT_SCOPE)
    set("${out_max_redirects}" "${max_redirects}" PARENT_SCOPE)
    set("${out_max_decompressed_bytes}" "${max_decompressed_bytes}" PARENT_SCOPE)
    set("${out_max_compression_ratio}" "${max_compression_ratio}" PARENT_SCOPE)
endfunction()
