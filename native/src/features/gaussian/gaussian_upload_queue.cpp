#include <gdspatial/gaussian/gaussian_upload_queue.h>

#include <algorithm>
#include <deque>
#include <map>
#include <utility>

namespace gdspatial::gaussian {
namespace {

[[nodiscard]] bool valid_identity(std::string_view value) noexcept {
    if (value.empty() ||
        value.size() > gaussian_device_arena_max_identity_bytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
    });
}

[[nodiscard]] constexpr std::size_t priority_index(
    GaussianUploadPriorityTier priority) noexcept {
    return static_cast<std::size_t>(priority);
}

[[nodiscard]] constexpr bool valid_priority(
    GaussianUploadPriorityTier priority) noexcept {
    return priority_index(priority) < gaussian_upload_priority_tier_count;
}

[[nodiscard]] bool valid_request(const GaussianUploadRequest& request) {
    return valid_identity(request.upload_id) &&
        valid_identity(request.page_identity.content_identity) &&
        valid_identity(request.page_identity.content_hash) &&
        request.page_identity.layout_version != 0 &&
        request.page_identity.shader_version != 0 &&
        request.owner_generation != 0 &&
        request.unaligned_bytes != 0 && valid_priority(request.priority);
}

} // namespace

bool GaussianUploadFrameResult::accepted() const noexcept {
    return result == GaussianUploadQueueResult::accepted;
}

bool GaussianUploadQueueCreation::accepted() const noexcept {
    return result == GaussianUploadQueueResult::accepted &&
        static_cast<bool>(queue);
}

class GaussianUploadQueue::Impl final {
public:
    struct UploadRecord final {
        GaussianUploadRequest request;
        GaussianArenaStagingReservation staging;
        std::uint64_t aligned_bytes = 0;
        std::uint64_t remaining_bytes = 0;
        std::uint64_t submission_id = 0;
        std::uint64_t last_sliced_frame_id = 0;
        std::uint64_t enqueued_scheduling_epoch = 0;
        std::uint64_t last_scheduled_epoch = 0;
        std::uint64_t enqueue_sequence = 0;
        bool cancelled = false;
    };

    Impl(
        GaussianRendererBudgetConfig config,
        GaussianDeviceArena& arena)
        : budget_config(config), staging_arena(&arena) {}

    [[nodiscard]] std::uint64_t pending_count() const noexcept {
        return queued.size() + submitted.size();
    }

    [[nodiscard]] bool contains(std::string_view upload_id) const {
        const auto in_queued = std::any_of(
            queued.begin(),
            queued.end(),
            [&](const UploadRecord& record) {
                return record.request.upload_id == upload_id;
            });
        return in_queued || submitted.count(upload_id) != 0;
    }

    GaussianRendererBudgetConfig budget_config;
    GaussianDeviceArena* staging_arena = nullptr;
    std::deque<UploadRecord> queued;
    std::map<std::string, UploadRecord, std::less<>> submitted;
    std::uint64_t next_submission_id = 1;
    std::uint64_t completion_watermark = 0;
    std::uint64_t completed_total_count = 0;
    std::uint64_t completed_total_bytes = 0;
    std::uint64_t frames_submitted = 0;
    std::uint64_t last_frame_submitted_bytes = 0;
    std::uint64_t peak_frame_submitted_bytes = 0;
    std::uint64_t enqueued_total_count = 0;
    std::uint64_t cancelled_total_count = 0;
    std::uint64_t cancelled_pre_upload_total_count = 0;
    std::uint64_t cancelled_submitted_total_count = 0;
    std::uint64_t queue_full_rejection_count = 0;
    std::uint64_t staging_rejection_count = 0;
    std::uint64_t scheduling_epoch = 0;
    std::uint64_t next_enqueue_sequence = 1;
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        submitted_slice_count_by_priority{};
    std::array<std::uint64_t, gaussian_upload_priority_tier_count>
        starved_frame_count_by_priority{};
    std::uint64_t priority_update_count = 0;
    std::uint64_t stale_priority_update_count = 0;
    std::uint64_t conflicting_priority_update_count = 0;
};

