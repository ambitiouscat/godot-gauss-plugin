#include <gdspatial/gaussian/gaussian_occlusion_runtime_bridge.h>

#include <algorithm>
#include <bitset>
#include <limits>
#include <span>
#include <utility>

namespace gdspatial::gaussian {
namespace {

[[nodiscard]] bool valid_configuration(
    const std::shared_ptr<GaussianOcclusionProxyPool>& proxy_pool,
    const std::uint32_t tileset_generation,
    const std::uint32_t occlusion_policy_identity,
    const std::uint32_t maximum_pending_result_batches,
    const std::uint32_t maximum_main_thread_results_per_frame) noexcept {
    return proxy_pool != nullptr && tileset_generation != 0 &&
        occlusion_policy_identity != 0 &&
        maximum_pending_result_batches >= 1 &&
        maximum_pending_result_batches <=
            gaussian_occlusion_maximum_pending_result_batches &&
        maximum_main_thread_results_per_frame <=
            gaussian_occlusion_maximum_main_thread_results;
}

[[nodiscard]] bool valid_candidate(
    const GaussianOcclusionQueryCandidate& candidate,
    const GaussianOcclusionEvidenceIdentity& evidence) noexcept {
    return candidate.handle.valid() &&
        candidate.evidence == evidence &&
        candidate.bound.status ==
            GaussianOcclusionBoundStatus::supported_oriented_box;
}

} // namespace

GaussianOcclusionRuntimeBridge::GaussianOcclusionRuntimeBridge(
    std::shared_ptr<GaussianOcclusionProxyPool> proxy_pool,
    const std::uint32_t tileset_generation,
    const std::uint32_t occlusion_policy_identity,
    const std::uint32_t maximum_pending_result_batches,
    const std::uint32_t maximum_main_thread_results_per_frame)
    : proxy_pool_(std::move(proxy_pool)),
      tileset_generation_(tileset_generation),
      occlusion_policy_identity_(occlusion_policy_identity),
      maximum_pending_result_batches_(
          maximum_pending_result_batches <=
                  gaussian_occlusion_maximum_pending_result_batches
              ? maximum_pending_result_batches
              : 0),
      maximum_main_thread_results_per_frame_(
          maximum_main_thread_results_per_frame <=
                  gaussian_occlusion_maximum_main_thread_results
              ? maximum_main_thread_results_per_frame
              : 0),
      configured_(valid_configuration(
          proxy_pool_,
          tileset_generation_,
          occlusion_policy_identity_,
          maximum_pending_result_batches,
          maximum_main_thread_results_per_frame)),
      accepting_queries_(configured_) {
    counters_.maximum_pending_result_batches =
        maximum_pending_result_batches_;
    counters_.maximum_main_thread_results_per_frame =
        maximum_main_thread_results_per_frame_;
}

GaussianOcclusionMainThreadIngestion
GaussianOcclusionRuntimeBridge::begin_main_frame(
    const std::optional<GaussianOcclusionPresentedEvidence>& source,
    const std::uint32_t active_authoritative_view_count,
    const std::uint64_t current_presented_frame) noexcept {
    bool apply_source = false;
    GaussianOcclusionPresentedEvidence accepted_source;
    {
        std::scoped_lock lock(mutex_);
        if (!configured_ || shutdown_started_ || !device_available_) {
            if (expected_source_.has_value()) {
                invalidate_locked();
            }
        } else if (active_authoritative_view_count == 1 &&
                   source.has_value() && source->valid() &&
                   source->evidence.tileset_generation ==
                       tileset_generation_ &&
                   source->evidence.occlusion_policy_identity ==
                       occlusion_policy_identity_ &&
                   current_presented_frame >= source->presented_frame) {
            if (!expected_source_.has_value() ||
                *expected_source_ != *source) {
                invalidate_locked();
                expected_source_ = source;
            }
            accepted_source = *source;
            apply_source = true;
        } else {
            invalidate_locked();
        }
    }

    if (!configured_ || proxy_pool_ == nullptr) {
        return {
            GaussianOcclusionRuntimeBridgeResult::invalid_configuration};
    }
    if (apply_source) {
        proxy_pool_->begin_frame(
            accepted_source.evidence,
            active_authoritative_view_count,
            current_presented_frame);
    } else {
        // Preserve the pool's dedicated multi-view diagnostic while keeping
        // every other unavailable state on the same immediate fail-open path.
        if (active_authoritative_view_count > 1) {
            proxy_pool_->begin_frame(
                GaussianOcclusionEvidenceIdentity{},
                active_authoritative_view_count,
                current_presented_frame);
        } else {
            proxy_pool_->invalidate();
        }
    }
    return ingest_completed_batches();
}

GaussianOcclusionRuntimeBridgeResult
GaussianOcclusionRuntimeBridge::collect_query_candidates() {
    if (!configured_ || proxy_pool_ == nullptr) {
        return GaussianOcclusionRuntimeBridgeResult::invalid_configuration;
    }
    std::vector<GaussianOcclusionQueryCandidate> queries =
        proxy_pool_->consume_query_candidates();
    if (queries.empty()) {
        return GaussianOcclusionRuntimeBridgeResult::no_queries;
    }

    std::scoped_lock lock(mutex_);
    counters_.query_candidates += queries.size();
    if (shutdown_started_) {
        return GaussianOcclusionRuntimeBridgeResult::shutting_down;
    }
    if (!device_available_) {
        return GaussianOcclusionRuntimeBridgeResult::device_unavailable;
    }
    if (!accepting_queries_ || !expected_source_.has_value()) {
        ++counters_.stale_batches;
        return GaussianOcclusionRuntimeBridgeResult::stale_identity;
    }
    if (queries.size() > gaussian_occlusion_maximum_queries ||
        std::ranges::any_of(
            queries,
            [this](const GaussianOcclusionQueryCandidate& candidate) {
                return !valid_candidate(
                    candidate,
                    expected_source_->evidence);
            })) {
        ++counters_.rejected_batches;
        return GaussianOcclusionRuntimeBridgeResult::invalid_batch;
    }

    BatchSlot* available = nullptr;
    for (std::uint32_t index = 0;
         index < maximum_pending_result_batches_;
         ++index) {
        if (slots_[index].phase == SlotPhase::free) {
            available = &slots_[index];
            break;
        }
    }
    if (available == nullptr) {
        ++counters_.pending_capacity_denied;
        return GaussianOcclusionRuntimeBridgeResult::
            pending_capacity_denied;
    }
    if (next_batch_serial_ == 0 ||
        next_batch_serial_ ==
            std::numeric_limits<std::uint32_t>::max()) {
        accepting_queries_ = false;
        ++counters_.rejected_batches;
        return GaussianOcclusionRuntimeBridgeResult::counter_overflow;
    }

    available->phase = SlotPhase::queued;
    available->publish_allowed = true;
    available->query.batch_serial = next_batch_serial_++;
    available->query.source = *expected_source_;
    available->query.queries = std::move(queries);
    available->completion = {};
    counters_.last_issued_batch_serial =
        available->query.batch_serial;
    ++counters_.query_batches_queued;
    return GaussianOcclusionRuntimeBridgeResult::accepted;
}

std::optional<GaussianOcclusionQueryBatch>
GaussianOcclusionRuntimeBridge::acquire_query_batch() noexcept {
    std::scoped_lock lock(mutex_);
    if (!configured_ || shutdown_started_ || !device_available_) {
        return std::nullopt;
    }
    BatchSlot* oldest = nullptr;
    for (std::uint32_t index = 0;
         index < maximum_pending_result_batches_;
         ++index) {
        BatchSlot& slot = slots_[index];
        if (slot.phase == SlotPhase::queued &&
            (oldest == nullptr ||
             slot.query.batch_serial < oldest->query.batch_serial)) {
            oldest = &slot;
        }
    }
    if (oldest == nullptr) {
        return std::nullopt;
    }
    oldest->phase = SlotPhase::in_flight;
    ++counters_.query_batches_acquired;
    return oldest->query;
}

GaussianOcclusionRuntimeBridgeResult
GaussianOcclusionRuntimeBridge::stage_completed_batch(
    GaussianOcclusionCompletedBatch batch) noexcept {
    std::scoped_lock lock(mutex_);
    BatchSlot* slot = find_slot_locked(batch.batch_serial);
    if (slot == nullptr) {
        ++counters_.rejected_batches;
        return GaussianOcclusionRuntimeBridgeResult::batch_not_found;
    }
    if (slot->phase == SlotPhase::staged ||
        slot->phase == SlotPhase::ingesting) {
        ++counters_.rejected_batches;
        return GaussianOcclusionRuntimeBridgeResult::duplicate_batch;
    }
    if (slot->phase != SlotPhase::in_flight ||
        !completion_matches_query_locked(*slot, batch)) {
        ++counters_.rejected_batches;
        clear_slot_locked(*slot);
        return GaussianOcclusionRuntimeBridgeResult::invalid_batch;
    }
    if (!slot->publish_allowed || shutdown_started_ ||
        !device_available_ || !expected_source_.has_value() ||
        slot->query.source != *expected_source_) {
        ++counters_.suppressed_batches;
        clear_slot_locked(*slot);
        return shutdown_started_
            ? GaussianOcclusionRuntimeBridgeResult::shutting_down
            : GaussianOcclusionRuntimeBridgeResult::stale_identity;
    }
    slot->completion = std::move(batch);
    slot->phase = SlotPhase::staged;
    ++counters_.completed_batches_staged;
    return GaussianOcclusionRuntimeBridgeResult::accepted;
}

GaussianOcclusionRuntimeBridgeResult
GaussianOcclusionRuntimeBridge::fail_batch(
    const std::uint32_t batch_serial,
    const bool device_unavailable) noexcept {
    std::scoped_lock lock(mutex_);
    BatchSlot* slot = find_slot_locked(batch_serial);
    if (slot == nullptr) {
        return GaussianOcclusionRuntimeBridgeResult::batch_not_found;
    }
    clear_slot_locked(*slot);
    ++counters_.suppressed_batches;
    if (device_unavailable) {
        device_available_ = false;
        accepting_queries_ = false;
        ++counters_.device_unavailable_count;
        invalidate_locked();
        return GaussianOcclusionRuntimeBridgeResult::device_unavailable;
    }
    return GaussianOcclusionRuntimeBridgeResult::accepted;
}

void GaussianOcclusionRuntimeBridge::begin_shutdown() noexcept {
    {
        std::scoped_lock lock(mutex_);
        if (shutdown_started_) {
            return;
        }
        shutdown_started_ = true;
        accepting_queries_ = false;
        render_thread_drain_confirmed_ = false;
        ++counters_.shutdown_count;
        invalidate_locked();
        for (std::uint32_t index = 0;
             index < maximum_pending_result_batches_;
             ++index) {
            BatchSlot& slot = slots_[index];
            slot.publish_allowed = false;
            if (slot.phase == SlotPhase::queued ||
                slot.phase == SlotPhase::staged) {
                ++counters_.suppressed_batches;
                clear_slot_locked(slot);
            }
        }
    }
    if (proxy_pool_ != nullptr) {
        proxy_pool_->invalidate();
    }
}

void GaussianOcclusionRuntimeBridge::confirm_render_thread_drain()
    noexcept {
    std::scoped_lock lock(mutex_);
    if (!shutdown_started_) {
        return;
    }
    for (std::uint32_t index = 0;
         index < maximum_pending_result_batches_;
         ++index) {
        BatchSlot& slot = slots_[index];
        if (slot.phase != SlotPhase::free) {
            ++counters_.suppressed_batches;
            clear_slot_locked(slot);
        }
    }
    render_thread_drain_confirmed_ = true;
}

GaussianOcclusionRuntimeBridgeResult
GaussianOcclusionRuntimeBridge::finish_shutdown() noexcept {
    {
        std::scoped_lock lock(mutex_);
        if (pool_shutdown_) {
            return GaussianOcclusionRuntimeBridgeResult::drained;
        }
        if (!shutdown_started_ || !render_thread_drain_confirmed_) {
            return GaussianOcclusionRuntimeBridgeResult::drain_pending;
        }
        for (std::uint32_t index = 0;
             index < maximum_pending_result_batches_;
             ++index) {
            if (slots_[index].phase != SlotPhase::free) {
                return GaussianOcclusionRuntimeBridgeResult::drain_pending;
            }
        }
    }
    if (proxy_pool_ != nullptr) {
        proxy_pool_->shutdown();
    }
    {
        std::scoped_lock lock(mutex_);
        pool_shutdown_ = true;
    }
    return GaussianOcclusionRuntimeBridgeResult::drained;
}

GaussianOcclusionRuntimeBridgeSnapshot
GaussianOcclusionRuntimeBridge::snapshot() const noexcept {
    std::scoped_lock lock(mutex_);
    return snapshot_locked();
}

GaussianOcclusionMainThreadIngestion
GaussianOcclusionRuntimeBridge::ingest_completed_batches() noexcept {
    GaussianOcclusionMainThreadIngestion report;
    while (true) {
        GaussianOcclusionCompletedBatch completed;
        {
            std::scoped_lock lock(mutex_);
            BatchSlot* oldest = nullptr;
            for (std::uint32_t index = 0;
                 index < maximum_pending_result_batches_;
                 ++index) {
                BatchSlot& slot = slots_[index];
                if (slot.phase == SlotPhase::staged &&
                    (oldest == nullptr ||
                     slot.query.batch_serial <
                         oldest->query.batch_serial)) {
                    oldest = &slot;
                }
            }
            if (oldest == nullptr) {
                if (report.batches == 0) {
                    report.result =
                        GaussianOcclusionRuntimeBridgeResult::
                            no_completed_batches;
                }
                break;
            }
            const std::size_t next_results =
                oldest->completion.decisions.size();
            if (next_results >
                maximum_main_thread_results_per_frame_ -
                    report.results) {
                ++counters_.main_thread_capacity_deferred;
                report.result =
                    GaussianOcclusionRuntimeBridgeResult::
                        main_thread_capacity_deferred;
                break;
            }
            oldest->phase = SlotPhase::ingesting;
            completed = std::move(oldest->completion);
        }

        const GaussianOcclusionBatchResult pool_result =
            proxy_pool_->publish_completed_batch(
                std::span<const GaussianOcclusionCompletedDecision>(
                    completed.decisions.data(),
                    completed.decisions.size()));
        {
            std::scoped_lock lock(mutex_);
            BatchSlot* slot = find_slot_locked(completed.batch_serial);
            if (slot != nullptr && slot->phase == SlotPhase::ingesting) {
                clear_slot_locked(*slot);
            }
            if (pool_result == GaussianOcclusionBatchResult::accepted) {
                ++counters_.completed_batches_ingested;
                counters_.completed_results_ingested +=
                    completed.decisions.size();
                ++report.batches;
                report.results += static_cast<std::uint32_t>(
                    completed.decisions.size());
                report.result =
                    GaussianOcclusionRuntimeBridgeResult::accepted;
            } else {
                ++counters_.rejected_batches;
                ++report.rejected_batches;
                if (pool_result ==
                        GaussianOcclusionBatchResult::stale_identity ||
                    pool_result ==
                        GaussianOcclusionBatchResult::stale_proxy) {
                    ++counters_.stale_batches;
                }
            }
        }
    }
    return report;
}

void GaussianOcclusionRuntimeBridge::invalidate_locked() noexcept {
    const bool had_expected = expected_source_.has_value();
    expected_source_.reset();
    suppress_stale_slots_locked();
    if (had_expected) {
        ++counters_.invalidation_count;
    }
}

void GaussianOcclusionRuntimeBridge::suppress_stale_slots_locked()
    noexcept {
    for (std::uint32_t index = 0;
         index < maximum_pending_result_batches_;
         ++index) {
        BatchSlot& slot = slots_[index];
        slot.publish_allowed = false;
        if (slot.phase == SlotPhase::queued ||
            slot.phase == SlotPhase::staged) {
            ++counters_.suppressed_batches;
            clear_slot_locked(slot);
        }
    }
}

void GaussianOcclusionRuntimeBridge::clear_slot_locked(
    BatchSlot& slot) noexcept {
    slot.phase = SlotPhase::free;
    slot.publish_allowed = false;
    slot.query = {};
    slot.completion = {};
}

GaussianOcclusionRuntimeBridge::BatchSlot*
GaussianOcclusionRuntimeBridge::find_slot_locked(
    const std::uint32_t batch_serial) noexcept {
    for (std::uint32_t index = 0;
         index < maximum_pending_result_batches_;
         ++index) {
        if (slots_[index].phase != SlotPhase::free &&
            slots_[index].query.batch_serial == batch_serial) {
            return &slots_[index];
        }
    }
    return nullptr;
}

const GaussianOcclusionRuntimeBridge::BatchSlot*
GaussianOcclusionRuntimeBridge::find_slot_locked(
    const std::uint32_t batch_serial) const noexcept {
    for (std::uint32_t index = 0;
         index < maximum_pending_result_batches_;
         ++index) {
        if (slots_[index].phase != SlotPhase::free &&
            slots_[index].query.batch_serial == batch_serial) {
            return &slots_[index];
        }
    }
    return nullptr;
}

bool GaussianOcclusionRuntimeBridge::completion_matches_query_locked(
    const BatchSlot& slot,
    const GaussianOcclusionCompletedBatch& batch) const noexcept {
    if (batch.batch_serial == 0 ||
        batch.batch_serial != slot.query.batch_serial ||
        batch.decisions.empty() ||
        batch.decisions.size() != slot.query.queries.size() ||
        batch.decisions.size() > gaussian_occlusion_maximum_queries) {
        return false;
    }
    std::bitset<gaussian_occlusion_maximum_live_proxies> seen;
    for (const GaussianOcclusionCompletedDecision& decision :
         batch.decisions) {
        if (decision.batch_serial != batch.batch_serial ||
            decision.evidence != slot.query.source.evidence ||
            decision.completion_presented_frame !=
                slot.query.source.presented_frame ||
            !decision.handle.valid() ||
            decision.handle.slot >=
                gaussian_occlusion_maximum_live_proxies ||
            seen.test(decision.handle.slot)) {
            return false;
        }
        const auto query = std::ranges::find_if(
            slot.query.queries,
            [&decision](const GaussianOcclusionQueryCandidate& candidate) {
                return candidate.handle == decision.handle &&
                    candidate.evidence == decision.evidence;
            });
        if (query == slot.query.queries.end()) {
            return false;
        }
        seen.set(decision.handle.slot);
    }
    return true;
}

GaussianOcclusionRuntimeBridgeSnapshot
GaussianOcclusionRuntimeBridge::snapshot_locked() const noexcept {
    GaussianOcclusionRuntimeBridgeSnapshot result = counters_;
    for (std::uint32_t index = 0;
         index < maximum_pending_result_batches_;
         ++index) {
        switch (slots_[index].phase) {
        case SlotPhase::free:
            break;
        case SlotPhase::queued:
            ++result.queued_query_batches;
            ++result.occupied_batch_slots;
            break;
        case SlotPhase::in_flight:
            ++result.in_flight_batches;
            ++result.occupied_batch_slots;
            break;
        case SlotPhase::staged:
            ++result.staged_completion_batches;
            ++result.occupied_batch_slots;
            break;
        case SlotPhase::ingesting:
            ++result.staged_completion_batches;
            ++result.occupied_batch_slots;
            break;
        }
    }
    result.configured = configured_;
    result.accepting_queries = accepting_queries_;
    result.expected_evidence_available = expected_source_.has_value();
    result.device_available = device_available_;
    result.shutdown_started = shutdown_started_;
    result.render_thread_drain_confirmed =
        render_thread_drain_confirmed_;
    result.pool_shutdown = pool_shutdown_;
    result.safe_to_destroy = shutdown_started_ &&
        render_thread_drain_confirmed_ && pool_shutdown_ &&
        result.occupied_batch_slots == 0;
    return result;
}

const char* gaussian_occlusion_runtime_bridge_result_name(
    const GaussianOcclusionRuntimeBridgeResult result) noexcept {
    switch (result) {
    case GaussianOcclusionRuntimeBridgeResult::accepted:
        return "accepted";
    case GaussianOcclusionRuntimeBridgeResult::no_queries:
        return "no_queries";
    case GaussianOcclusionRuntimeBridgeResult::no_completed_batches:
        return "no_completed_batches";
    case GaussianOcclusionRuntimeBridgeResult::invalid_configuration:
        return "invalid_configuration";
    case GaussianOcclusionRuntimeBridgeResult::invalid_batch:
        return "invalid_batch";
    case GaussianOcclusionRuntimeBridgeResult::stale_identity:
        return "stale_identity";
    case GaussianOcclusionRuntimeBridgeResult::duplicate_batch:
        return "duplicate_batch";
    case GaussianOcclusionRuntimeBridgeResult::batch_not_found:
        return "batch_not_found";
    case GaussianOcclusionRuntimeBridgeResult::pending_capacity_denied:
        return "pending_capacity_denied";
    case GaussianOcclusionRuntimeBridgeResult::
             main_thread_capacity_deferred:
        return "main_thread_capacity_deferred";
    case GaussianOcclusionRuntimeBridgeResult::counter_overflow:
        return "counter_overflow";
    case GaussianOcclusionRuntimeBridgeResult::device_unavailable:
        return "device_unavailable";
    case GaussianOcclusionRuntimeBridgeResult::shutting_down:
        return "shutting_down";
    case GaussianOcclusionRuntimeBridgeResult::drain_pending:
        return "drain_pending";
    case GaussianOcclusionRuntimeBridgeResult::drained:
        return "drained";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
