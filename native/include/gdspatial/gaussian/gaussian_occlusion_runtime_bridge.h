#pragma once

#include <gdspatial/gaussian/gaussian_occlusion_proxy_pool.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace gdspatial::gaussian {

// Immutable identity of the previous fully completed target that the
// compositor has actually selected for presentation. The render-side producer
// may publish this record from another thread; only the Cesium/main thread may
// apply it to the proxy pool.
struct GaussianOcclusionPresentedEvidence final {
    GaussianOcclusionEvidenceIdentity evidence;
    std::uint64_t presented_frame = 0;

    [[nodiscard]] bool valid() const noexcept {
        return evidence.valid() && presented_frame != 0;
    }

    [[nodiscard]] bool operator==(
        const GaussianOcclusionPresentedEvidence&) const = default;
};

struct GaussianOcclusionQueryBatch final {
    std::uint32_t batch_serial = 0;
    GaussianOcclusionPresentedEvidence source;
    std::vector<GaussianOcclusionQueryCandidate> queries;
};

struct GaussianOcclusionCompletedBatch final {
    std::uint32_t batch_serial = 0;
    std::vector<GaussianOcclusionCompletedDecision> decisions;
};

enum class GaussianOcclusionRuntimeBridgeResult : std::uint8_t {
    accepted = 0,
    no_queries,
    no_completed_batches,
    invalid_configuration,
    invalid_batch,
    stale_identity,
    duplicate_batch,
    batch_not_found,
    pending_capacity_denied,
    main_thread_capacity_deferred,
    counter_overflow,
    device_unavailable,
    shutting_down,
    drain_pending,
    drained,
};

struct GaussianOcclusionMainThreadIngestion final {
    GaussianOcclusionRuntimeBridgeResult result =
        GaussianOcclusionRuntimeBridgeResult::no_completed_batches;
    std::uint32_t batches = 0;
    std::uint32_t results = 0;
    std::uint32_t rejected_batches = 0;
};

struct GaussianOcclusionRuntimeBridgeSnapshot final {
    std::uint32_t maximum_pending_result_batches = 0;
    std::uint32_t maximum_main_thread_results_per_frame = 0;
    std::uint32_t queued_query_batches = 0;
    std::uint32_t in_flight_batches = 0;
    std::uint32_t staged_completion_batches = 0;
    std::uint32_t occupied_batch_slots = 0;
    std::uint32_t last_issued_batch_serial = 0;
    std::uint64_t query_candidates = 0;
    std::uint64_t query_batches_queued = 0;
    std::uint64_t query_batches_acquired = 0;
    std::uint64_t completed_batches_staged = 0;
    std::uint64_t completed_batches_ingested = 0;
    std::uint64_t completed_results_ingested = 0;
    std::uint64_t pending_capacity_denied = 0;
    std::uint64_t main_thread_capacity_deferred = 0;
    std::uint64_t rejected_batches = 0;
    std::uint64_t stale_batches = 0;
    std::uint64_t suppressed_batches = 0;
    std::uint64_t invalidation_count = 0;
    std::uint64_t device_unavailable_count = 0;
    std::uint64_t shutdown_count = 0;
    bool configured = false;
    bool accepting_queries = false;
    bool expected_evidence_available = false;
    bool device_available = true;
    bool shutdown_started = false;
    bool render_thread_drain_confirmed = false;
    bool pool_shutdown = false;
    bool safe_to_destroy = false;
};

// Bounded cross-thread handoff between one tileset-owned Cesium proxy pool and
// the Gaussian render/device lane. The bridge never traverses Cesium, computes
// SSE, requests content or writes through a proxy from a callback. Query and
// result slots stay occupied from render admission until main-thread
// ingestion, enforcing the approved shared pending-batch ceiling.
class GaussianOcclusionRuntimeBridge final {
public:
    GaussianOcclusionRuntimeBridge(
        std::shared_ptr<GaussianOcclusionProxyPool> proxy_pool,
        std::uint32_t tileset_generation,
        std::uint32_t occlusion_policy_identity,
        std::uint32_t maximum_pending_result_batches,
        std::uint32_t maximum_main_thread_results_per_frame);

    GaussianOcclusionRuntimeBridge(
        const GaussianOcclusionRuntimeBridge&) = delete;
    GaussianOcclusionRuntimeBridge& operator=(
        const GaussianOcclusionRuntimeBridge&) = delete;