GaussianUploadQueue::GaussianUploadQueue(
    std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}

GaussianUploadQueue::~GaussianUploadQueue() = default;

GaussianUploadQueueResult GaussianUploadQueue::enqueue(
    const GaussianUploadRequest& request) {
    if (!valid_request(request)) {
        return GaussianUploadQueueResult::invalid_request;
    }
    if (impl_->contains(request.upload_id)) {
        return GaussianUploadQueueResult::duplicate_upload_id;
    }
    if (impl_->pending_count() >=
        impl_->budget_config.maximum_pending_uploads) {
        ++impl_->queue_full_rejection_count;
        return GaussianUploadQueueResult::queue_full;
    }
    const GaussianArenaStagingResult staging =
        impl_->staging_arena->allocate_staging(request.unaligned_bytes);
    if (!staging.accepted()) {
        if (staging.result ==
            GaussianDeviceArenaResult::arithmetic_overflow) {
            return GaussianUploadQueueResult::arithmetic_overflow;
        }
        ++impl_->staging_rejection_count;
        return GaussianUploadQueueResult::staging_exceeded;
    }
    Impl::UploadRecord record;
    record.request = request;
    record.staging = staging.reservation;
    record.aligned_bytes = staging.reservation.aligned_bytes;
    record.remaining_bytes = request.unaligned_bytes;
    record.enqueued_scheduling_epoch = impl_->scheduling_epoch;
    record.enqueue_sequence = impl_->next_enqueue_sequence;
    ++impl_->next_enqueue_sequence;
    impl_->queued.push_back(std::move(record));
    ++impl_->enqueued_total_count;
    return GaussianUploadQueueResult::accepted;
}

GaussianUploadQueueResult GaussianUploadQueue::update_priority(
    std::string_view upload_id,
    GaussianUploadPriorityTier priority,
    std::uint64_t priority_generation) {
    if (!valid_identity(upload_id) || !valid_priority(priority) ||
        priority_generation == 0) {
        return GaussianUploadQueueResult::invalid_request;
    }
    for (Impl::UploadRecord& record : impl_->queued) {
        if (record.request.upload_id != upload_id || record.cancelled) {
            continue;
        }
        if (priority_generation < record.request.priority_generation) {
            ++impl_->stale_priority_update_count;
            return GaussianUploadQueueResult::stale_priority_generation;
        }
        if (priority_generation == record.request.priority_generation) {
            if (priority != record.request.priority) {
                ++impl_->conflicting_priority_update_count;
                return GaussianUploadQueueResult::
                    priority_generation_conflict;
            }
            return GaussianUploadQueueResult::accepted;
        }
        if (record.request.priority != priority) {
            // Newer Cesium evidence moves the record into a different fair
            // tier. Its service cursor belongs to the old tier and must not
            // penalize first service among peers in the rebuilt tier.
            record.last_scheduled_epoch = 0;
        }
        record.request.priority = priority;
        record.request.priority_generation = priority_generation;
        ++impl_->priority_update_count;
        return GaussianUploadQueueResult::accepted;
    }
    if (impl_->submitted.count(upload_id) != 0) {
        // Once all bytes are submitted scheduling priority is no longer live;
        // accepting a newer observation would make telemetry claim a queue
        // mutation that cannot occur.
        return GaussianUploadQueueResult::cancel_not_allowed;
    }
    // Cancellation is terminal. A partially sliced record remains in the
    // queue only until its completion watermark can reclaim staging, but it
    // must no longer accept priority mutations.
    for (const Impl::UploadRecord& record : impl_->queued) {
        if (record.request.upload_id == upload_id && record.cancelled) {
            return GaussianUploadQueueResult::cancel_not_allowed;
        }
    }
    return GaussianUploadQueueResult::unknown_upload;
}

