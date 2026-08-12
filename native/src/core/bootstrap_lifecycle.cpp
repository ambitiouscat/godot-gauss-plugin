#include <gdspatial/core/bootstrap_lifecycle.h>

#include <algorithm>

namespace gdspatial {

InitializationResult BootstrapLifecycle::begin_initialization() {
    std::scoped_lock lock(mutex_);
    if (stage_ == BootstrapStage::running) {
        return InitializationResult::already_initialized;
    }
    if (stage_ != BootstrapStage::cold) {
        return InitializationResult::invalid_state;
    }

    ++generation_;
    stage_ = BootstrapStage::initializing;
    return InitializationResult::initialized;
}

bool BootstrapLifecycle::register_core() {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::initializing) {
        stage_ = BootstrapStage::failed;
        return false;
    }
    stage_ = BootstrapStage::core_registered;
    return true;
}

bool BootstrapLifecycle::register_process_services() {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::core_registered) {
        stage_ = BootstrapStage::failed;
        return false;
    }
    stage_ = BootstrapStage::process_services_registered;
    return true;
}

bool BootstrapLifecycle::register_feature_adapters() {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::process_services_registered) {
        stage_ = BootstrapStage::failed;
        return false;
    }
    stage_ = BootstrapStage::feature_adapters_registered;
    return true;
}

bool BootstrapLifecycle::register_shell_types() {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::feature_adapters_registered) {
        stage_ = BootstrapStage::failed;
        return false;
    }
    stage_ = BootstrapStage::shell_types_registered;
    return true;
}

bool BootstrapLifecycle::finish_initialization() {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::shell_types_registered) {
        stage_ = BootstrapStage::failed;
        return false;
    }
    stage_ = BootstrapStage::running;
    accepting_work_ = true;
    return true;
}

std::optional<WorkTicket> BootstrapLifecycle::try_begin_work(WorkLane lane) {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::running || !accepting_work_) {
        return std::nullopt;
    }

    const std::uint64_t serial = next_serial_++;
    active_tickets_.emplace(serial, lane);
    ++active_by_lane_[lane_index(lane)];
    return WorkTicket{generation_, serial, lane};
}

bool BootstrapLifecycle::complete_work(const WorkTicket& ticket) {
    std::scoped_lock lock(mutex_);
    if (!ticket.valid() || ticket.generation != generation_) {
        return false;
    }

    const auto active = active_tickets_.find(ticket.serial);
    if (active == active_tickets_.end() || active->second != ticket.lane) {
        return false;
    }

    const std::size_t index = lane_index(ticket.lane);
    if (active_by_lane_[index] == 0) {
        stage_ = BootstrapStage::failed;
        return false;
    }

    --active_by_lane_[index];
    active_tickets_.erase(active);
    return true;
}

bool BootstrapLifecycle::accepts_callback(const WorkTicket& ticket) const {
    std::scoped_lock lock(mutex_);
    return stage_ == BootstrapStage::running && accepting_work_ && ticket.valid() &&
           ticket.generation == generation_ && active_tickets_.contains(ticket.serial);
}

StopDisposition BootstrapLifecycle::request_stop(StopReason reason) {
    std::scoped_lock lock(mutex_);
    if (reason != StopReason::process_exit) {
        if (stage_ != BootstrapStage::running) {
            return StopDisposition::invalid_state;
        }
        restart_required_ = true;
        return StopDisposition::restart_required;
    }

    if (stage_ == BootstrapStage::draining) {
        return StopDisposition::already_stopping;
    }
    if (stage_ != BootstrapStage::running) {
        return StopDisposition::invalid_state;
    }

    accepting_work_ = false;
    stage_ = BootstrapStage::draining;
    shutdown_barrier_ = ShutdownBarrier::worker_drain;
    return StopDisposition::drain_started;
}

bool BootstrapLifecycle::advance_shutdown_barrier() {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::draining) {
        return false;
    }

    switch (shutdown_barrier_) {
    case ShutdownBarrier::worker_drain:
        if (active_by_lane_[lane_index(WorkLane::worker)] != 0) {
            return false;
        }
        shutdown_barrier_ = ShutdownBarrier::main_queue_drain;
        return true;
    case ShutdownBarrier::main_queue_drain:
        if (active_by_lane_[lane_index(WorkLane::main)] != 0) {
            return false;
        }
        shutdown_barrier_ = ShutdownBarrier::render_queue_drain;
        return true;
    case ShutdownBarrier::render_queue_drain:
        if (active_by_lane_[lane_index(WorkLane::render)] != 0) {
            return false;
        }
        shutdown_barrier_ = ShutdownBarrier::rendering_device_retirement;
        return true;
    case ShutdownBarrier::rendering_device_retirement:
        if (active_by_lane_[lane_index(WorkLane::rendering_device_resource)] != 0) {
            return false;
        }
        shutdown_barrier_ = ShutdownBarrier::feature_destruction;
        return true;
    case ShutdownBarrier::feature_destruction:
        shutdown_barrier_ = ShutdownBarrier::process_services_release;
        return true;
    case ShutdownBarrier::none:
    case ShutdownBarrier::process_services_release:
        return false;
    }
    return false;
}

bool BootstrapLifecycle::finalize_process_exit() {
    std::scoped_lock lock(mutex_);
    if (stage_ != BootstrapStage::draining ||
        shutdown_barrier_ != ShutdownBarrier::process_services_release ||
        !no_active_work_locked()) {
        return false;
    }

    ++generation_;
    stage_ = BootstrapStage::terminated;
    return true;
}

LifecycleSnapshot BootstrapLifecycle::snapshot() const {
    std::scoped_lock lock(mutex_);
    return LifecycleSnapshot{
        stage_,
        generation_,
        accepting_work_,
        restart_required_,
        false,
        shutdown_barrier_,
        active_by_lane_,
    };
}

std::size_t BootstrapLifecycle::lane_index(WorkLane lane) noexcept {
    return static_cast<std::size_t>(lane);
}

bool BootstrapLifecycle::no_active_work_locked() const noexcept {
    return active_tickets_.empty() &&
           std::ranges::all_of(active_by_lane_, [](std::size_t count) { return count == 0; });
}

BootstrapLifecycle& process_lifecycle() noexcept {
    static BootstrapLifecycle lifecycle;
    return lifecycle;
}

} // namespace gdspatial
