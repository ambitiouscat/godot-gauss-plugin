#include <gdspatial/core/godot_spatial_process_runtime.h>

#include <gdspatial/core/godot_worker_task_processor.h>

#include <memory>
#include <mutex>

namespace gdspatial {
namespace {

struct RuntimeState final {
    std::mutex mutex;
    std::shared_ptr<GodotWorkerTaskProcessor> worker;
    std::unique_ptr<SpatialProcessServices> process;
};

[[nodiscard]] RuntimeState& runtime_state() noexcept {
    static RuntimeState state;
    return state;
}

} // namespace

GodotSpatialProcessRuntimeResult initialize_godot_spatial_process_runtime() {
    RuntimeState& state = runtime_state();
    std::scoped_lock lock(state.mutex);
    if (state.process) {
        return GodotSpatialProcessRuntimeResult::already_initialized;
    }

    auto worker = std::make_shared<GodotWorkerTaskProcessor>();
    if (!worker->valid()) {
        return GodotSpatialProcessRuntimeResult::invalid_worker_pool;
    }
    auto process = std::make_unique<SpatialProcessServices>(worker);
    if (!process->valid()) {
        return GodotSpatialProcessRuntimeResult::invalid_process_services;
    }
    state.worker = std::move(worker);
    state.process = std::move(process);
    return GodotSpatialProcessRuntimeResult::initialized;
}

SpatialProcessServices* godot_spatial_process_services() noexcept {
    RuntimeState& state = runtime_state();
    std::scoped_lock lock(state.mutex);
    return state.process.get();
}

GodotSpatialProcessRuntimeResult shutdown_godot_spatial_process_runtime() {
    RuntimeState& state = runtime_state();
    std::scoped_lock lock(state.mutex);
    if (!state.process || !state.worker) {
        return GodotSpatialProcessRuntimeResult::not_initialized;
    }

    const SpatialProcessServicesResult begin = state.process->begin_shutdown();
    if (begin != SpatialProcessServicesResult::shutdown_started &&
        begin != SpatialProcessServicesResult::already_stopping) {
        return GodotSpatialProcessRuntimeResult::invalid_process_services;
    }
    (void)state.worker->begin_shutdown();
    state.worker->wait_for_idle();

    if (state.process->finish_shutdown() !=
        SpatialProcessServicesResult::shutdown_complete) {
        return GodotSpatialProcessRuntimeResult::live_children;
    }
    state.process.reset();
    state.worker.reset();
    return GodotSpatialProcessRuntimeResult::shutdown_complete;
}

GodotSpatialProcessRuntimeSnapshot
godot_spatial_process_runtime_snapshot() noexcept {
    RuntimeState& state = runtime_state();
    std::scoped_lock lock(state.mutex);
    GodotSpatialProcessRuntimeSnapshot snapshot;
    snapshot.initialized = state.process != nullptr && state.worker != nullptr;
    if (state.worker) {
        const GodotWorkerTaskProcessorSnapshot worker = state.worker->snapshot();
        snapshot.worker_valid = worker.valid;
        snapshot.worker_accepting_tasks = worker.accepting_tasks;
        snapshot.worker_scheduled_tasks = worker.scheduled_tasks;
        snapshot.worker_completed_tasks = worker.completed_tasks;
        snapshot.worker_active_tasks = worker.active_tasks;
    }
    if (state.process) {
        snapshot.process = state.process->snapshot();
    }
    return snapshot;
}

const GodotSpatialProcessRuntimeIdentity&
godot_spatial_process_runtime_identity() noexcept {
    static constexpr GodotSpatialProcessRuntimeIdentity identity{
        "gdspatial.core.godot_spatial_process_runtime.internal.v1",
        true,
        true,
        true,
        false,
        "godot::WorkerThreadPool::add_native_task",
        false,
        false,
        false,
    };
    return identity;
}

} // namespace gdspatial