GaussianUploadQueueResult GaussianUploadQueue::cancel(
    std::string_view upload_id) {
    if (!valid_identity(upload_id)) {
        return GaussianUploadQueueResult::invalid_request;
    }
    for (auto iterator = impl_->queued.begin();
         iterator != impl_->queued.end();
         ++iterator) {
        if (iterator->request.upload_id != upload_id) {
            continue;
        }
        if (iterator->cancelled) {
            // Logical cancellation is idempotent.
            return GaussianUploadQueueResult::accepted;
        }
        if (iterator->remaining_bytes !=
            iterator->request.unaligned_bytes) {
            // Partial submission: stop future slices. If the completion
            // watermark already covers the last slice, reclaim immediately;
            // otherwise defer until that exact completion arrives.
            if (iterator->last_sliced_frame_id <=
                impl_->completion_watermark) {
                if (impl_->staging_arena->release_staging(
                        iterator->staging.token) !=
                    GaussianDeviceArenaResult::accepted) {
                    return GaussianUploadQueueResult::
                        staging_release_failed;
                }
                impl_->queued.erase(iterator);
                ++impl_->cancelled_submitted_total_count;
                ++impl_->cancelled_total_count;
                return GaussianUploadQueueResult::accepted;
            }
            iterator->cancelled = true;
            ++impl_->cancelled_submitted_total_count;
            ++impl_->cancelled_total_count;
            return GaussianUploadQueueResult::accepted;
        }
        if (impl_->staging_arena->release_staging(
                iterator->staging.token) !=
            GaussianDeviceArenaResult::accepted) {
            return GaussianUploadQueueResult::staging_release_failed;
        }
        impl_->queued.erase(iterator);
        ++impl_->cancelled_pre_upload_total_count;
        ++impl_->cancelled_total_count;
        return GaussianUploadQueueResult::accepted;
    }
    const auto submitted_iterator = impl_->submitted.find(upload_id);
    if (submitted_iterator != impl_->submitted.end()) {
        if (submitted_iterator->second.cancelled) {
            return GaussianUploadQueueResult::accepted;
        }
        submitted_iterator->second.cancelled = true;
        ++impl_->cancelled_submitted_total_count;
        ++impl_->cancelled_total_count;
        return GaussianUploadQueueResult::accepted;
    }
    return GaussianUploadQueueResult::unknown_upload;
}

std::uint64_t GaussianUploadQueue::cancel_all_pending() {
    std::uint64_t cancelled = 0;
    for (auto iterator = impl_->queued.begin();
         iterator != impl_->queued.end();) {
        if (iterator->cancelled) {
            ++iterator;
            continue;
        }
        if (iterator->remaining_bytes ==
            iterator->request.unaligned_bytes) {
            if (impl_->staging_arena->release_staging(
                    iterator->staging.token) !=
                GaussianDeviceArenaResult::accepted) {
                ++iterator;
                continue;
            }
            iterator = impl_->queued.erase(iterator);
            ++impl_->cancelled_pre_upload_total_count;
        } else if (iterator->last_sliced_frame_id <=
                   impl_->completion_watermark) {
            if (impl_->staging_arena->release_staging(
                    iterator->staging.token) !=
                GaussianDeviceArenaResult::accepted) {
                ++iterator;
                continue;
            }
            iterator = impl_->queued.erase(iterator);
            ++impl_->cancelled_submitted_total_count;
        } else {
            iterator->cancelled = true;
            ++impl_->cancelled_submitted_total_count;
            ++iterator;
        }
        ++impl_->cancelled_total_count;
        ++cancelled;
    }
    return cancelled;
}

GaussianUploadFrameResult GaussianUploadQueue::begin_frame() {
    return begin_frame(impl_->budget_config.upload_bytes_per_frame);
}

