#pragma once

#include <CesiumAsync/ITaskProcessor.h>

#include <cstdint>
#include <memory>
#include <string_view>

namespace gdspatial {

struct GodotWorkerTaskProcessorSnapshot final {
    bool valid = false;
    bool accepting_tasks = false;
    std::uint64_t scheduled_tasks = 0;
    std::uint64_t completed_tasks = 0;
    std::uint64_t active_tasks = 0;
    std::uint64_t inline_fallback_tasks = 0;
    std::uint64_t late_tasks = 0;
    std::uint64_t schedule_failures = 0;
    std::uint64_t task_exceptions = 0;
};

struct GodotWorkerTaskProcessorIdentity final {
    std::string_view id;
    std::string_view backend;
    bool callbacks_own_shared_state;
    bool shutdown_waits_for_idle;
    bool owns_threads;
    bool touches_scene_tree;
    bool touches_rendering_device;
};

// Cesium worker adapter backed by Godot's process-wide WorkerThreadPool.
// The adapter does not create threads. Its shared callback state remains alive
// until the final scheduled native task returns.
class GodotWorkerTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    GodotWorkerTaskProcessor();
    ~GodotWorkerTaskProcessor() override;

    GodotWorkerTaskProcessor(const GodotWorkerTaskProcessor&) = delete;
    GodotWorkerTaskProcessor& operator=(const GodotWorkerTaskProcessor&) = delete;

    void startTask(std::function<void()> task) override;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool begin_shutdown() noexcept;
    void wait_for_idle() noexcept;
    [[nodiscard]] GodotWorkerTaskProcessorSnapshot snapshot() const noexcept;

private:
    struct SharedState;
    struct TaskEnvelope;
    static void run_inline_fallback(
        const std::shared_ptr<SharedState>& state,
        std::function<void()> task) noexcept;
    static void run_native_task(void* userdata) noexcept;

    std::shared_ptr<SharedState> state_;
};

[[nodiscard]] const GodotWorkerTaskProcessorIdentity&
godot_worker_task_processor_identity() noexcept;

} // namespace gdspatial
