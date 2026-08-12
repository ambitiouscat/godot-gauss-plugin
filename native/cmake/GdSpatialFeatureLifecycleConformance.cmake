include_guard(GLOBAL)

function(
    gdspatial_read_feature_lifecycle_conformance
    policy_path
    out_policy_id
    out_test_target
)
    if(NOT EXISTS "${policy_path}")
        message(FATAL_ERROR "Feature-lifecycle policy is missing: ${policy_path}")
    endif()

    file(READ "${policy_path}" policy_json)
    string(JSON schema GET "${policy_json}" schema_version)
    string(JSON policy_id GET "${policy_json}" policy_id)
    string(JSON status GET "${policy_json}" status)
    string(JSON task_0 GET "${policy_json}" tasks 0)
    string(JSON task_1 GET "${policy_json}" tasks 1)
    string(JSON task_2 GET "${policy_json}" tasks 2)
    string(JSON public_api GET "${policy_json}" public_classdb_api)
    string(JSON production_registration GET "${policy_json}" production_registration)
    string(JSON feature_claim GET "${policy_json}" production_feature_payload_support_claimed)
    string(JSON adapter_id GET "${policy_json}" adapter_interface id)
    string(JSON default_registration GET "${policy_json}" adapter_interface default_registration)
    string(JSON task_22 GET "${policy_json}" acceptance_effect task_2_2_may_close)
    string(JSON task_24 GET "${policy_json}" acceptance_effect task_2_4_may_close)
    string(JSON task_25 GET "${policy_json}" acceptance_effect task_2_5_may_close)
    string(JSON production_deferred GET "${policy_json}" acceptance_effect production_gaussian_mesh_binding_deferred)
    string(JSON downstream_allowed GET "${policy_json}" acceptance_effect downstream_feature_adapters_authorized)
    string(JSON core_exit GET "${policy_json}" acceptance_effect core_exit_criteria_passed)
    string(JSON target GET "${policy_json}" target)

    if(NOT schema STREQUAL "gdspatial-spatial-core-feature-lifecycle-policy-v1" OR
       NOT policy_id STREQUAL "gdspatial.core.feature_lifecycle_conformance.internal.v1")
        message(FATAL_ERROR "Unsupported feature-lifecycle conformance schema.")
    endif()
    if(NOT status STREQUAL "frozen_technical_policy" OR
       NOT task_0 STREQUAL "2.2" OR NOT task_1 STREQUAL "2.4" OR
       NOT task_2 STREQUAL "2.5")
        message(FATAL_ERROR "Feature-lifecycle conformance task boundary changed.")
    endif()
    if(public_api OR production_registration OR feature_claim OR default_registration)
        message(FATAL_ERROR "Renderer-neutral conformance escaped into product registration.")
    endif()
    if(NOT adapter_id STREQUAL "gdspatial.core.feature_prepare_adapter.internal.v1")
        message(FATAL_ERROR "Feature prepare adapter identity changed.")
    endif()
    if(NOT task_22 OR NOT task_24 OR NOT task_25 OR NOT production_deferred OR
       downstream_allowed OR core_exit)
        message(FATAL_ERROR "Feature-lifecycle acceptance boundary changed.")
    endif()
    set("${out_policy_id}" "${policy_id}" PARENT_SCOPE)
    set("${out_test_target}" "${target}" PARENT_SCOPE)
endfunction()