GaussianUploadFrameResult GaussianUploadQueue::begin_frame(
    std::uint64_t requested_cap_bytes) {
    GaussianUploadFrameResult frame;
    if (requested_cap_bytes == 0) {
        frame.result = GaussianUploadQueueResult::invalid_request;
        return frame;
    }
    frame.result = GaussianUploadQueueResult::accepted;
    if (impl_->queued.empty()) {
        return frame;
    }
    // The submission id is allocated lazily with the first real slice: a
    // frame that only walks cancelled records submits nothing and burns no
    // submission id.
    std::uint64_t frame_id = 0;

    std::uint64_t cap_remaining =
        std::min(
            requested_cap_bytes,
            impl_->budget_config.upload_bytes_per_frame);
    for (auto iterator = impl_->queued.begin();
         iterator != impl_->queued.end() && cap_remaining != 0;) {
        if (iterator->cancelled) {
            ++iterator;
            continue;
        }
        if (frame_id == 0) {
            frame_id = impl_->next_submission_id;
            ++impl_->next_submission_id;
            frame.frame_submission_id = frame_id;
        }
        Impl::UploadRecord& front = *iterator;
        const std::uint64_t source_offset =
            front.request.unaligned_bytes - front.remaining_bytes;
        const std::uint64_t slice =
            std::min(front.remaining_bytes, cap_remaining);
        front.remaining_bytes -= slice;
        cap_remaining -= slice;
        frame.submitted_bytes += slice;
        front.last_sliced_frame_id = frame_id;

        GaussianUploadFrameSlice frame_slice;
        frame_slice.upload_id = front.request.upload_id;
        frame_slice.source_offset_bytes = source_offset;
        frame_slice.slice_bytes = slice;
        frame_slice.final_slice = front.remaining_bytes == 0;
        frame_slice.priority = front.request.priority;
        frame_slice.queue_age_frames = 0;
        frame.slices.push_back(std::move(frame_slice));

        if (front.remaining_bytes == 0) {
            front.submission_id = frame_id;
            const std::string upload_id = front.request.upload_id;
            impl_->submitted.emplace(
                std::move(upload_id), std::move(front));
            iterator = impl_->queued.erase(iterator);
        } else {
            break;
        }
    }

    if (frame.submitted_bytes != 0) {
        ++impl_->frames_submitted;
        impl_->last_frame_submitted_bytes = frame.submitted_bytes;
        impl_->peak_frame_submitted_bytes = std::max(
            impl_->peak_frame_submitted_bytes, frame.submitted_bytes);
    }
    return frame;
}

