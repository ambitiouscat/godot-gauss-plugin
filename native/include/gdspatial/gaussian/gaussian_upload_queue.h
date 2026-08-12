#pragma once

#include <gdspatial/gaussian/gaussian_device_arena.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

enum class GaussianUploadQueueResult : std::uint8_t {
    accepted,
    invalid_budget_configuration,
    invalid_request,
    duplicate_upload_id,
    queue_full,
    staging_exceeded,
    unknown_upload,
    cancel_not_allowed,
    invalid_submission_id,
    staging_release_failed,
    arithmetic_overflow,
    stale_priority_generation,
    priority_generation_conflict,
};

// Frozen v3 upload order. The legacy FIFO begin_frame() entry point ignores
// this field, while begin_frame_fair() consumes it as a strict priority tier
// and remains work-conserving inside the aggregate frame allowance.
enum class GaussianUploadPriorityTier : std::uint8_t {
    current_frontier_missing_base,
    covered_replacement_base,
    current_frontier_enhancement,
    approved_ancestor_preload,
};

inline constexpr std::size_t gaussian_upload_priority_tier_count = 4;

struct GaussianUploadRequest final {
    std::string upload_id;
    GaussianArenaPageIdentity page_identity;
    std::uint64_t owner_generation = 0;
    std::uint64_t unaligned_bytes = 0;
    GaussianUploadPriorityTier priority =
        GaussianUploadPriorityTier::current_frontier_missing_base;
    // Zero means unclassified legacy evidence. V3 callers always provide the
    // authoritative Cesium selection generation explicitly; it must never be
    // substituted with the unrelated arena owner generation.
    std::uint64_t priority_generation = 0;
};

struct GaussianUploadFrameSlice final {
    std::string upload_id;
    std::uint64_t source_offset_bytes = 0;
    std::uint64_t slice_bytes = 0;
    bool final_slice = false;
    GaussianUploadPriorityTier priority =
        GaussianUploadPriorityTier::current_frontier_missing_base;
    std::uint64_t queue_age_frames = 0;
};

struct GaussianUploadFrameResult final {
    GaussianUploadQueueResult result =
        GaussianUploadQueueResult::invalid_request;
    std::uint64_t frame_submission_id = 0;
    std::uint64_t submitted_bytes = 0;
    std::vector<GaussianUploadFrameSlice> slices;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianUploadQueueSnapshot final {
    std::uint64_t staging_capacity_bytes = 0;
    std::uint64_t staging_committed_bytes = 0;
    std::uint64_t upload_bytes_per_frame = 0;
    std::uint32_t maximum_pending_uploads = 0;

    std::uint64_t queued_count = 0;
    std::uint64_t queued_bytes = 0;
    std::uint64_t submitted_count = 0;
    std::uint64_t submitted_bytes = 0;
    std::uint64_t completed_total_count = 0;
    std::uint64_t completed_total_bytes = 0;

    std::uint64_t submission_watermark = 0;
    std::uint64_t last_allocated_submission_id = 0;
    std::uint64_t frames_submitted = 0;
    std::uint64_t last_frame_submitted_bytes = 0;
    std::uint64_t peak_frame_submitted_bytes = 0;
    std::uint64_t enqueued_total_count = 0;
    std::uint64_t cancelled_total_count = 0;
    std::uint64_t cancelled_pre_upload_total_count = 0;
    std::uint64_t cancelled_submitted_total_count = 0;
    std::uint64_t cancelled_pending_count = 0;
    std::uint64_t queue_full_rejection_count = 0;
    std::uint64_t staging_rejection_count = 0;
    std::uint64_t scheduling_epoch = 0;
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        queued_count_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        queued_bytes_by_priority{};
    // Pending, non-cancelled queue records only. Submitted and cancelled
    // records have no remaining scheduling age.
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        oldest_queue_age_frames_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        submitted_slice_count_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        starved_frame_count_by_priority{};
    std::uint64_t priority_update_count = 0;
    std::uint64_t stale_priority_update_count = 0;
    std::uint64_t conflicting_priority_update_count = 0;
};

struct GaussianUploadQueueCreation;

[[nodiscard]] GaussianUploadQueueCreation create_gaussian_upload_queue(
    const GaussianRendererBudgetConfig& config,
    GaussianDeviceArena& staging_arena);

class GaussianUploadQueue final {
public:
    ~GaussianUploadQueue();

