#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_raw_byte_budget.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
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

    void expect_result(
        gdspatial::SpatialBudgetResult actual,
        gdspatial::SpatialBudgetResult expected,
        std::string_view label) {
        expect(actual == expected, label);
    }

    [[nodiscard]] bool passed() const noexcept { return failures_ == 0; }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-budget] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-budget] PASS (" << checks_
                  << " checks; two worlds; shared physical charge; exact zero)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

void retire_ticket(
    CheckContext& check,
    gdspatial::SpatialBudgetCoordinator& coordinator,
    std::uint64_t ticket,
    std::string_view label) {
    check.expect_result(
        coordinator.begin_retire(ticket),
        gdspatial::SpatialBudgetResult::retirement_started,
        label);
    check.expect_result(
        coordinator.finish_retire(ticket),
        gdspatial::SpatialBudgetResult::released,
        label);
}

void write_trace(
    const char* path,
    const gdspatial::SpatialBudgetConfig& config,
    const gdspatial::SpatialBudgetSnapshot& shared,
    const gdspatial::SpatialWorldBudgetSnapshot& world_a,
    const gdspatial::SpatialWorldBudgetSnapshot& world_b,
    const gdspatial::SpatialViewBudgetSnapshot& view_a,
    const gdspatial::SpatialViewBudgetSnapshot& view_b,
    const gdspatial::SpatialBudgetSnapshot& pending,
    const gdspatial::SpatialBudgetSnapshot& final,
    bool passed) {
    if (path == nullptr || *path == '\0') {
        return;
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "FAIL: cannot create budget trace\n";
        return;
    }
    output
        << "{\n"
        << "  \"schema_version\": \"gdspatial-budget-trace-v1\",\n"
        << "  \"result\": \"" << (passed ? "PASS" : "FAIL") << "\",\n"
        << "  \"rendering_device_owner_id\": " << shared.rendering_device_owner_id << ",\n"
        << "  \"worlds\": [10, 20],\n"
        << "  \"tilesets\": [\"tileset-world-10\", \"tileset-world-20\"],\n"
        << "  \"views\": [101, 201],\n"
        << "  \"configured\": {\n"
        << "    \"device_gpu_bytes\": " << config.device_gpu_bytes << ",\n"
        << "    \"device_staging_bytes\": " << config.device_staging_bytes << ",\n"
        << "    \"world_decoded_bytes\": " << config.world_decoded_bytes << ",\n"
        << "    \"world_transition_bytes\": " << config.world_transition_bytes << ",\n"
        << "    \"view_workspace_bytes\": " << config.view_workspace_bytes << ",\n"
        << "    \"cesium_maximum_cached_bytes\": " << config.cesium_maximum_cached_bytes << ",\n"
        << "    \"maximum_simultaneous_tile_loads\": " << config.maximum_simultaneous_tile_loads << "\n"
        << "  },\n"
        << "  \"process_raw\": {\"logical_consumers\": 2, \"physical_charges\": 1, "
        << "\"charged_bytes\": 64, \"limit_bytes\": " << shared.process_raw_configured
        << ", \"observed_peak_bytes\": " << shared.process_raw_peak << "},\n"
        << "  \"shared_gpu_page\": {\"identity\": \"gpu-page-a\", \"world_references\": 2, "
        << "\"physical_charges\": 1, \"charged_bytes\": 400},\n"
        << "  \"shared_snapshot\": {\n"
        << "    \"physical_gpu_committed\": " << shared.physical_gpu.committed << ",\n"
        << "    \"physical_gpu_peak\": " << shared.physical_gpu.peak << ",\n"
        << "    \"staging_committed\": " << shared.staging.committed << ",\n"
        << "    \"world_decoded_committed\": " << shared.world_decoded_committed << ",\n"
        << "    \"world_transition_committed\": " << shared.world_transition_committed << ",\n"
        << "    \"view_workspace_committed\": " << shared.view_workspace_committed << ",\n"
        << "    \"registered_worlds\": " << shared.registered_worlds << ",\n"
        << "    \"registered_views\": " << shared.registered_views << ",\n"
        << "    \"active_tickets\": " << shared.active_tickets << ",\n"
        << "    \"shared_gpu_allocations\": " << shared.shared_gpu_allocations << "\n"
        << "  },\n"
        << "  \"world_snapshots\": [\n"
        << "    {\"world_id\": " << world_a.world_id << ", \"decoded_committed\": "
        << world_a.decoded.committed << ", \"transition_committed\": "
        << world_a.transition.committed << ", \"view_count\": " << world_a.view_count << "},\n"
        << "    {\"world_id\": " << world_b.world_id << ", \"decoded_committed\": "
        << world_b.decoded.committed << ", \"transition_committed\": "
        << world_b.transition.committed << ", \"view_count\": " << world_b.view_count << "}\n"
        << "  ],\n"
        << "  \"view_snapshots\": [\n"
        << "    {\"view_id\": " << view_a.view_id << ", \"world_id\": " << view_a.world_id
        << ", \"workspace_committed\": " << view_a.workspace.committed << "},\n"
        << "    {\"view_id\": " << view_b.view_id << ", \"world_id\": " << view_b.world_id
        << ", \"workspace_committed\": " << view_b.workspace.committed << "}\n"
        << "  ],\n"
        << "  \"denials\": [\"THROTTLED\", \"FEATURE_DENIED\", \"BUDGET_EXCEEDED\"],\n"
        << "  \"pending_retirement\": {\"physical_gpu_bytes\": "
        << pending.physical_gpu.pending_retirement << ", \"physical_gpu_committed\": "
        << pending.physical_gpu.committed << "},\n"
        << "  \"final\": {\n"
        << "    \"process_raw_inflight\": " << final.process_raw_inflight << ",\n"
        << "    \"physical_gpu_used\": "
        << (final.physical_gpu.reserved + final.physical_gpu.committed + final.physical_gpu.pending_retirement) << ",\n"
        << "    \"staging_used\": "
        << (final.staging.reserved + final.staging.committed + final.staging.pending_retirement) << ",\n"
        << "    \"world_decoded_used\": "
        << (final.world_decoded_reserved + final.world_decoded_committed + final.world_decoded_pending_retirement) << ",\n"
        << "    \"world_transition_used\": "
        << (final.world_transition_reserved + final.world_transition_committed + final.world_transition_pending_retirement) << ",\n"
        << "    \"view_workspace_used\": "
        << (final.view_workspace_reserved + final.view_workspace_committed + final.view_workspace_pending_retirement) << ",\n"
        << "    \"registered_worlds\": " << final.registered_worlds << ",\n"
        << "    \"registered_views\": " << final.registered_views << ",\n"
        << "    \"active_tickets\": " << final.active_tickets << ",\n"
        << "    \"active_loads\": " << final.active_loads << "\n"
        << "  }\n"
        << "}\n";
}

} // namespace