GaussianUploadFrameResult GaussianUploadQueue::begin_frame_fair(
    std::uint64_t requested_cap_bytes,
    std::uint64_t maximum_page_slice_bytes) {
    GaussianUploadFrameResult frame;
    if (requested_cap_bytes == 0 || maximum_page_slice_bytes == 0) {
        frame.result = GaussianUploadQueueResult::invalid_request;
        return frame;
    }
    frame.result = GaussianUploadQueueResult::accepted;
    if (impl_->queued.empty()) {
        return frame;
    }

    ++impl_->scheduling_epoch;
    const std::uint64_t current_epoch = impl_->scheduling_epoch;
    std::uint64_t cap_remaining = std::min(
        requested_cap_bytes,
        impl_->budget_config.upload_bytes_per_frame);
    std::uint64_t frame_id = 0;
    std::array<bool, gaussian_upload_priority_tier_count> pending_before{};
    std::array<bool, gaussian_upload_priority_tier_count> served{};
    for (const Impl::UploadRecord& record : impl_->queued) {
        if (!record.cancelled) {
            pending_before[priority_index(record.request.priority)] = true;
        }
    }

    // Strict tier order comes from the frozen v3 profile. Within one tier,
    // the least-recently-served/oldest record wins and each record receives at
    // most one bounded slice in this scheduling epoch.
    for (std::size_t tier = 0;
         tier < gaussian_upload_priority_tier_count && cap_remaining != 0;
         ++tier) {
        while (cap_remaining != 0) {
            auto best = impl_->queued.end();
            for (auto iterator = impl_->queued.begin();
                 iterator != impl_->queued.end();
                 ++iterator) {
                if (iterator->cancelled ||
                    priority_index(iterator->request.priority) != tier ||
                    iterator->last_scheduled_epoch == current_epoch) {
                    continue;
                }
                if (best == impl_->queued.end() ||
                    iterator->last_scheduled_epoch <
                        best->last_scheduled_epoch ||
                    (iterator->last_scheduled_epoch ==
                         best->last_scheduled_epoch &&
                     iterator->enqueued_scheduling_epoch <
                         best->enqueued_scheduling_epoch) ||
                    (iterator->last_scheduled_epoch ==
                         best->last_scheduled_epoch &&
                     iterator->enqueued_scheduling_epoch ==
                         best->enqueued_scheduling_epoch &&
                     iterator->enqueue_sequence < best->enqueue_sequence)) {
                    best = iterator;
                }
            }
            if (best == impl_->queued.end()) {
                break;
            }
            if (frame_id == 0) {
                frame_id = impl_->next_submission_id;
                ++impl_->next_submission_id;
                frame.frame_submission_id = frame_id;
            }
            const std::uint64_t source_offset =
                best->request.unaligned_bytes - best->remaining_bytes;
            const std::uint64_t slice = std::min(
                {best->remaining_bytes,
                 cap_remaining,
                 maximum_page_slice_bytes});
            best->remaining_bytes -= slice;
            cap_remaining -= slice;
            frame.submitted_bytes += slice;
            best->last_sliced_frame_id = frame_id;
            best->last_scheduled_epoch = current_epoch;
            served[tier] = true;
            ++impl_->submitted_slice_count_by_priority[tier];

            GaussianUploadFrameSlice frame_slice;
            frame_slice.upload_id = best->request.upload_id;
            frame_slice.source_offset_bytes = source_offset;
            frame_slice.slice_bytes = slice;
            frame_slice.final_slice = best->remaining_bytes == 0;
            frame_slice.priority = best->request.priority;
            frame_slice.queue_age_frames =
                current_epoch - best->enqueued_scheduling_epoch;
            frame.slices.push_back(std::move(frame_slice));

            if (best->remaining_bytes == 0) {
                best->submission_id = frame_id;
                const std::string upload_id = best->request.upload_id;
                Impl::UploadRecord completed = std::move(*best);
                impl_->queued.erase(best);
                impl_->submitted.emplace(upload_id, std::move(completed));
            }
        }
    }
    for (std::size_t tier = 0;
         tier < gaussian_upload_priority_tier_count;
         ++tier) {
        if (pending_before[tier] && !served[tier]) {
            ++impl_->starved_frame_count_by_priority[tier];
        }
    }
    if (frame.submitted_bytes != 0) {
        ++impl_->frames_submitted;
        impl_->last_frame_submitted_bytes = frame.submitted_bytes;
        impl_->peak_frame_submitted_bytes = std::max(
            impl_->peak_frame_submitted_bytes,
            frame.submitted_bytes);
    }
    return frame;
}

std::uint64_t GaussianUploadQueue::reserve_completion_submission() {
    const std::uint64_t submission_id = impl_->next_submission_id;
    ++impl_->next_submission_id;
    return submission_id;
}

