#include <gdspatial/core/spatial_process_services.h>
#include <gdspatial/core/spatial_tileset_instance.h>
#include <gdspatial/core/spatial_view_context.h>

#include <CesiumAsync/ITaskProcessor.h>

#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <string_view>
#include <vector>

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-process-services] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-process-services] PASS (" << checks_
                  << " checks; one process, device domains, world runtimes, reverse drain)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override { task(); }
};

[[nodiscard]] gdspatial::SpatialBudgetConfig budget_config(
    std::uint64_t scale = 1) {
    return {
        1024 * scale,
        512 * scale,
        768 * scale,
        256 * scale,
        128 * scale,
        896 * scale,
        4,
    };
}

template <typename Enum>
[[nodiscard]] std::size_t index_of(Enum value) {
    return static_cast<std::size_t>(value);
}

[[nodiscard]] bool one_lifecycle_cycle(
    const std::shared_ptr<CesiumAsync::ITaskProcessor>& processor,
    std::uint64_t offset) {
    using namespace gdspatial;
    SpatialProcessServices services(processor);
    const SpatialOwnerId device = 1000 + offset * 10;
    const SpatialOwnerId world = device + 1;
    return services.valid() &&
        services.register_rendering_device(device, budget_config()) ==
            SpatialProcessServicesResult::registered &&
        services.register_world(world, device) ==
            SpatialProcessServicesResult::registered &&
        services.begin_shutdown() ==
            SpatialProcessServicesResult::shutdown_started &&
        services.remove_world(world) == SpatialProcessServicesResult::removed &&
        services.remove_rendering_device(device) ==
            SpatialProcessServicesResult::removed &&
        services.finish_shutdown() ==
            SpatialProcessServicesResult::shutdown_complete &&
        services.snapshot().shutdown_complete;
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialProcessServicesIdentity& identity =
        spatial_process_services_identity();
    check.expect(
        identity.id == "gdspatial.core.process_services.internal.v1",
        "process service identity");
    check.expect(
        identity.one_per_process && identity.async_system_shared &&
            identity.credit_system_shared && identity.credit_aggregation_shared &&
            identity.telemetry_shared && identity.accessor_policy_shared,
        "process async, credits, telemetry and access policy are shared once");
    check.expect(
        identity.one_budget_domain_per_rendering_device &&
            identity.one_runtime_per_world_and_device,
        "device and world cardinalities are explicit");
    check.expect(
        !identity.owns_tileset_selection &&
            !identity.owns_feature_device_allocations,
        "process owner does not duplicate feature authority");

    SpatialProcessServices invalid(nullptr);
    check.expect(
        !invalid.valid() && !invalid.snapshot().accepting_registrations,
        "missing task processor fails closed");

    const auto processor = std::make_shared<InlineTaskProcessor>();
    SpatialProcessServices services(processor);
    check.expect(
        services.valid() && services.credit_system() &&
            services.snapshot().rendering_device_domains == 0 &&
            services.credit_snapshot().registered_owner_sets == 0 &&
            services.credit_bridge_snapshot().registered_tileset_sources == 0,
        "valid construction owns shared async and credit services only");

    check.expect(
        services.register_rendering_device(10, budget_config()) ==
            SpatialProcessServicesResult::registered &&
            services.register_rendering_device(11, budget_config(2)) ==
                SpatialProcessServicesResult::registered,
        "two physical device domains register independently");
    check.expect(
        services.register_rendering_device(10, budget_config()) ==
            SpatialProcessServicesResult::already_registered &&
            services.register_rendering_device(10, budget_config(3)) ==
                SpatialProcessServicesResult::identity_conflict,
        "device identity is idempotent but configuration is immutable");
    check.expect(
        services.register_rendering_device(0, budget_config()) ==
            SpatialProcessServicesResult::invalid_configuration,
        "invalid physical device owner is rejected");

    check.expect(
        services.register_world(20, 10) == SpatialProcessServicesResult::registered &&
            services.register_world(21, 10) == SpatialProcessServicesResult::registered &&
            services.register_world(30, 11) == SpatialProcessServicesResult::registered,
        "world runtimes bind to explicit devices");
    check.expect(
        services.world_ids() == std::vector<SpatialOwnerId>{20, 21, 30},
        "world runtime enumeration is stable and sorted");
    check.expect(
        services.register_world(20, 10) ==
                SpatialProcessServicesResult::already_registered &&
            services.register_world(20, 11) ==
                SpatialProcessServicesResult::identity_conflict &&
            services.register_world(40, 999) ==
                SpatialProcessServicesResult::not_found,
        "world identity cannot migrate or use a missing device");

    check.expect(
        services.register_view(70, 20) == SpatialProcessServicesResult::registered &&
            services.register_view(71, 20) ==
                SpatialProcessServicesResult::registered &&
            services.register_view(70, 20) ==
                SpatialProcessServicesResult::already_registered &&
            services.register_view(70, 30) ==
                SpatialProcessServicesResult::identity_conflict &&
            services.register_view(72, 999) ==
                SpatialProcessServicesResult::not_found,
        "views register explicitly and cannot migrate between worlds");
    auto runtime_view = services.make_view_context(
        70,
        "gaussian-sort-v1",
        "gaussian-pipeline-v1");
    auto editor_view = services.make_view_context(
        71,
        "mesh-cull-v1",
        "mesh-pipeline-v1");
    check.expect(
        runtime_view && editor_view &&
            services.snapshot().live_views == 2 &&
            services.snapshot().view_contexts_created == 2 &&
            services.world_snapshot(20)->registered_views == 2 &&
            services.view_snapshot(70)->rendering_device_owner_id == 10,
        "process factory binds two independent contexts to one world and device");

    check.expect(
        services.telemetry().set_gauge(
            SpatialTelemetryGauge::tile_selected,
            5) == SpatialTelemetryResult::accepted &&
            services.telemetry().record_timing(
                SpatialTelemetryStage::selection,
                400) == SpatialTelemetryResult::accepted &&
            services.telemetry().record_error(
                SpatialTelemetryErrorCategory::missing_feature,
                SpatialTelemetryStage::render_prepare,
                50,
                1) == SpatialTelemetryResult::accepted,
        "feature lanes can publish numeric structured telemetry through one service");
    const SpatialTelemetrySnapshot active_telemetry =
        services.telemetry_snapshot();
    check.expect(
        active_telemetry.gauges[index_of(
            SpatialTelemetryGauge::owner_process)] == 1 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::owner_rendering_device)] == 2 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::owner_world)] == 3 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::owner_view)] == 2 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::tile_selected)] == 5,
        "process snapshot composes ownership and feature tile state");
    check.expect(
        active_telemetry.gauges[index_of(
            SpatialTelemetryGauge::physical_gpu_configured_bytes)] == 3072 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::staging_upload_configured_bytes)] ==
                1536 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::decoded_cpu_configured_bytes)] == 3072 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::transition_configured_bytes)] == 1024 &&
            active_telemetry.gauges[index_of(
                SpatialTelemetryGauge::view_workspace_configured_bytes)] == 256,
        "process snapshot composes device, world and view budget domains once");
    check.expect(
        active_telemetry.timings[index_of(SpatialTelemetryStage::selection)]
                    .samples == 1 &&
            active_telemetry.error_counts[index_of(
                SpatialTelemetryErrorCategory::missing_feature)] == 1 &&
            active_telemetry.recent_errors.size() == 1,
        "timing and stable error provenance survive snapshot composition");

    SpatialBudgetCoordinator* device_10 = services.budget_coordinator(10);
    const auto world_20 = services.world_snapshot(20);
    const auto device_10_snapshot = services.device_snapshot(10);
    check.expect(
        device_10 && world_20 && world_20->rendering_device_owner_id == 10 &&
            device_10_snapshot && device_10_snapshot->registered_worlds == 2 &&
            device_10_snapshot->budget.registered_worlds == 2,
        "two worlds share exactly one device budget coordinator");

    SpatialAccessorRouteConfig invalid_route;
    check.expect(
        !services.make_asset_accessor(invalid_route),
        "empty accessor route fails closed");
    SpatialAccessorRouteConfig project_route;
    project_route.enable_project_res = true;
    project_route.declared_project_root_uri = "res://fixtures/";
    const auto project_accessor = services.make_asset_accessor(project_route);
    SpatialAccessorRouteConfig combined_route = project_route;
    combined_route.enable_remote_https = true;
    combined_route.remote_options.allowed_origins = {"https://tiles.example"};
    combined_route.remote_options.credential_partition = "public-fixture";
    const auto combined_accessor = services.make_asset_accessor(combined_route);
    check.expect(
        project_accessor && combined_accessor &&
            services.snapshot().accessor_routers_created == 2,
        "process service creates shared-policy PCK and PCK-plus-HTTPS routers");

    {
        auto instance = services.make_tileset_instance(
            20,
            50,
            60,
            project_accessor);
        check.expect(
            instance && services.snapshot().tileset_instances_created == 1 &&
                services.ownership_registry().snapshot().tilesets == 0,
            "tileset construction is delegated and remains I/O free");
    }

    check.expect(
        services.ownership_registry().register_tileset(51, 20) ==
            SpatialOwnershipResult::registered &&
            services.remove_world(20) == SpatialProcessServicesResult::live_children,
        "live tileset blocks world removal");
    check.expect(
        services.device_snapshot(10)->budget.registered_worlds == 2,
        "failed world removal restores the device budget record");
    runtime_view.reset();
    editor_view.reset();
    check.expect(
        services.ownership_registry().remove(51) == SpatialOwnershipResult::removed &&
            services.remove_view(70) == SpatialProcessServicesResult::removed &&
            services.remove_view(71) == SpatialProcessServicesResult::removed &&
            services.remove_world(20) == SpatialProcessServicesResult::removed &&
            services.remove_rendering_device(10) ==
                SpatialProcessServicesResult::live_children,
        "device removal waits for every world");
    check.expect(
        services.remove_world(21) == SpatialProcessServicesResult::removed &&
            services.remove_rendering_device(10) ==
                SpatialProcessServicesResult::removed,
        "first device domain drains after its worlds");

    check.expect(
        services.begin_shutdown() == SpatialProcessServicesResult::shutdown_started &&
            services.begin_shutdown() == SpatialProcessServicesResult::already_stopping,
        "shutdown closes process admission exactly once");
    check.expect(
        services.register_world(31, 11) ==
                SpatialProcessServicesResult::admission_closed &&
            services.register_view(73, 30) ==
                SpatialProcessServicesResult::admission_closed &&
            !services.make_asset_accessor(project_route) &&
            services.finish_shutdown() == SpatialProcessServicesResult::drain_pending,
        "closed process rejects new work while live children drain");
    check.expect(
        services.remove_world(30) == SpatialProcessServicesResult::removed &&
            services.remove_rendering_device(11) ==
                SpatialProcessServicesResult::removed &&
            services.finish_shutdown() ==
                SpatialProcessServicesResult::shutdown_complete,
        "reverse teardown releases process after world and device");
    (void)services.telemetry().set_gauge(
        SpatialTelemetryGauge::tile_selected,
        0);
    const SpatialProcessServicesSnapshot stopped = services.snapshot();
    check.expect(
        stopped.shutdown_complete && !stopped.valid &&
            stopped.rendering_device_domains == 0 && stopped.world_runtimes == 0 &&
            stopped.live_tilesets == 0 && stopped.live_views == 0 &&
            stopped.credit_owner_sets == 0 && stopped.unique_credits == 0,
        "shutdown reconciliation reaches exact zero");
    const SpatialTelemetrySnapshot stopped_telemetry =
        services.telemetry_snapshot();
    check.expect(
        stopped_telemetry.gauges[index_of(
            SpatialTelemetryGauge::owner_process)] == 0 &&
            stopped_telemetry.gauges[index_of(
                SpatialTelemetryGauge::owner_rendering_device)] == 0 &&
            stopped_telemetry.gauges[index_of(
                SpatialTelemetryGauge::owner_world)] == 0 &&
            stopped_telemetry.gauges[index_of(
                SpatialTelemetryGauge::owner_tileset)] == 0 &&
            stopped_telemetry.gauges[index_of(
                SpatialTelemetryGauge::owner_view)] == 0 &&
            stopped_telemetry.gauges[index_of(
                SpatialTelemetryGauge::tile_selected)] == 0,
        "stopped process telemetry reconciles all live-owner and tile gauges");

    bool cycles_ok = true;
    for (std::uint64_t cycle = 1; cycle <= 100; ++cycle) {
        cycles_ok = cycles_ok && one_lifecycle_cycle(processor, cycle);
    }
    check.expect(cycles_ok, "100 process-device-world lifecycle cycles drain exactly");
    return check.finish();
}
