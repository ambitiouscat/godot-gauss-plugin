#pragma once

#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/gaussian/gaussian_occlusion_query_encoder.h>

#include <cstdint>
#include <memory>
#include <optional>

namespace gdspatial::gaussian {

struct GaussianOcclusionGeoreferenceIdentity final {
    std::uint64_t georeference_generation = 0;
    std::uint64_t origin_rebase_generation = 0;
    std::uint64_t world_transform_generation = 0;

    [[nodiscard]] bool valid() const noexcept {
        // Rebase and world-transform generations legitimately remain zero
        // while their configured identity transforms have never changed.
        return georeference_generation != 0;
    }

    [[nodiscard]] bool operator==(
        const GaussianOcclusionGeoreferenceIdentity&) const = default;
};

enum class GaussianOcclusionRenderRegistryResult : std::uint8_t {
    accepted = 0,
    unchanged,
    no_query_batch,
    not_found,
    identity_mismatch,
    invalid_input,
    encoding_failed,
    shutting_down,
    drain_pending,
    drained,
};

struct GaussianOcclusionRenderAcquireResult final {
    GaussianOcclusionRenderRegistryResult result =
        GaussianOcclusionRenderRegistryResult::not_found;
    GaussianOcclusionEncodedQueryBatch encoded;
    float opaque_threshold = 0.0F;
    float depth_epsilon_view_units = 0.0F;
};

struct GaussianOcclusionRenderRegistrySnapshot final {
    std::uint64_t active_owners = 0;
    std::uint64_t retiring_owners = 0;
    std::uint64_t presented_sources = 0;
    std::uint64_t pending_callbacks = 0;
    std::uint64_t registrations = 0;
    std::uint64_t publications = 0;
    std::uint64_t unavailable_publications = 0;
    std::uint64_t query_batches_acquired = 0;
    std::uint64_t query_batches_completed = 0;
    std::uint64_t query_batches_failed = 0;
    std::uint64_t stale_publications = 0;
    std::uint64_t georeference_invalidations = 0;
};

[[nodiscard]] GaussianOcclusionRenderRegistryResult
register_gaussian_occlusion_render_owner(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation,
    std::uint32_t occlusion_policy_identity,
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge,
    const GaussianOcclusionPolicyConfig& policy,
    const SpatialGeoreferenceSnapshot& georeference) noexcept;

[[nodiscard]] GaussianOcclusionRenderRegistryResult
update_gaussian_occlusion_render_georeference(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation,
    const SpatialGeoreferenceSnapshot& georeference) noexcept;

[[nodiscard]] std::optional<GaussianOcclusionPresentedEvidence>
gaussian_occlusion_presented_evidence(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation,
    const std::array<double, 16>& current_world_to_view,
    const std::array<double, 16>& current_view_to_clip) noexcept;

// Render thread: publishes the exact presented target and, when the bridge
// has a queued Cesium batch for that same identity, produces immutable 88-byte
// query records. No RenderingDevice object is retained by the registry.
[[nodiscard]] GaussianOcclusionRenderAcquireResult
publish_and_acquire_gaussian_occlusion_queries(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation,
    const GaussianOcclusionProjectionContext& presented_context) noexcept;

[[nodiscard]] GaussianOcclusionRenderRegistryResult
publish_gaussian_occlusion_unavailable(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation) noexcept;

[[nodiscard]] GaussianOcclusionRenderRegistryResult
complete_gaussian_occlusion_render_batch(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation,
    GaussianOcclusionCompletedBatch batch) noexcept;

[[nodiscard]] GaussianOcclusionRenderRegistryResult
fail_gaussian_occlusion_render_batch(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation,
    std::uint32_t batch_serial,
    bool device_unavailable) noexcept;

void begin_gaussian_occlusion_render_owner_shutdown(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation) noexcept;

// Main thread: queues an actual RenderingServer barrier. The registry and its
// shared bridge remain alive until that barrier and every async callback have
// both reached a terminal state.
void request_gaussian_occlusion_render_owner_drain(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation) noexcept;

// Render thread, after a queued RenderingServer barrier. Confirmation is
// deferred while a buffer callback still owns an acquired batch.
void confirm_gaussian_occlusion_render_owner_drain(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation) noexcept;

// Main thread. Erases the retired registry entry only after callbacks, the
// bridge and its pool all report terminal drain.
[[nodiscard]] GaussianOcclusionRenderRegistryResult
finish_gaussian_occlusion_render_owner_shutdown(
    std::uint64_t tileset_node_id,
    std::uint32_t tileset_generation) noexcept;

[[nodiscard]] GaussianOcclusionRenderRegistrySnapshot
gaussian_occlusion_render_registry_snapshot() noexcept;

[[nodiscard]] const char* gaussian_occlusion_render_registry_result_name(
    GaussianOcclusionRenderRegistryResult result) noexcept;

} // namespace gdspatial::gaussian