GaussianUploadQueueResult GaussianUploadQueue::complete_up_to(
    std::uint64_t completed_submission_id) {
    if (completed_submission_id == 0 ||
        completed_submission_id < impl_->completion_watermark) {
        return GaussianUploadQueueResult::invalid_submission_id;
    }
    impl_->completion_watermark = completed_submission_id;
    for (auto iterator = impl_->queued.begin();
         iterator != impl_->queued.end();) {
        if (iterator->cancelled &&
            iterator->last_sliced_frame_id <= completed_submission_id) {
            if (impl_->staging_arena->release_staging(
                    iterator->staging.token) !=
                GaussianDeviceArenaResult::accepted) {
                return GaussianUploadQueueResult::staging_release_failed;
            }
            iterator = impl_->queued.erase(iterator);
        } else {
            ++iterator;
        }
    }
    for (auto iterator = impl_->submitted.begin();
         iterator != impl_->submitted.end();) {
        if (iterator->second.submission_id > completed_submission_id) {
            ++iterator;
            continue;
        }
        if (impl_->staging_arena->release_staging(
                iterator->second.staging.token) !=
            GaussianDeviceArenaResult::accepted) {
            return GaussianUploadQueueResult::staging_release_failed;
        }
        if (iterator->second.cancelled) {
            // Cancelled submissions reclaim physically but never complete
            // successfully.
            iterator = impl_->submitted.erase(iterator);
            continue;
        }
        impl_->completed_total_bytes +=
            iterator->second.request.unaligned_bytes;
        ++impl_->completed_total_count;
        iterator = impl_->submitted.erase(iterator);
    }
    return GaussianUploadQueueResult::accepted;
}

GaussianUploadQueueSnapshot GaussianUploadQueue::snapshot() const noexcept {
    GaussianUploadQueueSnapshot state;
    const GaussianDeviceArenaSnapshot arena =
        impl_->staging_arena->snapshot();
    state.staging_capacity_bytes = arena.staging_capacity_bytes;
    state.staging_committed_bytes = arena.staging_committed_bytes;
    state.upload_bytes_per_frame =
        impl_->budget_config.upload_bytes_per_frame;
    state.maximum_pending_uploads =
        impl_->budget_config.maximum_pending_uploads;
    state.queued_count = impl_->queued.size();
    for (const auto& record : impl_->queued) {
        state.queued_bytes += record.remaining_bytes;
    }
    state.submitted_count = impl_->submitted.size();
    for (const auto& [id, record] : impl_->submitted) {
        state.submitted_bytes += record.request.unaligned_bytes;
    }
    state.completed_total_count = impl_->completed_total_count;
    state.completed_total_bytes = impl_->completed_total_bytes;
    state.submission_watermark = impl_->completion_watermark;
    state.last_allocated_submission_id = impl_->next_submission_id - 1;
    state.frames_submitted = impl_->frames_submitted;
    state.last_frame_submitted_bytes = impl_->last_frame_submitted_bytes;
    state.peak_frame_submitted_bytes = impl_->peak_frame_submitted_bytes;
    state.enqueued_total_count = impl_->enqueued_total_count;
    state.cancelled_total_count = impl_->cancelled_total_count;
    state.cancelled_pre_upload_total_count =
        impl_->cancelled_pre_upload_total_count;
    state.cancelled_submitted_total_count =
        impl_->cancelled_submitted_total_count;
    for (const auto& record : impl_->queued) {
        if (record.cancelled) {
            ++state.cancelled_pending_count;
        }
    }
    for (const auto& [id, record] : impl_->submitted) {
        if (record.cancelled) {
            ++state.cancelled_pending_count;
        }
    }
    state.queue_full_rejection_count = impl_->queue_full_rejection_count;
    state.staging_rejection_count = impl_->staging_rejection_count;
    state.scheduling_epoch = impl_->scheduling_epoch;
    for (const Impl::UploadRecord& record : impl_->queued) {
        if (record.cancelled) {
            continue;
        }
        const std::size_t tier = priority_index(record.request.priority);
        ++state.queued_count_by_priority[tier];
        state.queued_bytes_by_priority[tier] += record.remaining_bytes;
        state.oldest_queue_age_frames_by_priority[tier] = std::max(
            state.oldest_queue_age_frames_by_priority[tier],
            impl_->scheduling_epoch - record.enqueued_scheduling_epoch);
    }
    state.submitted_slice_count_by_priority =
        impl_->submitted_slice_count_by_priority;
    state.starved_frame_count_by_priority =
        impl_->starved_frame_count_by_priority;
    state.priority_update_count = impl_->priority_update_count;
    state.stale_priority_update_count =
        impl_->stale_priority_update_count;
    state.conflicting_priority_update_count =
        impl_->conflicting_priority_update_count;
    return state;
}

