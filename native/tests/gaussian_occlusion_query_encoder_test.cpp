#include <gdspatial/gaussian/gaussian_occlusion_query_encoder.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using gdspatial::gaussian::GaussianOcclusionBoundStatus;
using gdspatial::gaussian::GaussianOcclusionCopiedBound;
using gdspatial::gaussian::GaussianOcclusionEvidenceIdentity;
using gdspatial::gaussian::GaussianOcclusionGpuQueryRecord;
using gdspatial::gaussian::GaussianOcclusionPolicyConfig;
using gdspatial::gaussian::GaussianOcclusionPresentedEvidence;
using gdspatial::gaussian::GaussianOcclusionProjectionContext;
using gdspatial::gaussian::GaussianOcclusionQueryBatch;
using gdspatial::gaussian::GaussianOcclusionQueryCandidate;
using gdspatial::gaussian::GaussianOcclusionQueryEncodingResult;
using gdspatial::gaussian::encode_gaussian_occlusion_query_batch;
using gdspatial::gaussian::gaussian_occlusion_canonicalize_downward_positive_f32;
using gdspatial::gaussian::gaussian_occlusion_extract_reverse_z_near_plane;
using gdspatial::gaussian::gaussian_occlusion_macro_cell_size;
using gdspatial::gaussian::gaussian_occlusion_maximum_queries;
using gdspatial::gaussian::gaussian_occlusion_query_flag_invalid;
using gdspatial::gaussian::gaussian_occlusion_query_flag_near_plane;
using gdspatial::spatial_identity_matrix4d;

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
            std::cerr << "[gdspatial-gaussian-occlusion-query-encoder] FAIL ("
                      << failures_ << '/' << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-occlusion-query-encoder] PASS ("
                  << checks_
                  << " checks; ABI, identity, projection and fail-open paths)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

[[nodiscard]] GaussianOcclusionPolicyConfig make_policy() {
    GaussianOcclusionPolicyConfig policy;
    policy.enabled = true;
    policy.macro_cell_size_pixels = gaussian_occlusion_macro_cell_size;
    policy.opaque_threshold = 0.99F;
    policy.depth_bias_view_units = 0.1F;
    policy.depth_epsilon_view_units = 0.00001F;
    policy.maximum_result_age_presented_frames = 2;
    policy.maximum_live_proxies = 4096;
    policy.maximum_queries_per_frame = gaussian_occlusion_maximum_queries;
    policy.maximum_pending_result_batches = 2;
    policy.maximum_main_thread_results_per_frame = 256;
    policy.maximum_internal_render_dimension = 4096;
    policy.gpu_transient_bytes_max = 3231872;
    policy.callback_staging_bytes_max = 41088;
    policy.combined_transient_bytes_max = 3272960;
    return policy;
}

[[nodiscard]] GaussianOcclusionEvidenceIdentity make_evidence() {
    return GaussianOcclusionEvidenceIdentity{
        .tileset_generation = 11,
        .view_group_identity = 17,
        .view_generation = 23,
        .camera_generation = 29,
        .selection_generation = 31,
        .render_publication_serial = 41,
        .visible_target_index = 1,
        .gpu_completion_token = 53,
        .internal_render_width = 64,
        .internal_render_height = 64,
        .occlusion_policy_identity = 67,
    };
}

[[nodiscard]] std::array<double, 16> make_view_to_clip() {
    // Right-handed, zero-to-one depth projection. ECEF/world/view remain
    // exact identity matrices in all projection fixtures.
    constexpr double near_plane = 0.1;
    constexpr double far_plane = 100.0;
    const double a = far_plane / (near_plane - far_plane);
    const double b = near_plane * far_plane / (near_plane - far_plane);
    std::array<double, 16> matrix{};
    matrix[0] = 1.0;
    matrix[5] = 1.0;
    matrix[10] = a;
    matrix[11] = -1.0;
    matrix[14] = b;
    return matrix;
}

[[nodiscard]] GaussianOcclusionProjectionContext make_context() {
    const GaussianOcclusionEvidenceIdentity evidence = make_evidence();
    GaussianOcclusionProjectionContext context;
    context.source = GaussianOcclusionPresentedEvidence{evidence, 7};
    context.ecef_to_world = spatial_identity_matrix4d();
    context.world_to_view = spatial_identity_matrix4d();
    context.view_to_clip = make_view_to_clip();
    context.near_plane = 0.1F;
    context.width = evidence.internal_render_width;
    context.height = evidence.internal_render_height;
    return context;
}

void test_reverse_z_near_plane_extraction(CheckContext& check) {
    constexpr double near_plane = 0.1;
    constexpr double far_plane = 1000.0;

    std::array<double, 16> perspective{};
    perspective[0] = 1.0;
    perspective[5] = 1.0;
    perspective[10] = near_plane / (far_plane - near_plane);
    perspective[11] = -1.0;
    perspective[14] = near_plane * far_plane / (far_plane - near_plane);

    float extracted = 0.0F;
    check.expect(
        gaussian_occlusion_extract_reverse_z_near_plane(
            perspective,
            extracted),
        "reverse-Z perspective near plane is extractable");
    check.expect(
        extracted >= static_cast<float>(near_plane) &&
            std::abs(extracted - static_cast<float>(near_plane)) <= 1.0e-6F,
        "reverse-Z perspective near plane is conservative and accurate");

    std::array<double, 16> infinite_perspective = perspective;
    infinite_perspective[10] = 0.0;
    infinite_perspective[14] = near_plane;
    extracted = 0.0F;
    check.expect(
        gaussian_occlusion_extract_reverse_z_near_plane(
            infinite_perspective,
            extracted) &&
            extracted >= static_cast<float>(near_plane) &&
            std::abs(extracted - static_cast<float>(near_plane)) <= 1.0e-6F,
        "infinite-far reverse-Z perspective keeps the physical near plane");

    std::array<double, 16> orthographic{};
    orthographic[0] = 1.0;
    orthographic[5] = 1.0;
    orthographic[10] = 1.0 / (far_plane - near_plane);
    orthographic[14] = far_plane / (far_plane - near_plane);
    orthographic[15] = 1.0;
    extracted = 0.0F;
    check.expect(
        gaussian_occlusion_extract_reverse_z_near_plane(
            orthographic,
            extracted),
        "reverse-Z orthographic near plane is extractable");
    check.expect(
        extracted >= static_cast<float>(near_plane) &&
            std::abs(extracted - static_cast<float>(near_plane)) <= 1.0e-6F,
        "reverse-Z orthographic near plane is conservative and accurate");

    std::array<double, 16> invalid = perspective;
    invalid[10] = invalid[11];
    check.expect(
        !gaussian_occlusion_extract_reverse_z_near_plane(invalid, extracted),
        "degenerate reverse-Z projection is rejected");

    invalid = perspective;
    invalid[14] = std::numeric_limits<double>::quiet_NaN();
    check.expect(
        !gaussian_occlusion_extract_reverse_z_near_plane(invalid, extracted),
        "non-finite reverse-Z projection is rejected");

    invalid = make_view_to_clip();
    check.expect(
        !gaussian_occlusion_extract_reverse_z_near_plane(invalid, extracted),
        "forward-Z projection cannot be misread as reverse-Z");
}

[[nodiscard]] GaussianOcclusionCopiedBound make_box(
    const double center_x,
    const double center_y,
    const double center_z,
    const double half_x = 0.5,
    const double half_y = 0.5,
    const double half_z = 0.123456789) {
    GaussianOcclusionCopiedBound bound;
    bound.status = GaussianOcclusionBoundStatus::supported_oriented_box;
    std::size_t offset = 0;
    for (const double x_sign : {-1.0, 1.0}) {
        for (const double y_sign : {-1.0, 1.0}) {
            for (const double z_sign : {-1.0, 1.0}) {
                bound.corners[offset++] = center_x + x_sign * half_x;
                bound.corners[offset++] = center_y + y_sign * half_y;
                bound.corners[offset++] = center_z + z_sign * half_z;
            }
        }
    }
    return bound;
}

[[nodiscard]] GaussianOcclusionQueryCandidate make_candidate(
    const GaussianOcclusionProjectionContext& context,
    const GaussianOcclusionCopiedBound& bound,
    const std::uint32_t slot = 3) {
    return GaussianOcclusionQueryCandidate{
        .handle = {slot, 5},
        .evidence = context.source.evidence,
        .bound = bound,
    };
}

[[nodiscard]] GaussianOcclusionQueryBatch make_batch(
    const GaussianOcclusionProjectionContext& context,
    GaussianOcclusionQueryCandidate candidate,
    const std::uint32_t serial = 101) {
    GaussianOcclusionQueryBatch batch;
    batch.batch_serial = serial;
    batch.source = context.source;
    batch.queries.push_back(std::move(candidate));
    return batch;
}

void test_abi_and_identity(CheckContext& check) {
    check.expect(sizeof(GaussianOcclusionGpuQueryRecord) == 88, "record is exactly 88 bytes");
    check.expect(alignof(GaussianOcclusionGpuQueryRecord) == alignof(std::uint32_t), "record has scalar ABI alignment");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, cell_x0) == 0, "cell_x0 offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, cell_y0) == 4, "cell_y0 offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, cell_x1) == 8, "cell_x1 offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, cell_y1) == 12, "cell_y1 offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, nearest_depth) == 16, "nearest_depth offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, flags) == 56, "flags offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, active_query) == 60, "active_query offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, view_group_identity) == 64, "view_group_identity offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, visible_target_index) == 68, "visible_target_index offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, gpu_completion_token) == 72, "gpu_completion_token offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, internal_render_width) == 76, "internal_render_width offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, internal_render_height) == 80, "internal_render_height offset");
    check.expect(offsetof(GaussianOcclusionGpuQueryRecord, occlusion_policy_identity) == 84, "policy identity offset");

    const GaussianOcclusionProjectionContext context = make_context();
    const GaussianOcclusionPolicyConfig policy = make_policy();
    const GaussianOcclusionQueryCandidate candidate = make_candidate(
        context,
        make_box(0.0, 0.0, -5.0));
    const auto encoded = encode_gaussian_occlusion_query_batch(
        make_batch(context, candidate), context, policy);
    check.expect(
        encoded.result == GaussianOcclusionQueryEncodingResult::accepted &&
            encoded.records.size() == 1,
        "identity fixture encodes one complete query");
    if (encoded.records.empty()) {
        return;
    }
    const GaussianOcclusionGpuQueryRecord& record = encoded.records.front();
    const auto& evidence = context.source.evidence;
    check.expect(record.query_id_proxy_slot == candidate.handle.slot, "proxy slot copied byte-for-byte");
    check.expect(record.tileset_generation == evidence.tileset_generation, "tileset generation copied byte-for-byte");
    check.expect(record.view_generation == evidence.view_generation, "view generation copied byte-for-byte");
    check.expect(record.camera_generation == evidence.camera_generation, "camera generation copied byte-for-byte");
    check.expect(record.selection_generation == evidence.selection_generation, "selection generation copied byte-for-byte");
    check.expect(record.publication_serial == evidence.render_publication_serial, "publication serial copied byte-for-byte");
    check.expect(record.proxy_reuse_generation == candidate.handle.reuse_generation, "reuse generation copied byte-for-byte");
    check.expect(record.view_group_identity == evidence.view_group_identity, "view group copied byte-for-byte");
    check.expect(record.visible_target_index == evidence.visible_target_index, "visible target copied byte-for-byte");
    check.expect(record.gpu_completion_token == evidence.gpu_completion_token, "completion token copied byte-for-byte");
    check.expect(record.internal_render_width == evidence.internal_render_width, "render width copied byte-for-byte");
    check.expect(record.internal_render_height == evidence.internal_render_height, "render height copied byte-for-byte");
    check.expect(record.occlusion_policy_identity == evidence.occlusion_policy_identity, "policy identity copied byte-for-byte");
    check.expect(record.depth_bias == policy.depth_bias_view_units, "depth bias copied byte-for-byte");
    check.expect(record.epsilon == policy.depth_epsilon_view_units, "depth epsilon copied byte-for-byte");
    check.expect(record.active_query == 1 && record.flags == 0, "projected identity query is active and unflagged");
    check.expect(record.cell_x1 > record.cell_x0 && record.cell_y1 > record.cell_y0, "projected query has non-empty cell rectangle");
}

