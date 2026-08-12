#include "features/mesh_3d_tiles/mesh_content_identity.h"

#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/mesh/mesh_resource_budget.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace {

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "mesh resource contract test failed: " << message << '\n';
    std::exit(EXIT_FAILURE);
}

void require(bool condition, std::string_view message) {
    if (!condition) {
        fail(message);
    }
}

gdspatial::SpatialBudgetConfig config_for(
    const gdspatial::mesh::MeshResourceBudgetPlan& plan) {
    return {
        plan.estimated_device_bytes,
        plan.staging_bytes,
        plan.decoded_cpu_bytes,
        plan.transition_bytes,
        1024,
        1024,
        1,
    };
}

} // namespace

int main() {
    using namespace gdspatial;
    using namespace gdspatial::mesh;

    const std::array<std::byte, 3> abc{
        std::byte{'a'},
        std::byte{'b'},
        std::byte{'c'},
    };
    const std::string identity = make_mesh_content_identity(
        "partition-a",
        "res://fixture.glb",
        abc);
    require(
        identity.find(
            "ba7816bf8f01cfea414140de5dae2223"
            "b00361a396177a9cb410ff61f20015ad") !=
            std::string::npos,
        "content identity must contain the exact SHA-256");
    require(
        identity != make_mesh_content_identity(
                        "partition-b",
                        "res://fixture.glb",
                        abc),
        "security partitions must not share identity");
    require(
        identity != make_mesh_content_identity(
                        "partition-a",
                        "res://other.glb",
                        abc),
        "distinct source identities must not alias");

    MeshCpuPayload payload;
    payload.bytes = {
        100,
        120,
        12,
        80,
        64,
        376,
    };
    MeshCpuTexture texture;
    texture.width = 4;
    texture.height = 4;
    texture.channels = 4;
    texture.bytes_per_channel = 1;
    texture.min_filter = 9987;
    texture.pixels.resize(64);
    payload.textures.push_back(std::move(texture));
    const std::string immutable_identity =
        make_mesh_immutable_content_identity(
            "partition-a",
            "res://fixture.glb",
            abc,
            payload);
    require(
        !immutable_identity.empty() &&
            immutable_identity ==
                make_mesh_immutable_content_identity(
                    "partition-a",
                    "res://fixture.glb",
                    abc,
                    payload),
        "immutable payload identity must be deterministic");
    MeshCpuPayload changed_dependency = payload;
    changed_dependency.textures[0].pixels[0] = std::byte{1};
    require(
        immutable_identity !=
            make_mesh_immutable_content_identity(
                "partition-a",
                "res://fixture.glb",
                abc,
                changed_dependency),
        "same-length external dependency changes must not share GPU identity");
    MeshCpuPayload changed_geometry = payload;
    MeshCpuPrimitive primitive;
    primitive.positions.push_back(glm::vec3{1.0F, 2.0F, 3.0F});
    changed_geometry.primitives.push_back(std::move(primitive));
    require(
        immutable_identity !=
            make_mesh_immutable_content_identity(
                "partition-a",
                "res://fixture.glb",
                abc,
                changed_geometry),
        "decoded geometry changes must not share GPU identity");
    const MeshResourceBudgetPlan plan =
        make_mesh_resource_budget_plan(payload);
    require(plan.valid(), "representative budget plan must be valid");
    require(
        plan.decoded_cpu_bytes == 276 &&
            plan.transition_bytes == 100 &&
            plan.generated_mipmap_bytes == 20 &&
            plan.device_texture_bytes == 84 &&
            plan.staging_bytes == 216 &&
            plan.estimated_device_bytes == 376 &&
            plan.temporary_peak_bytes == 592,
        "budget plan category totals changed");

    SpatialBudgetCoordinator exact(10, config_for(plan));
    require(exact.valid(), "exact budget coordinator must be valid");
    require(
        exact.register_world(20) == SpatialBudgetResult::accepted,
        "exact budget world registration");
    const auto reserve_commit = [&](SpatialBudgetCategory category,
                                    std::uint64_t bytes,
                                    std::string_view gpu_identity = {}) {
        const SpatialBudgetTicket ticket = exact.reserve({
            category,
            20,
            bytes,
            SpatialBudgetFailureMode::deny_feature,
            gpu_identity,
        });
        require(
            ticket.result == SpatialBudgetResult::accepted,
            "exact budget reservation must succeed");
        require(
            exact.commit(ticket.ticket_id) ==
                SpatialBudgetResult::committed,
            "exact budget commit must succeed");
        return ticket.ticket_id;
    };
    const std::uint64_t decoded = reserve_commit(
        SpatialBudgetCategory::decoded_cpu,
        plan.decoded_cpu_bytes);
    const std::uint64_t transition = reserve_commit(
        SpatialBudgetCategory::transition,
        plan.transition_bytes);
    const std::uint64_t staging = reserve_commit(
        SpatialBudgetCategory::staging_upload,
        plan.staging_bytes);
    const std::uint64_t gpu = reserve_commit(
        SpatialBudgetCategory::physical_gpu,
        plan.estimated_device_bytes,
        identity);
    const SpatialBudgetSnapshot committed = exact.snapshot();
    require(
        committed.world_decoded_committed ==
                plan.decoded_cpu_bytes &&
            committed.world_transition_committed ==
                plan.transition_bytes &&
            committed.staging.committed == plan.staging_bytes &&
            committed.physical_gpu.committed ==
                plan.estimated_device_bytes,
        "exact budget committed bytes must match the plan");

    const SpatialBudgetTicket shared = exact.reserve({
        SpatialBudgetCategory::physical_gpu,
        20,
        plan.estimated_device_bytes,
        SpatialBudgetFailureMode::deny_feature,
        identity,
    });
    require(
        shared.result == SpatialBudgetResult::shared &&
            shared.shared_physical_allocation,
        "same security/content identity must share physical GPU bytes");
    require(
        exact.snapshot().physical_gpu.committed ==
                plan.estimated_device_bytes &&
            exact.snapshot().shared_gpu_allocations == 1,
        "shared lease must not double-charge physical GPU bytes");

    require(
        exact.begin_retire(gpu) ==
                SpatialBudgetResult::retirement_started &&
            exact.finish_retire(gpu) == SpatialBudgetResult::released &&
            exact.snapshot().physical_gpu.committed ==
                plan.estimated_device_bytes,
        "first shared owner retirement must preserve allocation");
    require(
        exact.begin_retire(shared.ticket_id) ==
                SpatialBudgetResult::retirement_started &&
            exact.snapshot().physical_gpu.pending_retirement ==
                plan.estimated_device_bytes &&
            exact.finish_retire(shared.ticket_id) ==
                SpatialBudgetResult::released &&
            exact.snapshot().physical_gpu.pending_retirement == 0,
        "last shared owner must own physical retirement");

    for (const std::uint64_t ticket :
         {decoded, transition, staging}) {
        require(
            exact.begin_retire(ticket) ==
                    SpatialBudgetResult::retirement_started &&
                exact.finish_retire(ticket) ==
                    SpatialBudgetResult::released,
            "non-GPU exact budget retirement");
    }
    require(
        exact.remove_world(20) == SpatialBudgetResult::released,
        "exact budget world must drain");

    SpatialBudgetConfig denied_config = config_for(plan);
    denied_config.world_decoded_bytes = plan.decoded_cpu_bytes - 1U;
    SpatialBudgetCoordinator denied(11, denied_config);
    require(
        denied.register_world(21) == SpatialBudgetResult::accepted,
        "denial budget world registration");
    const SpatialBudgetTicket denied_ticket = denied.reserve({
        SpatialBudgetCategory::decoded_cpu,
        21,
        plan.decoded_cpu_bytes,
        SpatialBudgetFailureMode::deny_feature,
        {},
    });
    require(
        denied_ticket.result == SpatialBudgetResult::feature_denied &&
            denied.snapshot().active_tickets == 0 &&
            denied.snapshot().world_decoded_committed == 0 &&
            !spatial_budget_contract().core_may_evict_required_tile,
        "one-byte-over denial must be atomic and must not evict");
    require(
        denied.remove_world(21) == SpatialBudgetResult::released,
        "denied world must remain clean");

    std::cout << "mesh resource contract test passed\n";
    return EXIT_SUCCESS;
}
