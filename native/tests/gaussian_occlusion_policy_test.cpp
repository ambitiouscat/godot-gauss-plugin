#include <gdspatial/gaussian/gaussian_occlusion_policy.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace {

using gdspatial::gaussian::GaussianOcclusionPolicyConfig;
using gdspatial::gaussian::GaussianOcclusionPolicyInput;
using gdspatial::gaussian::GaussianOcclusionPolicyResult;
using gdspatial::gaussian::gaussian_occlusion_approved_candidate_sha256;
using gdspatial::gaussian::gaussian_occlusion_callback_staging_bytes_max;
using gdspatial::gaussian::gaussian_occlusion_canonicalize_downward_positive_f32;
using gdspatial::gaussian::gaussian_occlusion_canonicalize_upward_f32;
using gdspatial::gaussian::gaussian_occlusion_combined_transient_bytes_max;
using gdspatial::gaussian::gaussian_occlusion_gpu_transient_bytes_max;
using gdspatial::gaussian::gaussian_occlusion_inflate_positive_f32;
using gdspatial::gaussian::gaussian_occlusion_macro_cell_size;
using gdspatial::gaussian::gaussian_occlusion_maximum_internal_dimension;
using gdspatial::gaussian::gaussian_occlusion_maximum_live_proxies;
using gdspatial::gaussian::gaussian_occlusion_maximum_main_thread_results;
using gdspatial::gaussian::gaussian_occlusion_maximum_pending_result_batches;
using gdspatial::gaussian::gaussian_occlusion_maximum_queries;
using gdspatial::gaussian::gaussian_occlusion_policy_result_code;
using gdspatial::gaussian::gaussian_occlusion_required_v3_candidate_sha256;
using gdspatial::gaussian::gaussian_occlusion_required_v3_identity;
using gdspatial::gaussian::resolve_gaussian_occlusion_policy;

constexpr std::string_view approved_v4_identity =
    "gdspatial.gaussian.streaming_profile.v4";
constexpr std::string_view approved_v4_candidate_sha256 =
    "18efe479fad2c2586de43bd74396a7d6e7cd9a37dbf66526e13832e8b29f8197";

class CheckContext final {
public:
    void expect(const bool condition, const std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-gaussian-occlusion-policy] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-occlusion-policy] PASS ("
                  << checks_
                  << " checks; approved v3 admission, checked policy bounds, "
                     "conservative float32 canonicalization)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

[[nodiscard]] GaussianOcclusionPolicyInput defaults() {
    return GaussianOcclusionPolicyInput{};
}

void expect_rejected(
    CheckContext& check,
    const GaussianOcclusionPolicyInput& input,
    const GaussianOcclusionPolicyResult expected,
    const std::string_view label) {
    GaussianOcclusionPolicyConfig resolved;
    resolved.enabled = true;
    resolved.maximum_live_proxies = 123;
    const GaussianOcclusionPolicyResult result =
        resolve_gaussian_occlusion_policy(
            input,
            gaussian_occlusion_required_v3_identity,
            gaussian_occlusion_required_v3_candidate_sha256,
            resolved);
    check.expect(result == expected, label);
    check.expect(!resolved.enabled, "rejected policy never leaves enabled config");
}

void expect_accepted(
    CheckContext& check,
    const GaussianOcclusionPolicyInput& input,
    const std::string_view label) {
    GaussianOcclusionPolicyConfig resolved;
    const GaussianOcclusionPolicyResult result =
        resolve_gaussian_occlusion_policy(
            input,
            gaussian_occlusion_required_v3_identity,
            gaussian_occlusion_required_v3_candidate_sha256,
            resolved);
    check.expect(result == GaussianOcclusionPolicyResult::accepted, label);
    check.expect(resolved.enabled, "accepted policy enables its resolved config");
}

template <typename Mutator>
void expect_rejected_mutation(
    CheckContext& check,
    const GaussianOcclusionPolicyResult expected,
    const std::string_view label,
    Mutator&& mutate) {
    GaussianOcclusionPolicyInput input = defaults();
    mutate(input);
    expect_rejected(check, input, expected, label);
}

template <typename Mutator>
void expect_accepted_mutation(
    CheckContext& check,
    const std::string_view label,
    Mutator&& mutate) {
    GaussianOcclusionPolicyInput input = defaults();
    mutate(input);
    expect_accepted(check, input, label);
}

} // namespace