void test_rejections(CheckContext& check) {
    const GaussianOcclusionProjectionContext context = make_context();
    const GaussianOcclusionPolicyConfig policy = make_policy();
    const GaussianOcclusionQueryCandidate candidate = make_candidate(
        context,
        make_box(0.0, 0.0, -5.0));

    GaussianOcclusionQueryBatch mismatched = make_batch(context, candidate);
    mismatched.queries.front().evidence.camera_generation++;
    auto encoded = encode_gaussian_occlusion_query_batch(mismatched, context, policy);
    check.expect(
        encoded.result == GaussianOcclusionQueryEncodingResult::invalid_batch &&
            encoded.records.empty(),
        "identity mismatch rejects the complete batch");

    GaussianOcclusionQueryBatch empty = make_batch(context, candidate);
    empty.queries.clear();
    encoded = encode_gaussian_occlusion_query_batch(empty, context, policy);
    check.expect(
        encoded.result == GaussianOcclusionQueryEncodingResult::invalid_batch,
        "empty batch is rejected");

    GaussianOcclusionQueryBatch zero_serial = make_batch(context, candidate, 0);
    encoded = encode_gaussian_occlusion_query_batch(zero_serial, context, policy);
    check.expect(
        encoded.result == GaussianOcclusionQueryEncodingResult::invalid_batch,
        "zero batch serial is rejected");

    GaussianOcclusionQueryBatch invalid_handle = make_batch(context, candidate);
    invalid_handle.queries.front().handle.reuse_generation = 0;
    encoded = encode_gaussian_occlusion_query_batch(invalid_handle, context, policy);
    check.expect(
        encoded.result == GaussianOcclusionQueryEncodingResult::invalid_batch,
        "invalid proxy handle is rejected");

    GaussianOcclusionQueryBatch over_capacity;
    over_capacity.batch_serial = 201;
    over_capacity.source = context.source;
    over_capacity.queries.reserve(gaussian_occlusion_maximum_queries + 1);
    for (std::uint32_t index = 0; index <= gaussian_occlusion_maximum_queries; ++index) {
        over_capacity.queries.push_back(make_candidate(context, make_box(0.0, 0.0, -5.0), index + 1));
    }
    encoded = encode_gaussian_occlusion_query_batch(over_capacity, context, policy);
    check.expect(
        encoded.result == GaussianOcclusionQueryEncodingResult::capacity_denied &&
            encoded.records.empty(),
        "query capacity rejects the complete batch");
}

