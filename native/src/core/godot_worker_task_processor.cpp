#include <gdspatial/core/godot_worker_task_processor.h>

#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/variant/string.hpp>

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <utility>

namespace gdspatial {

struct GodotWorkerTaskProcessor::SharedState final {
    mutable std::mutex mutex;
    std::condition_variable idle;
    godot::WorkerThreadPool* pool = nullptr;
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

struct GodotWorkerTaskProcessor::TaskEnvelope final {
    std::shared_ptr<SharedState> state;
    std::function<void()> task;
};

void GodotWorkerTaskProcessor::run_inline_fallback(
    const std::shared_ptr<SharedState>& state,
    std::function<void()> task) noexcept {
    bool threw = false;
    try {
        if (task) {
            task();
        }
    } catch (...) {
        threw = true;
    }
    std::scoped_lock lock(state->mutex);
    ++state->completed_tasks;
    state->task_exceptions += threw ? 1U : 0U;
}

GodotWorkerTaskProcessor::GodotWorkerTaskProcessor()
    : state_(std::make_shared<SharedState>()) {
    state_->pool = godot::WorkerThreadPool::get_singleton();
    state_->valid = state_->pool != nullptr;
    state_->accepting_tasks = state_->valid;
}

GodotWorkerTaskProcessor::~GodotWorkerTaskProcessor() {
    (void)begin_shutdown();
    wait_for_idle();
}

void GodotWorkerTaskProcessor::startTask(std::function<void()> task) {
    const std::shared_ptr<SharedState> state = state_;
    godot::WorkerThreadPool* pool = nullptr;
    {
        std::scoped_lock lock(state->mutex);
        if (!state->valid || !state->accepting_tasks) {
            ++state->inline_fallback_tasks;
            ++state->late_tasks;
        } else if (!task) {
            ++state->inline_fallback_tasks;
            ++state->schedule_failures;
        } else {
            pool = state->pool;
            ++state->scheduled_tasks;
            ++state->active_tasks;
        }
    }

    if (pool == nullptr) {
        run_inline_fallback(state, std::move(task));
        return;
    }

    auto* envelope = new (std::nothrow) TaskEnvelope{state, std::move(task)};
    if (envelope == nullptr) {
        {
            std::scoped_lock lock(state->mutex);
            --state->active_tasks;
            ++state->inline_fallback_tasks;
            ++state->schedule_failures;
            if (state->active_tasks == 0) {
                state->idle.notify_all();
            }
        }
        run_inline_fallback(state, std::move(task));
        return;
    }

    const godot::WorkerThreadPool::TaskID task_id = pool->add_native_task(
        &GodotWorkerTaskProcessor::run_native_task,
        envelope,
        false,
        godot::String("GDSpatial Cesium worker task"));
    if (task_id != godot::WorkerThreadPool::INVALID_TASK_ID) {
        return;
    }

    std::function<void()> fallback = std::move(envelope->task);
    delete envelope;
    {
        std::scoped_lock lock(state->mutex);
        --state->active_tasks;
        ++state->inline_fallback_tasks;
        ++state->schedule_failures;
        if (state->active_tasks == 0) {
            state->idle.notify_all();
        }
    }
    run_inline_fallback(state, std::move(fallback));
}

void GodotWorkerTaskProcessor::run_native_task(void* userdata) noexcept {
    std::unique_ptr<TaskEnvelope> envelope(static_cast<TaskEnvelope*>(userdata));
    const std::shared_ptr<SharedState> state = envelope->state;
    bool threw = false;
    try {
        envelope->task();
    } catch (...) {
        threw = true;
    }

    std::scoped_lock lock(state->mutex);
    if (state->active_tasks != 0) {
        --state->active_tasks;
    }
    ++state->completed_tasks;
    state->task_exceptions += threw ? 1U : 0U;
    if (state->active_tasks == 0) {
        state->idle.notify_all();
    }
}

bool GodotWorkerTaskProcessor::valid() const noexcept {
    return snapshot().valid;
}

bool GodotWorkerTaskProcessor::begin_shutdown() noexcept {
    std::scoped_lock lock(state_->mutex);
    if (!state_->accepting_tasks) {
        return false;
    }
    state_->accepting_tasks = false;
    return true;
}

void GodotWorkerTaskProcessor::wait_for_idle() noexcept {
    std::unique_lock lock(state_->mutex);
    state_->idle.wait(lock, [this] { return state_->active_tasks == 0; });
}

GodotWorkerTaskProcessorSnapshot
GodotWorkerTaskProcessor::snapshot() const noexcept {
    std::scoped_lock lock(state_->mutex);
    return {
        state_->valid,
        state_->accepting_tasks,
        state_->scheduled_tasks,
        state_->completed_tasks,
        state_->active_tasks,
        state_->inline_fallback_tasks,
        state_->late_tasks,
        state_->schedule_failures,
        state_->task_exceptions,
    };
}

const GodotWorkerTaskProcessorIdentity&
godot_worker_task_processor_identity() noexcept {
    static constexpr GodotWorkerTaskProcessorIdentity identity{
        "gdspatial.core.godot_worker_task_processor.internal.v1",
        "godot::WorkerThreadPool::add_native_task",
        true,
        true,
        false,
        false,
        false,
    };
    return identity;
}

} // namespace gdspatial
