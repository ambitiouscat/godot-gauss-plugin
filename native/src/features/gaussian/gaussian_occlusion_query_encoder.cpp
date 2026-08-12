#include <gdspatial/gaussian/gaussian_occlusion_query_encoder.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace gdspatial::gaussian {
namespace {

struct Vector4d final {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double w = 0.0;
};

[[nodiscard]] bool finite(const Vector4d& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
        std::isfinite(value.z) && std::isfinite(value.w);
}

[[nodiscard]] bool finite_matrix(
    const std::array<double, 16>& matrix) noexcept {
    return std::ranges::all_of(
        matrix,
        [](const double value) { return std::isfinite(value); });
}

[[nodiscard]] Vector4d transform(
    const std::array<double, 16>& matrix,
    const Vector4d& point) noexcept {
    return {
        matrix[0] * point.x + matrix[4] * point.y +
            matrix[8] * point.z + matrix[12] * point.w,
        matrix[1] * point.x + matrix[5] * point.y +
            matrix[9] * point.z + matrix[13] * point.w,
        matrix[2] * point.x + matrix[6] * point.y +
            matrix[10] * point.z + matrix[14] * point.w,
        matrix[3] * point.x + matrix[7] * point.y +
            matrix[11] * point.z + matrix[15] * point.w,
    };
}

[[nodiscard]] bool valid_policy(
    const GaussianOcclusionPolicyConfig& policy) noexcept {
    return policy.enabled &&
        policy.macro_cell_size_pixels == gaussian_occlusion_macro_cell_size &&
        std::isfinite(policy.opaque_threshold) &&
        policy.opaque_threshold >= 0.99F && policy.opaque_threshold <= 1.0F &&
        std::isfinite(policy.depth_bias_view_units) &&
        policy.depth_bias_view_units >= 0.1F &&
        std::isfinite(policy.depth_epsilon_view_units) &&
        policy.depth_epsilon_view_units >= 0.00001F &&
        policy.maximum_queries_per_frame <=
            gaussian_occlusion_maximum_queries &&
        policy.maximum_internal_render_dimension <=
            gaussian_occlusion_maximum_internal_dimension;
}

[[nodiscard]] bool valid_context(
    const GaussianOcclusionProjectionContext& context,
    const GaussianOcclusionPolicyConfig& policy) noexcept {
    return context.source.valid() && valid_policy(policy) &&
        context.width == context.source.evidence.internal_render_width &&
        context.height == context.source.evidence.internal_render_height &&
        context.width >= gaussian_occlusion_macro_cell_size &&
        context.height >= gaussian_occlusion_macro_cell_size &&
        context.width <= policy.maximum_internal_render_dimension &&
        context.height <= policy.maximum_internal_render_dimension &&
        std::isfinite(context.near_plane) && context.near_plane > 0.0F &&
        finite_matrix(context.ecef_to_world) &&
        finite_matrix(context.world_to_view) &&
        finite_matrix(context.view_to_clip);
}

void apply_identity(
    GaussianOcclusionGpuQueryRecord& record,
    const GaussianOcclusionQueryCandidate& candidate,
    const GaussianOcclusionEvidenceIdentity& evidence,
    const GaussianOcclusionPolicyConfig& policy) noexcept {
    record.depth_bias = policy.depth_bias_view_units;
    record.epsilon = policy.depth_epsilon_view_units;
    record.query_id_proxy_slot = candidate.handle.slot;
    record.tileset_generation = evidence.tileset_generation;
    record.view_generation = evidence.view_generation;
    record.camera_generation = evidence.camera_generation;
    record.selection_generation = evidence.selection_generation;
    record.publication_serial = evidence.render_publication_serial;
    record.proxy_reuse_generation = candidate.handle.reuse_generation;
    record.active_query = 1;
    record.view_group_identity = evidence.view_group_identity;
    record.visible_target_index = evidence.visible_target_index;
    record.gpu_completion_token = evidence.gpu_completion_token;
    record.internal_render_width = evidence.internal_render_width;
    record.internal_render_height = evidence.internal_render_height;
    record.occlusion_policy_identity = evidence.occlusion_policy_identity;
}

void make_invalid_rectangle(
    GaussianOcclusionGpuQueryRecord& record,
    const std::uint32_t flag) noexcept {
    // Keep the rectangle representable so the shader can emit a complete
    // NotOccluded record carrying the more specific host failure flag.
    record.cell_x0 = 0;
    record.cell_y0 = 0;
    record.cell_x1 = 1;
    record.cell_y1 = 1;
    record.nearest_depth = 0.0F;
    record.flags = flag;
}

[[nodiscard]] bool checked_cell_extent(
    const double minimum,
    const double maximum,
    const std::uint32_t dimension,
    std::uint32_t& first,
    std::uint32_t& last) noexcept {
    if (!std::isfinite(minimum) || !std::isfinite(maximum) ||
        maximum < minimum) {
        return false;
    }
    // The approved rule first rounds outward, then adds one internal-render
    // pixel on each side, and finally expands to whole 16-pixel cells.
    const double guarded_minimum = std::floor(minimum) - 1.0;
    const double guarded_maximum = std::ceil(maximum) + 1.0;
    if (guarded_minimum < 0.0 || guarded_maximum > dimension) {
        return false;
    }
    const double macro = gaussian_occlusion_macro_cell_size;
    const double cell_minimum = std::floor(guarded_minimum / macro);
    const double cell_maximum = std::ceil(guarded_maximum / macro);
    if (cell_minimum < 0.0 || cell_maximum <= cell_minimum ||
        cell_maximum * macro > dimension ||
        cell_maximum > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    first = static_cast<std::uint32_t>(cell_minimum);
    last = static_cast<std::uint32_t>(cell_maximum);
    return true;
}

enum class ProjectionOutcome : std::uint8_t {
    projected,
    near_plane,
    viewport,
    invalid,
};

[[nodiscard]] ProjectionOutcome project_candidate(
    const GaussianOcclusionQueryCandidate& candidate,
    const GaussianOcclusionProjectionContext& context,
    GaussianOcclusionGpuQueryRecord& record) noexcept {
    if (candidate.bound.status !=
        GaussianOcclusionBoundStatus::supported_oriented_box) {
        make_invalid_rectangle(
            record,
            gaussian_occlusion_query_flag_unsupported);
        return ProjectionOutcome::invalid;
    }

    double minimum_x = std::numeric_limits<double>::infinity();
    double minimum_y = std::numeric_limits<double>::infinity();
    double maximum_x = -std::numeric_limits<double>::infinity();
    double maximum_y = -std::numeric_limits<double>::infinity();
    double nearest_depth = std::numeric_limits<double>::infinity();
    for (std::size_t index = 0; index < 8; ++index) {
        const Vector4d ecef{
            candidate.bound.corners[index * 3],
            candidate.bound.corners[index * 3 + 1],
            candidate.bound.corners[index * 3 + 2],
            1.0,
        };
        const Vector4d world = transform(context.ecef_to_world, ecef);
        const Vector4d view = transform(context.world_to_view, world);
        const Vector4d clip = transform(context.view_to_clip, view);
        if (!finite(ecef) || !finite(world) || !finite(view) ||
            !finite(clip)) {
            make_invalid_rectangle(
                record,
                gaussian_occlusion_query_flag_invalid);
            return ProjectionOutcome::invalid;
        }
        const double depth = -view.z;
        if (clip.w <= 0.0 || depth <=
                static_cast<double>(context.near_plane) +
                    static_cast<double>(record.epsilon)) {
            make_invalid_rectangle(
                record,
                gaussian_occlusion_query_flag_near_plane);
            return ProjectionOutcome::near_plane;
        }
        const double ndc_x = clip.x / clip.w;
        const double ndc_y = clip.y / clip.w;
        const double ndc_z = clip.z / clip.w;
        if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y) ||
            !std::isfinite(ndc_z)) {
            make_invalid_rectangle(
                record,
                gaussian_occlusion_query_flag_invalid);
            return ProjectionOutcome::invalid;
        }
        if (ndc_z < 0.0 || ndc_z > 1.0) {
            make_invalid_rectangle(
                record,
                gaussian_occlusion_query_flag_near_plane);
            return ProjectionOutcome::near_plane;
        }
        const double screen_x = (ndc_x + 1.0) * 0.5 *
            static_cast<double>(context.width - 1);
        const double screen_y = (ndc_y + 1.0) * 0.5 *
            static_cast<double>(context.height - 1);
        minimum_x = std::min(minimum_x, screen_x);
        minimum_y = std::min(minimum_y, screen_y);
        maximum_x = std::max(maximum_x, screen_x);
        maximum_y = std::max(maximum_y, screen_y);
        nearest_depth = std::min(nearest_depth, depth);
    }