int main() {
    CheckContext check;

    check.expect(
        gaussian_occlusion_required_v3_identity ==
            "gdspatial.gaussian.streaming_profile.v3",
        "approved v3 identity is frozen");
    check.expect(
        gaussian_occlusion_required_v3_candidate_sha256 ==
            "e6871ec6f0df986020aa560c1b899c8bdc41dc16edfc65e0438acb63da26326d",
        "approved v3 candidate hash is frozen");
    check.expect(
        gaussian_occlusion_approved_candidate_sha256 ==
            "787c3d221bebe04af4cd1ccc8a4f7b76cf2e87c68bcbc9ab7804862761563059",
        "approved occlusion candidate hash is frozen");

    const GaussianOcclusionPolicyInput baseline = defaults();
    GaussianOcclusionPolicyConfig resolved;
    check.expect(
        resolve_gaussian_occlusion_policy(
            baseline,
            gaussian_occlusion_required_v3_identity,
            gaussian_occlusion_required_v3_candidate_sha256,
            resolved) == GaussianOcclusionPolicyResult::accepted,
        "exact approved v3 identity and candidate hash are accepted");
    check.expect(
        std::string_view(gaussian_occlusion_policy_result_code(
            GaussianOcclusionPolicyResult::accepted)) == "OK",
        "accepted policy reports stable result code");
    check.expect(
        resolve_gaussian_occlusion_policy(
            baseline,
            "gdspatial.gaussian.streaming_profile.v2",
            gaussian_occlusion_required_v3_candidate_sha256,
            resolved) == GaussianOcclusionPolicyResult::incompatible_streaming_profile,
        "wrong streaming identity is rejected");
    check.expect(
        resolve_gaussian_occlusion_policy(
            baseline,
            gaussian_occlusion_required_v3_identity,
            "0000000000000000000000000000000000000000000000000000000000000000",
            resolved) == GaussianOcclusionPolicyResult::incompatible_streaming_profile,
        "wrong v3 candidate hash is rejected");
    resolved.enabled = true;
    const GaussianOcclusionPolicyResult v4_result =
        resolve_gaussian_occlusion_policy(
            baseline,
            approved_v4_identity,
            approved_v4_candidate_sha256,
            resolved);
    check.expect(
        v4_result == GaussianOcclusionPolicyResult::incompatible_streaming_profile,
        "approved v4 identity and candidate hash remain incompatible with legacy occlusion");
    check.expect(
        std::string_view(gaussian_occlusion_policy_result_code(v4_result)) ==
            "GAUSSIAN_OCCLUSION_REQUIRES_APPROVED_V3",
        "v4 plus legacy occlusion reports the stable pre-IO rejection code");
    check.expect(
        !resolved.enabled,
        "v4 plus legacy occlusion never leaves an enabled resolved policy");

    expect_accepted_mutation(
        check,
        "default approved policy is accepted",
        [](GaussianOcclusionPolicyInput&) {});

    // Every public field is checked at its approved boundary and just outside
    // that boundary.  These are policy-level tests, before any pool/GPU work.
    expect_accepted_mutation(
        check,
        "macro-cell lower boundary is accepted",
        [](auto& input) { input.macro_cell_size_pixels = 16; });
    expect_accepted_mutation(
        check,
        "opaque threshold lower boundary is accepted",
        [](auto& input) { input.opaque_threshold = 0.99; });
    expect_accepted_mutation(
        check,
        "opaque threshold upper boundary is accepted",
        [](auto& input) { input.opaque_threshold = 1.0; });
    expect_accepted_mutation(
        check,
        "depth bias lower boundary is accepted",
        [](auto& input) { input.depth_bias_view_units = 0.1; });
    expect_accepted_mutation(
        check,
        "depth bias upper boundary is accepted",
        [](auto& input) { input.depth_bias_view_units = 100.0; });
    expect_accepted_mutation(
        check,
        "depth epsilon lower boundary is accepted",
        [](auto& input) { input.depth_epsilon_view_units = 0.00001; });
    expect_accepted_mutation(
        check,
        "depth epsilon upper boundary is accepted",
        [](auto& input) { input.depth_epsilon_view_units = 0.01; });
    expect_accepted_mutation(
        check,
        "result age lower boundary is accepted",
        [](auto& input) { input.maximum_result_age_presented_frames = 0; });
    expect_accepted_mutation(
        check,
        "result age upper boundary is accepted",
        [](auto& input) { input.maximum_result_age_presented_frames = 2; });
    expect_accepted_mutation(
        check,
        "live-proxy lower boundary is accepted",
        [](auto& input) { input.maximum_live_proxies = 0; });
    expect_accepted_mutation(
        check,
        "live-proxy upper boundary is accepted",
        [](auto& input) { input.maximum_live_proxies = 4096; });
    expect_accepted_mutation(
        check,
        "query lower boundary is accepted",
        [](auto& input) { input.maximum_queries_per_frame = 0; });
    expect_accepted_mutation(
        check,
        "query upper boundary is accepted",
        [](auto& input) { input.maximum_queries_per_frame = 256; });
    expect_accepted_mutation(
        check,
        "pending-batch lower boundary is accepted",
        [](auto& input) { input.maximum_pending_result_batches = 1; });
    expect_accepted_mutation(
        check,
        "pending-batch upper boundary is accepted",
        [](auto& input) { input.maximum_pending_result_batches = 2; });
    expect_accepted_mutation(
        check,
        "main-thread result lower boundary is accepted",
        [](auto& input) { input.maximum_main_thread_results_per_frame = 0; });
    expect_accepted_mutation(
        check,
        "main-thread result upper boundary is accepted",
        [](auto& input) { input.maximum_main_thread_results_per_frame = 256; });
    expect_accepted_mutation(
        check,
        "internal dimension lower boundary is accepted",
        [](auto& input) { input.maximum_internal_render_dimension = 16; });
    expect_accepted_mutation(
        check,
        "internal dimension upper boundary is accepted",
        [](auto& input) { input.maximum_internal_render_dimension = 4096; });

    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_macro_cell_size,
        "macro-cell below supported value is rejected",
        [](auto& input) { input.macro_cell_size_pixels = 15; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_macro_cell_size,
        "macro-cell above supported value is rejected",
        [](auto& input) { input.macro_cell_size_pixels = 17; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_opaque_threshold,
        "opaque threshold below range is rejected",
        [](auto& input) { input.opaque_threshold = 0.989999; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_opaque_threshold,
        "opaque threshold above range is rejected",
        [](auto& input) { input.opaque_threshold = 1.000001; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_depth_bias,
        "depth bias below range is rejected",
        [](auto& input) { input.depth_bias_view_units = 0.099999; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_depth_bias,
        "depth bias above range is rejected",
        [](auto& input) { input.depth_bias_view_units = 100.000001; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_depth_epsilon,
        "depth epsilon below range is rejected",
        [](auto& input) { input.depth_epsilon_view_units = 0.000009; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_depth_epsilon,
        "depth epsilon above range is rejected",
        [](auto& input) { input.depth_epsilon_view_units = 0.010001; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_result_age,
        "result age below range is rejected",
        [](auto& input) { input.maximum_result_age_presented_frames = -1; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_result_age,
        "result age above range is rejected",
        [](auto& input) { input.maximum_result_age_presented_frames = 3; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_live_proxies,
        "live-proxy limit below range is rejected",
        [](auto& input) { input.maximum_live_proxies = -1; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_live_proxies,
        "live-proxy limit above range is rejected",
        [](auto& input) { input.maximum_live_proxies = 4097; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_queries,
        "query limit below range is rejected",
        [](auto& input) { input.maximum_queries_per_frame = -1; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_queries,
        "query limit above range is rejected",
        [](auto& input) { input.maximum_queries_per_frame = 257; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_pending_batches,
        "pending-batch limit below range is rejected",
        [](auto& input) { input.maximum_pending_result_batches = 0; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_pending_batches,
        "pending-batch limit above range is rejected",
        [](auto& input) { input.maximum_pending_result_batches = 3; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_main_thread_results,
        "main-thread result limit below range is rejected",
        [](auto& input) { input.maximum_main_thread_results_per_frame = -1; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_main_thread_results,
        "main-thread result limit above range is rejected",
        [](auto& input) { input.maximum_main_thread_results_per_frame = 257; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_internal_dimension,
        "internal dimension below range is rejected",
        [](auto& input) { input.maximum_internal_render_dimension = 15; });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_internal_dimension,
        "internal dimension above range is rejected",
        [](auto& input) { input.maximum_internal_render_dimension = 4097; });

    // Checked conversion rejects integer extremes instead of wrapping them.
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_macro_cell_size,
        "signed integer minimum cannot wrap into macro-cell size",
        [](auto& input) {
            input.macro_cell_size_pixels =
                std::numeric_limits<std::int64_t>::min();
        });
    expect_rejected_mutation(
        check,
        GaussianOcclusionPolicyResult::invalid_maximum_live_proxies,
        "signed integer maximum cannot wrap into proxy limit",
        [](auto& input) {
            input.maximum_live_proxies =
                std::numeric_limits<std::int64_t>::max();
        });

    for (const auto value : {
             std::numeric_limits<double>::quiet_NaN(),
             std::numeric_limits<double>::infinity(),
             -std::numeric_limits<double>::infinity()}) {
        expect_rejected_mutation(
            check,
            GaussianOcclusionPolicyResult::invalid_opaque_threshold,
            "opaque threshold rejects NaN and infinities",
            [value](auto& input) { input.opaque_threshold = value; });
        expect_rejected_mutation(
            check,
            GaussianOcclusionPolicyResult::invalid_depth_bias,
            "depth bias rejects NaN and infinities",
            [value](auto& input) { input.depth_bias_view_units = value; });
        expect_rejected_mutation(
            check,
            GaussianOcclusionPolicyResult::invalid_depth_epsilon,
            "depth epsilon rejects NaN and infinities",
            [value](auto& input) { input.depth_epsilon_view_units = value; });
    }

    // Public float64 policy values round upward to the smallest finite f32
    // that is not less than the input.
    float canonical = 0.0F;
    const float upward_base = 0.1F;
    const double upward_just_above = std::nextafter(
        static_cast<double>(upward_base),
        std::numeric_limits<double>::infinity());
    check.expect(
        gaussian_occlusion_canonicalize_upward_f32(
            upward_just_above,
            canonical) &&
            canonical == std::nextafter(
                upward_base,
                std::numeric_limits<float>::infinity()),
        "float64 policy canonicalization rounds upward by one ULP");
    check.expect(
        gaussian_occlusion_canonicalize_upward_f32(
            static_cast<double>(upward_base),
            canonical) && canonical == upward_base,
        "exactly representable float32 policy remains unchanged");
    check.expect(
        !gaussian_occlusion_canonicalize_upward_f32(
            std::numeric_limits<double>::max(),
            canonical),
        "float64-to-float32 upward overflow is rejected");

    const double downward_just_below = std::nextafter(
        static_cast<double>(upward_base),
        -std::numeric_limits<double>::infinity());
    check.expect(
        gaussian_occlusion_canonicalize_downward_positive_f32(
            downward_just_below,
            canonical) &&
            canonical == std::nextafter(
                upward_base,
                -std::numeric_limits<float>::infinity()),
        "bound nearest depth canonicalization rounds downward by one ULP");
    check.expect(
        gaussian_occlusion_canonicalize_downward_positive_f32(
            static_cast<double>(upward_base),
            canonical) && canonical == upward_base,
        "exactly representable positive bound depth remains unchanged");
    check.expect(
        !gaussian_occlusion_canonicalize_downward_positive_f32(
            std::numeric_limits<double>::denorm_min(),
            canonical),
        "positive bound depth that underflows float32 is rejected");

    float inflated = 0.0F;
    check.expect(
        gaussian_occlusion_inflate_positive_f32(
            upward_base,
            inflated) &&
            inflated == std::nextafter(
                upward_base,
                std::numeric_limits<float>::infinity()),
        "cell maximum depth is conservatively inflated by one ULP");
    check.expect(
        !gaussian_occlusion_inflate_positive_f32(
            std::numeric_limits<float>::max(),
            inflated),
        "cell depth inflation rejects float32 overflow");
    check.expect(
        !gaussian_occlusion_inflate_positive_f32(0.0F, inflated),
        "cell depth inflation rejects non-positive depth");

    check.expect(
        gaussian_occlusion_macro_cell_size == 16 &&
            gaussian_occlusion_maximum_live_proxies == 4096 &&
            gaussian_occlusion_maximum_queries == 256 &&
            gaussian_occlusion_maximum_pending_result_batches == 2 &&
            gaussian_occlusion_maximum_main_thread_results == 256 &&
            gaussian_occlusion_maximum_internal_dimension == 4096,
        "frozen policy limits match the approved candidate");
    check.expect(
        gaussian_occlusion_gpu_transient_bytes_max == 3231872 &&
            gaussian_occlusion_callback_staging_bytes_max == 41088 &&
            gaussian_occlusion_combined_transient_bytes_max == 3272960,
        "frozen transient and callback budgets match approval");

    return check.finish();
}
