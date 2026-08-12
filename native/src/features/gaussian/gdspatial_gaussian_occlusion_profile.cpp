#include <gdspatial/gaussian/gdspatial_gaussian_occlusion_profile.h>

#include <godot_cpp/core/class_db.hpp>

#include <limits>
#include <string_view>

namespace gdspatial::api {
namespace {

[[nodiscard]] godot::String godot_string(const std::string_view value) {
    return godot::String::utf8(value.data(), value.size());
}

[[nodiscard]] godot::Dictionary policy_values_snapshot(
    const gaussian::GaussianOcclusionPolicyInput& input) {
    godot::Dictionary values;
    values["macro_cell_size_pixels"] = input.macro_cell_size_pixels;
    values["opaque_threshold"] = input.opaque_threshold;
    values["depth_bias_view_units"] = input.depth_bias_view_units;
    values["depth_epsilon_view_units"] = input.depth_epsilon_view_units;
    values["maximum_result_age_presented_frames"] =
        input.maximum_result_age_presented_frames;
    values["maximum_live_proxies"] = input.maximum_live_proxies;
    values["maximum_queries_per_frame"] =
        input.maximum_queries_per_frame;
    values["maximum_pending_result_batches"] =
        input.maximum_pending_result_batches;
    values["maximum_main_thread_results_per_frame"] =
        input.maximum_main_thread_results_per_frame;
    values["maximum_internal_render_dimension"] =
        input.maximum_internal_render_dimension;
    return values;
}

[[nodiscard]] godot::Dictionary base_snapshot(
    const gaussian::GaussianOcclusionPolicyInput& input) {
    godot::Dictionary result;
    result["schema"] =
        "gdspatial-gaussian-occlusion-profile-snapshot-v1";
    result["profile_identity"] = godot_string(
        gaussian::gaussian_occlusion_profile_identity);
    result["approved_candidate_sha256"] = godot_string(
        gaussian::gaussian_occlusion_approved_candidate_sha256);
    result["required_streaming_profile_identity"] = godot_string(
        gaussian::gaussian_occlusion_required_v3_identity);
    result["required_streaming_profile_candidate_sha256"] = godot_string(
        gaussian::gaussian_occlusion_required_v3_candidate_sha256);
    result["policy_values"] = policy_values_snapshot(input);
    return result;
}

[[nodiscard]] godot::Dictionary accepted_snapshot(
    const gaussian::GaussianOcclusionPolicyInput& input,
    const gaussian::GaussianOcclusionPolicyConfig& policy) {
    godot::Dictionary result = base_snapshot(input);
    result["resolved"] = true;
    result["profile_validated"] = true;
    result["enabled"] = false;
    result["runtime_attached"] = false;
    result["requested_cesium_enable_occlusion_culling"] = true;
    result["cesium_enable_occlusion_culling"] = false;
    result["cesium_delay_refinement_for_occlusion"] = false;
    result["occlusion_unavailable_allowed"] = false;
    result["maximum_active_authoritative_views"] = 1;
    result["second_active_view_behavior"] =
        "MULTI_VIEW_FAIL_OPEN";
    result["representation_identity"] =
        "gdspatial.gaussian.occlusion_macro_grid.coverage_depth_16.v1";
    result["gpu_abi_identity"] =
        "gdspatial.gaussian.occlusion_async_ssbo.v1";

    godot::Dictionary canonical;
    canonical["opaque_threshold_f32"] = policy.opaque_threshold;
    canonical["depth_bias_view_units_f32"] =
        policy.depth_bias_view_units;
    canonical["depth_epsilon_view_units_f32"] =
        policy.depth_epsilon_view_units;
    result["canonical_wire_values"] = canonical;

    godot::Dictionary limits;
    limits["maximum_live_proxies"] =
        static_cast<std::int64_t>(policy.maximum_live_proxies);
    limits["maximum_queries_per_frame"] =
        static_cast<std::int64_t>(policy.maximum_queries_per_frame);
    limits["maximum_pending_result_batches"] =
        static_cast<std::int64_t>(
            policy.maximum_pending_result_batches);
    limits["maximum_main_thread_results_per_frame"] =
        static_cast<std::int64_t>(
            policy.maximum_main_thread_results_per_frame);
    limits["maximum_internal_render_dimension"] =
        static_cast<std::int64_t>(
            policy.maximum_internal_render_dimension);
    limits["gpu_transient_bytes_max"] =
        static_cast<std::int64_t>(policy.gpu_transient_bytes_max);
    limits["callback_staging_bytes_max"] =
        static_cast<std::int64_t>(policy.callback_staging_bytes_max);
    limits["combined_transient_bytes_max"] =
        static_cast<std::int64_t>(policy.combined_transient_bytes_max);
    result["limits"] = limits;
    return result;
}

[[nodiscard]] godot::Dictionary failure_snapshot(
    const gaussian::GaussianOcclusionPolicyInput& input,
    const gaussian::GaussianOcclusionPolicyResult failure) {
    godot::Dictionary result = base_snapshot(input);
    result["resolved"] = false;
    result["enabled"] = false;
    result["failure_code"] = godot_string(
        gaussian::gaussian_occlusion_policy_result_code(failure));
    result["failure_message"] = godot_string(
        gaussian::gaussian_occlusion_policy_result_message(failure));
    result["cesium_enable_occlusion_culling"] = false;
    result["cesium_delay_refinement_for_occlusion"] = false;
    return result;
}

} // namespace

godot::Error GDSpatialGaussianOcclusionProfile::set_macro_cell_size_pixels(
    const std::int64_t value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.macro_cell_size_pixels = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

std::int64_t
GDSpatialGaussianOcclusionProfile::get_macro_cell_size_pixels()
    const noexcept {
    return input_.macro_cell_size_pixels;
}

godot::Error GDSpatialGaussianOcclusionProfile::set_opaque_threshold(
    const double value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.opaque_threshold = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

double GDSpatialGaussianOcclusionProfile::get_opaque_threshold()
    const noexcept {
    return input_.opaque_threshold;
}

godot::Error GDSpatialGaussianOcclusionProfile::set_depth_bias_view_units(
    const double value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.depth_bias_view_units = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

double GDSpatialGaussianOcclusionProfile::get_depth_bias_view_units()
    const noexcept {
    return input_.depth_bias_view_units;
}

godot::Error GDSpatialGaussianOcclusionProfile::set_depth_epsilon_view_units(
    const double value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.depth_epsilon_view_units = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

double GDSpatialGaussianOcclusionProfile::get_depth_epsilon_view_units()
    const noexcept {
    return input_.depth_epsilon_view_units;
}

godot::Error GDSpatialGaussianOcclusionProfile::
set_maximum_result_age_presented_frames(
    const std::int64_t value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.maximum_result_age_presented_frames = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

std::int64_t GDSpatialGaussianOcclusionProfile::
get_maximum_result_age_presented_frames() const noexcept {
    return input_.maximum_result_age_presented_frames;
}

godot::Error GDSpatialGaussianOcclusionProfile::set_maximum_live_proxies(
    const std::int64_t value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.maximum_live_proxies = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

std::int64_t GDSpatialGaussianOcclusionProfile::get_maximum_live_proxies()
    const noexcept {
    return input_.maximum_live_proxies;
}

godot::Error GDSpatialGaussianOcclusionProfile::set_maximum_queries_per_frame(
    const std::int64_t value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.maximum_queries_per_frame = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

std::int64_t GDSpatialGaussianOcclusionProfile::
get_maximum_queries_per_frame() const noexcept {
    return input_.maximum_queries_per_frame;
}

godot::Error GDSpatialGaussianOcclusionProfile::
set_maximum_pending_result_batches(
    const std::int64_t value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.maximum_pending_result_batches = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

std::int64_t GDSpatialGaussianOcclusionProfile::
get_maximum_pending_result_batches() const noexcept {
    return input_.maximum_pending_result_batches;
}

godot::Error GDSpatialGaussianOcclusionProfile::
set_maximum_main_thread_results_per_frame(
    const std::int64_t value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.maximum_main_thread_results_per_frame = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

std::int64_t GDSpatialGaussianOcclusionProfile::
get_maximum_main_thread_results_per_frame() const noexcept {
    return input_.maximum_main_thread_results_per_frame;
}

godot::Error GDSpatialGaussianOcclusionProfile::
set_maximum_internal_render_dimension(
    const std::int64_t value) noexcept {
    if (active_runtime_users_ != 0) {
        return godot::ERR_BUSY;
    }
    input_.maximum_internal_render_dimension = value;
    invalidate_resolution();
    emit_changed();
    return godot::OK;
}

std::int64_t GDSpatialGaussianOcclusionProfile::
get_maximum_internal_render_dimension() const noexcept {
    return input_.maximum_internal_render_dimension;
}

godot::Dictionary
GDSpatialGaussianOcclusionProfile::get_resolved_snapshot() const {
    godot::Dictionary result;
    if (!resolved_snapshot_.is_empty()) {
        result = resolved_snapshot_.duplicate(true);
    } else {
        result = base_snapshot(input_);
        result["resolved"] = false;
        result["profile_validated"] = false;
        result["enabled"] = false;
        result["failure_code"] = "GAUSSIAN_OCCLUSION_NOT_RESOLVED";
        result["cesium_enable_occlusion_culling"] = false;
        result["cesium_delay_refinement_for_occlusion"] = false;
    }
    result["configuration_frozen"] = active_runtime_users_ != 0;
    result["active_runtime_users"] =
        static_cast<std::int64_t>(active_runtime_users_);
    return result;
}

bool GDSpatialGaussianOcclusionProfile::resolve(
    const std::string_view streaming_profile_identity,
    const std::string_view streaming_profile_candidate_sha256,
    GDSpatialGaussianResolvedOcclusionProfile& resolved,
    godot::StringName& failure_code,
    godot::String& failure_message) {
    invalidate_resolution();
    resolved = {};
    gaussian::GaussianOcclusionPolicyConfig policy;
    const gaussian::GaussianOcclusionPolicyResult result =
        gaussian::resolve_gaussian_occlusion_policy(
            input_,
            streaming_profile_identity,
            streaming_profile_candidate_sha256,
            policy);
    if (result != gaussian::GaussianOcclusionPolicyResult::accepted) {
        const std::string_view code =
            gaussian::gaussian_occlusion_policy_result_code(result);
        const std::string_view message =
            gaussian::gaussian_occlusion_policy_result_message(result);
        failure_code = godot::StringName(godot_string(code));
        failure_message = godot_string(message);
        resolved_snapshot_ = failure_snapshot(input_, result);
        return false;
    }
    failure_code = godot::StringName();
    failure_message = godot::String();
    resolved.policy = policy;
    resolved.snapshot = accepted_snapshot(input_, policy);
    resolved_snapshot_ = resolved.snapshot.duplicate(true);
    return true;
}

bool GDSpatialGaussianOcclusionProfile::begin_runtime_use() noexcept {
    if (active_runtime_users_ ==
        std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    ++active_runtime_users_;
    return true;
}

void GDSpatialGaussianOcclusionProfile::end_runtime_use() noexcept {
    if (active_runtime_users_ != 0) {
        --active_runtime_users_;
    }
}

void GDSpatialGaussianOcclusionProfile::invalidate_resolution() noexcept {
    resolved_snapshot_.clear();
}

void GDSpatialGaussianOcclusionProfile::_bind_methods() {
#define GDSPATIAL_BIND_OCCLUSION_PROPERTY(Name)                            \
    godot::ClassDB::bind_method(                                           \
        godot::D_METHOD("set_" #Name, "value"),                         \
        &GDSpatialGaussianOcclusionProfile::set_##Name);                   \
    godot::ClassDB::bind_method(                                           \
        godot::D_METHOD("get_" #Name),                                  \
        &GDSpatialGaussianOcclusionProfile::get_##Name)

    GDSPATIAL_BIND_OCCLUSION_PROPERTY(macro_cell_size_pixels);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(opaque_threshold);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(depth_bias_view_units);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(depth_epsilon_view_units);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(
        maximum_result_age_presented_frames);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(maximum_live_proxies);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(maximum_queries_per_frame);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(maximum_pending_result_batches);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(
        maximum_main_thread_results_per_frame);
    GDSPATIAL_BIND_OCCLUSION_PROPERTY(
        maximum_internal_render_dimension);
#undef GDSPATIAL_BIND_OCCLUSION_PROPERTY

    godot::ClassDB::bind_method(
        godot::D_METHOD("get_resolved_snapshot"),
        &GDSpatialGaussianOcclusionProfile::get_resolved_snapshot);

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "macro_cell_size_pixels",
            godot::PROPERTY_HINT_ENUM,
            "16"),
        "set_macro_cell_size_pixels",
        "get_macro_cell_size_pixels");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "opaque_threshold",
            godot::PROPERTY_HINT_RANGE,
            "0.99,1.0,0.0001"),
        "set_opaque_threshold",
        "get_opaque_threshold");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "depth_bias_view_units",
            godot::PROPERTY_HINT_RANGE,
            "0.1,100.0,0.01"),
        "set_depth_bias_view_units",
        "get_depth_bias_view_units");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "depth_epsilon_view_units",
            godot::PROPERTY_HINT_RANGE,
            "0.00001,0.01,0.00001"),
        "set_depth_epsilon_view_units",
        "get_depth_epsilon_view_units");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "maximum_result_age_presented_frames",
            godot::PROPERTY_HINT_RANGE,
            "0,2,1"),
        "set_maximum_result_age_presented_frames",
        "get_maximum_result_age_presented_frames");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "maximum_live_proxies",
            godot::PROPERTY_HINT_RANGE,
            "0,4096,1"),
        "set_maximum_live_proxies",
        "get_maximum_live_proxies");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "maximum_queries_per_frame",
            godot::PROPERTY_HINT_RANGE,
            "0,256,1"),
        "set_maximum_queries_per_frame",
        "get_maximum_queries_per_frame");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "maximum_pending_result_batches",
            godot::PROPERTY_HINT_RANGE,
            "1,2,1"),
        "set_maximum_pending_result_batches",
        "get_maximum_pending_result_batches");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "maximum_main_thread_results_per_frame",
            godot::PROPERTY_HINT_RANGE,
            "0,256,1"),
        "set_maximum_main_thread_results_per_frame",
        "get_maximum_main_thread_results_per_frame");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "maximum_internal_render_dimension",
            godot::PROPERTY_HINT_RANGE,
            "16,4096,1"),
        "set_maximum_internal_render_dimension",
        "get_maximum_internal_render_dimension");
}

} // namespace gdspatial::api
