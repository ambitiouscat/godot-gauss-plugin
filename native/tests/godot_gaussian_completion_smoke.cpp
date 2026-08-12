#include <gdspatial/core/godot_buffer_completion_ingress.h>
#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/experimental/gaussian_residency_prototype.h>
#include <gdspatial/experimental/gaussian_transition_budget_prototype.h>
#include <gdspatial/gaussian/gaussian_page_descriptor.h>
#include <gdspatial/gaussian/godot_gaussian_renderer_runtime.h>
#include <gdspatial/gaussian/legacy_ldg_godot_bridge.h>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gdspatial::test {
namespace {

constexpr std::uint32_t page_bytes = 3840;
constexpr std::uint32_t page_words = page_bytes / sizeof(std::uint32_t);
constexpr std::uint32_t consumer_result_bytes = 16;
constexpr std::uint32_t stress_cycles = 1000;
constexpr std::uint32_t topology_cycles = 100;
constexpr std::uint32_t stress_cycles_per_rid_set = 10;
constexpr std::uint32_t expected_rid_sets =
    stress_cycles / stress_cycles_per_rid_set;
constexpr std::uint64_t page_a_unaligned_bytes = 12'228'480;
constexpr std::uint64_t page_a_aligned_bytes = 12'228'608;
constexpr std::uint64_t view_a_workspace_bytes = 409'600;
constexpr std::uint64_t view_b_workspace_bytes = 921'600;
constexpr std::uint64_t overlap_pair_bytes_per_view = 2'048;
constexpr std::uint64_t transition_metadata_bytes = 32;
constexpr std::uint64_t world_quota_bytes = 20'000'000;
constexpr SpatialTilesetOwnerId tileset_owner_id = 6101;
constexpr SpatialAdapterOwnerId adapter_owner_id = 6201;
constexpr SpatialGeneration tileset_generation = 1;
constexpr SpatialContentId initial_page_b_content_id = 6301;

constexpr std::string_view enhancement_probe_content_identity =
    "gaussian-enhancement-probe";
constexpr std::string_view enhancement_probe_content_hash =
    "enhancement-probe-hash";
constexpr std::string_view enhancement_probe_base_identity =
    "gaussian-enhancement-probe-enhancement-probe-hash";
constexpr std::string_view enhancement_probe_enhancement_identity =
    "gaussian-enhancement-probe-enhancement-probe-hash-e2";

[[nodiscard]] std::shared_ptr<const gdspatial::gaussian::GaussianPageDescriptor>
make_enhancement_probe_descriptor(
    std::string_view identity,
    std::uint32_t layout_version,
    std::uint32_t shader_version,
    std::uint32_t sh_degree,
    std::uint64_t stride_bytes) {
    using namespace gdspatial::gaussian;
    constexpr std::uint64_t point_count = 2;
    std::vector<std::byte> bytes(static_cast<std::size_t>(
        point_count * stride_bytes));
    // Descriptor validation requires finite values, not a specific payload
    // encoding. Distinct finite words make accidental aliasing visible while
    // keeping the source small enough for the runtime smoke.
    for (std::size_t index = 0; index < bytes.size(); index += sizeof(float)) {
        const float value = static_cast<float>(1.0 + index / sizeof(float));
        std::memcpy(bytes.data() + index, &value, sizeof(value));
    }

    GaussianPageDescriptorInput input;
    input.content_identity = std::string(identity);
    input.content_hash = std::string(enhancement_probe_content_hash);
    input.layout_version = layout_version;
    input.shader_version = shader_version;
    input.sh_degree = sh_degree;
    input.point_count = point_count;
    input.aabb_min = {0.0, 0.0, 0.0};
    input.aabb_max = {10.0, 20.0, 30.0};
    input.coordinate_space = GaussianPageCoordinateSpace::model_local_meters;
    input.payload = std::make_shared<const GaussianPagePayload>(
        "gaussian-enhancement-probe-storage",
        std::move(bytes));
    const auto built = make_gaussian_page_descriptor(input);
    return built.accepted() ? built.descriptor : nullptr;
}

[[nodiscard]] bool dictionary_status(
    const godot::Dictionary& value,
    const char* status,
    bool accepted) {
    return static_cast<bool>(value.get("accepted", false)) == accepted &&
           godot::String(value.get("status", godot::String{})) ==
               godot::String(status);
}

[[nodiscard]] SpatialContentOwnerTag initial_page_b_tag() noexcept {
    return SpatialContentOwnerTag{
        tileset_owner_id,
        adapter_owner_id,
        initial_page_b_content_id,
        tileset_generation,
        1,
    };
}

[[nodiscard]] std::uint32_t pattern_word(
    std::uint32_t generation,
    std::uint32_t word_index,
    bool page_c) noexcept {
    const std::uint32_t page_seed =
        page_c ? UINT32_C(0xc35a91e7) : UINT32_C(0xb17d4a23);
    return page_seed ^ (generation * UINT32_C(0x9e3779b9)) ^
           (word_index * UINT32_C(0x85ebca6b));
}

[[nodiscard]] godot::PackedByteArray make_page(
    std::uint32_t generation,
    bool page_c) {
    godot::PackedByteArray bytes;
    bytes.resize(page_bytes);
    for (std::uint32_t word = 0; word < page_words; ++word) {
        bytes.encode_u32(
            static_cast<std::int64_t>(word * sizeof(std::uint32_t)),
            pattern_word(generation, word, page_c));
    }
    return bytes;
}

[[nodiscard]] bool page_matches(
    const godot::PackedByteArray& bytes,
    std::uint32_t generation,
    bool page_c) {
    if (bytes.size() != page_bytes) {
        return false;
    }
    for (std::uint32_t word = 0; word < page_words; ++word) {
        const auto actual = static_cast<std::uint32_t>(
            bytes.decode_u32(
                static_cast<std::int64_t>(word * sizeof(std::uint32_t))));
        if (actual != pattern_word(generation, word, page_c)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool is_render_thread() {
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    return server != nullptr && server->is_on_render_thread();
}

[[nodiscard]] int result_code(GodotCompletionIngressResult result) noexcept {
    return static_cast<int>(result);
}

struct TopologyLifecycleMetrics final {
    std::uint32_t completed_cycles = 0;
    std::uint32_t loader_leases = 0;
    std::uint64_t page_upload_bytes = 0;
    std::uint64_t metadata_bytes = 0;
    std::uint64_t overlap_entries = 0;
};

[[nodiscard]] bool residency_accepted(
    experimental::GaussianResidencyPrototypeError result) noexcept {
    return result ==
           experimental::GaussianResidencyPrototypeError::accepted;
}

[[nodiscard]] bool lifecycle_step(
    bool condition,
    std::uint32_t cycle,
    const char* step,
    std::string& failure) {
    if (condition) {
        return true;
    }
    failure = "topology cycle " + std::to_string(cycle) +
              " failed at " + step;
    return false;
}

[[nodiscard]] experimental::GaussianTransitionBudgetMeasurement
transition_measurement() {
    return {
        {"page-a.allocation", page_a_aligned_bytes},
        {},
        {
            {"view-a.workspace", view_a_workspace_bytes},
            {"view-b.workspace", view_b_workspace_bytes},
        },
        {"page-b", page_bytes},
        page_bytes,
        {"page-b.upload-staging", page_bytes},
        {
            {"view-a.transition-overlap-pairs",
             overlap_pair_bytes_per_view},
            {"view-b.transition-overlap-pairs",
             overlap_pair_bytes_per_view},
        },
        {"page-b.metadata", transition_metadata_bytes},
    };
}

[[nodiscard]] bool retire_budget_ticket(
    SpatialBudgetCoordinator& coordinator,
    std::uint64_t ticket_id) {
    return coordinator.begin_retire(ticket_id) ==
               SpatialBudgetResult::retirement_started &&
           coordinator.finish_retire(ticket_id) ==
               SpatialBudgetResult::released;
}

[[nodiscard]] bool budget_snapshot_is_terminal(
    const SpatialBudgetSnapshot& snapshot) noexcept {
    return snapshot.physical_gpu.reserved == 0 &&
           snapshot.physical_gpu.committed == 0 &&
           snapshot.physical_gpu.pending_retirement == 0 &&
           snapshot.staging.reserved == 0 &&
           snapshot.staging.committed == 0 &&
           snapshot.staging.pending_retirement == 0 &&
           snapshot.world_decoded_reserved == 0 &&
           snapshot.world_decoded_committed == 0 &&
           snapshot.world_decoded_pending_retirement == 0 &&
           snapshot.world_transition_reserved == 0 &&
           snapshot.world_transition_committed == 0 &&
           snapshot.world_transition_pending_retirement == 0 &&
           snapshot.view_workspace_reserved == 0 &&
           snapshot.view_workspace_committed == 0 &&
           snapshot.view_workspace_pending_retirement == 0 &&
           snapshot.registered_worlds == 0 &&
           snapshot.registered_views == 0 &&
           snapshot.active_tickets == 0 &&
           snapshot.shared_gpu_allocations == 0 &&
           snapshot.active_loads == 0;
}

[[nodiscard]] bool transition_snapshot_is_terminal(
    const experimental::GaussianTransitionBudgetLedgerSnapshot&
        snapshot) noexcept {
    return snapshot.stage ==
               experimental::GaussianTransitionBudgetStage::closed &&
           snapshot.reserved_bytes == 0 &&
           snapshot.committed_bytes == 0 &&
           snapshot.pending_retirement_bytes == 0 &&
           snapshot.device_bytes == 0 &&
           snapshot.world_reserved_bytes == 0 &&
           snapshot.world_committed_bytes == 0 &&
           snapshot.world_pending_retirement_bytes == 0 &&
           snapshot.view_reserved_bytes == 0 &&
           snapshot.view_committed_bytes == 0 &&
           snapshot.view_pending_retirement_bytes == 0 &&
           snapshot.active_transitions == 0;
}

[[nodiscard]] bool run_topology_lifecycle_proof(
    TopologyLifecycleMetrics& metrics,
    std::string& failure) {
    using namespace experimental;

    const GaussianTransitionBudgetPlan plan =
        build_gaussian_transition_budget_plan(transition_measurement());
    if (!plan.valid()) {
        failure = "topology transition plan is invalid";
        return false;
    }

    const GaussianPrototypePageDefinition page_a_definition{
        "page-a",
        "150f080698b476d2ad54433f722d66258f25a7d73d6a87d48ef2f2c43f50d3a4",
        page_a_unaligned_bytes,
        page_a_aligned_bytes,
    };
    const GaussianPrototypePageDefinition page_b_definition{
        "page-b",
        "17d79312d4a7a3cea8fc2168d35939e8350ad7bc39e3dcfefe58089571be3898",
        page_bytes,
        page_bytes,
    };
    const SpatialBudgetConfig budget_config{
        20'000'000,
        20'000'000,
        20'000'000,
        20'000'000,
        2'000'000,
        20'000'000,
        4,
    };

    for (std::uint32_t cycle = 0; cycle < topology_cycles; ++cycle) {
        constexpr std::uint64_t device_owner = 8'001;
        constexpr std::uint64_t world_a_owner = 8'101;
        constexpr std::uint64_t world_b_owner = 8'102;
        constexpr std::uint64_t view_a_owner = 8'201;
        constexpr std::uint64_t view_b_owner = 8'202;

        SpatialBudgetCoordinator coordinator(device_owner, budget_config);
        if (!lifecycle_step(
                coordinator.valid() &&
                    coordinator.register_world(world_a_owner) ==
                        SpatialBudgetResult::accepted &&
                    coordinator.register_world(world_b_owner) ==
                        SpatialBudgetResult::accepted &&
                    coordinator.register_view(
                        view_a_owner, world_a_owner) ==
                        SpatialBudgetResult::accepted &&
                    coordinator.register_view(
                        view_b_owner, world_a_owner) ==
                        SpatialBudgetResult::accepted,
                cycle,
                "Core world/view registration",
                failure)) {
            return false;
        }
        const SpatialLoadAdmission load = coordinator.begin_load();
        if (!lifecycle_step(
                load.result == SpatialBudgetResult::accepted &&
                    load.token != 0,
                cycle,
                "loader lease admission",
                failure)) {
            return false;
        }
        ++metrics.loader_leases;

        const SpatialBudgetTicket page_a_world_a = coordinator.reserve(
            {SpatialBudgetCategory::physical_gpu,
             world_a_owner,
             page_a_aligned_bytes,
             SpatialBudgetFailureMode::fail_root,
             "page-a"});
        if (!lifecycle_step(
                page_a_world_a.result == SpatialBudgetResult::accepted &&
                    coordinator.commit(page_a_world_a.ticket_id) ==
                        SpatialBudgetResult::committed,
                cycle,
                "Page A physical budget commit",
                failure)) {
            return false;
        }
        const SpatialBudgetTicket page_a_world_b = coordinator.reserve(
            {SpatialBudgetCategory::physical_gpu,
             world_b_owner,
             page_a_aligned_bytes,
             SpatialBudgetFailureMode::fail_root,
             "page-a"});
        if (!lifecycle_step(
                page_a_world_b.result == SpatialBudgetResult::shared &&
                    page_a_world_b.shared_physical_allocation,
                cycle,
                "Page A shared physical budget",
                failure)) {
            return false;
        }

        const SpatialBudgetTicket view_a_workspace = coordinator.reserve(
            {SpatialBudgetCategory::view_workspace,
             view_a_owner,
             view_a_workspace_bytes,
             SpatialBudgetFailureMode::fail_root,
             {}});
        const SpatialBudgetTicket view_b_workspace = coordinator.reserve(
            {SpatialBudgetCategory::view_workspace,
             view_b_owner,
             view_b_workspace_bytes,
             SpatialBudgetFailureMode::fail_root,
             {}});
        if (!lifecycle_step(
                view_a_workspace.result == SpatialBudgetResult::accepted &&
                    view_b_workspace.result ==
                        SpatialBudgetResult::accepted &&
                    coordinator.commit(view_a_workspace.ticket_id) ==
                        SpatialBudgetResult::committed &&
                    coordinator.commit(view_b_workspace.ticket_id) ==
                        SpatialBudgetResult::committed,
                cycle,
                "per-view workspace budget commit",
                failure)) {
            return false;
        }

        GaussianTransitionBudgetLedger transition(
            {plan.required_device_peak, plan.required_transition_reserve},
            plan);
        if (!lifecycle_step(
                transition.valid() &&
                    transition.begin_transition() ==
                        GaussianTransitionBudgetResult::accepted,
                cycle,
                "transition reservation",
                failure)) {
            return false;
        }

        GaussianResidencyPrototypeRegistry registry;
        const auto arena = registry.acquire_device("rd-lifecycle");
        if (!lifecycle_step(
                arena &&
                    residency_accepted(arena->register_world(
                        "world-a", world_quota_bytes)) &&
                    residency_accepted(arena->register_world(
                        "world-b", world_quota_bytes)) &&
                    residency_accepted(arena->register_view(
                        "view-a",
                        "world-a",
                        view_a_workspace_bytes)) &&
                    residency_accepted(arena->register_view(
                        "view-b",
                        "world-a",
                        view_b_workspace_bytes)),
                cycle,
                "prototype world/view registration",
                failure)) {
            return false;
        }

        const GaussianPrototypeAdmissionResult page_a =
            arena->admit_page(page_a_definition);
        if (!lifecycle_step(
                page_a.accepted() && page_a.uploaded &&
                    residency_accepted(arena->add_world_reference(
                        "world-a", page_a.handle)) &&
                    residency_accepted(arena->add_world_reference(
                        "world-b", page_a.handle)) &&
                    residency_accepted(arena->add_view_reference(
                        "view-a", page_a.handle)) &&
                    residency_accepted(arena->add_view_reference(
                        "view-b", page_a.handle)),
                cycle,
                "Page A admission and sharing",
                failure)) {
            return false;
        }

        const SpatialBudgetTicket page_b_budget = coordinator.reserve(
            {SpatialBudgetCategory::physical_gpu,
             world_a_owner,
             page_bytes,
             SpatialBudgetFailureMode::fail_root,
             "page-b"});
        const SpatialBudgetTicket staging_budget = coordinator.reserve(
            {SpatialBudgetCategory::staging_upload,
             world_a_owner,
             page_bytes,
             SpatialBudgetFailureMode::fail_root,
             {}});
        const SpatialBudgetTicket transition_budget = coordinator.reserve(
            {SpatialBudgetCategory::transition,
             world_a_owner,
             overlap_pair_bytes_per_view * 2 +
                 transition_metadata_bytes,
             SpatialBudgetFailureMode::fail_root,
             {}});
        if (!lifecycle_step(
                page_b_budget.result == SpatialBudgetResult::accepted &&
                    staging_budget.result == SpatialBudgetResult::accepted &&
                    transition_budget.result ==
                        SpatialBudgetResult::accepted &&
                    coordinator.commit(page_b_budget.ticket_id) ==
                        SpatialBudgetResult::committed &&
                    coordinator.commit(staging_budget.ticket_id) ==
                        SpatialBudgetResult::committed &&
                    coordinator.commit(transition_budget.ticket_id) ==
                        SpatialBudgetResult::committed,
                cycle,
                "Page B transition budget commit",
                failure)) {
            return false;
        }

        const GaussianPrototypeAdmissionResult page_b =
            arena->admit_page(page_b_definition);
        if (!lifecycle_step(
                page_b.accepted() && page_b.uploaded &&
                    transition.commit_pre_switch() ==
                        GaussianTransitionBudgetResult::committed,
                cycle,
                "Page B admission and pre-switch commit",
                failure)) {
            return false;
        }
        metrics.page_upload_bytes +=
            page_a.upload_bytes + page_b.upload_bytes;

        if (!lifecycle_step(
                residency_accepted(arena->remove_view_reference(
                    "view-a", page_a.handle)) &&
                    residency_accepted(arena->remove_view_reference(
                        "view-b", page_a.handle)) &&
                    residency_accepted(arena->remove_world_reference(
                        "world-a", page_a.handle)) &&
                    arena->page_snapshot("page-a").world_reference_count ==
                        1 &&
                    residency_accepted(arena->add_world_reference(
                        "world-a", page_b.handle)) &&
                    residency_accepted(arena->add_view_reference(
                        "view-a", page_b.handle)) &&
                    residency_accepted(arena->add_view_reference(
                        "view-b", page_b.handle)) &&
                    residency_accepted(arena->remove_world_reference(
                        "world-b", page_a.handle)) &&
                    residency_accepted(
                        arena->publish_active_page_metadata(
                            {page_b.handle})) &&
                    transition.commit_frame_boundary() ==
                        GaussianTransitionBudgetResult::retirement_started,
                cycle,
                "frame-boundary replacement publication",
                failure)) {
            return false;
        }
        metrics.metadata_bytes += transition_metadata_bytes;
        metrics.overlap_entries += 512;

        if (!lifecycle_step(
                retire_budget_ticket(
                    coordinator, page_a_world_a.ticket_id) &&
                    retire_budget_ticket(
                        coordinator, page_a_world_b.ticket_id) &&
                    residency_accepted(
                        arena->acknowledge_prototype_retirement(
                            page_a.handle)) &&
                    transition.finish_retirement() ==
                        GaussianTransitionBudgetResult::released &&
                    retire_budget_ticket(
                        coordinator, staging_budget.ticket_id) &&
                    retire_budget_ticket(
                        coordinator, transition_budget.ticket_id),
                cycle,
                "Page A/staging/transition retirement",
                failure)) {
            return false;
        }

        if (!lifecycle_step(
                residency_accepted(arena->remove_view_reference(
                    "view-a", page_b.handle)) &&
                    residency_accepted(arena->remove_view_reference(
                        "view-b", page_b.handle)) &&
                    residency_accepted(arena->remove_world_reference(
                        "world-a", page_b.handle)) &&
                    residency_accepted(arena->remove_view("view-a")) &&
                    residency_accepted(arena->remove_view("view-b")) &&
                    residency_accepted(arena->remove_world("world-a")) &&
                    residency_accepted(arena->remove_world("world-b")) &&
                    residency_accepted(
                        arena->acknowledge_prototype_retirement(
                            page_b.handle)) &&
                    arena->empty() &&
                    residency_accepted(
                        registry.release_empty_device("rd-lifecycle")) &&
                    registry.snapshot().device_domains == 0,
                cycle,
                "prototype reverse teardown",
                failure)) {
            return false;
        }

        if (!lifecycle_step(
                retire_budget_ticket(
                    coordinator, page_b_budget.ticket_id) &&
                    retire_budget_ticket(
                        coordinator, view_a_workspace.ticket_id) &&
                    retire_budget_ticket(
                        coordinator, view_b_workspace.ticket_id) &&
                    coordinator.finish_load(load.token) ==
                        SpatialBudgetResult::released &&
                    coordinator.remove_view(view_a_owner) ==
                        SpatialBudgetResult::released &&
                    coordinator.remove_view(view_b_owner) ==
                        SpatialBudgetResult::released &&
                    coordinator.remove_world(world_a_owner) ==
                        SpatialBudgetResult::released &&
                    coordinator.remove_world(world_b_owner) ==
                        SpatialBudgetResult::released &&
                    budget_snapshot_is_terminal(coordinator.snapshot()) &&
                    transition.close() ==
                        GaussianTransitionBudgetResult::released &&
                    transition_snapshot_is_terminal(transition.snapshot()),
                cycle,
                "Core/transition terminal reconciliation",
                failure)) {
            return false;
        }

        ++metrics.completed_cycles;
    }
    return true;
}

} // namespace

class GodotGaussianCompletionSmoke final : public godot::Node {
    GDCLASS(GodotGaussianCompletionSmoke, godot::Node)

public:
    GodotGaussianCompletionSmoke()
        : readiness_(tileset_owner_id),
          initial_tag_(initial_page_b_tag()) {}

    void _ready() override {
        set_process(true);
        std::string topology_failure;
        if (!run_topology_lifecycle_proof(
                topology_metrics_, topology_failure)) {
            fail(topology_failure);
            return;
        }
        ingress_.instantiate();
        ingress_owner_ = ingress_.ptr();
        if (ingress_owner_ == nullptr ||
            ingress_owner_->configure(readiness_) !=
                GodotCompletionIngressResult::configured ||
            readiness_.consume_cesium_selection(
                tileset_generation,
                1,
                SpatialRefinementMode::replace,
                true,
                {initial_tag_}) != SpatialReadinessResult::accepted ||
            readiness_.mark_decoded(initial_tag_) !=
                SpatialReadinessResult::accepted ||
            readiness_.mark_main_prepared(initial_tag_) !=
                SpatialReadinessResult::accepted ||
            readiness_.mark_upload_submitted(initial_tag_) !=
                SpatialReadinessResult::accepted) {
            fail("initial readiness configuration failed");
            return;
        }
        if (!prepare_enhancement_probe()) {
            return;
        }
        schedule_render(
            callable_mp(
                this,
                &GodotGaussianCompletionSmoke::run_enhancement_probe));
    }

    void _process(double) override {
        ++process_frames_;
        if (process_frames_ > 10000 && !failed_.load(std::memory_order_acquire)) {
            fail("timed out waiting for completion-backed stress callbacks");
        }

        if (failed_.load(std::memory_order_acquire)) {
            drain_failed_run();
            return;
        }

        if (phase_ == Phase::initial_readiness) {
            poll_initial_readiness();
        } else if (phase_ == Phase::stress) {
            poll_stress();
        } else if (phase_ == Phase::shutdown) {
            poll_shutdown();
        }
    }

protected:
    static void _bind_methods() {}

private:
    enum class Phase : std::uint8_t {
        initial_readiness,
        stress,
        shutdown,
        complete,
    };

    enum class RangeState : std::uint8_t {
        reusable,
        upload_pending,
        render_ready,
        retirement_pending,
    };

    void schedule_render(const godot::Callable& callable) {
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        if (server == nullptr) {
            fail("RenderingServer is unavailable");
            return;
        }
        server->call_on_render_thread(callable);
    }

    [[nodiscard]] bool prepare_enhancement_probe() {
        using namespace gdspatial::gaussian;

        const auto base_descriptor = make_enhancement_probe_descriptor(
            enhancement_probe_base_identity,
            gaussian_page_layout_compact_base_v1,
            gaussian_page_shader_compact_v1,
            2,
            64);
        const auto enhancement_descriptor =
            make_enhancement_probe_descriptor(
                enhancement_probe_enhancement_identity,
                gaussian_page_layout_compact_enhancement_v1,
                gaussian_page_shader_compact_v1,
                2,
                96);
        if (!base_descriptor || !enhancement_descriptor) {
            fail("enhancement probe descriptor construction failed");
            return false;
        }

        const auto& base_identity = base_descriptor->identity();
        const auto& enhancement_identity =
            enhancement_descriptor->identity();
        if (base_identity.content_hash !=
                enhancement_identity.content_hash ||
            base_descriptor->point_count() !=
                enhancement_descriptor->point_count() ||
            base_descriptor->aabb_min() != enhancement_descriptor->aabb_min() ||
            base_descriptor->aabb_max() != enhancement_descriptor->aabb_max() ||
            base_descriptor->coordinate_space() !=
                enhancement_descriptor->coordinate_space() ||
            base_descriptor->sh_degree() != enhancement_descriptor->sh_degree() ||
            base_descriptor->unaligned_bytes() != 128 ||
            enhancement_descriptor->unaligned_bytes() != 192) {
            fail("enhancement probe descriptor metadata is not shared");
            return false;
        }

        enhancement_probe_resource_.instantiate();
        if (enhancement_probe_resource_.is_null() ||
            !enhancement_probe_resource_->initialize(
                base_descriptor,
                enhancement_probe_content_identity,
                enhancement_descriptor)) {
            fail("enhancement probe Resource initialization failed");
            return false;
        }

        const auto base_only_descriptor = make_enhancement_probe_descriptor(
            "gaussian-enhancement-base-only-enhancement-probe-hash",
            gaussian_page_layout_compact_base_v1,
            gaussian_page_shader_compact_v1,
            0,
            64);
        if (!base_only_descriptor) {
            fail("base-only enhancement rejection descriptor failed");
            return false;
        }
        enhancement_probe_base_only_resource_.instantiate();
        if (enhancement_probe_base_only_resource_.is_null() ||
            !enhancement_probe_base_only_resource_->initialize(
                base_only_descriptor,
                "gaussian-enhancement-base-only")) {
            fail("base-only enhancement rejection Resource failed");
            return false;
        }
        return true;
    }

    void run_enhancement_probe() {
        using namespace gdspatial::gaussian;
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::Engine* engine = godot::Engine::get_singleton();
        auto* runtime =
            engine == nullptr
                ? nullptr
                : godot::Object::cast_to<GodotGaussianRendererRuntime>(
                      engine->get_singleton(
                          godot::StringName(
                              "GDSpatialGaussianRuntimeInternal")));
        if (server == nullptr || runtime == nullptr || !is_render_thread()) {
            fail("enhancement probe runtime is unavailable on render thread");
            return;
        }

        const godot::Dictionary configured =
            runtime->configure_reference_high(
                "GodotRenderingServer.enhancement-probe");
        if (!dictionary_status(configured, "ACCEPTED", true)) {
            fail("enhancement probe runtime configuration failed");
            return;
        }

        const godot::Dictionary described =
            runtime->describe_page_enhancement_source(
                enhancement_probe_resource_.ptr());
        const bool described_metadata =
            dictionary_status(described, "ACCEPTED", true) &&
            static_cast<bool>(described.get("present", false)) &&
            godot::String(
                described.get("content_identity", godot::String{})) ==
                godot::String(enhancement_probe_enhancement_identity.data()) &&
            godot::String(
                described.get("content_hash", godot::String{})) ==
                godot::String(enhancement_probe_content_hash.data()) &&
            static_cast<std::int64_t>(
                described.get("schema_version", 0)) == 1 &&
            static_cast<std::int64_t>(
                described.get("layout_version", 0)) ==
                gaussian_page_layout_compact_enhancement_v1 &&
            static_cast<std::int64_t>(
                described.get("shader_version", 0)) ==
                gaussian_page_shader_compact_v1 &&
            static_cast<std::int64_t>(described.get("sh_degree", -1)) == 2 &&
            static_cast<std::int64_t>(described.get("point_count", 0)) == 2 &&
            static_cast<std::int64_t>(
                described.get("unaligned_bytes", 0)) == 192 &&
            godot::String(
                described.get("coordinate_space", godot::String{})) ==
                godot::String("model_local_meters");
        if (!described_metadata) {
            fail("enhancement descriptor describe metadata mismatch");
            return;
        }

        const godot::Dictionary invalid_source =
            runtime->describe_page_enhancement_source(nullptr);
        const godot::Dictionary invalid_admission =
            runtime->admit_page_enhancement_source(nullptr);
        const godot::Dictionary no_enhancement =
            runtime->describe_page_enhancement_source(
                enhancement_probe_base_only_resource_.ptr());
        const godot::Dictionary no_enhancement_admission =
            runtime->admit_page_enhancement_source(
                enhancement_probe_base_only_resource_.ptr());
        if (!dictionary_status(invalid_source, "INVALID_PAGE_SOURCE", false) ||
            !dictionary_status(
                invalid_admission,
                "INVALID_PAGE_SOURCE",
                false) ||
            !dictionary_status(no_enhancement, "NO_ENHANCEMENT", true) ||
            static_cast<bool>(no_enhancement.get("present", true)) ||
            !dictionary_status(
                no_enhancement_admission,
                "NO_ENHANCEMENT",
                false)) {
            fail("enhancement source invalid-input rejection mismatch");
            return;
        }

        const godot::Dictionary admitted =
            runtime->admit_page_enhancement_source(
                enhancement_probe_resource_.ptr());
        if (!dictionary_status(admitted, "ACCEPTED", true) ||
            static_cast<std::int64_t>(
                admitted.get("layout_version", 0)) !=
                gaussian_page_layout_compact_enhancement_v1 ||
            static_cast<std::int64_t>(
                admitted.get("shader_version", 0)) !=
                gaussian_page_shader_compact_v1 ||
            static_cast<std::int64_t>(admitted.get("sh_degree", -1)) != 2 ||
            static_cast<std::int64_t>(admitted.get("point_count", 0)) != 2 ||
            static_cast<std::int64_t>(
                admitted.get("unaligned_bytes", 0)) != 192) {
            fail("enhancement source admission failed");
            return;
        }

        const godot::String admitted_identity =
            admitted.get("content_identity", godot::String{});
        const std::int64_t generation =
            admitted.get("generation", 0);
        // The probe intentionally has not submitted an upload. Use the
        // production cancellation path for an unsubmitted page so the test
        // does not enqueue a completion callback merely to clean up a
        // descriptor admission.
        const godot::Dictionary abandoned =
            runtime->abandon_unsubmitted_page(
                admitted_identity,
                generation);
        const godot::Dictionary abandoned_again =
            runtime->abandon_unsubmitted_page(
                admitted_identity,
                generation);
        // With no pending completion proof, begin_shutdown performs the
        // lifecycle drain/retire/destroy transition synchronously.
        const godot::Dictionary shutdown = runtime->begin_shutdown();
        const bool runtime_shutdown =
            dictionary_status(shutdown, "ACCEPTED", true);
        if (!dictionary_status(abandoned, "ACCEPTED", true) ||
            !dictionary_status(
                abandoned_again,
                "IDENTITY_MISMATCH",
                false) ||
            !runtime_shutdown) {
            fail("enhancement source unsubmitted cleanup leaked a page");
            return;
        }

        godot::UtilityFunctions::print(
            "[gdspatial-gaussian-completion] ENHANCEMENT "
            "describe=accepted admit=accepted invalid=accepted "
            "abandon=accepted reabandon=identity-mismatch "
            "shutdown=accepted");
        // Continue with the pre-existing completion-backed smoke after the
        // compact plane has exercised the real native runtime boundary.
        run_initial_upload();
    }

    [[nodiscard]] bool create_compute_resources(
        godot::RenderingDevice& device) {
        const godot::String shader_code = R"(
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer PageData {
    uint words[];
} page_data;

layout(set = 0, binding = 1, std430) writeonly buffer ConsumerResult {
    uint words[];
} consumer_result;

layout(push_constant, std430) uniform Params {
    uint generation;
    uint reserved_0;
    uint reserved_1;
    uint reserved_2;
} params;

void main() {
    uint first_word = page_data.words[0];
    uint last_word = page_data.words[959];
    consumer_result.words[0] = first_word;
    consumer_result.words[1] = last_word;
    consumer_result.words[2] = params.generation;
    consumer_result.words[3] =
        first_word ^ last_word ^ params.generation;
}
)";

        godot::Ref<godot::RDShaderSource> source;
        source.instantiate();
        source->set_stage_source(
            godot::RenderingDevice::SHADER_STAGE_COMPUTE,
            shader_code);
        const godot::Ref<godot::RDShaderSPIRV> spirv =
            device.shader_compile_spirv_from_source(source, false);
        if (spirv.is_null()) {
            fail("compute shader compiler returned no SPIR-V resource");
            return false;
        }
        const godot::String compile_error =
            spirv->get_stage_compile_error(
                godot::RenderingDevice::SHADER_STAGE_COMPUTE);
        if (!compile_error.is_empty()) {
            godot::UtilityFunctions::print(
                "[gdspatial-gaussian-completion] shader compile: ",
                compile_error);
            fail("compute shader compilation failed");
            return false;
        }

        shader_ = device.shader_create_from_spirv(
            spirv,
            "gdspatial_dg5a_completion_consumer");
        if (!shader_.is_valid()) {
            fail("compute shader RID creation failed");
            return false;
        }
        pipeline_ = device.compute_pipeline_create(shader_);
        if (!pipeline_.is_valid()) {
            fail("compute pipeline creation failed");
            return false;
        }

        godot::PackedByteArray output_bytes;
        output_bytes.resize(consumer_result_bytes);
        output_buffer_ =
            device.storage_buffer_create(consumer_result_bytes, output_bytes);
        if (!output_buffer_.is_valid()) {
            fail("consumer result buffer creation failed");
            return false;
        }

        godot::Ref<godot::RDUniform> page_uniform;
        page_uniform.instantiate();
        page_uniform->set_uniform_type(
            godot::RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
        page_uniform->set_binding(0);
        page_uniform->add_id(page_buffer_);

        godot::Ref<godot::RDUniform> result_uniform;
        result_uniform.instantiate();
        result_uniform->set_uniform_type(
            godot::RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
        result_uniform->set_binding(1);
        result_uniform->add_id(output_buffer_);

        godot::TypedArray<godot::Ref<godot::RDUniform>> uniforms;
        uniforms.append(page_uniform);
        uniforms.append(result_uniform);
        uniform_set_ = device.uniform_set_create(uniforms, shader_, 0);
        if (!uniform_set_.is_valid()) {
            fail("compute uniform-set creation failed");
            return false;
        }
        return true;
    }

    [[nodiscard]] bool create_rid_set(
        godot::RenderingDevice& device,
        const godot::PackedByteArray& initial_bytes) {
        page_buffer_ =
            device.storage_buffer_create(page_bytes, initial_bytes);
        if (!page_buffer_.is_valid()) {
            fail("real RD page buffer creation failed");
            return false;
        }
        if (!create_compute_resources(device)) {
            return false;
        }
        ++rid_sets_created_;
        return true;
    }

    void destroy_rid_set(godot::RenderingDevice& device) {
        bool had_valid_rid = false;
        for (godot::RID* rid : {
                 &uniform_set_,
                 &pipeline_,
                 &shader_,
                 &output_buffer_,
                 &page_buffer_,
             }) {
            if (rid->is_valid()) {
                had_valid_rid = true;
                device.free_rid(*rid);
                *rid = godot::RID();
            }
        }
        if (had_valid_rid) {
            ++rid_sets_destroyed_;
        }
    }

    [[nodiscard]] bool all_rids_invalid() const noexcept {
        return !uniform_set_.is_valid() && !pipeline_.is_valid() &&
               !shader_.is_valid() && !output_buffer_.is_valid() &&
               !page_buffer_.is_valid();
    }

    void run_initial_upload() {
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (device == nullptr || ingress_owner_ == nullptr ||
            !is_render_thread()) {
            fail("initial upload did not execute on the render thread");
            initial_submission_done_.store(true, std::memory_order_release);
            return;
        }

        const godot::PackedByteArray initial_bytes = make_page(0, false);
        if (!create_rid_set(*device, initial_bytes)) {
            initial_submission_done_.store(true, std::memory_order_release);
            return;
        }

        const GodotCompletionIngressResult submit =
            ingress_owner_->submit_buffer_completion(
                *device,
                page_buffer_,
                initial_tag_,
                0,
                page_bytes);
        initial_submit_result_.store(
            result_code(submit),
            std::memory_order_release);
        initial_pre_callback_ready_.store(
            readiness_.snapshot().render_ready_content,
            std::memory_order_release);
        initial_submission_done_.store(true, std::memory_order_release);
        if (submit != GodotCompletionIngressResult::scheduled) {
            fail("initial completion request was not scheduled");
        }
    }

    void poll_initial_readiness() {
        if (!initial_submission_done_.load(std::memory_order_acquire)) {
            return;
        }
        const GodotCompletionIngressSnapshot ingress = ingress_owner_->snapshot();
        if (ingress.pending_callbacks != 0) {
            return;
        }
        const SpatialReadinessSnapshot before_commit = readiness_.snapshot();
        if (initial_submit_result_.load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::scheduled) ||
            initial_pre_callback_ready_.load(std::memory_order_acquire) != 0 ||
            ingress.accepted_completions != 1 ||
            before_commit.render_ready_content != 1 ||
            before_commit.displayable_content != 0 ||
            !before_commit.ancestor_displayable ||
            readiness_.commit_at_frame_boundary(tileset_generation, 1) !=
                SpatialReadinessResult::committed) {
            fail("Core readiness was published before completion or committed early");
            return;
        }

        const SpatialReadinessSnapshot committed = readiness_.snapshot();
        if (committed.displayable_content != 1 ||
            committed.ancestor_displayable ||
            !committed.replacement_committed ||
            ingress_owner_->cancel_content(initial_tag_) !=
                GodotCompletionIngressResult::cancelled) {
            fail("completion-backed frame-boundary readiness did not close");
            return;
        }

        phase_ = Phase::stress;
        uploads_scheduled_ = 1;
        schedule_render(
            callable_mp(this, &GodotGaussianCompletionSmoke::run_upload_cycle)
                .bind(std::int64_t{0}));
    }

    void run_upload_cycle(std::int64_t cycle_value) {
        const auto cycle = static_cast<std::uint32_t>(cycle_value);
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (device == nullptr || !is_render_thread() ||
            cycle >= stress_cycles) {
            fail("invalid render-thread upload cycle");
            return;
        }
        if (range_state_ != RangeState::reusable) {
            ++early_reuse_attempts_;
            fail("page range reused before last-use completion");
            return;
        }

        range_state_ = RangeState::upload_pending;
        active_cycle_ = cycle;
        active_generation_ = cycle + 1;
        active_page_c_ = (cycle & 1U) != 0;
        const godot::PackedByteArray bytes =
            make_page(active_generation_, active_page_c_);
        if (device->buffer_update(page_buffer_, 0, page_bytes, bytes) !=
            godot::OK) {
            fail("page upload failed");
            return;
        }
        upload_submitted_at_ = std::chrono::steady_clock::now();
        ++upload_submissions_;

        pending_custom_callbacks_.fetch_add(1, std::memory_order_acq_rel);
        const godot::Error result = device->buffer_get_data_async(
            page_buffer_,
            callable_mp(
                this,
                &GodotGaussianCompletionSmoke::on_upload_completion)
                .bind(cycle_value, static_cast<std::int64_t>(active_generation_)),
            0,
            page_bytes);
        if (result != godot::OK) {
            pending_custom_callbacks_.fetch_sub(1, std::memory_order_acq_rel);
            fail("upload completion callback could not be scheduled");
        }
    }

    void on_upload_completion(
        const godot::PackedByteArray& data,
        std::int64_t cycle_value,
        std::int64_t generation_value) {
        pending_custom_callbacks_.fetch_sub(1, std::memory_order_acq_rel);
        const auto cycle = static_cast<std::uint32_t>(cycle_value);
        const auto generation = static_cast<std::uint32_t>(generation_value);
        const bool page_c = (cycle & 1U) != 0;
        if (!is_render_thread() || range_state_ != RangeState::upload_pending ||
            cycle != active_cycle_ || generation != active_generation_ ||
            page_c != active_page_c_ ||
            !page_matches(data, generation, page_c)) {
            ++wrong_payload_observations_;
            fail("upload completion observed a stale or incorrect page generation");
            return;
        }

        const auto latency = std::chrono::duration_cast<
            std::chrono::microseconds>(
            std::chrono::steady_clock::now() - upload_submitted_at_);
        const auto latency_us =
            static_cast<std::uint64_t>(latency.count());
        upload_completion_total_us_ += latency_us;
        upload_completion_max_us_ =
            std::max(upload_completion_max_us_, latency_us);
        range_state_ = RangeState::render_ready;
        ++upload_completions_;
        upload_callbacks_.store(cycle + 1, std::memory_order_release);
    }

    void run_consume_cycle(std::int64_t cycle_value) {
        const auto cycle = static_cast<std::uint32_t>(cycle_value);
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (device == nullptr || !is_render_thread() ||
            cycle != active_cycle_ ||
            range_state_ != RangeState::render_ready) {
            fail("render consumer ran before the page became ready");
            return;
        }

        godot::PackedByteArray push_constants;
        push_constants.resize(16);
        push_constants.encode_u32(0, active_generation_);
        const std::int64_t compute_list = device->compute_list_begin();
        device->compute_list_bind_compute_pipeline(compute_list, pipeline_);
        device->compute_list_bind_uniform_set(compute_list, uniform_set_, 0);
        device->compute_list_set_push_constant(
            compute_list,
            push_constants,
            static_cast<std::uint32_t>(push_constants.size()));
        device->compute_list_dispatch(compute_list, 1, 1, 1);
        device->compute_list_end();
        consumer_submitted_at_ = std::chrono::steady_clock::now();
        ++consumer_submissions_;

        range_state_ = RangeState::retirement_pending;
        pending_custom_callbacks_.fetch_add(1, std::memory_order_acq_rel);
        const godot::Error result = device->buffer_get_data_async(
            output_buffer_,
            callable_mp(
                this,
                &GodotGaussianCompletionSmoke::on_consumer_completion)
                .bind(
                    cycle_value,
                    static_cast<std::int64_t>(active_generation_)),
            0,
            consumer_result_bytes);
        if (result != godot::OK) {
            pending_custom_callbacks_.fetch_sub(1, std::memory_order_acq_rel);
            fail("last-use completion callback could not be scheduled");
        }
    }

    void on_consumer_completion(
        const godot::PackedByteArray& data,
        std::int64_t cycle_value,
        std::int64_t generation_value) {
        pending_custom_callbacks_.fetch_sub(1, std::memory_order_acq_rel);
        const auto cycle = static_cast<std::uint32_t>(cycle_value);
        const auto generation = static_cast<std::uint32_t>(generation_value);
        const bool page_c = (cycle & 1U) != 0;
        const std::uint32_t expected_first =
            pattern_word(generation, 0, page_c);
        const std::uint32_t expected_last =
            pattern_word(generation, page_words - 1, page_c);
        const bool output_valid =
            data.size() == consumer_result_bytes &&
            static_cast<std::uint32_t>(data.decode_u32(0)) == expected_first &&
            static_cast<std::uint32_t>(data.decode_u32(4)) == expected_last &&
            static_cast<std::uint32_t>(data.decode_u32(8)) == generation &&
            static_cast<std::uint32_t>(data.decode_u32(12)) ==
                (expected_first ^ expected_last ^ generation);
        if (!is_render_thread() ||
            range_state_ != RangeState::retirement_pending ||
            cycle != active_cycle_ || generation != active_generation_ ||
            !output_valid) {
            ++wrong_payload_observations_;
            fail("consumer completion observed the wrong B/C generation");
            return;
        }

        const auto latency = std::chrono::duration_cast<
            std::chrono::microseconds>(
            std::chrono::steady_clock::now() - consumer_submitted_at_);
        const auto latency_us =
            static_cast<std::uint64_t>(latency.count());
        consumer_completion_total_us_ += latency_us;
        consumer_completion_max_us_ =
            std::max(consumer_completion_max_us_, latency_us);
        range_state_ = RangeState::reusable;
        ++retirement_completions_;
        if (page_c) {
            ++page_c_observations_;
        } else {
            ++page_b_observations_;
        }
        consumer_callbacks_.store(cycle + 1, std::memory_order_release);
    }

    void run_recreate_and_upload(std::int64_t cycle_value) {
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (device == nullptr || !is_render_thread() ||
            range_state_ != RangeState::reusable ||
            pending_custom_callbacks_.load(std::memory_order_acquire) != 0) {
            fail("RID set recreation started before safe retirement");
            return;
        }
        destroy_rid_set(*device);
        const godot::PackedByteArray initial_bytes =
            make_page(static_cast<std::uint32_t>(cycle_value), false);
        if (!create_rid_set(*device, initial_bytes)) {
            return;
        }
        run_upload_cycle(cycle_value);
    }

    void poll_stress() {
        const std::uint32_t upload_callbacks =
            upload_callbacks_.load(std::memory_order_acquire);
        const std::uint32_t consumer_callbacks =
            consumer_callbacks_.load(std::memory_order_acquire);

        if (upload_callbacks > consumers_scheduled_) {
            const std::uint32_t cycle = consumers_scheduled_;
            ++consumers_scheduled_;
            schedule_render(
                callable_mp(
                    this,
                    &GodotGaussianCompletionSmoke::run_consume_cycle)
                    .bind(static_cast<std::int64_t>(cycle)));
            return;
        }

        if (consumer_callbacks == uploads_scheduled_ &&
            uploads_scheduled_ < stress_cycles) {
            const std::uint32_t cycle = uploads_scheduled_;
            ++uploads_scheduled_;
            if (cycle % stress_cycles_per_rid_set == 0) {
                schedule_render(
                    callable_mp(
                        this,
                        &GodotGaussianCompletionSmoke::
                            run_recreate_and_upload)
                        .bind(static_cast<std::int64_t>(cycle)));
            } else {
                schedule_render(
                    callable_mp(
                        this,
                        &GodotGaussianCompletionSmoke::run_upload_cycle)
                        .bind(static_cast<std::int64_t>(cycle)));
            }
            return;
        }

        if (consumer_callbacks != stress_cycles) {
            return;
        }
        if (upload_submissions_ != stress_cycles ||
            upload_completions_ != stress_cycles ||
            consumer_submissions_ != stress_cycles ||
            retirement_completions_ != stress_cycles ||
            page_b_observations_ != stress_cycles / 2 ||
            page_c_observations_ != stress_cycles / 2 ||
            early_reuse_attempts_ != 0 ||
            wrong_payload_observations_ != 0 ||
            rid_sets_created_ != expected_rid_sets ||
            rid_sets_destroyed_ != expected_rid_sets - 1 ||
            topology_metrics_.completed_cycles != topology_cycles ||
            topology_metrics_.loader_leases != topology_cycles ||
            pending_custom_callbacks_.load(std::memory_order_acquire) != 0) {
            fail("completion stress counters did not reconcile");
            return;
        }

        ingress_owner_->begin_shutdown();
        phase_ = Phase::shutdown;
        schedule_cleanup();
    }

    void schedule_cleanup() {
        if (cleanup_scheduled_) {
            return;
        }
        cleanup_scheduled_ = true;
        schedule_render(
            callable_mp(this, &GodotGaussianCompletionSmoke::run_cleanup));
    }

    void run_cleanup() {
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (ingress_owner_ != nullptr) {
            drain_result_.store(
                result_code(ingress_owner_->confirm_render_thread_drain()),
                std::memory_order_release);
        }
        if (device != nullptr) {
            destroy_rid_set(*device);
        }
        cleanup_done_.store(true, std::memory_order_release);
    }

    void poll_shutdown() {
        if (!cleanup_done_.load(std::memory_order_acquire)) {
            return;
        }
        const GodotCompletionIngressSnapshot ingress = ingress_owner_->snapshot();
        if (drain_result_.load(std::memory_order_acquire) !=
                result_code(GodotCompletionIngressResult::drained) ||
            !ingress.safe_to_destroy || ingress.pending_callbacks != 0 ||
            ingress.callback_thread_violations != 0 ||
            ingress.scheduled_callbacks != 1 ||
            ingress.accepted_completions != 1 ||
            ingress.logical_cancellations != 1 ||
            rid_sets_created_ != expected_rid_sets ||
            rid_sets_destroyed_ != expected_rid_sets ||
            !all_rids_invalid()) {
            fail("completion owner did not drain safely");
            drain_failed_run();
            return;
        }

        godot::UtilityFunctions::print(
            "[gdspatial-gaussian-completion] PASS "
            "cycles=1000 uploads=1000 consumers=1000 retirements=1000 "
            "page_b=500 page_c=500 early_reuse=0 wrong_payload=0 "
            "pending=0");
        godot::UtilityFunctions::print(
            "[gdspatial-gaussian-completion] LIFECYCLE "
            "topology_cycles=100 rid_cycles=100 rid_sets_created=100 "
            "rid_sets_destroyed=100 loader_leases=100 final_pages=0 "
            "final_rids=0 final_callbacks=0 final_reservations=0 "
            "final_pending_retirement_bytes=0 final_loader_leases=0");
        godot::UtilityFunctions::print(
            godot::String(
                "[gdspatial-gaussian-completion] METRICS "
                "page_upload_bytes=") +
            godot::String::num_uint64(topology_metrics_.page_upload_bytes) +
            " metadata_bytes=" +
            godot::String::num_uint64(topology_metrics_.metadata_bytes) +
            " overlap_entries=" +
            godot::String::num_uint64(topology_metrics_.overlap_entries) +
            " view_a_workspace_bytes=" +
            godot::String::num_uint64(view_a_workspace_bytes) +
            " view_b_workspace_bytes=" +
            godot::String::num_uint64(view_b_workspace_bytes) +
            " upload_completion_total_us=" +
            godot::String::num_uint64(upload_completion_total_us_) +
            " upload_completion_max_us=" +
            godot::String::num_uint64(upload_completion_max_us_) +
            " consumer_completion_total_us=" +
            godot::String::num_uint64(consumer_completion_total_us_) +
            " consumer_completion_max_us=" +
            godot::String::num_uint64(consumer_completion_max_us_));
        phase_ = Phase::complete;
        get_tree()->quit(0);
    }

    void fail(const std::string& message) {
        bool expected = false;
        if (!failed_.compare_exchange_strong(
                expected,
                true,
                std::memory_order_acq_rel)) {
            return;
        }
        {
            std::scoped_lock lock(failure_mutex_);
            failure_message_ = message;
        }
        if (ingress_owner_ != nullptr) {
            ingress_owner_->suppress_all_pending();
        }
    }

    void drain_failed_run() {
        if (ingress_owner_ != nullptr &&
            ingress_owner_->snapshot().pending_callbacks != 0) {
            return;
        }
        if (pending_custom_callbacks_.load(std::memory_order_acquire) != 0) {
            return;
        }
        if (!cleanup_scheduled_) {
            if (ingress_owner_ != nullptr) {
                ingress_owner_->begin_shutdown();
            }
            schedule_cleanup();
            return;
        }
        if (!cleanup_done_.load(std::memory_order_acquire)) {
            return;
        }
        std::string failure;
        {
            std::scoped_lock lock(failure_mutex_);
            failure = failure_message_;
        }
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-gaussian-completion] FAIL ") +
            godot::String::utf8(failure.c_str()));
        phase_ = Phase::complete;
        get_tree()->quit(1);
    }

    SpatialReadinessOverlay readiness_;
    godot::Ref<GodotBufferCompletionIngress> ingress_;
    godot::Ref<gdspatial::gaussian::LegacyLdgGaussianResource>
        enhancement_probe_resource_;
    godot::Ref<gdspatial::gaussian::LegacyLdgGaussianResource>
        enhancement_probe_base_only_resource_;
    GodotBufferCompletionIngress* ingress_owner_ = nullptr;
    const SpatialContentOwnerTag initial_tag_;

    godot::RID page_buffer_;
    godot::RID output_buffer_;
    godot::RID shader_;
    godot::RID pipeline_;
    godot::RID uniform_set_;

    RangeState range_state_ = RangeState::reusable;
    std::uint32_t active_cycle_ = 0;
    std::uint32_t active_generation_ = 0;
    bool active_page_c_ = false;
    std::uint32_t upload_submissions_ = 0;
    std::uint32_t upload_completions_ = 0;
    std::uint32_t consumer_submissions_ = 0;
    std::uint32_t retirement_completions_ = 0;
    std::uint32_t page_b_observations_ = 0;
    std::uint32_t page_c_observations_ = 0;
    std::uint32_t early_reuse_attempts_ = 0;
    std::uint32_t wrong_payload_observations_ = 0;
    std::uint32_t rid_sets_created_ = 0;
    std::uint32_t rid_sets_destroyed_ = 0;
    std::uint64_t upload_completion_total_us_ = 0;
    std::uint64_t upload_completion_max_us_ = 0;
    std::uint64_t consumer_completion_total_us_ = 0;
    std::uint64_t consumer_completion_max_us_ = 0;
    std::chrono::steady_clock::time_point upload_submitted_at_;
    std::chrono::steady_clock::time_point consumer_submitted_at_;
    TopologyLifecycleMetrics topology_metrics_;

    std::atomic<std::uint32_t> upload_callbacks_{0};
    std::atomic<std::uint32_t> consumer_callbacks_{0};
    std::atomic<std::uint32_t> pending_custom_callbacks_{0};
    std::atomic<bool> initial_submission_done_{false};
    std::atomic<std::size_t> initial_pre_callback_ready_{0};
    std::atomic<int> initial_submit_result_{-1};
    std::atomic<int> drain_result_{-1};
    std::atomic<bool> cleanup_done_{false};
    std::atomic<bool> failed_{false};

    std::mutex failure_mutex_;
    std::string failure_message_;
    Phase phase_ = Phase::initial_readiness;
    std::uint32_t uploads_scheduled_ = 0;
    std::uint32_t consumers_scheduled_ = 0;
    std::uint64_t process_frames_ = 0;
    bool cleanup_scheduled_ = false;
};

void initialize_gaussian_completion_smoke(
    godot::ModuleInitializationLevel level) {
    if (level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    godot::ClassDB::register_internal_class<GodotBufferCompletionIngress>();
    godot::ClassDB::register_internal_class<
        gdspatial::gaussian::GodotGaussianPageSourceResource>();
    godot::ClassDB::register_internal_class<
        gdspatial::gaussian::GodotGaussianRendererRuntime>();
    godot::ClassDB::register_class<
        gdspatial::gaussian::LegacyLdgGaussianResource>();
    godot::ClassDB::register_class<
        gdspatial::gaussian::LegacyLdgGaussianReference3D>();
    if (!gdspatial::gaussian::initialize_godot_gaussian_renderer_runtime()) {
        godot::UtilityFunctions::print(
            "[gdspatial-gaussian-completion] runtime initialization failed");
    }
    godot::ClassDB::register_class<GodotGaussianCompletionSmoke>();
}

void uninitialize_gaussian_completion_smoke(
    godot::ModuleInitializationLevel level) {
    static_cast<void>(level);
}

} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT gdspatial_gaussian_completion_smoke_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(
        gdspatial::test::initialize_gaussian_completion_smoke);
    init_object.register_terminator(
        gdspatial::test::uninitialize_gaussian_completion_smoke);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
