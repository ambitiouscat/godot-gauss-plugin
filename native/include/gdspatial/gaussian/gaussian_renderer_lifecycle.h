#pragma once

#include <gdspatial/gaussian/gaussian_device_arena.h>
#include <gdspatial/gaussian/gaussian_readiness_tracker.h>
#include <gdspatial/gaussian/gaussian_upload_queue.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

enum class GaussianLifecyclePhase : std::uint8_t {
    running,
    draining,
    retired,
    destroyed,
};

enum class GaussianLifecycleResult : std::uint8_t {
    accepted,
    invalid_budget_configuration,
    shutting_down,
    invalid_transition,
    identity_mismatch,
    completion_pending,
    component_failure,
};

struct GaussianLifecycleAdmissionResult final {
    GaussianLifecycleResult lifecycle = GaussianLifecycleResult::accepted;
    GaussianArenaAdmissionResult admission;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianLifecycleEnqueueResult final {
    GaussianLifecycleResult lifecycle = GaussianLifecycleResult::accepted;
    GaussianUploadQueueResult enqueue =
        GaussianUploadQueueResult::invalid_request;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianLifecycleRecordResult final {
    GaussianLifecycleResult lifecycle = GaussianLifecycleResult::accepted;
    GaussianReadinessResult record = GaussianReadinessResult::invalid_identity;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianLifecycleCompletionResult final {
    GaussianLifecycleResult lifecycle = GaussianLifecycleResult::accepted;
    GaussianDeviceArenaResult arena = GaussianDeviceArenaResult::accepted;
    GaussianUploadQueueResult queue =
        GaussianUploadQueueResult::accepted;
    GaussianReadinessResult readiness = GaussianReadinessResult::accepted;
    std::uint64_t arena_freed_pages = 0;
    std::uint64_t readiness_publications = 0;
    std::vector<GaussianReadinessPublication> publications;

    [[nodiscard]] bool accepted() const noexcept;
};

// Live gauges only; cumulative counters are stable history and are not
// part of the declared terminal-zero baseline.
struct GaussianLifecycleSnapshot final {
    GaussianLifecyclePhase phase = GaussianLifecyclePhase::running;
    bool drained = false;

    std::uint64_t active_pages = 0;
    std::uint64_t quarantined_pages = 0;
    std::uint64_t active_bytes = 0;
    std::uint64_t quarantined_bytes = 0;
    std::uint64_t reference_count = 0;
    std::uint64_t resident_capacity_bytes = 0;
    std::uint64_t total_free_bytes = 0;
    std::uint64_t largest_free_block_bytes = 0;
    std::uint64_t free_block_count = 0;
    std::uint32_t allocation_alignment_bytes = 0;
    std::uint32_t external_fragmentation_ratio_scaled = 0;
    std::uint32_t external_fragmentation_ratio_limit_scaled = 0;
    std::uint64_t fragmentation_threshold_breach_count = 0;
    bool fragmentation_threshold_breached = false;
    std::uint64_t allocation_count = 0;
    std::uint64_t budget_rejection_count = 0;
    std::uint64_t fragmented_rejection_count = 0;

    std::uint64_t staging_committed_bytes = 0;
    std::uint64_t staging_peak_bytes = 0;
    std::uint64_t queued_count = 0;
    std::uint64_t submitted_count = 0;
    std::uint64_t cancelled_pending_count = 0;
    std::uint64_t upload_bytes_per_frame = 0;
    std::uint64_t upload_frames_submitted = 0;
    std::uint64_t upload_last_frame_submitted_bytes = 0;
    std::uint64_t upload_peak_frame_submitted_bytes = 0;
    std::uint64_t completion_watermark = 0;
    std::uint64_t upload_scheduling_epoch = 0;
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        queued_upload_count_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        queued_upload_bytes_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        oldest_queue_age_frames_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        submitted_slice_count_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        starved_frame_count_by_priority{};
    std::uint64_t upload_priority_update_count = 0;
    std::uint64_t stale_upload_priority_update_count = 0;
    std::uint64_t conflicting_upload_priority_update_count = 0;

    std::uint64_t pending_readiness = 0;
    std::uint64_t retained_readiness_records = 0;
    std::uint64_t upload_binding_count = 0;

    [[nodiscard]] bool terminal_zero() const noexcept;
};

struct GaussianRendererLifecycleCreation;

[[nodiscard]] GaussianRendererLifecycleCreation
    create_gaussian_renderer_lifecycle(
        std::string device_identity,
        const GaussianRendererBudgetConfig& config);

// Ordered shutdown coordinator (frozen lifecycle order): reject new
// admission, invalidate owners/generations, drain and resolve
// submissions, retire pages after completion, then destroy.
class GaussianRendererLifecycle final {
public:
    ~GaussianRendererLifecycle();

    GaussianRendererLifecycle(const GaussianRendererLifecycle&) = delete;
    GaussianRendererLifecycle& operator=(const GaussianRendererLifecycle&) =
        delete;
    GaussianRendererLifecycle(GaussianRendererLifecycle&&) = delete;
    GaussianRendererLifecycle& operator=(GaussianRendererLifecycle&&) =
        delete;

    [[nodiscard]] GaussianLifecycleAdmissionResult admit_page(
        const GaussianArenaPageDefinition& definition);
    [[nodiscard]] GaussianArenaGroupPreflightResult preflight_pages(
        const std::vector<GaussianArenaPageDefinition>& definitions);
    [[nodiscard]] GaussianLifecycleEnqueueResult enqueue_upload(
        const GaussianUploadRequest& request);
    [[nodiscard]] GaussianUploadQueueResult update_upload_priority(
        std::string_view upload_id,
        GaussianUploadPriorityTier priority,
        std::uint64_t priority_generation);
    [[nodiscard]] GaussianLifecycleRecordResult record_readiness(
        const GaussianReadinessSubmission& submission);
    // Frames are ungated: after the drain the queue is empty, so pumping
    // frames is a natural no-op.
    [[nodiscard]] GaussianUploadFrameResult begin_frame();
    [[nodiscard]] GaussianUploadFrameResult begin_frame(
        std::uint64_t requested_cap_bytes,
        std::uint64_t maximum_page_slice_bytes = 0);
    // Reserves a completion marker from the upload queue's submission
    // sequence so upload, render-use retirement and completion watermarks
    // cannot diverge into independent id domains.
    [[nodiscard]] std::uint64_t reserve_completion_submission();
    [[nodiscard]] GaussianLifecycleResult retire_page(
        const std::shared_ptr<const GaussianArenaPageHandle>& handle,
        std::uint64_t last_gpu_submission_id);
    [[nodiscard]] GaussianLifecycleResult discard_unsubmitted_page(
        const std::shared_ptr<const GaussianArenaPageHandle>& handle);
    [[nodiscard]] GaussianLifecycleResult cancel_page_uploads(
        const std::shared_ptr<const GaussianArenaPageHandle>& handle);
    // One completion watermark fans out to arena retirement, upload
    // staging release and readiness publication (running/draining only).
    [[nodiscard]] GaussianLifecycleCompletionResult complete_up_to(
        std::uint64_t completed_submission_id);

    [[nodiscard]] GaussianLifecycleResult begin_shutdown();
    // Invalidates/cancels logical work and reports completion_pending while
    // real GPU submissions remain unresolved. Only complete_up_to(), called
    // by the RenderingDevice completion ingress, advances physical safety.
    [[nodiscard]] GaussianLifecycleResult drain();
    [[nodiscard]] GaussianLifecycleResult retire_pages();
    [[nodiscard]] GaussianLifecycleResult destroy();

    [[nodiscard]] GaussianLifecyclePhase phase() const noexcept;
    [[nodiscard]] GaussianLifecycleSnapshot snapshot() const noexcept;

private:
    friend struct GaussianRendererLifecycleCreation;
    friend GaussianRendererLifecycleCreation
        create_gaussian_renderer_lifecycle(
            std::string device_identity,
            const GaussianRendererBudgetConfig& config);

    class Impl;
    explicit GaussianRendererLifecycle(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

struct GaussianRendererLifecycleCreation final {
    GaussianLifecycleResult result =
        GaussianLifecycleResult::invalid_budget_configuration;
    std::unique_ptr<GaussianRendererLifecycle> lifecycle;

    [[nodiscard]] bool accepted() const noexcept;
};

[[nodiscard]] GaussianRendererLifecycleCreation
    create_gaussian_renderer_lifecycle(
        std::string device_identity,
        const GaussianRendererBudgetConfig& config);

[[nodiscard]] std::string_view gaussian_lifecycle_result_name(
    GaussianLifecycleResult result) noexcept;

[[nodiscard]] std::string_view gaussian_lifecycle_phase_name(
    GaussianLifecyclePhase phase) noexcept;

} // namespace gdspatial::gaussian
