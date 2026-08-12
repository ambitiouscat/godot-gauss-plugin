#include <gdspatial/gaussian/gaussian_occlusion_policy.h>

#include <cmath>
#include <limits>

namespace gdspatial::gaussian {
namespace {

[[nodiscard]] bool in_closed_range(
    const std::int64_t value,
    const std::int64_t minimum,
    const std::int64_t maximum) noexcept {
    return value >= minimum && value <= maximum;
}

[[nodiscard]] bool finite_in_closed_range(
    const double value,
    const double minimum,
    const double maximum) noexcept {
    return std::isfinite(value) && value >= minimum && value <= maximum;
}

} // namespace

bool gaussian_occlusion_canonicalize_upward_f32(
    const double value,
    float& canonical) noexcept {
    canonical = 0.0F;
    if (!std::isfinite(value)) {
        return false;
    }
    float result = static_cast<float>(value);
    if (!std::isfinite(result)) {
        return false;
    }
    if (static_cast<double>(result) < value) {
        result = std::nextafter(
            result,
            std::numeric_limits<float>::infinity());
    }
    if (!std::isfinite(result) || static_cast<double>(result) < value) {
        return false;
    }
    canonical = result;
    return true;
}

bool gaussian_occlusion_canonicalize_downward_positive_f32(
    const double value,
    float& canonical) noexcept {
    canonical = 0.0F;
    if (!std::isfinite(value) || value <= 0.0) {
        return false;
    }
    float result = static_cast<float>(value);
    if (!std::isfinite(result)) {
        return false;
    }
    if (static_cast<double>(result) > value) {
        result = std::nextafter(
            result,
            -std::numeric_limits<float>::infinity());
    }
    if (!std::isfinite(result) || result <= 0.0F ||
        static_cast<double>(result) > value) {
        return false;
    }
    canonical = result;
    return true;
}

bool gaussian_occlusion_inflate_positive_f32(
    const float value,
    float& inflated) noexcept {
    inflated = 0.0F;
    if (!std::isfinite(value) || value <= 0.0F) {
        return false;
    }
    const float result = std::nextafter(
        value,
        std::numeric_limits<float>::infinity());
    if (!std::isfinite(result) || result <= value) {
        return false;
    }
    inflated = result;
    return true;
}

GaussianOcclusionPolicyResult resolve_gaussian_occlusion_policy(
    const GaussianOcclusionPolicyInput& input,
    const std::string_view streaming_profile_identity,
    const std::string_view streaming_profile_candidate_sha256,
    GaussianOcclusionPolicyConfig& resolved) noexcept {
    resolved = {};
    if (streaming_profile_identity !=
            gaussian_occlusion_required_v3_identity ||
        streaming_profile_candidate_sha256 !=
            gaussian_occlusion_required_v3_candidate_sha256) {
        return GaussianOcclusionPolicyResult::
            incompatible_streaming_profile;
    }
    if (input.macro_cell_size_pixels !=
        gaussian_occlusion_macro_cell_size) {
        return GaussianOcclusionPolicyResult::invalid_macro_cell_size;
    }
    if (!finite_in_closed_range(input.opaque_threshold, 0.99, 1.0)) {
        return GaussianOcclusionPolicyResult::invalid_opaque_threshold;
    }
    if (!finite_in_closed_range(
            input.depth_bias_view_units,
            0.1,
            100.0)) {
        return GaussianOcclusionPolicyResult::invalid_depth_bias;
    }
    if (!finite_in_closed_range(
            input.depth_epsilon_view_units,
            0.00001,
            0.01)) {
        return GaussianOcclusionPolicyResult::invalid_depth_epsilon;
    }
    if (!in_closed_range(
            input.maximum_result_age_presented_frames,
            0,
            2)) {
        return GaussianOcclusionPolicyResult::invalid_maximum_result_age;
    }
    if (!in_closed_range(
            input.maximum_live_proxies,
            0,
            gaussian_occlusion_maximum_live_proxies)) {
        return GaussianOcclusionPolicyResult::invalid_maximum_live_proxies;
    }
    if (!in_closed_range(
            input.maximum_queries_per_frame,
            0,
            gaussian_occlusion_maximum_queries)) {
        return GaussianOcclusionPolicyResult::invalid_maximum_queries;
    }
    if (!in_closed_range(
            input.maximum_pending_result_batches,
            1,
            gaussian_occlusion_maximum_pending_result_batches)) {
        return GaussianOcclusionPolicyResult::
            invalid_maximum_pending_batches;
    }
    if (!in_closed_range(
            input.maximum_main_thread_results_per_frame,
            0,
            gaussian_occlusion_maximum_main_thread_results)) {
        return GaussianOcclusionPolicyResult::
            invalid_maximum_main_thread_results;
    }
    if (!in_closed_range(
            input.maximum_internal_render_dimension,
            gaussian_occlusion_macro_cell_size,
            gaussian_occlusion_maximum_internal_dimension)) {
        return GaussianOcclusionPolicyResult::
            invalid_maximum_internal_dimension;
    }

    float opaque_threshold = 0.0F;
    float depth_bias = 0.0F;
    float depth_epsilon = 0.0F;
    if (!gaussian_occlusion_canonicalize_upward_f32(
            input.opaque_threshold,
            opaque_threshold) ||
        !gaussian_occlusion_canonicalize_upward_f32(
            input.depth_bias_view_units,
            depth_bias) ||
        !gaussian_occlusion_canonicalize_upward_f32(
            input.depth_epsilon_view_units,
            depth_epsilon)) {
        return GaussianOcclusionPolicyResult::
            float32_canonicalization_failed;
    }

    resolved.enabled = true;
    resolved.macro_cell_size_pixels =
        static_cast<std::uint32_t>(input.macro_cell_size_pixels);
    resolved.opaque_threshold = opaque_threshold;
    resolved.depth_bias_view_units = depth_bias;
    resolved.depth_epsilon_view_units = depth_epsilon;
    resolved.maximum_result_age_presented_frames =
        static_cast<std::uint32_t>(
            input.maximum_result_age_presented_frames);
    resolved.maximum_live_proxies =
        static_cast<std::uint32_t>(input.maximum_live_proxies);
    resolved.maximum_queries_per_frame =
        static_cast<std::uint32_t>(input.maximum_queries_per_frame);
    resolved.maximum_pending_result_batches =
        static_cast<std::uint32_t>(
            input.maximum_pending_result_batches);
    resolved.maximum_main_thread_results_per_frame =
        static_cast<std::uint32_t>(
            input.maximum_main_thread_results_per_frame);
    resolved.maximum_internal_render_dimension =
        static_cast<std::uint32_t>(
            input.maximum_internal_render_dimension);
    resolved.gpu_transient_bytes_max =
        gaussian_occlusion_gpu_transient_bytes_max;
    resolved.callback_staging_bytes_max =
        gaussian_occlusion_callback_staging_bytes_max;
    resolved.combined_transient_bytes_max =
        gaussian_occlusion_combined_transient_bytes_max;
    return GaussianOcclusionPolicyResult::accepted;
}

std::string_view gaussian_occlusion_policy_result_code(
    const GaussianOcclusionPolicyResult result) noexcept {
    switch (result) {
    case GaussianOcclusionPolicyResult::accepted:
        return "OK";
    case GaussianOcclusionPolicyResult::incompatible_streaming_profile:
        return "GAUSSIAN_OCCLUSION_REQUIRES_APPROVED_V3";
    case GaussianOcclusionPolicyResult::invalid_macro_cell_size:
        return "GAUSSIAN_OCCLUSION_INVALID_MACRO_CELL_SIZE";
    case GaussianOcclusionPolicyResult::invalid_opaque_threshold:
        return "GAUSSIAN_OCCLUSION_INVALID_OPAQUE_THRESHOLD";
    case GaussianOcclusionPolicyResult::invalid_depth_bias:
        return "GAUSSIAN_OCCLUSION_INVALID_DEPTH_BIAS";
    case GaussianOcclusionPolicyResult::invalid_depth_epsilon:
        return "GAUSSIAN_OCCLUSION_INVALID_DEPTH_EPSILON";
    case GaussianOcclusionPolicyResult::invalid_maximum_result_age:
        return "GAUSSIAN_OCCLUSION_INVALID_RESULT_AGE";
    case GaussianOcclusionPolicyResult::invalid_maximum_live_proxies:
        return "GAUSSIAN_OCCLUSION_INVALID_PROXY_LIMIT";
    case GaussianOcclusionPolicyResult::invalid_maximum_queries:
        return "GAUSSIAN_OCCLUSION_INVALID_QUERY_LIMIT";
    case GaussianOcclusionPolicyResult::invalid_maximum_pending_batches:
        return "GAUSSIAN_OCCLUSION_INVALID_PENDING_BATCH_LIMIT";
    case GaussianOcclusionPolicyResult::invalid_maximum_main_thread_results:
        return "GAUSSIAN_OCCLUSION_INVALID_INGESTION_LIMIT";
    case GaussianOcclusionPolicyResult::invalid_maximum_internal_dimension:
        return "GAUSSIAN_OCCLUSION_INVALID_INTERNAL_DIMENSION";
    case GaussianOcclusionPolicyResult::float32_canonicalization_failed:
        return "GAUSSIAN_OCCLUSION_FLOAT32_CANONICALIZATION_FAILED";
    }
    return "GAUSSIAN_OCCLUSION_UNKNOWN_POLICY_RESULT";
}

std::string_view gaussian_occlusion_policy_result_message(
    const GaussianOcclusionPolicyResult result) noexcept {
    switch (result) {
    case GaussianOcclusionPolicyResult::accepted:
        return "The Gaussian occlusion policy was accepted.";
    case GaussianOcclusionPolicyResult::incompatible_streaming_profile:
        return "The occlusion profile requires the exact approved responsive v3 streaming identity.";
    case GaussianOcclusionPolicyResult::invalid_macro_cell_size:
        return "The occlusion macro-cell size must be exactly 16 pixels.";
    case GaussianOcclusionPolicyResult::invalid_opaque_threshold:
        return "The occlusion opacity threshold must be finite and within 0.99 through 1.0.";
    case GaussianOcclusionPolicyResult::invalid_depth_bias:
        return "The occlusion depth bias must be finite and within 0.1 through 100.0 view units.";
    case GaussianOcclusionPolicyResult::invalid_depth_epsilon:
        return "The occlusion depth epsilon must be finite and within 0.00001 through 0.01 view units.";
    case GaussianOcclusionPolicyResult::invalid_maximum_result_age:
        return "The occlusion result age must be within zero through two presented frames.";
    case GaussianOcclusionPolicyResult::invalid_maximum_live_proxies:
        return "The live occlusion proxy limit exceeds the approved 4096 ceiling.";
    case GaussianOcclusionPolicyResult::invalid_maximum_queries:
        return "The per-frame occlusion query limit exceeds the approved 256 ceiling.";
    case GaussianOcclusionPolicyResult::invalid_maximum_pending_batches:
        return "The pending occlusion batch limit must be one or two.";
    case GaussianOcclusionPolicyResult::invalid_maximum_main_thread_results:
        return "The main-thread occlusion ingestion limit exceeds the approved 256 ceiling.";
    case GaussianOcclusionPolicyResult::invalid_maximum_internal_dimension:
        return "The occlusion internal render dimension must be within 16 through 4096.";
    case GaussianOcclusionPolicyResult::float32_canonicalization_failed:
        return "The occlusion policy could not be conservatively represented as float32.";
    }
    return "The Gaussian occlusion policy returned an unknown result.";
}

} // namespace gdspatial::gaussian