int main(int argc, char** argv) {
    using namespace gdspatial;
    CheckContext check;
    const SpatialBudgetContract& contract = spatial_budget_contract();
    check.expect(contract.id == "gdspatial.spatial_core.budget.internal.v1", "contract identity");
    check.expect(contract.cesium_owns_tile_cpu_lifecycle, "Cesium owns tile CPU lifecycle");
    check.expect(!contract.core_may_evict_required_tile, "Core cannot evict required Cesium tile");
    check.expect(!contract.core_may_free_without_owner_retirement, "owner retirement is mandatory");
    check.expect(contract.physical_gpu_charged_once_per_device_identity, "physical GPU charge is shared");

    const SpatialBudgetConfig config{1000, 400, 300, 200, 100, 600, 2};
    SpatialBudgetCoordinator coordinator(1, config);
    check.expect(coordinator.valid(), "valid coordinator configuration");
    check.expect_result(coordinator.register_world(10), SpatialBudgetResult::accepted, "world 10 registered");
    check.expect_result(coordinator.register_world(20), SpatialBudgetResult::accepted, "world 20 registered");
    check.expect_result(coordinator.register_view(101, 10), SpatialBudgetResult::accepted, "view 101 registered");
    check.expect_result(coordinator.register_view(201, 20), SpatialBudgetResult::accepted, "view 201 registered");

    const SpatialLoadAdmission load_a = coordinator.begin_load();
    const SpatialLoadAdmission load_b = coordinator.begin_load();
    const SpatialLoadAdmission load_c = coordinator.begin_load();
    check.expect(load_a.result == SpatialBudgetResult::accepted && load_a.token != 0, "first load admitted");
    check.expect(load_b.result == SpatialBudgetResult::accepted && load_b.token != 0, "second load admitted");
    check.expect(load_c.result == SpatialBudgetResult::throttled && load_c.token == 0, "third load throttled");
    check.expect_result(coordinator.finish_load(load_a.token), SpatialBudgetResult::released, "first load finished");
    check.expect_result(coordinator.finish_load(load_b.token), SpatialBudgetResult::released, "second load finished");

    check.expect(spatial_raw_byte_budget_snapshot().inflight_bytes == 0, "raw parent starts at zero");
    check.expect(spatial_raw_byte_budget_try_reserve(64), "one raw response charge admitted");

    const SpatialBudgetTicket gpu_a = coordinator.reserve(
        {SpatialBudgetCategory::physical_gpu, 10, 400, SpatialBudgetFailureMode::fail_root, "gpu-page-a"});
    check.expect(gpu_a.result == SpatialBudgetResult::accepted && !gpu_a.shared_physical_allocation, "first GPU page reserved");
    check.expect_result(coordinator.commit(gpu_a.ticket_id), SpatialBudgetResult::committed, "first GPU page committed");
    const SpatialBudgetTicket gpu_b = coordinator.reserve(
        {SpatialBudgetCategory::physical_gpu, 20, 400, SpatialBudgetFailureMode::fail_root, "gpu-page-a"});
    check.expect(gpu_b.result == SpatialBudgetResult::shared && gpu_b.shared_physical_allocation, "second world shares GPU page");

    std::vector<std::uint64_t> ordinary_tickets;
    const auto reserve_and_commit = [&](SpatialBudgetCategory category, std::uint64_t owner, std::uint64_t bytes, std::string_view label) {
        const SpatialBudgetTicket ticket = coordinator.reserve(
            {category, owner, bytes, SpatialBudgetFailureMode::fail_root, {}});
        check.expect(ticket.result == SpatialBudgetResult::accepted && ticket.ticket_id != 0, label);
        check.expect_result(coordinator.commit(ticket.ticket_id), SpatialBudgetResult::committed, label);
        ordinary_tickets.push_back(ticket.ticket_id);
    };
    reserve_and_commit(SpatialBudgetCategory::decoded_cpu, 10, 100, "world 10 decoded");
    reserve_and_commit(SpatialBudgetCategory::decoded_cpu, 20, 120, "world 20 decoded");
    reserve_and_commit(SpatialBudgetCategory::transition, 10, 30, "world 10 transition");
    reserve_and_commit(SpatialBudgetCategory::transition, 20, 40, "world 20 transition");
    reserve_and_commit(SpatialBudgetCategory::view_workspace, 101, 50, "view 101 workspace");
    reserve_and_commit(SpatialBudgetCategory::view_workspace, 201, 60, "view 201 workspace");
    reserve_and_commit(SpatialBudgetCategory::staging_upload, 10, 80, "device staging");

    const SpatialBudgetTicket feature_denied = coordinator.reserve(
        {SpatialBudgetCategory::decoded_cpu, 10, 201, SpatialBudgetFailureMode::deny_feature, {}});
    const SpatialBudgetTicket root_denied = coordinator.reserve(
        {SpatialBudgetCategory::decoded_cpu, 10, 201, SpatialBudgetFailureMode::fail_root, {}});
    check.expect(feature_denied.result == SpatialBudgetResult::feature_denied, "optional feature denied stably");
    check.expect(root_denied.result == SpatialBudgetResult::budget_exceeded, "root content budget failure is stable");
    check.expect(spatial_budget_result_name(SpatialBudgetResult::throttled) == "THROTTLED", "throttle name stable");
    check.expect(spatial_budget_result_name(feature_denied.result) == "FEATURE_DENIED", "feature denial name stable");
    check.expect(spatial_budget_result_name(root_denied.result) == "BUDGET_EXCEEDED", "root denial name stable");

    const SpatialBudgetSnapshot shared = coordinator.snapshot();
    check.expect(shared.process_raw_inflight == 64, "raw bytes charged once");
    check.expect(shared.physical_gpu.committed == 400, "shared GPU bytes charged once");
    check.expect(shared.physical_gpu.peak == 400, "shared GPU peak charged once");
    check.expect(shared.shared_gpu_allocations == 1, "shared allocation has two references");
    check.expect(shared.world_decoded_committed == 220, "world decoded counters aggregate");
    check.expect(shared.world_transition_committed == 70, "world transition counters aggregate");
    check.expect(shared.view_workspace_committed == 110, "view workspace counters aggregate");
    check.expect(shared.staging.committed == 80, "device staging committed");
    check.expect(shared.registered_worlds == 2 && shared.registered_views == 2, "two worlds and views coexist");
    const auto world_a = coordinator.world_snapshot(10);
    const auto world_b = coordinator.world_snapshot(20);
    const auto view_a = coordinator.view_snapshot(101);
    const auto view_b = coordinator.view_snapshot(201);
    check.expect(world_a.has_value() && world_b.has_value(), "two world quota snapshots available");
    check.expect(view_a.has_value() && view_b.has_value(), "two view quota snapshots available");

    check.expect_result(coordinator.begin_retire(gpu_a.ticket_id), SpatialBudgetResult::retirement_started, "first GPU reference retires");
    check.expect(coordinator.snapshot().physical_gpu.pending_retirement == 0, "non-final reference does not retire physical bytes");
    check.expect_result(coordinator.begin_retire(gpu_b.ticket_id), SpatialBudgetResult::retirement_started, "final GPU reference retires");
    const SpatialBudgetSnapshot pending = coordinator.snapshot();
    check.expect(pending.physical_gpu.committed == 0, "final GPU lease leaves committed state");
    check.expect(pending.physical_gpu.pending_retirement == 400, "physical GPU pending retirement remains charged");
    check.expect_result(coordinator.finish_retire(gpu_b.ticket_id), SpatialBudgetResult::released, "later GPU reference completes first");
    check.expect(coordinator.snapshot().physical_gpu.pending_retirement == 400, "physical page waits for every retirement completion");

    for (const std::uint64_t ticket : ordinary_tickets) {
        retire_ticket(check, coordinator, ticket, "ordinary allocation retirement");
    }
    check.expect_result(coordinator.finish_retire(gpu_a.ticket_id), SpatialBudgetResult::released, "physical GPU retirement completed last");
    spatial_raw_byte_budget_release(64);
    check.expect_result(coordinator.remove_view(101), SpatialBudgetResult::released, "view 101 removed");
    check.expect_result(coordinator.remove_view(201), SpatialBudgetResult::released, "view 201 removed");
    check.expect_result(coordinator.remove_world(10), SpatialBudgetResult::released, "world 10 removed");
    check.expect_result(coordinator.remove_world(20), SpatialBudgetResult::released, "world 20 removed");

    const SpatialBudgetSnapshot final = coordinator.snapshot();
    check.expect(final.process_raw_inflight == 0, "raw parent reconciles to zero");
    check.expect(final.physical_gpu.reserved == 0 && final.physical_gpu.committed == 0 && final.physical_gpu.pending_retirement == 0, "GPU counters reconcile to zero");
    check.expect(final.staging.reserved == 0 && final.staging.committed == 0 && final.staging.pending_retirement == 0, "staging counters reconcile to zero");
    check.expect(final.world_decoded_reserved == 0 && final.world_decoded_committed == 0 && final.world_decoded_pending_retirement == 0, "decoded counters reconcile to zero");
    check.expect(final.world_transition_reserved == 0 && final.world_transition_committed == 0 && final.world_transition_pending_retirement == 0, "transition counters reconcile to zero");
    check.expect(final.view_workspace_reserved == 0 && final.view_workspace_committed == 0 && final.view_workspace_pending_retirement == 0, "workspace counters reconcile to zero");
    check.expect(final.registered_worlds == 0 && final.registered_views == 0, "owners reconcile to zero");
    check.expect(final.active_tickets == 0 && final.active_loads == 0, "tickets and loads reconcile to zero");

    write_trace(
        argc > 1 ? argv[1] : nullptr,
        config,
        shared,
        world_a.value_or(SpatialWorldBudgetSnapshot{}),
        world_b.value_or(SpatialWorldBudgetSnapshot{}),
        view_a.value_or(SpatialViewBudgetSnapshot{}),
        view_b.value_or(SpatialViewBudgetSnapshot{}),
        pending,
        final,
        check.passed());
    return check.finish();
}
