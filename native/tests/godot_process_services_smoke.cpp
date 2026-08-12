#include <gdspatial/core/godot_worker_task_processor.h>
#include <gdspatial/core/spatial_process_services.h>
#include <gdspatial/core/spatial_view_context.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/Future.h>

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <atomic>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gdspatial::test {

class GodotProcessServicesSmoke final : public godot::Node3D {
    GDCLASS(GodotProcessServicesSmoke, godot::Node3D)

public:
    void _ready() override {
        set_process(true);

        godot::RenderingServer* rendering_server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* rendering_device = rendering_server == nullptr
            ? nullptr
            : rendering_server->get_rendering_device();
        world_ = get_world_3d();
        godot::WorkerThreadPool* worker_pool =
            godot::WorkerThreadPool::get_singleton();
        if (rendering_device == nullptr || world_.is_null() || worker_pool == nullptr) {
            fail("Godot RenderingDevice, World3D, or WorkerThreadPool is unavailable");
            return;
        }

        device_owner_id_ = rendering_device->get_instance_id();
        world_owner_id_ = world_->get_instance_id();
        scenario_valid_ = world_->get_scenario().is_valid();
        space_valid_ = world_->get_space().is_valid();
        if (device_owner_id_ == 0 || world_owner_id_ == 0 ||
            device_owner_id_ == world_owner_id_ || !scenario_valid_ || !space_valid_) {
            fail("Godot runtime identities or World3D RIDs are invalid");
            return;
        }

        processor_ = std::make_shared<GodotWorkerTaskProcessor>();
        if (!processor_->valid()) {
            fail("Godot WorkerThreadPool adapter is invalid");
            return;
        }
        services_ = std::make_unique<SpatialProcessServices>(processor_);
        if (!services_->valid() ||
            services_->register_rendering_device(device_owner_id_, budget_config()) !=
                SpatialProcessServicesResult::registered ||
            services_->register_world(world_owner_id_, device_owner_id_) !=
                SpatialProcessServicesResult::registered) {
            fail("real RenderingDevice or World3D registration failed");
            return;
        }
        device_registered_ = true;
        world_registered_ = true;

        if (!initialize_explicit_views()) {
            fail("explicit runtime/editor view registration failed");
            return;
        }

        SpatialAccessorRouteConfig local_route;
        local_route.enable_project_res = true;
        local_route.declared_project_root_uri = "res://";
        SpatialAccessorRouteConfig combined_route = local_route;
        combined_route.enable_remote_https = true;
        combined_route.remote_options.allowed_origins = {
            "https://tiles.example",
        };
        combined_route.remote_options.credential_partition = "smoke-public";
        if (!services_->make_asset_accessor(local_route) ||
            !services_->make_asset_accessor(combined_route)) {
            fail("process-owned PCK/HTTPS route construction failed");
            return;
        }
        if (services_->telemetry().set_gauge(
                SpatialTelemetryGauge::tile_selected,
                2) != SpatialTelemetryResult::accepted ||
            services_->telemetry().record_timing(
                SpatialTelemetryStage::selection,
                1000) != SpatialTelemetryResult::accepted ||
            services_->telemetry().record_error(
                SpatialTelemetryErrorCategory::missing_feature,
                SpatialTelemetryStage::render_prepare,
                world_owner_id_,
                1) != SpatialTelemetryResult::accepted) {
            fail("structured telemetry publication failed");
            return;
        }
        const SpatialTelemetrySnapshot telemetry =
            services_->telemetry_snapshot();
        if (telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_process)] != 1 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_rendering_device)] != 1 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_world)] != 1 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_view)] != 2 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::tile_selected)] != 2 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::physical_gpu_configured_bytes)] !=
                budget_config().device_gpu_bytes ||
            telemetry.error_counts[static_cast<std::size_t>(
                SpatialTelemetryErrorCategory::missing_feature)] != 1 ||
            telemetry.timings[static_cast<std::size_t>(
                SpatialTelemetryStage::selection)].samples != 1) {
            fail("structured telemetry composition is incomplete");
            return;
        }

        futures_.reserve(task_count);
        for (std::uint64_t index = 0; index < task_count; ++index) {
            futures_.emplace_back(
                services_->async_system()
                    .runInWorkerThread([this, index]() {
                        const std::int64_t caller_task =
                            godot::WorkerThreadPool::get_singleton()->get_caller_task_id();
                        if (caller_task == godot::WorkerThreadPool::INVALID_TASK_ID) {
                            worker_identity_failures_.fetch_add(
                                1,
                                std::memory_order_relaxed);
                        }
                        worker_sum_.fetch_add(index + 1, std::memory_order_relaxed);
                        worker_callbacks_.fetch_add(1, std::memory_order_release);
                    })
                    .thenInMainThread([this]() {
                        main_callbacks_.fetch_add(1, std::memory_order_release);
                    }));
        }
    }

    void _process(double) override {
        ++frames_;
        if (services_) {
            services_->async_system().dispatchMainThreadTasks();
        }
        if (failed_) {
            finish_failure();
            return;
        }
        if (main_callbacks_.load(std::memory_order_acquire) == task_count) {
            finish_success();
            return;
        }
        if (frames_ > 1200) {
            fail("timed out waiting for WorkerThreadPool and main-thread continuations");
        }
    }