    // Cesium/main thread only. Applying a changed, absent or ambiguous target
    // invalidates every old public decision before traversal. Completed
    // callback batches are ingested atomically only after the new expected
    // identity is installed.
    [[nodiscard]] GaussianOcclusionMainThreadIngestion begin_main_frame(
        const std::optional<GaussianOcclusionPresentedEvidence>& source,
        std::uint32_t active_authoritative_view_count,
        std::uint64_t current_presented_frame) noexcept;

    // Cesium/main thread only, after traversal. Takes only candidates that the
    // pinned Cesium proxy contract requested while refining this frame.
    [[nodiscard]] GaussianOcclusionRuntimeBridgeResult
    collect_query_candidates();

    // Render thread only. Returns the oldest immutable queued batch and keeps
    // its bounded slot occupied until a completion, failure or drain arrives.
    [[nodiscard]] std::optional<GaussianOcclusionQueryBatch>
    acquire_query_batch() noexcept;

    // Render callback only. The whole batch is checked against its immutable
    // query set before it becomes visible to the main thread. No partial
    // result is ever staged.
    [[nodiscard]] GaussianOcclusionRuntimeBridgeResult
    stage_completed_batch(GaussianOcclusionCompletedBatch batch) noexcept;

    // Render/device lane. Request failure or device loss retires the exact
    // occupied slot without publishing a decision. Device loss latches until
    // this load is destroyed.
    [[nodiscard]] GaussianOcclusionRuntimeBridgeResult fail_batch(
        std::uint32_t batch_serial,
        bool device_unavailable) noexcept;

    // Cesium/main thread begins teardown before destroying the tileset.
    void begin_shutdown() noexcept;
    // Called only after a later render-thread barrier proves that no callback
    // can still arrive. It is deliberately separate from begin_shutdown so
    // teardown never substitutes an arbitrary frame delay for completion.
    void confirm_render_thread_drain() noexcept;
    // Cesium/main thread, after the tileset has released proxy mappings.
    [[nodiscard]] GaussianOcclusionRuntimeBridgeResult
    finish_shutdown() noexcept;

    [[nodiscard]] GaussianOcclusionRuntimeBridgeSnapshot snapshot()
        const noexcept;

private:
    enum class SlotPhase : std::uint8_t {
        free = 0,
        queued,
        in_flight,
        staged,
        ingesting,
    };

    struct BatchSlot final {
        SlotPhase phase = SlotPhase::free;
        bool publish_allowed = false;
        GaussianOcclusionQueryBatch query;
        GaussianOcclusionCompletedBatch completion;
    };

    [[nodiscard]] GaussianOcclusionMainThreadIngestion
    ingest_completed_batches() noexcept;
    void invalidate_locked() noexcept;
    void suppress_stale_slots_locked() noexcept;
    void clear_slot_locked(BatchSlot& slot) noexcept;
    [[nodiscard]] BatchSlot* find_slot_locked(
        std::uint32_t batch_serial) noexcept;
    [[nodiscard]] const BatchSlot* find_slot_locked(
        std::uint32_t batch_serial) const noexcept;
    [[nodiscard]] bool completion_matches_query_locked(
        const BatchSlot& slot,
        const GaussianOcclusionCompletedBatch& batch) const noexcept;
    [[nodiscard]] GaussianOcclusionRuntimeBridgeSnapshot
    snapshot_locked() const noexcept;

    std::shared_ptr<GaussianOcclusionProxyPool> proxy_pool_;
    std::uint32_t tileset_generation_ = 0;
    std::uint32_t occlusion_policy_identity_ = 0;
    std::uint32_t maximum_pending_result_batches_ = 0;
    std::uint32_t maximum_main_thread_results_per_frame_ = 0;
    mutable std::mutex mutex_;
    std::array<
        BatchSlot,
        gaussian_occlusion_maximum_pending_result_batches>
        slots_{};
    std::optional<GaussianOcclusionPresentedEvidence> expected_source_;
    std::uint32_t next_batch_serial_ = 1;
    GaussianOcclusionRuntimeBridgeSnapshot counters_;
    bool configured_ = false;
    bool accepting_queries_ = false;
    bool device_available_ = true;
    bool shutdown_started_ = false;
    bool render_thread_drain_confirmed_ = false;
    bool pool_shutdown_ = false;
};

[[nodiscard]] const char* gaussian_occlusion_runtime_bridge_result_name(
    GaussianOcclusionRuntimeBridgeResult result) noexcept;

} // namespace gdspatial::gaussian
