#include <gdspatial/core/spatial_tileset_work_ledger.h>

#ifndef GDSPATIAL_TILESET_WORK_LEDGER_ID
#error "GDSPATIAL_TILESET_WORK_LEDGER_ID must come from the checked readiness contract"
#endif

#include <algorithm>
#include <limits>

namespace gdspatial {

bool SpatialTilesetWorkTicket::valid() const noexcept {
    return tileset_owner_id != 0 && tileset_generation != 0 && serial != 0 &&
           content.valid() && content.tileset_owner_id == tileset_owner_id &&
           content.tileset_generation == tileset_generation;
}

SpatialTilesetWorkLedger::SpatialTilesetWorkLedger(
    SpatialTilesetOwnerId tileset_owner_id)
    : tileset_owner_id_(tileset_owner_id) {}

SpatialTilesetWorkResult SpatialTilesetWorkLedger::configure_generation(
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    if (tileset_owner_id_ == 0) {
        return SpatialTilesetWorkResult::invalid_owner;
    }
    if (tileset_generation == 0) {
        return SpatialTilesetWorkResult::invalid_generation;
    }
    if (accepting_work_) {
        return tileset_generation == tileset_generation_
            ? SpatialTilesetWorkResult::already_configured
            : SpatialTilesetWorkResult::invalid_state;
    }
    if (!active_.empty() ||
        (drain_barrier_ != SpatialTilesetDrainBarrier::none &&
         drain_barrier_ != SpatialTilesetDrainBarrier::drained)) {
        return SpatialTilesetWorkResult::drain_pending;
    }
    if (tileset_generation <= tileset_generation_) {
        return SpatialTilesetWorkResult::invalid_generation;
    }

    tileset_generation_ = tileset_generation;
    accepting_work_ = true;
    generation_invalidated_ = false;
    drain_barrier_ = SpatialTilesetDrainBarrier::none;
    return SpatialTilesetWorkResult::configured;
}

SpatialTilesetWorkTransition SpatialTilesetWorkLedger::admit_worker(
    const SpatialContentOwnerTag& content) {
    std::scoped_lock lock(mutex_);
    if (!content.valid()) {
        return {SpatialTilesetWorkResult::invalid_tag, {}, false};
    }
    if (content.tileset_owner_id != tileset_owner_id_) {
        return {SpatialTilesetWorkResult::invalid_owner, {}, false};
    }
    if (content.tileset_generation != tileset_generation_) {
        return {SpatialTilesetWorkResult::invalid_generation, {}, false};
    }
    if (!accepting_work_ || generation_invalidated_) {
        return {SpatialTilesetWorkResult::admission_closed, {}, false};
    }
    const bool duplicate = std::ranges::any_of(
        active_,
        [&content](const auto& entry) { return entry.second.content == content; });
    if (duplicate) {
        return {SpatialTilesetWorkResult::duplicate_content, {}, false};
    }
    if (next_serial_ == 0 || next_serial_ == std::numeric_limits<std::uint64_t>::max()) {
        return {SpatialTilesetWorkResult::serial_exhausted, {}, false};
    }

    const std::uint64_t serial = next_serial_++;
    const ActiveWork work{content, WorkLane::worker, true};
    active_.emplace(serial, work);
    ++active_by_lane_[lane_index(WorkLane::worker)];
    ++admitted_work_;
    return {
        SpatialTilesetWorkResult::admitted,
        make_ticket_locked(serial, work),
        true,
    };
}

SpatialTilesetWorkTransition SpatialTilesetWorkLedger::advance(
    const SpatialTilesetWorkTicket& ticket,
    WorkLane next_lane) {
    std::scoped_lock lock(mutex_);
    const auto entry = active_.find(ticket.serial);
    if (entry == active_.end()) {
        ++rejected_callbacks_;
        return {SpatialTilesetWorkResult::not_found, {}, false};
    }
    if (!ticket_matches_locked(ticket, entry->second)) {
        ++rejected_callbacks_;
        return {SpatialTilesetWorkResult::ticket_mismatch, {}, false};
    }
    if (!is_next_lane(entry->second.lane, next_lane)) {
        ++rejected_callbacks_;
        return {SpatialTilesetWorkResult::invalid_transition, ticket, false};
    }
    if (next_lane == WorkLane::rendering_device_resource &&
        !entry->second.publication_allowed) {
        ++rejected_callbacks_;
        return {SpatialTilesetWorkResult::invalid_transition, ticket, false};
    }

    const std::size_t current_index = lane_index(entry->second.lane);
    if (active_by_lane_[current_index] == 0) {
        ++rejected_callbacks_;
        return {SpatialTilesetWorkResult::invalid_state, ticket, false};
    }
    --active_by_lane_[current_index];
    entry->second.lane = next_lane;
    ++active_by_lane_[lane_index(next_lane)];
    ++advanced_work_;
    return {
        SpatialTilesetWorkResult::advanced,
        make_ticket_locked(ticket.serial, entry->second),
        entry->second.publication_allowed,
    };
}

SpatialTilesetWorkResult SpatialTilesetWorkLedger::complete(
    const SpatialTilesetWorkTicket& ticket) {
    std::scoped_lock lock(mutex_);
    const auto entry = active_.find(ticket.serial);
    if (entry == active_.end()) {
        ++rejected_callbacks_;
        return SpatialTilesetWorkResult::not_found;
    }
    if (!ticket_matches_locked(ticket, entry->second)) {
        ++rejected_callbacks_;
        return SpatialTilesetWorkResult::ticket_mismatch;
    }

    const std::size_t index = lane_index(entry->second.lane);
    if (active_by_lane_[index] == 0) {
        ++rejected_callbacks_;
        return SpatialTilesetWorkResult::invalid_state;
    }
    const bool publication_allowed = entry->second.publication_allowed;
    --active_by_lane_[index];
    active_.erase(entry);
    ++completed_work_;
    if (!publication_allowed) {
        ++suppressed_completions_;
        return SpatialTilesetWorkResult::cancelled;
    }
    return SpatialTilesetWorkResult::completed;
}

SpatialTilesetWorkResult SpatialTilesetWorkLedger::cancel_content(
    const SpatialContentOwnerTag& content) {
    std::scoped_lock lock(mutex_);
    if (!content.valid()) {
        return SpatialTilesetWorkResult::invalid_tag;
    }
    if (content.tileset_owner_id != tileset_owner_id_) {
        return SpatialTilesetWorkResult::invalid_owner;
    }
    if (content.tileset_generation != tileset_generation_) {
        return SpatialTilesetWorkResult::invalid_generation;
    }
    auto entry = std::ranges::find_if(
        active_,
        [&content](const auto& candidate) {
            return candidate.second.content == content;
        });
    if (entry == active_.end()) {
        return SpatialTilesetWorkResult::not_found;
    }
    if (!entry->second.publication_allowed) {
        return SpatialTilesetWorkResult::already_cancelled;
    }
    entry->second.publication_allowed = false;
    ++logical_cancellations_;
    return SpatialTilesetWorkResult::cancelled;
}

SpatialTilesetWorkResult SpatialTilesetWorkLedger::begin_shutdown(
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    if (tileset_owner_id_ == 0) {
        return SpatialTilesetWorkResult::invalid_owner;
    }
    if (tileset_generation == 0 || tileset_generation != tileset_generation_) {
        return SpatialTilesetWorkResult::invalid_generation;
    }
    if (drain_barrier_ != SpatialTilesetDrainBarrier::none) {
        return drain_barrier_ == SpatialTilesetDrainBarrier::drained
            ? SpatialTilesetWorkResult::drained
            : SpatialTilesetWorkResult::already_stopping;
    }
    if (!accepting_work_) {
        return SpatialTilesetWorkResult::invalid_state;
    }

    accepting_work_ = false;
    generation_invalidated_ = true;
    drain_barrier_ = SpatialTilesetDrainBarrier::worker;
    for (auto& [serial, work] : active_) {
        (void)serial;
        if (work.publication_allowed) {
            work.publication_allowed = false;
            ++invalidated_work_;
        }
    }
    return SpatialTilesetWorkResult::shutdown_started;
}

SpatialTilesetWorkResult SpatialTilesetWorkLedger::advance_shutdown_barrier() {
    std::scoped_lock lock(mutex_);
    switch (drain_barrier_) {
        case SpatialTilesetDrainBarrier::none:
            return SpatialTilesetWorkResult::invalid_state;
        case SpatialTilesetDrainBarrier::worker:
            if (active_by_lane_[lane_index(WorkLane::worker)] != 0) {
                return SpatialTilesetWorkResult::drain_pending;
            }
            drain_barrier_ = SpatialTilesetDrainBarrier::main;
            return SpatialTilesetWorkResult::drain_advanced;
        case SpatialTilesetDrainBarrier::main:
            if (active_by_lane_[lane_index(WorkLane::main)] != 0) {
                return SpatialTilesetWorkResult::drain_pending;
            }
            drain_barrier_ = SpatialTilesetDrainBarrier::render;
            return SpatialTilesetWorkResult::drain_advanced;
        case SpatialTilesetDrainBarrier::render:
            if (active_by_lane_[lane_index(WorkLane::render)] != 0) {
                return SpatialTilesetWorkResult::drain_pending;
            }
            drain_barrier_ = SpatialTilesetDrainBarrier::rendering_device_resource;
            return SpatialTilesetWorkResult::drain_advanced;
        case SpatialTilesetDrainBarrier::rendering_device_resource:
            if (active_by_lane_[lane_index(WorkLane::rendering_device_resource)] != 0 ||
                !active_.empty()) {
                return SpatialTilesetWorkResult::drain_pending;
            }
            drain_barrier_ = SpatialTilesetDrainBarrier::drained;
            return SpatialTilesetWorkResult::drained;
        case SpatialTilesetDrainBarrier::drained:
            return SpatialTilesetWorkResult::drained;
    }
    return SpatialTilesetWorkResult::invalid_state;
}

bool SpatialTilesetWorkLedger::owns_ticket(
    const SpatialTilesetWorkTicket& ticket) const {
    std::scoped_lock lock(mutex_);
    const auto entry = active_.find(ticket.serial);
    return entry != active_.end() && ticket_matches_locked(ticket, entry->second);
}

bool SpatialTilesetWorkLedger::accepts_publication(
    const SpatialTilesetWorkTicket& ticket) const {
    std::scoped_lock lock(mutex_);
    const auto entry = active_.find(ticket.serial);
    return entry != active_.end() && ticket_matches_locked(ticket, entry->second) &&
           entry->second.publication_allowed && accepting_work_ &&
           !generation_invalidated_;
}

SpatialTilesetWorkSnapshot SpatialTilesetWorkLedger::snapshot() const {
    std::scoped_lock lock(mutex_);
    return SpatialTilesetWorkSnapshot{
        tileset_owner_id_,
        tileset_generation_,
        tileset_generation_ != 0,
        accepting_work_,
        generation_invalidated_,
        !accepting_work_ && active_.empty() &&
            drain_barrier_ == SpatialTilesetDrainBarrier::drained,
        drain_barrier_,
        active_by_lane_,
        active_.size(),
        admitted_work_,
        advanced_work_,
        completed_work_,
        logical_cancellations_,
        invalidated_work_,
        suppressed_completions_,
        rejected_callbacks_,
    };
}

std::size_t SpatialTilesetWorkLedger::lane_index(WorkLane lane) noexcept {
    return static_cast<std::size_t>(lane);
}

bool SpatialTilesetWorkLedger::is_next_lane(
    WorkLane current,
    WorkLane next) noexcept {
    switch (current) {
        case WorkLane::worker:
            return next == WorkLane::main;
        case WorkLane::main:
            return next == WorkLane::render;
        case WorkLane::render:
            return next == WorkLane::rendering_device_resource;
        case WorkLane::rendering_device_resource:
            return false;
    }
    return false;
}

bool SpatialTilesetWorkLedger::ticket_matches_locked(
    const SpatialTilesetWorkTicket& ticket,
    const ActiveWork& work) const noexcept {
    return ticket.valid() && ticket.tileset_owner_id == tileset_owner_id_ &&
           ticket.tileset_generation == tileset_generation_ &&
           ticket.lane == work.lane && ticket.content == work.content;
}

SpatialTilesetWorkTicket SpatialTilesetWorkLedger::make_ticket_locked(
    std::uint64_t serial,
    const ActiveWork& work) const noexcept {
    return SpatialTilesetWorkTicket{
        tileset_owner_id_,
        tileset_generation_,
        serial,
        work.lane,
        work.content,
    };
}

const SpatialTilesetWorkLedgerIdentity&
spatial_tileset_work_ledger_identity() noexcept {
    static constexpr SpatialTilesetWorkLedgerIdentity identity{
        GDSPATIAL_TILESET_WORK_LEDGER_ID,
        false,
        false,
    };
    return identity;
}

} // namespace gdspatial