    if (!checked_cell_extent(
            minimum_x,
            maximum_x,
            context.width,
            record.cell_x0,
            record.cell_x1) ||
        !checked_cell_extent(
            minimum_y,
            maximum_y,
            context.height,
            record.cell_y0,
            record.cell_y1)) {
        make_invalid_rectangle(
            record,
            gaussian_occlusion_query_flag_invalid);
        return ProjectionOutcome::viewport;
    }
    if (!gaussian_occlusion_canonicalize_downward_positive_f32(
            nearest_depth,
            record.nearest_depth) ||
        record.nearest_depth <= context.near_plane + record.epsilon) {
        make_invalid_rectangle(
            record,
            gaussian_occlusion_query_flag_near_plane);
        return ProjectionOutcome::near_plane;
    }
    return ProjectionOutcome::projected;
}

} // namespace

bool gaussian_occlusion_extract_reverse_z_near_plane(
    const std::array<double, 16>& view_to_clip,
    float& near_plane) noexcept {
    near_plane = 0.0F;
    if (!finite_matrix(view_to_clip)) {
        return false;
    }

    // With column-major clip_z = A * view_z + B * view_w and
    // clip_w = C * view_z + D * view_w, Godot's reverse-Z near plane is
    // the positive view depth whose NDC z is 1:
    //   (-A * depth + B) / (-C * depth + D) = 1.
    const double a = view_to_clip[10];
    const double b = view_to_clip[14];
    const double c = view_to_clip[11];
    const double d = view_to_clip[15];
    const double denominator = a - c;
    const double reverse_z_derivative = b * c - a * d;
    if (denominator == 0.0 || !std::isfinite(reverse_z_derivative) ||
        reverse_z_derivative >= 0.0) {
        return false;
    }

    const double extracted = (b - d) / denominator;
    if (!std::isfinite(extracted) || extracted <= 0.0 ||
        extracted > static_cast<double>(std::numeric_limits<float>::max())) {
        return false;
    }

    float conservative = static_cast<float>(extracted);
    if (static_cast<double>(conservative) < extracted) {
        conservative = std::nextafter(
            conservative,
            std::numeric_limits<float>::infinity());
    }
    if (!std::isfinite(conservative) || conservative <= 0.0F) {
        return false;
    }
    near_plane = conservative;
    return true;
}

