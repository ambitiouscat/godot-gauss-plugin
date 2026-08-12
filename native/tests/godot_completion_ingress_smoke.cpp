#include <gdspatial/core/godot_buffer_completion_ingress.h>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace gdspatial::test {
namespace {

constexpr SpatialTilesetOwnerId tileset_owner_id = 3001;
constexpr SpatialAdapterOwnerId adapter_owner_id = 4001;
constexpr SpatialGeneration tileset_generation = 1;

[[nodiscard]] SpatialContentOwnerTag make_tag(
    SpatialContentId content_id,
    SpatialGeneration content_generation) noexcept {
    return SpatialContentOwnerTag{
        tileset_owner_id,
        adapter_owner_id,
        content_id,
        tileset_generation,
        content_generation,
    };
}

[[nodiscard]] int result_code(GodotCompletionIngressResult result) noexcept {
    return static_cast<int>(result);
}

} // namespace

class GodotCompletionIngressSmoke final : public godot::Node {
    GDCLASS(GodotCompletionIngressSmoke, godot::Node)

public:
    GodotCompletionIngressSmoke()
        : readiness_(tileset_owner_id),
          success_tag_(make_tag(5101, 1)),
          cancel_tag_(make_tag(5102, 1)),
          stale_tag_(make_tag(5103, 1)),
          shutdown_probe_tag_(make_tag(5104, 1)) {}

    void _ready() override {
        set_process(true);
        ingress_.instantiate();
        ingress_owner_ = ingress_.ptr();
        if (ingress_owner_ == nullptr ||
            ingress_owner_->configure(readiness_) !=
                GodotCompletionIngressResult::configured ||
            !prepare_selection(1, success_tag_)) {
            fail("initial configuration failed");
            return;
        }
        schedule_render_case(0);
    }

    void _process(double) override {
        ++process_frames_;
        if (process_frames_ > 1200 && !failed_) {
            fail("timed out waiting for a fence-backed callback");
        }

        if (failed_) {
            drain_failed_run();
            return;
        }

        switch (phase_) {
            case 0:
                poll_success();
                break;
            case 1:
                poll_cancel();
                break;
            case 2:
                poll_stale();
                break;
            case 3:
                poll_shutdown();
                break;
            default:
                break;
        }
    }

protected:
    static void _bind_methods() {}

private:
    [[nodiscard]] bool prepare_selection(
        SpatialGeneration selection_generation,
        const SpatialContentOwnerTag& tag) {
        return readiness_.consume_cesium_selection(
                   tileset_generation,
                   selection_generation,
                   SpatialRefinementMode::replace,
                   true,
                   {tag}) == SpatialReadinessResult::accepted &&
               readiness_.mark_decoded(tag) == SpatialReadinessResult::accepted &&
               readiness_.mark_main_prepared(tag) == SpatialReadinessResult::accepted &&
               readiness_.mark_upload_submitted(tag) == SpatialReadinessResult::accepted;
    }

    void schedule_render_case(std::int64_t scenario) {
        godot::RenderingServer* server = godot::RenderingServer::get_singleton();
        if (server == nullptr) {
            fail("RenderingServer is unavailable");
            return;
        }
        server->call_on_render_thread(
            callable_mp(this, &GodotCompletionIngressSmoke::run_render_case)
                .bind(scenario));
    }

    void run_render_case(std::int64_t scenario) {
        godot::RenderingServer* server = godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        render_thread_confirmed_.store(
            server != nullptr && server->is_on_render_thread(),
            std::memory_order_release);
        if (device == nullptr || ingress_owner_ == nullptr) {
            render_result_[static_cast<std::size_t>(scenario)].store(
                -1,
                std::memory_order_release);
            render_done_[static_cast<std::size_t>(scenario)].store(
                true,
                std::memory_order_release);
            return;
        }

        godot::PackedByteArray bytes;
        bytes.resize(16);
        for (std::int64_t i = 0; i < bytes.size(); ++i) {
            bytes.ptrw()[i] = static_cast<std::uint8_t>(scenario * 16 + i);
        }
        const godot::RID buffer = device->storage_buffer_create(16, bytes);
        if (!buffer.is_valid()) {
            render_result_[static_cast<std::size_t>(scenario)].store(
                -2,
                std::memory_order_release);
            render_done_[static_cast<std::size_t>(scenario)].store(
                true,
                std::memory_order_release);
            return;
        }
        buffers_.push_back(buffer);

        const SpatialContentOwnerTag* tag = &success_tag_;
        if (scenario == 1) {
            tag = &cancel_tag_;
        } else if (scenario == 2) {
            tag = &stale_tag_;
        }
        const GodotCompletionIngressResult submit =
            ingress_owner_->submit_buffer_completion(*device, buffer, *tag, 0, 16);
        render_result_[static_cast<std::size_t>(scenario)].store(
            result_code(submit),
            std::memory_order_release);

        if (scenario == 1 && submit == GodotCompletionIngressResult::scheduled) {
            cancel_result_.store(
                result_code(ingress_owner_->cancel_content(cancel_tag_)),
                std::memory_order_release);
        } else if (
            scenario == 2 && submit == GodotCompletionIngressResult::scheduled) {
            stale_invalidation_result_.store(
                static_cast<int>(
                    readiness_.invalidate_tileset_generation(tileset_generation)),
                std::memory_order_release);
        }
        render_done_[static_cast<std::size_t>(scenario)].store(
            true,
            std::memory_order_release);
    }