void test_projection_and_fail_open(CheckContext& check) {
    const GaussianOcclusionProjectionContext context = make_context();
    const GaussianOcclusionPolicyConfig policy = make_policy();

    const double center_z = -5.678901234;
    const double half_z = 0.123456789;
    const auto projected = encode_gaussian_occlusion_query_batch(
        make_batch(
            context,
            make_candidate(context, make_box(0.0, 0.0, center_z, 0.5, 0.5, half_z))),
        context,
        policy);
    check.expect(
        projected.result == GaussianOcclusionQueryEncodingResult::accepted &&
            projected.projected_queries == 1 && projected.records.size() == 1,
        "identity ECEF/world/view matrices project an oriented box");
    if (!projected.records.empty()) {
        float expected_depth = 0.0F;
        const bool canonicalized = gaussian_occlusion_canonicalize_downward_positive_f32(
            -(center_z + half_z),
            expected_depth);
        check.expect(canonicalized, "nearest depth fixture is canonicalizable");
        check.expect(
            projected.records.front().nearest_depth == expected_depth,
            "nearest depth uses downward float32 canonicalization");
        check.expect(
            static_cast<double>(projected.records.front().nearest_depth) <=
                -(center_z + half_z),
            "canonical nearest depth never exceeds host depth");
    }

    const auto near_plane = encode_gaussian_occlusion_query_batch(
        make_batch(context, make_candidate(context, make_box(0.0, 0.0, -0.05, 0.005, 0.005, 0.005))),
        context,
        policy);
    check.expect(
        near_plane.result == GaussianOcclusionQueryEncodingResult::accepted &&
            near_plane.near_plane_fail_open == 1 && near_plane.records.size() == 1,
        "near-plane candidate is accepted only as fail-open query");
    if (!near_plane.records.empty()) {
        check.expect(
            near_plane.records.front().flags == gaussian_occlusion_query_flag_near_plane &&
                near_plane.records.front().active_query == 1 &&
                near_plane.records.front().cell_x1 > near_plane.records.front().cell_x0 &&
                near_plane.records.front().cell_y1 > near_plane.records.front().cell_y0,
            "near-plane fail-open carries complete-query rectangle and flag");
    }

    const auto partial_edge = encode_gaussian_occlusion_query_batch(
        make_batch(context, make_candidate(context, make_box(-4.9, 0.0, -5.0, 0.5, 0.5, 0.1))),
        context,
        policy);
    check.expect(
        partial_edge.result == GaussianOcclusionQueryEncodingResult::accepted &&
            partial_edge.viewport_fail_open == 1 && partial_edge.records.size() == 1,
        "viewport partial-edge candidate is accepted only as fail-open query");
    if (!partial_edge.records.empty()) {
        check.expect(
            partial_edge.records.front().flags == gaussian_occlusion_query_flag_invalid &&
                partial_edge.records.front().active_query == 1 &&
                partial_edge.records.front().cell_x1 > partial_edge.records.front().cell_x0 &&
                partial_edge.records.front().cell_y1 > partial_edge.records.front().cell_y0,
            "viewport fail-open carries complete-query rectangle and invalid flag");
    }

    GaussianOcclusionCopiedBound nan_bound = make_box(0.0, 0.0, -5.0);
    nan_bound.corners[0] = std::numeric_limits<double>::quiet_NaN();
    const auto nan = encode_gaussian_occlusion_query_batch(
        make_batch(context, make_candidate(context, nan_bound)),
        context,
        policy);
    check.expect(
        nan.result == GaussianOcclusionQueryEncodingResult::accepted &&
            nan.invalid_fail_open == 1 && nan.records.size() == 1,
        "NaN candidate is accepted only as fail-open query");
    if (!nan.records.empty()) {
        check.expect(
            nan.records.front().flags == gaussian_occlusion_query_flag_invalid &&
                nan.records.front().active_query == 1 &&
                nan.records.front().cell_x1 > nan.records.front().cell_x0 &&
                nan.records.front().cell_y1 > nan.records.front().cell_y0,
            "NaN fail-open carries complete-query rectangle and invalid flag");
    }
}

} // namespace

int main() {
    CheckContext check;
    test_reverse_z_near_plane_extraction(check);
    test_abi_and_identity(check);
    test_rejections(check);
    test_projection_and_fail_open(check);
    return check.finish();
}