GaussianOcclusionEncodedQueryBatch encode_gaussian_occlusion_query_batch(
    const GaussianOcclusionQueryBatch& batch,
    const GaussianOcclusionProjectionContext& context,
    const GaussianOcclusionPolicyConfig& policy) noexcept {
    GaussianOcclusionEncodedQueryBatch result;
    result.batch_serial = batch.batch_serial;
    if (!valid_context(context, policy)) {
        return result;
    }
    if (batch.batch_serial == 0 || !batch.source.valid() ||
        batch.source != context.source || batch.queries.empty() ||
        std::ranges::any_of(
            batch.queries,
            [&context](const GaussianOcclusionQueryCandidate& candidate) {
                return !candidate.handle.valid() ||
                    candidate.evidence != context.source.evidence;
            })) {
        result.result = GaussianOcclusionQueryEncodingResult::invalid_batch;
        return result;
    }
    if (batch.queries.size() > policy.maximum_queries_per_frame ||
        batch.queries.size() > gaussian_occlusion_maximum_queries) {
        result.result =
            GaussianOcclusionQueryEncodingResult::capacity_denied;
        return result;
    }

    result.records.reserve(batch.queries.size());
    for (const GaussianOcclusionQueryCandidate& candidate : batch.queries) {
        GaussianOcclusionGpuQueryRecord record;
        apply_identity(record, candidate, context.source.evidence, policy);
        switch (project_candidate(candidate, context, record)) {
        case ProjectionOutcome::projected:
            ++result.projected_queries;
            break;
        case ProjectionOutcome::near_plane:
            ++result.near_plane_fail_open;
            break;
        case ProjectionOutcome::viewport:
            ++result.viewport_fail_open;
            break;
        case ProjectionOutcome::invalid:
            ++result.invalid_fail_open;
            break;
        }
        result.records.push_back(record);
    }
    result.result = GaussianOcclusionQueryEncodingResult::accepted;
    return result;
}

const char* gaussian_occlusion_query_encoding_result_name(
    const GaussianOcclusionQueryEncodingResult result) noexcept {
    switch (result) {
    case GaussianOcclusionQueryEncodingResult::accepted:
        return "accepted";
    case GaussianOcclusionQueryEncodingResult::invalid_context:
        return "invalid_context";
    case GaussianOcclusionQueryEncodingResult::invalid_batch:
        return "invalid_batch";
    case GaussianOcclusionQueryEncodingResult::capacity_denied:
        return "capacity_denied";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