    void run_shutdown_probe() {
        godot::RenderingServer* server = godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (device == nullptr || buffers_.empty() || ingress_owner_ == nullptr) {
            drain_result_.store(-1, std::memory_order_release);
            shutdown_result_.store(-1, std::memory_order_release);
        } else {
            drain_result_.store(
                result_code(ingress_owner_->confirm_render_thread_drain()),
                std::memory_order_release);
            shutdown_result_.store(
                result_code(ingress_owner_->submit_buffer_completion(
                    *device,
                    buffers_.front(),
                    shutdown_probe_tag_,
                    0,
                    16)),
                std::memory_order_release);
        }
        if (device != nullptr) {
            for (const godot::RID& buffer : buffers_) {
                if (buffer.is_valid()) {
                    device->free_rid(buffer);
                }
            }
        }
        buffers_.clear();
        shutdown_done_.store(true, std::memory_order_release);
    }

    void run_cleanup() {
        godot::RenderingServer* server = godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (ingress_owner_ != nullptr) {
            (void)ingress_owner_->confirm_render_thread_drain();
        }
        if (device != nullptr) {
            for (const godot::RID& buffer : buffers_) {
                if (buffer.is_valid()) {
                    device->free_rid(buffer);
                }
            }
        }
        buffers_.clear();
        cleanup_done_.store(true, std::memory_order_release);
    }

