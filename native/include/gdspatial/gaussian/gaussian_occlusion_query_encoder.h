#pragma once

#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/gaussian/gaussian_occlusion_policy.h>
#include <gdspatial/gaussian/gaussian_occlusion_runtime_bridge.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gdspatial::gaussian {

inline constexpr std::uint32_t gaussian_occlusion_query_flag_unsupported = 1;
inline constexpr std::uint32_t gaussian_occlusion_query_flag_near_plane = 2;
inline constexpr std::uint32_t gaussian_occlusion_query_flag_invalid = 4;

// Exact approved 88-byte little-endian std430 record. The host fills every
// field explicitly and uploads the records byte-for-byte; no Godot Variant or
// compiler-dependent padding crosses the GPU boundary.
struct GaussianOcclusionGpuQueryRecord final {
    std::uint32_t cell_x0 = 0;
    std::uint32_t cell_y0 = 0;
    std::uint32_t cell_x1 = 0;
    std::uint32_t cell_y1 = 0;
    float nearest_depth = 0.0F;
    float depth_bias = 0.0F;
    float epsilon = 0.0F;
    std::uint32_t query_id_proxy_slot = 0;
    std::uint32_t tileset_generation = 0;
    std::uint32_t view_generation = 0;
    std::uint32_t camera_generation = 0;
    std::uint32_t selection_generation = 0;
    std::uint32_t publication_serial = 0;
    std::uint32_t proxy_reuse_generation = 0;
    std::uint32_t flags = 0;
    std::uint32_t active_query = 0;
    std::uint32_t view_group_identity = 0;
    std::uint32_t visible_target_index = 0;
    std::uint32_t gpu_completion_token = 0;
    std::uint32_t internal_render_width = 0;
    std::uint32_t internal_render_height = 0;
    std::uint32_t occlusion_policy_identity = 0;
};

static_assert(sizeof(GaussianOcclusionGpuQueryRecord) == 88);
static_assert(offsetof(GaussianOcclusionGpuQueryRecord, nearest_depth) == 16);
static_assert(offsetof(GaussianOcclusionGpuQueryRecord, flags) == 56);
static_assert(
    offsetof(GaussianOcclusionGpuQueryRecord, occlusion_policy_identity) == 84);

struct GaussianOcclusionProjectionContext final {
    GaussianOcclusionPresentedEvidence source;
    SpatialMatrix4d ecef_to_world{};
    // Column-major matrices matching the exact v3 projection shader inputs.
    std::array<double, 16> world_to_view{};
    std::array<double, 16> view_to_clip{};
    float near_plane = 0.0F;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

enum class GaussianOcclusionQueryEncodingResult : std::uint8_t {
    accepted = 0,
    invalid_context,
    invalid_batch,
    capacity_denied,
};

struct GaussianOcclusionEncodedQueryBatch final {
    GaussianOcclusionQueryEncodingResult result =
        GaussianOcclusionQueryEncodingResult::invalid_context;
    std::uint32_t batch_serial = 0;
    std::vector<GaussianOcclusionGpuQueryRecord> records;
    std::uint32_t projected_queries = 0;
    std::uint32_t near_plane_fail_open = 0;
    std::uint32_t viewport_fail_open = 0;
    std::uint32_t invalid_fail_open = 0;
};

// Godot's RenderingDevice projection maps the physical near plane to NDC z=1
// (reverse Z, zero-to-one depth). Extract that physical distance from the exact
// column-major matrix supplied to the v3 projection shader, rounding upward to
// a conservative float32 near-plane threshold.
[[nodiscard]] bool gaussian_occlusion_extract_reverse_z_near_plane(
    const std::array<double, 16>& view_to_clip,
    float& near_plane) noexcept;

[[nodiscard]] GaussianOcclusionEncodedQueryBatch
encode_gaussian_occlusion_query_batch(
    const GaussianOcclusionQueryBatch& batch,
    const GaussianOcclusionProjectionContext& context,
    const GaussianOcclusionPolicyConfig& policy) noexcept;

[[nodiscard]] const char* gaussian_occlusion_query_encoding_result_name(
    GaussianOcclusionQueryEncodingResult result) noexcept;

} // namespace gdspatial::gaussian
