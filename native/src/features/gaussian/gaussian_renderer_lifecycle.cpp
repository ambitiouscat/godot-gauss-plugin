#include <gdspatial/gaussian/gaussian_renderer_lifecycle.h>

#include <algorithm>
#include <map>
#include <utility>

namespace gdspatial::gaussian {

bool GaussianLifecycleAdmissionResult::accepted() const noexcept {
    return lifecycle == GaussianLifecycleResult::accepted &&
        admission.accepted();
}

bool GaussianLifecycleEnqueueResult::accepted() const noexcept {
    return lifecycle == GaussianLifecycleResult::accepted &&
        enqueue == GaussianUploadQueueResult::accepted;
}

bool GaussianLifecycleRecordResult::accepted() const noexcept {
    return lifecycle == GaussianLifecycleResult::accepted &&
        record == GaussianReadinessResult::accepted;
}

bool GaussianLifecycleCompletionResult::accepted() const noexcept {
    return lifecycle == GaussianLifecycleResult::accepted &&
        arena == GaussianDeviceArenaResult::accepted &&
        queue == GaussianUploadQueueResult::accepted &&
        readiness == GaussianReadinessResult::accepted;
}

bool GaussianLifecycleSnapshot::terminal_zero() const noexcept {
    return active_pages == 0 && quarantined_pages == 0 &&
        active_bytes == 0 && quarantined_bytes == 0 &&
        reference_count == 0 && staging_committed_bytes == 0 &&
        queued_count == 0 && submitted_count == 0 &&
        cancelled_pending_count == 0 && pending_readiness == 0 &&
        retained_readiness_records == 0 && upload_binding_count == 0;
}

bool GaussianRendererLifecycleCreation::accepted() const noexcept {
    return result == GaussianLifecycleResult::accepted &&
        static_cast<bool>(lifecycle);
}

class GaussianRendererLifecycle::Impl final {
public:
    struct UploadBinding final {
        GaussianArenaPageIdentity page_identity;
        std::uint64_t page_generation = 0;
        std::uint64_t final_submission_id = 0;
        bool readiness_recorded = false;
    };