bool GaussianUploadQueue::empty() const noexcept {
    return impl_->queued.empty() && impl_->submitted.empty();
}

GaussianUploadQueueCreation create_gaussian_upload_queue(
    const GaussianRendererBudgetConfig& config,
    GaussianDeviceArena& staging_arena) {
    GaussianUploadQueueCreation creation;
    if (validate_gaussian_renderer_budget(config) !=
            GaussianRendererBudgetResult::accepted ||
        config.staging_bytes != staging_arena.budget().staging_bytes ||
        config.allocation_alignment_bytes !=
            staging_arena.budget().allocation_alignment_bytes) {
        creation.result =
            GaussianUploadQueueResult::invalid_budget_configuration;
        return creation;
    }
    creation.queue = std::unique_ptr<GaussianUploadQueue>(
        new GaussianUploadQueue(
            std::make_unique<GaussianUploadQueue::Impl>(
                config, staging_arena)));
    creation.result = GaussianUploadQueueResult::accepted;
    return creation;
}

std::string_view gaussian_upload_queue_result_name(
    GaussianUploadQueueResult result) noexcept {
    switch (result) {
        case GaussianUploadQueueResult::accepted:
            return "ACCEPTED";
        case GaussianUploadQueueResult::invalid_budget_configuration:
            return "INVALID_BUDGET_CONFIGURATION";
        case GaussianUploadQueueResult::invalid_request:
            return "INVALID_REQUEST";
        case GaussianUploadQueueResult::duplicate_upload_id:
            return "DUPLICATE_UPLOAD_ID";
        case GaussianUploadQueueResult::queue_full:
            return "QUEUE_FULL";
        case GaussianUploadQueueResult::staging_exceeded:
            return "STAGING_EXCEEDED";
        case GaussianUploadQueueResult::unknown_upload:
            return "UNKNOWN_UPLOAD";
        case GaussianUploadQueueResult::cancel_not_allowed:
            return "CANCEL_NOT_ALLOWED";
        case GaussianUploadQueueResult::invalid_submission_id:
            return "INVALID_SUBMISSION_ID";
        case GaussianUploadQueueResult::staging_release_failed:
            return "STAGING_RELEASE_FAILED";
        case GaussianUploadQueueResult::arithmetic_overflow:
            return "ARITHMETIC_OVERFLOW";
        case GaussianUploadQueueResult::stale_priority_generation:
            return "STALE_PRIORITY_GENERATION";
        case GaussianUploadQueueResult::priority_generation_conflict:
            return "PRIORITY_GENERATION_CONFLICT";
    }
    return "UNKNOWN";
}

std::string_view gaussian_upload_priority_tier_name(
    GaussianUploadPriorityTier priority) noexcept {
    switch (priority) {
        case GaussianUploadPriorityTier::current_frontier_missing_base:
            return "current_frontier_missing_base";
        case GaussianUploadPriorityTier::covered_replacement_base:
            return "covered_replacement_base";
        case GaussianUploadPriorityTier::current_frontier_enhancement:
            return "current_frontier_enhancement";
        case GaussianUploadPriorityTier::approved_ancestor_preload:
            return "approved_ancestor_preload";
    }
    return "unknown";
}

bool parse_gaussian_upload_priority_tier(
    std::string_view value,
    GaussianUploadPriorityTier& priority) noexcept {
    for (std::size_t index = 0;
         index < gaussian_upload_priority_tier_count;
         ++index) {
        const auto candidate = static_cast<GaussianUploadPriorityTier>(index);
        if (gaussian_upload_priority_tier_name(candidate) == value) {
            priority = candidate;
            return true;
        }
    }
    return false;
}

} // namespace gdspatial::gaussian