protected:
    static void _bind_methods() {}

private:
    [[nodiscard]] static SpatialBudgetConfig budget_config() noexcept {
        return {
            64 * 1024 * 1024,
            16 * 1024 * 1024,
            32 * 1024 * 1024,
            8 * 1024 * 1024,
            4 * 1024 * 1024,
            48 * 1024 * 1024,
            8,
        };
    }

    [[nodiscard]] static std::array<double, 16> projection_values(
        const godot::Projection& projection) {
        std::array<double, 16> result{};
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                result[static_cast<std::size_t>(column * 4 + row)] =
                    static_cast<double>(projection[column][row]);
            }
        }
        return result;
    }

    [[nodiscard]] static SpatialViewInput camera_input(
        godot::Camera3D& camera,
        godot::Viewport& viewport,
        SpatialViewSourceKind source,
        std::uint32_t width,
        std::uint32_t height) {
        SpatialViewInput input;
        input.source = source;
        input.camera_owner_id = camera.get_instance_id();
        input.viewport_owner_id = viewport.get_instance_id();
        input.view_matrix = projection_values(
            godot::Projection(camera.get_camera_transform().affine_inverse()));
        input.projection_matrix = projection_values(camera.get_camera_projection());
        input.viewport_width = width;
        input.viewport_height = height;
        input.subview_count = 1;
        return input;
    }

    [[nodiscard]] bool initialize_explicit_views() {
        godot::Viewport* main_viewport = get_viewport();
        if (main_viewport == nullptr) {
            return false;
        }

        runtime_camera_ = memnew(godot::Camera3D);
        runtime_camera_->set_name("ExplicitRuntimeCamera");
        add_child(runtime_camera_);
        runtime_camera_->set_perspective(70.0F, 0.1F, 10000.0F);
        runtime_camera_->set_position(godot::Vector3(2.0F, 3.0F, 8.0F));

        editor_viewport_ = memnew(godot::SubViewport);
        editor_viewport_->set_name("ExplicitEditorViewport");
        editor_viewport_->set_size(godot::Vector2i(160, 90));
        editor_viewport_->set_update_mode(godot::SubViewport::UPDATE_DISABLED);
        add_child(editor_viewport_);
        editor_camera_ = memnew(godot::Camera3D);
        editor_camera_->set_name("ExplicitEditorCamera");
        editor_viewport_->add_child(editor_camera_);
        editor_camera_->set_perspective(55.0F, 0.25F, 5000.0F);
        editor_camera_->set_position(godot::Vector3(-5.0F, 4.0F, 12.0F));

        runtime_view_id_ = runtime_camera_->get_instance_id();
        editor_view_id_ = editor_camera_->get_instance_id();
        if (runtime_view_id_ == 0 || editor_view_id_ == 0 ||
            runtime_view_id_ == editor_view_id_) {
            return false;
        }
        if (services_->register_view(runtime_view_id_, world_owner_id_) !=
            SpatialProcessServicesResult::registered) {
            return false;
        }
        runtime_view_registered_ = true;
        if (services_->register_view(editor_view_id_, world_owner_id_) !=
            SpatialProcessServicesResult::registered) {
            return false;
        }
        editor_view_registered_ = true;

        runtime_view_ = services_->make_view_context(
            runtime_view_id_,
            "gaussian-sort-v1",
            "gaussian-pipeline-v1");
        editor_view_ = services_->make_view_context(
            editor_view_id_,
            "mesh-cull-v1",
            "mesh-pipeline-v1");
        if (!runtime_view_ || !editor_view_ ||
            runtime_view_->begin_frame(256 * 1024) !=
                SpatialViewContextResult::no_valid_view ||
            runtime_view_->snapshot().workspace_tickets != 0) {
            return false;
        }

        const SpatialViewInput runtime_input = camera_input(
            *runtime_camera_,
            *main_viewport,
            SpatialViewSourceKind::runtime_camera,
            320,
            180);
        const SpatialViewInput editor_input = camera_input(
            *editor_camera_,
            *editor_viewport_,
            SpatialViewSourceKind::editor_camera,
            160,
            90);
        if (runtime_view_->update_input(runtime_input) !=
                SpatialViewContextResult::accepted ||
            editor_view_->update_input(editor_input) !=
                SpatialViewContextResult::accepted ||
            runtime_view_->begin_frame(256 * 1024) !=
                SpatialViewContextResult::accepted ||
            editor_view_->begin_frame(128 * 1024) !=
                SpatialViewContextResult::accepted) {
            return false;
        }

        const SpatialViewContextSnapshot runtime_first = runtime_view_->snapshot();
        const SpatialViewContextSnapshot editor_first = editor_view_->snapshot();
        runtime_camera_->set_position(godot::Vector3(4.0F, 3.0F, 8.0F));
        if (runtime_view_->update_input(camera_input(
                *runtime_camera_,
                *main_viewport,
                SpatialViewSourceKind::runtime_camera,
                320,
                180)) != SpatialViewContextResult::accepted ||
            runtime_view_->begin_frame(384 * 1024) !=
                SpatialViewContextResult::accepted) {
            return false;
        }
        const SpatialViewContextSnapshot runtime_second = runtime_view_->snapshot();
        const SpatialViewContextSnapshot editor_unchanged = editor_view_->snapshot();
        views_independent_ =
            runtime_first.workspace_identity != editor_first.workspace_identity &&
            runtime_second.view_generation == runtime_first.view_generation + 1 &&
            runtime_second.frame_generation == runtime_first.frame_generation + 1 &&
            editor_unchanged.view_generation == editor_first.view_generation &&
            editor_unchanged.frame_generation == editor_first.frame_generation &&
            services_->world_snapshot(world_owner_id_)->registered_views == 2;
        return views_independent_;
    }

    [[nodiscard]] bool drain_explicit_views() {
        bool success = true;
        if (runtime_view_) {
            success = runtime_view_->begin_shutdown() ==
                    SpatialViewContextResult::shutdown_started &&
                runtime_view_->finish_shutdown(true) ==
                    SpatialViewContextResult::shutdown_complete &&
                success;
            runtime_view_.reset();
        }
        if (editor_view_) {
            success = editor_view_->begin_shutdown() ==
                    SpatialViewContextResult::shutdown_started &&
                editor_view_->finish_shutdown(true) ==
                    SpatialViewContextResult::shutdown_complete &&
                success;
            editor_view_.reset();
        }
        if (runtime_view_registered_) {
            success = services_->remove_view(runtime_view_id_) ==
                    SpatialProcessServicesResult::removed &&
                success;
            runtime_view_registered_ = false;
        }
        if (editor_view_registered_) {
            success = services_->remove_view(editor_view_id_) ==
                    SpatialProcessServicesResult::removed &&
                success;
            editor_view_registered_ = false;
        }
        return success;
    }

    void finish_success() {
        if (done_) {
            return;
        }
        done_ = true;
        const std::uint64_t expected_sum = task_count * (task_count + 1) / 2;
        if (worker_callbacks_.load(std::memory_order_acquire) != task_count ||
            worker_identity_failures_.load(std::memory_order_acquire) != 0 ||
            worker_sum_.load(std::memory_order_acquire) != expected_sum) {
            fail("worker callbacks did not execute on Godot native pool tasks");
            done_ = false;
            return;
        }

        if (services_->begin_shutdown() !=
                SpatialProcessServicesResult::shutdown_started ||
            !processor_->begin_shutdown()) {
            fail("shutdown admission did not close once");
            done_ = false;
            return;
        }
        processor_->wait_for_idle();
        const GodotWorkerTaskProcessorSnapshot worker = processor_->snapshot();
        if (worker.scheduled_tasks != task_count ||
            worker.completed_tasks != task_count || worker.active_tasks != 0 ||
            worker.inline_fallback_tasks != 0 || worker.late_tasks != 0 ||
            worker.schedule_failures != 0 || worker.task_exceptions != 0) {
            fail("WorkerThreadPool adapter counters did not reconcile");
            done_ = false;
            return;
        }

        if (!views_independent_ || !drain_explicit_views()) {
            fail("explicit view contexts did not remain isolated or drain");
            done_ = false;
            return;
        }
        (void)services_->telemetry().set_gauge(
            SpatialTelemetryGauge::tile_selected,
            0);

        if (services_->remove_world(world_owner_id_) !=
                SpatialProcessServicesResult::removed ||
            services_->remove_rendering_device(device_owner_id_) !=
                SpatialProcessServicesResult::removed ||
            services_->finish_shutdown() !=
                SpatialProcessServicesResult::shutdown_complete) {
            fail("real World3D and RenderingDevice reverse teardown failed");
            done_ = false;
            return;
        }
        world_registered_ = false;
        device_registered_ = false;
        const SpatialProcessServicesSnapshot process = services_->snapshot();
        const SpatialTelemetrySnapshot telemetry =
            services_->telemetry_snapshot();
        if (!process.shutdown_complete || process.rendering_device_domains != 0 ||
            process.world_runtimes != 0 || process.live_tilesets != 0 ||
            process.live_views != 0 || process.accessor_routers_created != 2 ||
            process.view_contexts_created != 2) {
            fail("process service shutdown did not reach exact zero");
            done_ = false;
            return;
        }
        if (telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_process)] != 0 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_rendering_device)] != 0 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_world)] != 0 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::owner_view)] != 0 ||
            telemetry.gauges[static_cast<std::size_t>(
                SpatialTelemetryGauge::tile_selected)] != 0) {
            fail("structured telemetry live gauges did not reconcile");
            done_ = false;
            return;
        }

        futures_.clear();
        godot::UtilityFunctions::print(
            "[gdspatial-process-services] PASS tasks=64 main=64 active=0 "
            "device_domains=0 worlds=0 views=2-independent no_view=observable "
            "scenario=valid space=valid routes=res,https telemetry=structured-secret-free");
        get_tree()->quit(0);
    }

    void fail(const std::string& message) {
        if (failed_) {
            return;
        }
        failed_ = true;
        failure_message_ = message;
    }

    void finish_failure() {
        if (done_) {
            return;
        }
        done_ = true;
        if (services_) {
            (void)services_->begin_shutdown();
        }
        if (processor_) {
            (void)processor_->begin_shutdown();
            processor_->wait_for_idle();
        }
        if (services_) {
            services_->async_system().dispatchMainThreadTasks();
            (void)drain_explicit_views();
            if (world_registered_) {
                world_registered_ =
                    services_->remove_world(world_owner_id_) !=
                    SpatialProcessServicesResult::removed;
            }
            if (device_registered_ && !world_registered_) {
                device_registered_ =
                    services_->remove_rendering_device(device_owner_id_) !=
                    SpatialProcessServicesResult::removed;
            }
            (void)services_->finish_shutdown();
        }
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-process-services] FAIL ") +
            godot::String::utf8(failure_message_.c_str()));
        get_tree()->quit(1);
    }

    static constexpr std::uint64_t task_count = 64;
    godot::Ref<godot::World3D> world_;
    std::shared_ptr<GodotWorkerTaskProcessor> processor_;
    std::unique_ptr<SpatialProcessServices> services_;
    std::unique_ptr<SpatialViewContext> runtime_view_;
    std::unique_ptr<SpatialViewContext> editor_view_;
    std::vector<CesiumAsync::Future<void>> futures_;
    std::atomic<std::uint64_t> worker_callbacks_{0};
    std::atomic<std::uint64_t> main_callbacks_{0};
    std::atomic<std::uint64_t> worker_identity_failures_{0};
    std::atomic<std::uint64_t> worker_sum_{0};
    SpatialOwnerId device_owner_id_ = 0;
    SpatialOwnerId world_owner_id_ = 0;
    SpatialOwnerId runtime_view_id_ = 0;
    SpatialOwnerId editor_view_id_ = 0;
    godot::Camera3D* runtime_camera_ = nullptr;
    godot::Camera3D* editor_camera_ = nullptr;
    godot::SubViewport* editor_viewport_ = nullptr;
    std::uint64_t frames_ = 0;
    bool scenario_valid_ = false;
    bool space_valid_ = false;
    bool device_registered_ = false;
    bool world_registered_ = false;
    bool runtime_view_registered_ = false;
    bool editor_view_registered_ = false;
    bool views_independent_ = false;
    bool failed_ = false;
    bool done_ = false;
    std::string failure_message_;
};

void initialize_process_services_smoke(godot::ModuleInitializationLevel level) {
    if (level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    godot::ClassDB::register_class<GodotProcessServicesSmoke>();
}

void uninitialize_process_services_smoke(godot::ModuleInitializationLevel) {}

} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT gdspatial_process_services_smoke_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(
        gdspatial::test::initialize_process_services_smoke);
    init_object.register_terminator(
        gdspatial::test::uninitialize_process_services_smoke);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
