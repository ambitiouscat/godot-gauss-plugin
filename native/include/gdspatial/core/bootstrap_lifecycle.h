#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace gdspatial {

enum class BootstrapStage : std::uint8_t {
    cold,
    initializing,
    core_registered,
    process_services_registered,
    feature_adapters_registered,
    shell_types_registered,
    running,
    draining,
    terminated,
    failed,
};

enum class InitializationResult : std::uint8_t {
    initialized,
    already_initialized,
    invalid_state,
};

enum class WorkLane : std::uint8_t {
    worker,
    main,
    render,
    rendering_device_resource,
};

enum class StopReason : std::uint8_t {
    plugin_disable,
    extension_unload,
    hot_reload,
    process_exit,
};

enum class StopDisposition : std::uint8_t {
    restart_required,
    drain_started,
    already_stopping,
    invalid_state,
};

enum class ShutdownBarrier : std::uint8_t {
    none,
    worker_drain,
    main_queue_drain,
    render_queue_drain,
    rendering_device_retirement,
    feature_destruction,
    process_services_release,
};

struct WorkTicket final {
    std::uint64_t generation = 0;
    std::uint64_t serial = 0;
    WorkLane lane = WorkLane::worker;

    [[nodiscard]] bool valid() const noexcept {
        return generation != 0 && serial != 0;
    }
};

struct LifecycleSnapshot final {
    BootstrapStage stage = BootstrapStage::cold;
    std::uint64_t generation = 0;
    bool accepting_work = false;
    bool restart_required = false;
    bool safe_unregister_available = false;
    ShutdownBarrier shutdown_barrier = ShutdownBarrier::none;
    std::array<std::size_t, 4> active_by_lane{};
};

class BootstrapLifecycle final {
public:
    [[nodiscard]] InitializationResult begin_initialization();
    [[nodiscard]] bool register_core();
    [[nodiscard]] bool register_process_services();
    [[nodiscard]] bool register_feature_adapters();
    [[nodiscard]] bool register_shell_types();
    [[nodiscard]] bool finish_initialization();

    [[nodiscard]] std::optional<WorkTicket> try_begin_work(WorkLane lane);
    [[nodiscard]] bool complete_work(const WorkTicket& ticket);
    [[nodiscard]] bool accepts_callback(const WorkTicket& ticket) const;

    [[nodiscard]] StopDisposition request_stop(StopReason reason);
    [[nodiscard]] bool advance_shutdown_barrier();
    [[nodiscard]] bool finalize_process_exit();
    [[nodiscard]] LifecycleSnapshot snapshot() const;

private:
    [[nodiscard]] static std::size_t lane_index(WorkLane lane) noexcept;
    [[nodiscard]] bool no_active_work_locked() const noexcept;

    mutable std::mutex mutex_;
    BootstrapStage stage_ = BootstrapStage::cold;
    std::uint64_t generation_ = 0;
    std::uint64_t next_serial_ = 1;
    bool accepting_work_ = false;
    bool restart_required_ = false;
    ShutdownBarrier shutdown_barrier_ = ShutdownBarrier::none;
    std::array<std::size_t, 4> active_by_lane_{};
    std::unordered_map<std::uint64_t, WorkLane> active_tickets_;
};

[[nodiscard]] BootstrapLifecycle& process_lifecycle() noexcept;

} // namespace gdspatial
