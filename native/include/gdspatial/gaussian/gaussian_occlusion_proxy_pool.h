#pragma once

#include <Cesium3DTilesSelection/TileOcclusionRendererProxy.h>

#include <gdspatial/gaussian/gaussian_occlusion_policy.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace gdspatial::gaussian {

enum class GaussianOcclusionBoundStatus : std::uint8_t {
    supported_oriented_box = 0,
    unsupported,
    invalid,
};

struct GaussianOcclusionCopiedBound final {
    GaussianOcclusionBoundStatus status =
        GaussianOcclusionBoundStatus::unsupported;
    // Eight ECEF/world-space corners, xyz interleaved. The derived proxy
    // copies these synchronously from Cesium and never retains a Tile pointer.
    std::array<double, 24> corners{};
};

struct GaussianOcclusionProxyHandle final {
    std::uint32_t slot = 0;
    std::uint32_t reuse_generation = 0;

    [[nodiscard]] bool valid() const noexcept {
        return reuse_generation != 0;
    }

    [[nodiscard]] bool operator==(
        const GaussianOcclusionProxyHandle&) const = default;
};

struct GaussianOcclusionEvidenceIdentity final {
    // These values are the exact nonzero, nonwrapping uint32 tokens used by
    // the approved GPU ABI. Wider host counters must be checked before they
    // are admitted here.
    std::uint32_t tileset_generation = 0;
    std::uint32_t view_group_identity = 0;
    std::uint32_t view_generation = 0;
    std::uint32_t camera_generation = 0;
    std::uint32_t selection_generation = 0;
    std::uint32_t render_publication_serial = 0;
    std::uint32_t visible_target_index = 0;
    std::uint32_t gpu_completion_token = 0;
    std::uint32_t internal_render_width = 0;
    std::uint32_t internal_render_height = 0;
    std::uint32_t occlusion_policy_identity = 0;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool operator==(
        const GaussianOcclusionEvidenceIdentity&) const = default;
};

struct GaussianOcclusionQueryCandidate final {
    GaussianOcclusionProxyHandle handle;
    GaussianOcclusionEvidenceIdentity evidence;
    GaussianOcclusionCopiedBound bound;
};

enum class GaussianOcclusionCompletedState : std::uint8_t {
    not_occluded = 0,
    occluded,
};

struct GaussianOcclusionCompletedDecision final {
    GaussianOcclusionProxyHandle handle;
    GaussianOcclusionEvidenceIdentity evidence;
    GaussianOcclusionCompletedState state =
        GaussianOcclusionCompletedState::not_occluded;
    std::uint32_t batch_serial = 0;
    std::uint64_t completion_presented_frame = 0;
};

enum class GaussianOcclusionBatchResult : std::uint8_t {
    accepted = 0,
    shutting_down,
    invalid_batch,
    stale_identity,
    stale_proxy,
    capacity_denied,
};

struct GaussianOcclusionProxyPoolSnapshot final {
    std::uint32_t capacity = 0;
    std::uint32_t maximum_queries_per_frame = 0;
    std::uint32_t maximum_result_age_presented_frames = 0;
    std::uint32_t live_proxies = 0;
    std::uint32_t assigned_proxies = 0;
    std::uint32_t free_proxies = 0;
    std::uint32_t queued_queries = 0;
    std::uint64_t created_proxies = 0;
    std::uint64_t destroyed_proxies = 0;
    std::uint64_t proxy_reuse_count = 0;
    std::uint64_t proxy_reuse_overflow_count = 0;
    std::uint64_t pool_exhaustion_count = 0;
    std::uint64_t queries_capacity_denied = 0;
    std::uint64_t completed_batches = 0;
    std::uint64_t completed_results = 0;
    std::uint64_t rejected_batches = 0;
    std::uint64_t rejected_stale_results = 0;
    std::uint64_t occluded_decisions = 0;
    std::uint64_t not_occluded_decisions = 0;
    std::uint64_t unsupported_bound_decisions = 0;
    std::uint64_t invalid_bound_decisions = 0;
    std::uint64_t multi_view_fail_open_count = 0;
    std::uint64_t invalidation_count = 0;
    std::uint64_t last_completed_batch_serial = 0;
    bool expected_evidence_available = false;
    bool shutting_down = false;
};

class GaussianOcclusionProxyPool final
    : public Cesium3DTilesSelection::TileOcclusionRendererProxyPool {
public:
    GaussianOcclusionProxyPool(
        std::uint32_t capacity,
        std::uint32_t maximum_queries_per_frame,
        std::uint32_t maximum_result_age_presented_frames);
    ~GaussianOcclusionProxyPool() override;

    GaussianOcclusionProxyPool(const GaussianOcclusionProxyPool&) = delete;
    GaussianOcclusionProxyPool& operator=(
        const GaussianOcclusionProxyPool&) = delete;

    // Called on the Cesium/main thread before traversal. Exactly one
    // authoritative view permits query collection; every other cardinality
    // clears prior results and globally fails open.
    void begin_frame(
        const GaussianOcclusionEvidenceIdentity& evidence,
        std::uint32_t active_authoritative_view_count,
        std::uint64_t current_presented_frame) noexcept;
    void invalidate() noexcept;

    [[nodiscard]] std::vector<GaussianOcclusionQueryCandidate>
    consume_query_candidates();

    // Main-thread atomic ingestion. Validation completes for the entire batch
    // before any public proxy decision changes.
    [[nodiscard]] GaussianOcclusionBatchResult publish_completed_batch(
        std::span<const GaussianOcclusionCompletedDecision> decisions) noexcept;

    void shutdown() noexcept;

    [[nodiscard]] GaussianOcclusionProxyPoolSnapshot snapshot() const noexcept;

    // Test-only seams exercise allocation failure and wire-generation
    // exhaustion without billions of reuse cycles.
    void fail_next_creation_for_test() noexcept;
    [[nodiscard]] bool force_reuse_generation_for_test(
        const GaussianOcclusionProxyHandle& handle,
        std::uint64_t reuse_generation) noexcept;

private:
    class Proxy;

    [[nodiscard]] Cesium3DTilesSelection::TileOcclusionRendererProxy*
    createProxy() override;
    void destroyProxy(
        Cesium3DTilesSelection::TileOcclusionRendererProxy* proxy) override;

    [[nodiscard]] Cesium3DTilesSelection::TileOcclusionState state_for(
        Proxy& proxy) noexcept;
    void note_reset(bool assigned, bool reuse_overflow) noexcept;
    void clear_completed_decisions() noexcept;
    [[nodiscard]] Proxy* find_proxy(std::uint32_t slot) const noexcept;

    std::uint32_t capacity_ = 0;
    std::uint32_t maximum_queries_per_frame_ = 0;
    std::uint32_t maximum_result_age_presented_frames_ = 0;
    std::vector<Proxy*> slots_;
    std::vector<GaussianOcclusionQueryCandidate> queued_queries_;
    std::optional<GaussianOcclusionEvidenceIdentity> expected_evidence_;
    std::uint64_t current_presented_frame_ = 0;
    GaussianOcclusionProxyPoolSnapshot counters_;
    bool fail_next_creation_ = false;
    bool shutdown_complete_ = false;
};

[[nodiscard]] const char* gaussian_occlusion_batch_result_name(
    GaussianOcclusionBatchResult result) noexcept;

} // namespace gdspatial::gaussian
