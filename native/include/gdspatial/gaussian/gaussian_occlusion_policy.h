#pragma once

#include <cstdint>
#include <string_view>

namespace gdspatial::gaussian {

inline constexpr std::string_view gaussian_occlusion_profile_identity =
    "gdspatial.gaussian.occlusion_profile.v1";
inline constexpr std::string_view
    gaussian_occlusion_approved_candidate_sha256 =
        "787c3d221bebe04af4cd1ccc8a4f7b76cf2e87c68bcbc9ab7804862761563059";
inline constexpr std::string_view gaussian_occlusion_required_v3_identity =
    "gdspatial.gaussian.streaming_profile.v3";
inline constexpr std::string_view
    gaussian_occlusion_required_v3_candidate_sha256 =
        "e6871ec6f0df986020aa560c1b899c8bdc41dc16edfc65e0438acb63da26326d";

inline constexpr std::uint32_t gaussian_occlusion_macro_cell_size = 16;
inline constexpr std::uint32_t gaussian_occlusion_maximum_live_proxies = 4096;
inline constexpr std::uint32_t gaussian_occlusion_maximum_queries = 256;
inline constexpr std::uint32_t
    gaussian_occlusion_maximum_pending_result_batches = 2;
inline constexpr std::uint32_t
    gaussian_occlusion_maximum_main_thread_results = 256;
inline constexpr std::uint32_t
    gaussian_occlusion_maximum_internal_dimension = 4096;
inline constexpr std::uint64_t
    gaussian_occlusion_gpu_transient_bytes_max = 3231872;
inline constexpr std::uint64_t
    gaussian_occlusion_callback_staging_bytes_max = 41088;
inline constexpr std::uint64_t
    gaussian_occlusion_combined_transient_bytes_max =
        gaussian_occlusion_gpu_transient_bytes_max +
        gaussian_occlusion_callback_staging_bytes_max;
static_assert(gaussian_occlusion_combined_transient_bytes_max == 3272960);

struct GaussianOcclusionPolicyInput final {
    std::int64_t macro_cell_size_pixels = 16;
    double opaque_threshold = 0.99;
    double depth_bias_view_units = 0.1;
    double depth_epsilon_view_units = 0.00001;
    std::int64_t maximum_result_age_presented_frames = 2;
    std::int64_t maximum_live_proxies = 4096;
    std::int64_t maximum_queries_per_frame = 256;
    std::int64_t maximum_pending_result_batches = 2;
    std::int64_t maximum_main_thread_results_per_frame = 256;
    std::int64_t maximum_internal_render_dimension = 4096;
};

struct GaussianOcclusionPolicyConfig final {
    bool enabled = false;
    std::uint32_t macro_cell_size_pixels = 0;
    float opaque_threshold = 0.0F;
    float depth_bias_view_units = 0.0F;
    float depth_epsilon_view_units = 0.0F;
    std::uint32_t maximum_result_age_presented_frames = 0;
    std::uint32_t maximum_live_proxies = 0;
    std::uint32_t maximum_queries_per_frame = 0;
    std::uint32_t maximum_pending_result_batches = 0;
    std::uint32_t maximum_main_thread_results_per_frame = 0;
    std::uint32_t maximum_internal_render_dimension = 0;
    std::uint64_t gpu_transient_bytes_max = 0;
    std::uint64_t callback_staging_bytes_max = 0;
    std::uint64_t combined_transient_bytes_max = 0;
};

enum class GaussianOcclusionPolicyResult : std::uint8_t {
    accepted = 0,
    incompatible_streaming_profile,
    invalid_macro_cell_size,
    invalid_opaque_threshold,
    invalid_depth_bias,
    invalid_depth_epsilon,
    invalid_maximum_result_age,
    invalid_maximum_live_proxies,
    invalid_maximum_queries,
    invalid_maximum_pending_batches,
    invalid_maximum_main_thread_results,
    invalid_maximum_internal_dimension,
    float32_canonicalization_failed,
};

[[nodiscard]] GaussianOcclusionPolicyResult resolve_gaussian_occlusion_policy(
    const GaussianOcclusionPolicyInput& input,
    std::string_view streaming_profile_identity,
    std::string_view streaming_profile_candidate_sha256,
    GaussianOcclusionPolicyConfig& resolved) noexcept;

[[nodiscard]] std::string_view gaussian_occlusion_policy_result_code(
    GaussianOcclusionPolicyResult result) noexcept;

[[nodiscard]] std::string_view gaussian_occlusion_policy_result_message(
    GaussianOcclusionPolicyResult result) noexcept;

[[nodiscard]] bool gaussian_occlusion_canonicalize_upward_f32(
    double value,
    float& canonical) noexcept;

[[nodiscard]] bool gaussian_occlusion_canonicalize_downward_positive_f32(
    double value,
    float& canonical) noexcept;

[[nodiscard]] bool gaussian_occlusion_inflate_positive_f32(
    float value,
    float& inflated) noexcept;

} // namespace gdspatial::gaussian