    GaussianUploadQueue(const GaussianUploadQueue&) = delete;
    GaussianUploadQueue& operator=(const GaussianUploadQueue&) = delete;
    GaussianUploadQueue(GaussianUploadQueue&&) = delete;
    GaussianUploadQueue& operator=(GaussianUploadQueue&&) = delete;

    [[nodiscard]] GaussianUploadQueueResult enqueue(
        const GaussianUploadRequest& request);
    // Rebuilds scheduling priority only from a newer authoritative selection
    // generation. Equal-generation changes fail closed so a generation-bound
    // queue snapshot is immutable and stale camera evidence cannot win.
    [[nodiscard]] GaussianUploadQueueResult update_priority(
        std::string_view upload_id,
        GaussianUploadPriorityTier priority,
        std::uint64_t priority_generation);
    // Pre-upload cancellation releases staging immediately. Cancelling a
    // partially or fully submitted request marks it cancelled; its staging
    // is reclaimed only when the completion watermark covers its last
    // sliced/submitted frame, never earlier.
    [[nodiscard]] GaussianUploadQueueResult cancel(
        std::string_view upload_id);
    // Shutdown drain primitive: logically cancels every queued record
    // (unsubmitted records release staging immediately; partially sliced
    // records mark cancelled and reclaim at the completion watermark).
    // Fully submitted records resolve through complete_up_to as usual.
    [[nodiscard]] std::uint64_t cancel_all_pending();

    // Submits queued bytes in FIFO order, slicing multi-frame requests so
    // the frame never exceeds the configured upload-byte cap.
    [[nodiscard]] GaussianUploadFrameResult begin_frame();
    // Internal scheduling override. The configured upload_bytes_per_frame
    // remains the hard ceiling; a caller may request a smaller positive cap
    // for a specific delivery path without changing the frozen budget.
    [[nodiscard]] GaussianUploadFrameResult begin_frame(
        std::uint64_t requested_cap_bytes);
    // V3 work-conserving fair scheduling: the first pass visits every page
    // that was queued at frame start at most once, advances no page by more
    // than maximum_page_slice_bytes, and may submit several pages up to the
    // aggregate requested/configured frame cap.
    [[nodiscard]] GaussianUploadFrameResult begin_frame_fair(
        std::uint64_t requested_cap_bytes,
        std::uint64_t maximum_page_slice_bytes);
    // Allocates an id from the same monotonic sequence as upload frames for a
    // real RenderingDevice completion marker (for example, page retirement).
    // The caller must submit the marker and later pass its proven completion
    // through complete_up_to().
    [[nodiscard]] std::uint64_t reserve_completion_submission();
    [[nodiscard]] GaussianUploadQueueResult complete_up_to(
        std::uint64_t completed_submission_id);

    [[nodiscard]] GaussianUploadQueueSnapshot snapshot() const noexcept;
    [[nodiscard]] bool empty() const noexcept;

private:
    friend struct GaussianUploadQueueCreation;
    friend GaussianUploadQueueCreation create_gaussian_upload_queue(
        const GaussianRendererBudgetConfig& config,
        GaussianDeviceArena& staging_arena);

    // The queue borrows the device arena. The arena must outlive the queue;
    // all physical staging reservations are owned by that one allocator.
    class Impl;
    explicit GaussianUploadQueue(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

struct GaussianUploadQueueCreation final {
    GaussianUploadQueueResult result =
        GaussianUploadQueueResult::invalid_budget_configuration;
    std::unique_ptr<GaussianUploadQueue> queue;

    [[nodiscard]] bool accepted() const noexcept;
};

[[nodiscard]] GaussianUploadQueueCreation create_gaussian_upload_queue(
    const GaussianRendererBudgetConfig& config,
    GaussianDeviceArena& staging_arena);

[[nodiscard]] std::string_view gaussian_upload_queue_result_name(
    GaussianUploadQueueResult result) noexcept;

[[nodiscard]] std::string_view gaussian_upload_priority_tier_name(
    GaussianUploadPriorityTier priority) noexcept;

[[nodiscard]] bool parse_gaussian_upload_priority_tier(
    std::string_view value,
    GaussianUploadPriorityTier& priority) noexcept;

} // namespace gdspatial::gaussian