    std::unique_ptr<GaussianDeviceArena> arena;
    std::unique_ptr<GaussianUploadQueue> queue;
    GaussianReadinessTracker tracker;
    std::map<std::string, UploadBinding, std::less<>> upload_bindings;
    GaussianLifecyclePhase phase = GaussianLifecyclePhase::running;
    bool drained = false;
    std::uint64_t final_watermark = 0;
};

GaussianRendererLifecycle::GaussianRendererLifecycle(
    std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}

GaussianRendererLifecycle::~GaussianRendererLifecycle() = default;

GaussianLifecycleAdmissionResult GaussianRendererLifecycle::admit_page(
    const GaussianArenaPageDefinition& definition) {
    GaussianLifecycleAdmissionResult outcome;
    if (impl_->phase != GaussianLifecyclePhase::running) {
        outcome.lifecycle = GaussianLifecycleResult::shutting_down;
        return outcome;
    }
    outcome.admission = impl_->arena->admit_page(definition);
    return outcome;
}

GaussianArenaGroupPreflightResult
GaussianRendererLifecycle::preflight_pages(
    const std::vector<GaussianArenaPageDefinition>& definitions) {
    if (impl_->phase != GaussianLifecyclePhase::running) {
        GaussianArenaGroupPreflightResult outcome;
        outcome.result =
            GaussianDeviceArenaResult::invalid_page_definition;
        return outcome;
    }
    return impl_->arena->preflight_pages(definitions);
}

GaussianLifecycleEnqueueResult GaussianRendererLifecycle::enqueue_upload(
    const GaussianUploadRequest& request) {
    GaussianLifecycleEnqueueResult outcome;
    if (impl_->phase != GaussianLifecyclePhase::running) {
        outcome.lifecycle = GaussianLifecycleResult::shutting_down;
        return outcome;
    }
    const GaussianArenaPageSnapshot page =
        impl_->arena->page_snapshot(request.page_identity);
    if (!page.found || page.state != GaussianArenaPageState::active ||
        !page.handle ||
        page.handle->generation() != request.owner_generation ||
        page.unaligned_bytes != request.unaligned_bytes ||
        page.handle->identity().layout_version !=
            request.page_identity.layout_version ||
        page.handle->identity().shader_version !=
            request.page_identity.shader_version) {
        outcome.lifecycle = GaussianLifecycleResult::identity_mismatch;
        return outcome;
    }
    const auto page_already_bound = std::any_of(
        impl_->upload_bindings.begin(),
        impl_->upload_bindings.end(),
        [&](const auto& entry) {
            return entry.second.page_identity == request.page_identity;
        });
    if (page_already_bound) {
        outcome.lifecycle = GaussianLifecycleResult::identity_mismatch;
        return outcome;
    }
    outcome.enqueue = impl_->queue->enqueue(request);
    if (outcome.enqueue == GaussianUploadQueueResult::accepted) {
        Impl::UploadBinding binding;
        binding.page_identity = request.page_identity;
        binding.page_generation = request.owner_generation;
        impl_->upload_bindings.emplace(request.upload_id, std::move(binding));
    }
    return outcome;
}

GaussianUploadQueueResult GaussianRendererLifecycle::update_upload_priority(
    std::string_view upload_id,
    GaussianUploadPriorityTier priority,
    std::uint64_t priority_generation) {
    if (!impl_ || impl_->phase != GaussianLifecyclePhase::running) {
        return GaussianUploadQueueResult::cancel_not_allowed;
    }
    return impl_->queue->update_priority(
        upload_id, priority, priority_generation);
}

GaussianLifecycleRecordResult GaussianRendererLifecycle::record_readiness(
    const GaussianReadinessSubmission& submission) {
    GaussianLifecycleRecordResult outcome;
    if (impl_->phase != GaussianLifecyclePhase::running) {
        outcome.lifecycle = GaussianLifecycleResult::shutting_down;
        return outcome;
    }
    const auto binding = impl_->upload_bindings.find(submission.owner_id);
    if (binding == impl_->upload_bindings.end() ||
        binding->second.page_generation != submission.owner_generation ||
        binding->second.page_identity.layout_version !=
            submission.layout_version ||
        binding->second.final_submission_id == 0 ||
        binding->second.final_submission_id != submission.submission_id ||
        binding->second.readiness_recorded) {
        outcome.lifecycle = GaussianLifecycleResult::identity_mismatch;
        return outcome;
    }
    outcome.record = impl_->tracker.record_submission(submission);
    if (outcome.record == GaussianReadinessResult::accepted) {
        binding->second.readiness_recorded = true;
    }
    return outcome;
}

GaussianUploadFrameResult GaussianRendererLifecycle::begin_frame() {
    return begin_frame(
        impl_->queue->snapshot().upload_bytes_per_frame,
        0);
}

GaussianUploadFrameResult GaussianRendererLifecycle::begin_frame(
    std::uint64_t requested_cap_bytes,
    std::uint64_t maximum_page_slice_bytes) {
    GaussianUploadFrameResult frame = maximum_page_slice_bytes == 0
        ? impl_->queue->begin_frame(requested_cap_bytes)
        : impl_->queue->begin_frame_fair(
              requested_cap_bytes,
              maximum_page_slice_bytes);
    if (!frame.accepted()) {
        return frame;
    }
    for (const GaussianUploadFrameSlice& slice : frame.slices) {
        if (!slice.final_slice) {
            continue;
        }
        const auto binding = impl_->upload_bindings.find(slice.upload_id);
        if (binding != impl_->upload_bindings.end()) {
            binding->second.final_submission_id =
                frame.frame_submission_id;
        }
    }
    return frame;
}

std::uint64_t
GaussianRendererLifecycle::reserve_completion_submission() {
    if (impl_->phase != GaussianLifecyclePhase::running) {
        return 0;
    }
    return impl_->queue->reserve_completion_submission();
}

GaussianLifecycleResult GaussianRendererLifecycle::retire_page(
    const std::shared_ptr<const GaussianArenaPageHandle>& handle,
    std::uint64_t last_gpu_submission_id) {
    if (impl_->phase != GaussianLifecyclePhase::running || !handle ||
        last_gpu_submission_id == 0) {
        return GaussianLifecycleResult::invalid_transition;
    }
    const GaussianDeviceArenaResult retired =
        impl_->arena->retire_page(handle, last_gpu_submission_id);
    return retired == GaussianDeviceArenaResult::accepted
        ? GaussianLifecycleResult::accepted
        : GaussianLifecycleResult::component_failure;
}

GaussianLifecycleResult
GaussianRendererLifecycle::discard_unsubmitted_page(
    const std::shared_ptr<const GaussianArenaPageHandle>& handle) {
    if (impl_->phase != GaussianLifecyclePhase::running || !handle) {
        return GaussianLifecycleResult::invalid_transition;
    }
    const GaussianDeviceArenaResult discarded =
        impl_->arena->discard_unsubmitted_page(handle);
    return discarded == GaussianDeviceArenaResult::accepted
        ? GaussianLifecycleResult::accepted
        : GaussianLifecycleResult::component_failure;
}

GaussianLifecycleResult
GaussianRendererLifecycle::cancel_page_uploads(
    const std::shared_ptr<const GaussianArenaPageHandle>& handle) {
    if (impl_->phase != GaussianLifecyclePhase::running || !handle) {
        return GaussianLifecycleResult::invalid_transition;
    }
    for (auto iterator = impl_->upload_bindings.begin();
         iterator != impl_->upload_bindings.end();) {
        Impl::UploadBinding& binding = iterator->second;
        if (binding.page_identity != handle->identity() ||
            binding.page_generation != handle->generation()) {
            ++iterator;
            continue;
        }
        const GaussianUploadQueueResult cancelled =
            impl_->queue->cancel(iterator->first);
        if (cancelled != GaussianUploadQueueResult::accepted) {
            return GaussianLifecycleResult::component_failure;
        }
        if (binding.readiness_recorded) {
            const GaussianReadinessResult invalidated =
                impl_->tracker.invalidate(
                    iterator->first, binding.page_generation);
            if (invalidated != GaussianReadinessResult::accepted) {
                return GaussianLifecycleResult::component_failure;
            }
        }
        iterator = impl_->upload_bindings.erase(iterator);
    }
    return GaussianLifecycleResult::accepted;
}

GaussianLifecycleCompletionResult
GaussianRendererLifecycle::complete_up_to(
    std::uint64_t completed_submission_id) {
    GaussianLifecycleCompletionResult outcome;
    if (impl_->phase == GaussianLifecyclePhase::retired ||
        impl_->phase == GaussianLifecyclePhase::destroyed) {
        outcome.lifecycle = GaussianLifecycleResult::invalid_transition;
        return outcome;
    }
    const auto arena_result =
        impl_->arena->complete_retirements_up_to(completed_submission_id);
    outcome.arena = arena_result.result;
    outcome.arena_freed_pages = arena_result.freed_pages;
    outcome.queue =
        impl_->queue->complete_up_to(completed_submission_id);
    const auto poll =
        impl_->tracker.complete_up_to(completed_submission_id);
    outcome.readiness = poll.result;
    outcome.readiness_publications = poll.publications.size();
    outcome.publications = poll.publications;
    if (poll.accepted()) {
        for (auto iterator = impl_->upload_bindings.begin();
             iterator != impl_->upload_bindings.end();) {
            if (iterator->second.readiness_recorded &&
                iterator->second.final_submission_id <=
                    completed_submission_id) {
                iterator = impl_->upload_bindings.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }
    return outcome;
}

GaussianLifecycleResult GaussianRendererLifecycle::begin_shutdown() {
    if (impl_->phase == GaussianLifecyclePhase::running) {
        impl_->phase = GaussianLifecyclePhase::draining;
        return GaussianLifecycleResult::accepted;
    }
    if (impl_->phase == GaussianLifecyclePhase::draining) {
        return GaussianLifecycleResult::accepted;
    }
    return GaussianLifecycleResult::invalid_transition;
}

GaussianLifecycleResult GaussianRendererLifecycle::drain() {
    if (impl_->phase != GaussianLifecyclePhase::draining ||
        impl_->drained) {
        return GaussianLifecycleResult::invalid_transition;
    }
    // Frozen order: invalidate owners/generations and cancel logical work.
    // Physical completion is never inferred from allocated ids. A caller
    // must feed a watermark obtained from the RenderingDevice completion
    // ingress through complete_up_to().
    [[maybe_unused]] const std::uint64_t invalidated_owners =
        impl_->tracker.invalidate_all();
    [[maybe_unused]] const std::uint64_t cancelled_uploads =
        impl_->queue->cancel_all_pending();
    if (!impl_->queue->empty() || !impl_->tracker.empty()) {
        return GaussianLifecycleResult::completion_pending;
    }
    impl_->final_watermark = std::max(
        {impl_->queue->snapshot().submission_watermark,
         impl_->tracker.snapshot().completion_watermark,
         impl_->arena->snapshot().completion_watermark});
    impl_->upload_bindings.clear();
    impl_->drained = true;
    return GaussianLifecycleResult::accepted;
}

GaussianLifecycleResult GaussianRendererLifecycle::retire_pages() {
    if (impl_->phase != GaussianLifecyclePhase::draining ||
        !impl_->drained) {
        return GaussianLifecycleResult::invalid_transition;
    }
    [[maybe_unused]] const std::uint64_t cleared_references =
        impl_->arena->clear_all_references();
    // Completion callbacks may legitimately advance the shared watermark
    // after drain() first reports COMPLETION_PENDING. Re-read every component
    // here so final retirement never attempts to regress behind that proven
    // RenderingDevice completion.
    const std::uint64_t watermark = std::max(
        {impl_->final_watermark,
         impl_->queue->snapshot().submission_watermark,
         impl_->tracker.snapshot().completion_watermark,
         impl_->arena->snapshot().completion_watermark,
         std::uint64_t{1}});
    const GaussianDeviceArenaResult retired =
        impl_->arena->retire_all_pages_for_shutdown(watermark, watermark);
    if (retired != GaussianDeviceArenaResult::accepted) {
        return GaussianLifecycleResult::component_failure;
    }
    impl_->phase = GaussianLifecyclePhase::retired;
    return GaussianLifecycleResult::accepted;
}

GaussianLifecycleResult GaussianRendererLifecycle::destroy() {
    if (impl_->phase != GaussianLifecyclePhase::retired) {
        return GaussianLifecycleResult::invalid_transition;
    }
    impl_->phase = GaussianLifecyclePhase::destroyed;
    return GaussianLifecycleResult::accepted;
}

GaussianLifecyclePhase GaussianRendererLifecycle::phase() const noexcept {
    return impl_->phase;
}

GaussianLifecycleSnapshot GaussianRendererLifecycle::snapshot()
    const noexcept {
    GaussianLifecycleSnapshot state;
    state.phase = impl_->phase;
    state.drained = impl_->drained;
    const auto arena = impl_->arena->snapshot();
    state.active_pages = arena.active_pages;
    state.quarantined_pages = arena.quarantined_pages;
    state.active_bytes = arena.active_bytes;
    state.quarantined_bytes = arena.quarantined_bytes;
    state.reference_count = arena.total_reference_count;
    state.resident_capacity_bytes = arena.resident_capacity_bytes;
    state.total_free_bytes = arena.total_free_bytes;
    state.largest_free_block_bytes =
        arena.largest_free_block_bytes;
    state.free_block_count = arena.free_block_count;
    state.allocation_alignment_bytes =
        arena.allocation_alignment_bytes;
    state.external_fragmentation_ratio_scaled =
        arena.external_fragmentation_ratio_scaled;
    state.external_fragmentation_ratio_limit_scaled =
        arena.external_fragmentation_ratio_limit_scaled;
    state.fragmentation_threshold_breach_count =
        arena.fragmentation_threshold_breach_count;
    state.fragmentation_threshold_breached =
        arena.fragmentation_threshold_breached;
    state.allocation_count = arena.allocation_count;
    state.budget_rejection_count =
        arena.budget_rejection_count;
    state.fragmented_rejection_count =
        arena.fragmented_rejection_count;
    const auto queue = impl_->queue->snapshot();
    state.staging_committed_bytes = queue.staging_committed_bytes;
    state.staging_peak_bytes = arena.staging_peak_bytes;
    state.queued_count = queue.queued_count;
    state.submitted_count = queue.submitted_count;
    state.cancelled_pending_count = queue.cancelled_pending_count;
    state.upload_bytes_per_frame = queue.upload_bytes_per_frame;
    state.upload_frames_submitted = queue.frames_submitted;
    state.upload_last_frame_submitted_bytes =
        queue.last_frame_submitted_bytes;
    state.upload_peak_frame_submitted_bytes =
        queue.peak_frame_submitted_bytes;
    state.upload_scheduling_epoch = queue.scheduling_epoch;
    state.queued_upload_count_by_priority =
        queue.queued_count_by_priority;
    state.queued_upload_bytes_by_priority =
        queue.queued_bytes_by_priority;
    state.oldest_queue_age_frames_by_priority =
        queue.oldest_queue_age_frames_by_priority;
    state.submitted_slice_count_by_priority =
        queue.submitted_slice_count_by_priority;
    state.starved_frame_count_by_priority =
        queue.starved_frame_count_by_priority;
    state.upload_priority_update_count = queue.priority_update_count;
    state.stale_upload_priority_update_count =
        queue.stale_priority_update_count;
    state.conflicting_upload_priority_update_count =
        queue.conflicting_priority_update_count;
    const auto readiness = impl_->tracker.snapshot();
    state.pending_readiness = readiness.pending_submissions;
    state.retained_readiness_records =
        readiness.retained_record_count;
    state.upload_binding_count = impl_->upload_bindings.size();
    state.completion_watermark = std::max(
        {queue.submission_watermark,
         readiness.completion_watermark,
         arena.completion_watermark});
    return state;
}

GaussianRendererLifecycleCreation create_gaussian_renderer_lifecycle(
    std::string device_identity,
    const GaussianRendererBudgetConfig& config) {
    GaussianRendererLifecycleCreation creation;
    auto arena = create_gaussian_device_arena(
        std::move(device_identity), config);
    if (!arena.accepted()) {
        creation.result =
            GaussianLifecycleResult::invalid_budget_configuration;
        return creation;
    }
    auto queue = create_gaussian_upload_queue(config, *arena.arena);
    if (!queue.accepted()) {
        creation.result =
            GaussianLifecycleResult::invalid_budget_configuration;
        return creation;
    }
    auto impl = std::make_unique<GaussianRendererLifecycle::Impl>();
    impl->arena = std::move(arena.arena);
    impl->queue = std::move(queue.queue);
    creation.lifecycle = std::unique_ptr<GaussianRendererLifecycle>(
        new GaussianRendererLifecycle(std::move(impl)));
    creation.result = GaussianLifecycleResult::accepted;
    return creation;
}

std::string_view gaussian_lifecycle_result_name(
    GaussianLifecycleResult result) noexcept {
    switch (result) {
        case GaussianLifecycleResult::accepted:
            return "ACCEPTED";
        case GaussianLifecycleResult::invalid_budget_configuration:
            return "INVALID_BUDGET_CONFIGURATION";
        case GaussianLifecycleResult::shutting_down:
            return "SHUTTING_DOWN";
        case GaussianLifecycleResult::invalid_transition:
            return "INVALID_TRANSITION";
        case GaussianLifecycleResult::identity_mismatch:
            return "IDENTITY_MISMATCH";
        case GaussianLifecycleResult::completion_pending:
            return "COMPLETION_PENDING";
        case GaussianLifecycleResult::component_failure:
            return "COMPONENT_FAILURE";
    }
    return "UNKNOWN";
}

std::string_view gaussian_lifecycle_phase_name(
    GaussianLifecyclePhase phase) noexcept {
    switch (phase) {
        case GaussianLifecyclePhase::running:
            return "running";
        case GaussianLifecyclePhase::draining:
            return "draining";
        case GaussianLifecyclePhase::retired:
            return "retired";
        case GaussianLifecyclePhase::destroyed:
            return "destroyed";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