    void poll_success() {
        const GodotCompletionIngressSnapshot ingress = ingress_owner_->snapshot();
        if (!render_done_[0].load(std::memory_order_acquire) ||
            ingress.pending_callbacks != 0 || ingress.accepted_completions != 1) {
            return;
        }
        const SpatialReadinessSnapshot before_commit = readiness_.snapshot();
        if (render_result_[0].load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::scheduled) ||
            before_commit.render_ready_content != 1 ||
            before_commit.displayable_content != 0 ||
            !before_commit.ancestor_displayable ||
            readiness_.commit_at_frame_boundary(tileset_generation, 1) !=
                SpatialReadinessResult::committed) {
            fail("success path violated pre-commit fallback or frame publication");
            return;
        }
        const SpatialReadinessSnapshot committed = readiness_.snapshot();
        if (committed.displayable_content != 1 ||
            committed.ancestor_displayable || !committed.replacement_committed) {
            fail("success path did not atomically replace the fallback");
            return;
        }
        if (ingress_owner_->cancel_content(success_tag_) !=
                GodotCompletionIngressResult::cancelled) {
            fail("post-completion cancellation was not accepted");
            return;
        }
        const SpatialReadinessSnapshot rolled_back = readiness_.snapshot();
        if (rolled_back.displayable_content != 0 ||
            !rolled_back.ancestor_displayable ||
            !prepare_selection(2, cancel_tag_)) {
            fail("post-completion cancellation did not restore the fallback");
            return;
        }
        phase_ = 1;
        schedule_render_case(1);
    }

    void poll_cancel() {
        const GodotCompletionIngressSnapshot ingress = ingress_owner_->snapshot();
        if (!render_done_[1].load(std::memory_order_acquire) ||
            ingress.pending_callbacks != 0 || ingress.suppressed_callbacks != 1) {
            return;
        }
        const SpatialReadinessSnapshot cancelled = readiness_.snapshot();
        if (render_result_[1].load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::scheduled) ||
            cancel_result_.load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::cancelled) ||
            ingress.logical_cancellations != 2 ||
            ingress.accepted_completions != 1 ||
            cancelled.render_ready_content != 0 ||
            cancelled.displayable_content != 0 ||
            !cancelled.ancestor_displayable ||
            readiness_.is_displayable(cancel_tag_) ||
            !prepare_selection(3, stale_tag_)) {
            fail("logical cancellation did not suppress late publication");
            return;
        }
        phase_ = 2;
        schedule_render_case(2);
    }

    void poll_stale() {
        const GodotCompletionIngressSnapshot ingress = ingress_owner_->snapshot();
        if (!render_done_[2].load(std::memory_order_acquire) ||
            ingress.pending_callbacks != 0 || ingress.stale_callbacks != 1) {
            return;
        }
        const SpatialReadinessSnapshot stale = readiness_.snapshot();
        if (render_result_[2].load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::scheduled) ||
            stale_invalidation_result_.load(std::memory_order_acquire) !=
                static_cast<int>(SpatialReadinessResult::accepted) ||
            ingress.scheduled_callbacks != 3 ||
            ingress.accepted_completions != 1 ||
            stale.render_ready_content != 0 || stale.displayable_content != 0 ||
            !stale.ancestor_displayable) {
            fail("stale generation callback was not rejected fail-closed");
            return;
        }

        ingress_owner_->begin_shutdown();
        godot::RenderingServer* server = godot::RenderingServer::get_singleton();
        if (server == nullptr) {
            fail("RenderingServer disappeared before shutdown probe");
            return;
        }
        phase_ = 3;
        server->call_on_render_thread(
            callable_mp(this, &GodotCompletionIngressSmoke::run_shutdown_probe));
    }

    void poll_shutdown() {
        if (!shutdown_done_.load(std::memory_order_acquire)) {
            return;
        }
        const GodotCompletionIngressSnapshot ingress = ingress_owner_->snapshot();
        if (shutdown_result_.load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::admission_closed) ||
            drain_result_.load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::drained) ||
            ingress.accepting_submissions || !ingress.safe_to_destroy ||
            ingress.pending_callbacks != 0 ||
            ingress.callback_thread_violations != 0 ||
            !render_thread_confirmed_.load(std::memory_order_acquire)) {
            fail("shutdown admission or callback ownership contract failed");
            return;
        }
        godot::UtilityFunctions::print(
            "[gdspatial-completion-ingress] PASS "
            "scheduled=3 accepted=1 cancelled=2 suppressed=1 stale=1 pending=0");
        phase_ = 4;
        get_tree()->quit(0);
    }

    void fail(const std::string& message) {
        if (failed_) {
            return;
        }
        failed_ = true;
        failure_message_ = message;
        if (ingress_owner_ != nullptr) {
            ingress_owner_->suppress_all_pending();
        }
    }

    void drain_failed_run() {
        if (ingress_owner_ != nullptr &&
            ingress_owner_->snapshot().pending_callbacks != 0) {
            return;
        }
        if (!cleanup_scheduled_) {
            godot::RenderingServer* server = godot::RenderingServer::get_singleton();
            if (server == nullptr) {
                finish_failure();
                return;
            }
            cleanup_scheduled_ = true;
            server->call_on_render_thread(
                callable_mp(this, &GodotCompletionIngressSmoke::run_cleanup));
            return;
        }
        if (cleanup_done_.load(std::memory_order_acquire)) {
            finish_failure();
        }
    }

    void finish_failure() {
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-completion-ingress] FAIL ") +
            godot::String::utf8(failure_message_.c_str()));
        get_tree()->quit(1);
    }

    SpatialReadinessOverlay readiness_;
    godot::Ref<GodotBufferCompletionIngress> ingress_;
    GodotBufferCompletionIngress* ingress_owner_ = nullptr;
    const SpatialContentOwnerTag success_tag_;
    const SpatialContentOwnerTag cancel_tag_;
    const SpatialContentOwnerTag stale_tag_;
    const SpatialContentOwnerTag shutdown_probe_tag_;
    std::vector<godot::RID> buffers_;
    std::array<std::atomic<bool>, 3> render_done_{};
    std::array<std::atomic<int>, 3> render_result_{};
    std::atomic<int> cancel_result_{-1};
    std::atomic<int> stale_invalidation_result_{-1};
    std::atomic<int> shutdown_result_{-1};
    std::atomic<int> drain_result_{-1};
    std::atomic<bool> shutdown_done_{false};
    std::atomic<bool> cleanup_done_{false};
    std::atomic<bool> render_thread_confirmed_{false};
    std::uint64_t process_frames_ = 0;
    int phase_ = 0;
    bool failed_ = false;
    bool cleanup_scheduled_ = false;
    std::string failure_message_;
};

void initialize_completion_ingress_smoke(godot::ModuleInitializationLevel level) {
    if (level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    godot::ClassDB::register_internal_class<GodotBufferCompletionIngress>();
    godot::ClassDB::register_class<GodotCompletionIngressSmoke>();
}

void uninitialize_completion_ingress_smoke(godot::ModuleInitializationLevel) {}

} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT gdspatial_completion_ingress_smoke_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(
        gdspatial::test::initialize_completion_ingress_smoke);
    init_object.register_terminator(
        gdspatial::test::uninitialize_completion_ingress_smoke);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
