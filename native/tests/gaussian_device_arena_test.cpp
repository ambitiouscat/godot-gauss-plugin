#include <gdspatial/gaussian/gaussian_device_arena.h>

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {

using gdspatial::gaussian::GaussianArenaOwnerKind;
using gdspatial::gaussian::GaussianArenaPageDefinition;
using gdspatial::gaussian::GaussianArenaPageHandle;
using gdspatial::gaussian::GaussianArenaPageIdentity;
using gdspatial::gaussian::GaussianArenaPageState;
using gdspatial::gaussian::GaussianDeviceArena;
using gdspatial::gaussian::GaussianDeviceArenaResult;
using gdspatial::gaussian::GaussianRendererBudgetConfig;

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
            std::cerr << "[gdspatial-gaussian-arena] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-arena] PASS (" << checks_
            << " checks; size-class rounded pages; deterministic best-fit;"
               " quarantine watermark; fail-closed fragmentation)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] GaussianRendererBudgetConfig small_config() {
    GaussianRendererBudgetConfig config;
    config.total_device_budget_bytes = 33792;
    config.resident_bytes = 16384;
    config.staging_bytes = 8192;
    config.upload_bytes_per_frame = 8192;
    config.overlap_pairs_per_view = 1024;
    config.sort_workspace_bytes_per_view = 1024;
    config.incremental_transition_workspace_bytes_per_view = 512;
    config.transition_reserve_limit_bytes = 2048;
    config.quarantined_bytes = 8192;
    config.maximum_page_bytes = 8192;
    config.maximum_active_views = 1;
    config.maximum_pending_uploads = 4;
    config.allocation_alignment_bytes = 256;
    config.page_size_classes_bytes = {1024, 2048, 4096, 8192};
    config.page_size_class_count = 4;
    config.external_fragmentation_ratio_limit_scaled = 500000;
    return config;
}

[[nodiscard]] GaussianRendererBudgetConfig breach_config() {
    GaussianRendererBudgetConfig config = small_config();
    config.external_fragmentation_ratio_limit_scaled = 250000;
    return config;
}

[[nodiscard]] GaussianArenaPageDefinition make_definition(
    std::string_view identity,
    std::uint64_t unaligned_bytes) {
    GaussianArenaPageDefinition definition;
    definition.identity.content_identity = std::string(identity);
    definition.identity.content_hash = "hash-" + std::string(identity);
    definition.identity.layout_version = 1;
    definition.identity.shader_version = 1;
    definition.unaligned_bytes = unaligned_bytes;
    return definition;
}

[[nodiscard]] bool reconciled(const GaussianDeviceArena& arena) {
    const auto state = arena.snapshot();
    std::uint64_t class_bytes_sum = 0;
    std::uint64_t class_pages_sum = 0;
    for (std::uint32_t index = 0; index < state.size_class_count; ++index) {
        class_bytes_sum += state.active_bytes_per_class[index];
        class_pages_sum += state.active_pages_per_class[index];
    }
    return state.active_bytes + state.quarantined_bytes +
                state.total_free_bytes ==
            state.resident_capacity_bytes &&
        class_bytes_sum == state.active_bytes &&
        class_pages_sum == state.active_pages &&
        state.staging_committed_bytes + state.staging_free_bytes ==
            state.staging_capacity_bytes;
}

void test_creation(CheckContext& check) {
    {
        auto creation = gdspatial::gaussian::create_gaussian_device_arena(
            "", small_config());
        check.expect(
            creation.result == GaussianDeviceArenaResult::invalid_identity,
            "empty device identity rejected");
    }
    {
        auto creation = gdspatial::gaussian::create_gaussian_device_arena(
            std::string(257, 'd'), small_config());
        check.expect(
            creation.result == GaussianDeviceArenaResult::invalid_identity,
            "oversized device identity rejected");
    }
    {
        auto creation = gdspatial::gaussian::create_gaussian_device_arena(
            "rd0", GaussianRendererBudgetConfig{});
        check.expect(
            creation.result ==
                GaussianDeviceArenaResult::invalid_budget_configuration,
            "unvalidated budget configuration rejected");
    }
    {
        auto creation = gdspatial::gaussian::create_gaussian_device_arena(
            "rd0", gdspatial::gaussian::gaussian_renderer_reference_high_budget());
        check.expect(creation.accepted(), "frozen reference budget accepted");
        const auto state = creation.arena->snapshot();
        check.expect(
            state.resident_capacity_bytes == 3221225472ULL &&
                state.staging_capacity_bytes == 268435456ULL &&
                state.quarantine_capacity_bytes == 536870912ULL &&
                state.allocation_alignment_bytes == 256U &&
                state.size_class_count == 11U,
            "frozen reference capacities wired");
        check.expect(
            state.total_free_bytes == state.resident_capacity_bytes &&
                state.largest_free_block_bytes ==
                    state.resident_capacity_bytes &&
                state.external_fragmentation_ratio_scaled == 0U,
            "fresh arena is one unfragmented block");
        check.expect(creation.arena->empty(), "fresh arena is empty");
        check.expect(
            creation.arena->device_identity() == "rd0",
            "device identity retained");
    }
}

void test_admission_validation(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    check.expect(creation.accepted(), "small config arena created");
    GaussianDeviceArena& arena = *creation.arena;

    {
        auto definition = make_definition("p", 100);
        definition.identity.content_identity.clear();
        check.expect(
            arena.admit_page(definition).result ==
                GaussianDeviceArenaResult::invalid_identity,
            "empty content identity rejected");
    }
    {
        auto definition = make_definition(std::string(257, 'x'), 100);
        check.expect(
            arena.admit_page(definition).result ==
                GaussianDeviceArenaResult::invalid_identity,
            "oversized content identity rejected");
    }
    {
        auto definition = make_definition("has space", 100);
        check.expect(
            arena.admit_page(definition).result ==
                GaussianDeviceArenaResult::invalid_identity,
            "non-printable content identity rejected");
    }
    {
        auto definition = make_definition("p", 100);
        definition.identity.content_hash.clear();
        check.expect(
            arena.admit_page(definition).result ==
                GaussianDeviceArenaResult::invalid_identity,
            "empty content hash rejected");
    }
    {
        auto definition = make_definition("p", 100);
        definition.identity.layout_version = 0;
        check.expect(
            arena.admit_page(definition).result ==
                GaussianDeviceArenaResult::invalid_identity,
            "zero layout version rejected");
    }
    {
        auto definition = make_definition("p", 100);
        definition.identity.shader_version = 0;
        check.expect(
            arena.admit_page(definition).result ==
                GaussianDeviceArenaResult::invalid_identity,
            "zero shader version rejected");
    }
    {
        check.expect(
            arena.admit_page(make_definition("p", 0)).result ==
                GaussianDeviceArenaResult::invalid_page_definition,
            "zero unaligned bytes rejected");
    }
    {
        check.expect(
            arena.admit_page(make_definition(
                                 "p",
                                 std::numeric_limits<std::uint64_t>::max()))
                .result == GaussianDeviceArenaResult::arithmetic_overflow,
            "alignment arithmetic overflow rejected");
    }
    {
        check.expect(
            arena.admit_page(make_definition("p", 8193)).result ==
                GaussianDeviceArenaResult::page_exceeds_maximum,
            "page above maximum class rejected");
    }
    check.expect(
        arena.snapshot().active_pages == 0 &&
            arena.snapshot().allocation_count == 0,
        "rejected admissions allocate nothing");
}

void test_size_class_rounding(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    const auto first = arena.admit_page(make_definition("p1", 1));
    check.expect(first.accepted(), "first page admitted");
    check.expect(
        first.handle->byte_offset() == 0 &&
            first.handle->class_bytes() == 1024 &&
            first.handle->unaligned_bytes() == 1 &&
            first.handle->size_class_index() == 0 &&
            first.handle->allocation_id() == 1 &&
            first.handle->generation() == 1,
        "one-byte page rounds to smallest class at offset zero");

    const auto second = arena.admit_page(make_definition("p2", 1025));
    check.expect(
        second.accepted() && second.handle->byte_offset() == 1024 &&
            second.handle->class_bytes() == 2048 &&
            second.handle->size_class_index() == 1 &&
            second.handle->generation() == 2,
        "second page rounds to 2048 class after first");

    const auto third = arena.admit_page(make_definition("p3", 4097));
    check.expect(
        third.accepted() && third.handle->byte_offset() == 3072 &&
            third.handle->class_bytes() == 8192 &&
            third.handle->size_class_index() == 3,
        "third page rounds to largest class");

    const auto state = arena.snapshot();
    check.expect(
        state.active_pages == 3 && state.active_bytes == 11264 &&
            state.total_free_bytes == 5120 &&
            state.largest_free_block_bytes == 5120,
        "class-rounded accounting reconciles");
    check.expect(
        state.active_pages_per_class[0] == 1 &&
            state.active_pages_per_class[1] == 1 &&
            state.active_pages_per_class[3] == 1 &&
            state.active_bytes_per_class[2] == 0,
        "per-class counters track rounded pages");

    const auto duplicate = arena.admit_page(make_definition("p1", 1));
    check.expect(
        duplicate.result == GaussianDeviceArenaResult::duplicate_conflict &&
            arena.snapshot().active_pages == 3,
        "duplicate identity rejected without mutation");
    check.expect(reconciled(arena), "rounding scenario reconciles");
}

void test_budget_boundaries(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    for (int index = 0; index < 4; ++index) {
        const auto admitted = arena.admit_page(
            make_definition("b" + std::to_string(index), 4096));
        check.expect(
            admitted.accepted() &&
                admitted.handle->byte_offset() ==
                    static_cast<std::uint64_t>(index) * 4096,
            "fill page admitted at expected offset");
    }
    check.expect(
        arena.snapshot().total_free_bytes == 0,
        "exact-boundary admissions consumed the arena");

    const auto rejected = arena.admit_page(make_definition("overflow", 4096));
    check.expect(
        rejected.result == GaussianDeviceArenaResult::budget_exceeded &&
            arena.snapshot().budget_rejection_count == 1 &&
            arena.snapshot().active_pages == 4,
        "aggregate capacity fails closed as BUDGET_EXCEEDED");
    check.expect(reconciled(arena), "budget scenario reconciles");
}

void test_fragmentation(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    const auto a = arena.admit_page(make_definition("a", 4096));
    const auto b = arena.admit_page(make_definition("b", 4096));
    const auto c = arena.admit_page(make_definition("c", 4096));
    const auto d = arena.admit_page(make_definition("d", 4096));
    check.expect(
        a.accepted() && b.accepted() && c.accepted() && d.accepted(),
        "four pages admitted");
    check.expect(
        arena.retire_page(b.handle, 1) ==
                GaussianDeviceArenaResult::accepted &&
            arena.retire_page(d.handle, 2) ==
                GaussianDeviceArenaResult::accepted,
        "alternating pages quarantined");
    const auto completed = arena.complete_retirements_up_to(2);
    check.expect(
        completed.accepted() && completed.freed_pages == 2 &&
            completed.freed_bytes == 8192,
        "completion frees quarantined pages");

    auto state = arena.snapshot();
    check.expect(
        state.total_free_bytes == 8192 &&
            state.largest_free_block_bytes == 4096 &&
            state.free_block_count == 2 &&
            state.external_fragmentation_ratio_scaled == 500000U,
        "fragmentation ratio follows frozen formula");
    check.expect(
        !state.fragmentation_threshold_breached &&
            state.fragmentation_threshold_breach_count == 0,
        "ratio exactly at the limit is not a breach");

    const auto fragmented = arena.admit_page(make_definition("big", 5000));
    check.expect(
        fragmented.result == GaussianDeviceArenaResult::arena_fragmented &&
            arena.snapshot().fragmented_rejection_count == 1,
        "compatible-class shortage fails as ARENA_FRAGMENTED");

    state = arena.snapshot();
    check.expect(
        state.active_pages == 2 && state.total_free_bytes == 8192 &&
            state.largest_free_block_bytes == 4096 &&
            state.active_bytes == 8192,
        "fragmented rejection is atomic and keeps existing pages");
    check.expect(
        arena.page_snapshot(a.handle->identity()).handle->byte_offset() ==
                0 &&
            arena.page_snapshot(c.handle->identity())
                    .handle->byte_offset() == 8192,
        "existing page offsets never move");

    const auto small = arena.admit_page(make_definition("small", 1000));
    check.expect(
        small.accepted() && small.handle->byte_offset() == 4096 &&
            small.handle->class_bytes() == 1024,
        "best-fit chooses the lowest sufficient block");
    state = arena.snapshot();
    check.expect(
        state.total_free_bytes == 7168 &&
            state.largest_free_block_bytes == 4096 &&
            state.external_fragmentation_ratio_scaled == 428572U,
        "partial block consumption updates ratio exactly");
    check.expect(reconciled(arena), "fragmentation scenario reconciles");
}

void test_atomic_group_preflight(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    const auto a = arena.admit_page(make_definition("group-a", 4096));
    const auto b = arena.admit_page(make_definition("group-b", 4096));
    const auto c = arena.admit_page(make_definition("group-c", 4096));
    const auto d = arena.admit_page(make_definition("group-d", 4096));
    [[maybe_unused]] const auto retire_b = arena.retire_page(b.handle, 1);
    [[maybe_unused]] const auto retire_d = arena.retire_page(d.handle, 2);
    [[maybe_unused]] const auto complete =
        arena.complete_retirements_up_to(2);
    const auto before = arena.snapshot();
    const auto a_before =
        arena.page_snapshot(a.handle->identity());
    const auto c_before =
        arena.page_snapshot(c.handle->identity());

    const std::vector<GaussianArenaPageDefinition> candidate{
        make_definition("group-incoming-large", 5000),
        make_definition("group-incoming-small", 1000),
    };
    const auto rejected = arena.preflight_pages(candidate);
    const auto after = arena.snapshot();
    check.expect(
        rejected.result ==
                GaussianDeviceArenaResult::arena_fragmented &&
            rejected.requested_page_count == 2 &&
            rejected.incoming_page_count == 0 &&
            rejected.incoming_class_bytes == 0,
        "candidate group reports ARENA_FRAGMENTED before allocation");
    check.expect(
        before.active_pages == after.active_pages &&
            before.active_bytes == after.active_bytes &&
            before.total_free_bytes == after.total_free_bytes &&
            before.largest_free_block_bytes ==
                after.largest_free_block_bytes &&
            before.free_block_count == after.free_block_count &&
            before.allocation_count == after.allocation_count &&
            after.fragmented_rejection_count ==
                before.fragmented_rejection_count + 1,
        "group preflight changes only rejection telemetry");
    check.expect(
        arena.page_snapshot(a.handle->identity())
                    .handle->byte_offset() ==
                a_before.handle->byte_offset() &&
            arena.page_snapshot(c.handle->identity())
                    .handle->byte_offset() ==
                c_before.handle->byte_offset(),
        "group preflight preserves every existing page offset");
    check.expect(
        !arena.page_snapshot(candidate[0].identity).found &&
            !arena.page_snapshot(candidate[1].identity).found,
        "failed group publishes no partial page");

    const std::vector<GaussianArenaPageDefinition> fitting{
        make_definition("group-fit-left", 1000),
        make_definition("group-fit-right", 1000),
    };
    const auto accepted = arena.preflight_pages(fitting);
    check.expect(
        accepted.accepted() &&
            accepted.incoming_page_count == 2 &&
            accepted.incoming_class_bytes == 2048 &&
            arena.snapshot().allocation_count ==
                before.allocation_count,
        "successful group preflight remains allocation-free");

    std::vector<GaussianArenaPageDefinition> wider_than_upload_queue;
    for (int index = 0; index < 5; ++index) {
        wider_than_upload_queue.push_back(
            make_definition(
                "group-wide-" + std::to_string(index),
                1000));
    }
    const auto wide = arena.preflight_pages(
        wider_than_upload_queue);
    check.expect(
        wide.accepted() &&
            wide.requested_page_count == 5 &&
            wide.incoming_page_count == 5 &&
            wide.incoming_class_bytes == 5120,
        "selected group may exceed concurrent upload queue depth");

    std::vector<GaussianArenaPageDefinition> impossible_group;
    for (int index = 0; index < 17; ++index) {
        impossible_group.push_back(
            make_definition(
                "group-impossible-" + std::to_string(index),
                1));
    }
    const auto impossible = arena.preflight_pages(impossible_group);
    check.expect(
        impossible.result == GaussianDeviceArenaResult::budget_exceeded &&
            impossible.requested_page_count == 17 &&
            impossible.incoming_page_count == 0 &&
            impossible.incoming_class_bytes == 0,
        "preflight cardinality is bounded by physical arena capacity");
    check.expect(reconciled(arena), "group preflight scenario reconciles");
}

void test_fragmentation_breach_edges(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", breach_config());
    GaussianDeviceArena& arena = *creation.arena;

    for (int index = 0; index < 4; ++index) {
        [[maybe_unused]] const auto admitted =
            arena.admit_page(make_definition("f" + std::to_string(index), 4096));
    }
    const auto state_b = arena.page_snapshot(make_definition("f1", 4096).identity);
    const auto state_d = arena.page_snapshot(make_definition("f3", 4096).identity);
    [[maybe_unused]] const auto retire_b = arena.retire_page(state_b.handle, 1);
    [[maybe_unused]] const auto retire_d = arena.retire_page(state_d.handle, 2);
    [[maybe_unused]] const auto complete_bd = arena.complete_retirements_up_to(2);
    check.expect(
        arena.snapshot().fragmentation_threshold_breached &&
            arena.snapshot().fragmentation_threshold_breach_count == 1,
        "rising edge above the frozen threshold counts once");

    const auto small = arena.admit_page(make_definition("pad", 1000));
    check.expect(
        small.accepted() &&
            arena.snapshot().fragmentation_threshold_breach_count == 1,
        "continued breach does not recount");

    const auto snap_a = arena.page_snapshot(make_definition("f0", 4096).identity);
    const auto snap_c = arena.page_snapshot(make_definition("f2", 4096).identity);
    const auto snap_pad = arena.page_snapshot(make_definition("pad", 1000).identity);
    [[maybe_unused]] const auto retire_a = arena.retire_page(snap_a.handle, 3);
    [[maybe_unused]] const auto retire_c = arena.retire_page(snap_c.handle, 4);
    [[maybe_unused]] const auto complete_ac = arena.complete_retirements_up_to(4);
    check.expect(
        arena.snapshot().fragmentation_threshold_breached &&
            arena.snapshot().fragmentation_threshold_breach_count == 1,
        "partial recovery inside the breach does not recount");
    [[maybe_unused]] const auto retire_pad = arena.retire_page(snap_pad.handle, 5);
    [[maybe_unused]] const auto complete_pad = arena.complete_retirements_up_to(5);
    check.expect(
        !arena.snapshot().fragmentation_threshold_breached &&
            arena.snapshot().fragmentation_threshold_breach_count == 1 &&
            arena.snapshot().external_fragmentation_ratio_scaled == 0U,
        "full recovery clears the breach state");

    for (int index = 0; index < 4; ++index) {
        [[maybe_unused]] const auto admitted = arena.admit_page(
            make_definition("g" + std::to_string(index), 4096));
    }
    const auto next_b = arena.page_snapshot(make_definition("g1", 4096).identity);
    const auto next_d = arena.page_snapshot(make_definition("g3", 4096).identity);
    [[maybe_unused]] const auto retire_nb = arena.retire_page(next_b.handle, 6);
    [[maybe_unused]] const auto retire_nd = arena.retire_page(next_d.handle, 7);
    [[maybe_unused]] const auto complete_nd = arena.complete_retirements_up_to(7);
    check.expect(
        arena.snapshot().fragmentation_threshold_breach_count == 2,
        "a new breach after recovery counts a second rising edge");
    check.expect(reconciled(arena), "breach scenario reconciles");
}

void test_references_and_generation(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    const auto page = arena.admit_page(make_definition("r", 2048));
    check.expect(page.accepted(), "reference subject admitted");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world, "w1", page.handle) ==
            GaussianDeviceArenaResult::accepted,
        "world reference added");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world, "w1", page.handle) ==
            GaussianDeviceArenaResult::reference_owner_exists,
        "duplicate owner reference rejected");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::view, "v1", page.handle) ==
            GaussianDeviceArenaResult::accepted,
        "view reference added");
    check.expect(
        arena.add_reference(GaussianArenaOwnerKind::view, "", page.handle) ==
            GaussianDeviceArenaResult::invalid_identity,
        "empty owner identity rejected");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world,
            std::string(257, 'o'),
            page.handle) == GaussianDeviceArenaResult::invalid_identity,
        "oversized owner identity rejected");
    {
        const auto snapshot =
            arena.page_snapshot(make_definition("r", 2048).identity);
        check.expect(
            snapshot.found && snapshot.world_reference_count == 1 &&
                snapshot.view_reference_count == 1,
            "reference counts observable per owner kind");
    }
    check.expect(
        arena.remove_reference(
            GaussianArenaOwnerKind::view, "v2", page.handle) ==
            GaussianDeviceArenaResult::reference_owner_missing,
        "unknown owner removal rejected");
    check.expect(
        arena.retire_page(page.handle, 3) ==
            GaussianDeviceArenaResult::reference_still_live,
        "retirement with live references rejected");
    check.expect(
        arena.remove_reference(
            GaussianArenaOwnerKind::world, "w1", page.handle) ==
                GaussianDeviceArenaResult::accepted &&
            arena.remove_reference(
                GaussianArenaOwnerKind::view, "v1", page.handle) ==
                GaussianDeviceArenaResult::accepted,
        "references removed");
    check.expect(
        arena.retire_page(page.handle, 3) ==
            GaussianDeviceArenaResult::accepted,
        "unreferenced page retires");
    {
        const auto snapshot =
            arena.page_snapshot(make_definition("r", 2048).identity);
        check.expect(
            snapshot.found &&
                snapshot.state == GaussianArenaPageState::quarantined &&
                snapshot.last_gpu_submission_id == 3,
            "quarantined page keeps its last submission");
    }
    check.expect(
        arena.admit_page(make_definition("r", 2048)).result ==
            GaussianDeviceArenaResult::duplicate_conflict,
        "quarantined identity still conflicts");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world, "w9", page.handle) ==
            GaussianDeviceArenaResult::page_not_active,
        "quarantined page rejects new references");
    [[maybe_unused]] const auto drained_refs = arena.complete_retirements_up_to(3);

    const auto first = arena.admit_page(make_definition("g", 1024));
    check.expect(
        first.accepted() && first.handle->allocation_id() == 2 &&
            first.handle->generation() == 2,
        "admission identifiers are monotonic");
    check.expect(
        arena.retire_page(first.handle, 4) ==
                GaussianDeviceArenaResult::accepted &&
            arena.complete_retirements_up_to(4).freed_pages == 1,
        "first generation retired");
    const auto second = arena.admit_page(make_definition("g", 1024));
    check.expect(
        second.accepted() && second.handle->byte_offset() == 0 &&
            second.handle->generation() == 3,
        "re-admitted identity reuses the freed offset with a new generation");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world, "w1", first.handle) ==
            GaussianDeviceArenaResult::generation_mismatch,
        "stale handle reference fails as generation mismatch");
    check.expect(
        arena.retire_page(first.handle, 5) ==
            GaussianDeviceArenaResult::generation_mismatch,
        "stale handle retirement fails as generation mismatch");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world, "w1", second.handle) ==
            GaussianDeviceArenaResult::accepted,
        "current generation accepts references");

    GaussianArenaPageIdentity foreign_identity =
        make_definition("foreign", 100).identity;
    const auto foreign = std::make_shared<const GaussianArenaPageHandle>(
        99, 99, 0, 1024, 100, 0, foreign_identity);
    check.expect(
        arena.remove_reference(
            GaussianArenaOwnerKind::world, "w1", foreign) ==
            GaussianDeviceArenaResult::unknown_page,
        "foreign handle fails as unknown page");
    check.expect(reconciled(arena), "reference scenario reconciles");
}

void test_retirement_and_quarantine(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    check.expect(
        arena.complete_retirements_up_to(0).result ==
            GaussianDeviceArenaResult::invalid_submission_id,
        "zero completion id rejected");
    check.expect(
        arena.retire_page(nullptr, 1) ==
            GaussianDeviceArenaResult::unknown_page,
        "null handle retirement rejected");

    const auto a = arena.admit_page(make_definition("a", 4096));
    const auto b = arena.admit_page(make_definition("b", 4096));
    const auto c = arena.admit_page(make_definition("c", 4096));
    check.expect(
        a.accepted() && b.accepted() && c.accepted(),
        "quarantine subjects admitted");
    check.expect(
        arena.retire_page(a.handle, 0) ==
            GaussianDeviceArenaResult::invalid_submission_id,
        "zero submission id rejected");
    check.expect(
        arena.retire_page(a.handle, 1) ==
                GaussianDeviceArenaResult::accepted &&
            arena.retire_page(b.handle, 2) ==
                GaussianDeviceArenaResult::accepted,
        "two pages quarantined at the cap");
    check.expect(
        arena.snapshot().quarantined_bytes == 8192 &&
            arena.snapshot().quarantined_pages == 2 &&
            arena.snapshot().active_bytes == 4096,
        "quarantine accounting exact at the cap");
    check.expect(
        arena.retire_page(c.handle, 3) ==
            GaussianDeviceArenaResult::quarantine_exceeded,
        "quarantine cap fails closed");
    check.expect(
        arena.page_snapshot(c.handle->identity()).state ==
            GaussianArenaPageState::active,
        "rejected retirement keeps the page active");
    check.expect(
        arena.retire_page(a.handle, 4) ==
            GaussianDeviceArenaResult::page_not_active,
        "double retirement rejected");

    const auto partial = arena.complete_retirements_up_to(1);
    check.expect(
        partial.accepted() && partial.freed_pages == 1 &&
            partial.freed_bytes == 4096,
        "watermark frees only completed submissions");
    check.expect(
        arena.retire_page(c.handle, 3) ==
            GaussianDeviceArenaResult::accepted,
        "drained quarantine admits retirement");
    check.expect(
        arena.complete_retirements_up_to(2).accepted() &&
            arena.snapshot().quarantined_pages == 1,
        "later submissions stay quarantined");
    check.expect(
        arena.complete_retirements_up_to(1).result ==
            GaussianDeviceArenaResult::invalid_submission_id,
        "regressing watermark rejected");
    const auto drained = arena.complete_retirements_up_to(3);
    check.expect(
        drained.accepted() && drained.freed_pages == 1 &&
            drained.freed_bytes == 4096 &&
            arena.empty() &&
            arena.snapshot().retired_page_count == 3 &&
            arena.snapshot().total_free_bytes ==
                arena.snapshot().resident_capacity_bytes,
        "full drain returns to the baseline");
    check.expect(
        arena.complete_retirements_up_to(3).accepted() &&
            arena.complete_retirements_up_to(3).freed_pages == 0,
        "repeated watermark completion is a benign no-op");
    check.expect(reconciled(arena), "quarantine scenario reconciles");
}

void test_offset_reuse_rules(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    const auto a = arena.admit_page(make_definition("a", 4096));
    const auto b = arena.admit_page(make_definition("b", 4096));
    check.expect(a.accepted() && b.accepted(), "subjects admitted");
    [[maybe_unused]] const auto retire_a = arena.retire_page(a.handle, 7);

    const auto c = arena.admit_page(make_definition("c", 4096));
    check.expect(
        c.accepted() && c.handle->byte_offset() == 8192,
        "quarantined offset is never reused before completion");
    check.expect(
        arena.complete_retirements_up_to(6).freed_pages == 0,
        "earlier watermark does not free the page");
    const auto d = arena.admit_page(make_definition("d", 4096));
    check.expect(
        d.accepted() && d.handle->byte_offset() == 12288,
        "new admissions still avoid the quarantined offset");
    check.expect(
        arena.complete_retirements_up_to(7).freed_pages == 1,
        "matching watermark frees the page");
    const auto e = arena.admit_page(make_definition("e", 4096));
    check.expect(
        e.accepted() && e.handle->byte_offset() == 0,
        "offset reusable after completion");
    check.expect(reconciled(arena), "offset reuse scenario reconciles");
}

void test_unsubmitted_discard(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;
    const auto page =
        arena.admit_page(make_definition("physical-allocation-failed", 700));
    check.expect(page.accepted(), "discard subject admitted");
    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world, "world", page.handle) ==
                GaussianDeviceArenaResult::accepted &&
            arena.discard_unsubmitted_page(page.handle) ==
                GaussianDeviceArenaResult::reference_still_live,
        "live references prevent setup rollback");
    check.expect(
        arena.remove_reference(
            GaussianArenaOwnerKind::world, "world", page.handle) ==
                GaussianDeviceArenaResult::accepted &&
            arena.discard_unsubmitted_page(page.handle) ==
                GaussianDeviceArenaResult::accepted,
        "never-submitted page rolls back without a synthetic completion");
    const auto state = arena.snapshot();
    check.expect(
        arena.empty() && state.active_pages == 0 &&
            state.quarantined_pages == 0 &&
            state.total_free_bytes == state.resident_capacity_bytes &&
            state.completion_watermark == 0,
        "setup rollback restores the arena without advancing completion");
    check.expect(
        arena.discard_unsubmitted_page(page.handle) ==
            GaussianDeviceArenaResult::unknown_page,
        "discard is not repeatable");
    check.expect(reconciled(arena), "discard scenario reconciles");
}

void test_staging(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0", small_config());
    GaussianDeviceArena& arena = *creation.arena;

    check.expect(
        arena.allocate_staging(0).result ==
            GaussianDeviceArenaResult::invalid_staging_request,
        "zero staging request rejected");
    check.expect(
        arena.allocate_staging(std::numeric_limits<std::uint64_t>::max())
                .result == GaussianDeviceArenaResult::arithmetic_overflow,
        "staging alignment overflow rejected");

    const auto first = arena.allocate_staging(1000);
    check.expect(
        first.accepted() && first.reservation.byte_offset == 0 &&
            first.reservation.aligned_bytes == 1024 &&
            arena.snapshot().staging_committed_bytes == 1024 &&
            arena.snapshot().staging_peak_bytes == 1024,
        "staging aligns and tracks committed bytes");
    const auto second = arena.allocate_staging(1024);
    const auto third = arena.allocate_staging(1024);
    const auto fourth = arena.allocate_staging(5000);
    check.expect(
        second.accepted() && third.accepted() && fourth.accepted() &&
            second.reservation.byte_offset == 1024 &&
            third.reservation.byte_offset == 2048 &&
            fourth.reservation.byte_offset == 3072 &&
            fourth.reservation.aligned_bytes == 5120 &&
            arena.snapshot().staging_committed_bytes == 8192,
        "staging fills to the configured cap");
    check.expect(
        arena.allocate_staging(256).result ==
                GaussianDeviceArenaResult::budget_exceeded &&
            arena.snapshot().staging_budget_rejection_count == 1,
        "staging cap fails closed as BUDGET_EXCEEDED");
    check.expect(
        arena.release_staging(999) ==
            GaussianDeviceArenaResult::unknown_staging_reservation,
        "unknown staging token rejected");

    check.expect(
        arena.release_staging(first.reservation.token) ==
                GaussianDeviceArenaResult::accepted &&
            arena.release_staging(third.reservation.token) ==
                GaussianDeviceArenaResult::accepted,
        "non-adjacent staging blocks released");
    check.expect(
        arena.allocate_staging(1536).result ==
                GaussianDeviceArenaResult::arena_fragmented &&
            arena.snapshot().staging_fragmented_rejection_count == 1 &&
            arena.snapshot().staging_free_bytes == 2048 &&
            arena.snapshot().staging_largest_free_block_bytes == 1024,
        "staging fragmentation fails closed as ARENA_FRAGMENTED");

    const auto fifth = arena.allocate_staging(1024);
    check.expect(
        fifth.accepted() && fifth.reservation.byte_offset == 0,
        "staging best-fit reuses the lowest block");
    check.expect(
        arena.release_staging(second.reservation.token) ==
                GaussianDeviceArenaResult::accepted &&
            arena.release_staging(fourth.reservation.token) ==
                GaussianDeviceArenaResult::accepted &&
            arena.release_staging(fifth.reservation.token) ==
                GaussianDeviceArenaResult::accepted,
        "all staging released");
    const auto state = arena.snapshot();
    check.expect(
        state.staging_committed_bytes == 0 &&
            state.staging_free_bytes == 8192 &&
            state.staging_largest_free_block_bytes == 8192 &&
            state.staging_peak_bytes == 8192 &&
            state.staging_reservation_count == 0 &&
            state.staging_allocation_count == 5,
        "staging drains to baseline and keeps the peak");
    check.expect(reconciled(arena), "staging scenario reconciles");
}

void test_result_names(CheckContext& check) {
    bool all_named = true;
    for (int value = 0;
         value <=
         static_cast<int>(GaussianDeviceArenaResult::arena_fragmented);
         ++value) {
        if (gdspatial::gaussian::gaussian_device_arena_result_name(
                static_cast<GaussianDeviceArenaResult>(value)) ==
            "UNKNOWN") {
            all_named = false;
        }
    }
    check.expect(all_named, "every result has a stable name");
    check.expect(
        gdspatial::gaussian::gaussian_device_arena_result_name(
            GaussianDeviceArenaResult::arena_fragmented) ==
                "ARENA_FRAGMENTED" &&
            gdspatial::gaussian::gaussian_device_arena_result_name(
                GaussianDeviceArenaResult::budget_exceeded) ==
                "BUDGET_EXCEEDED" &&
            gdspatial::gaussian::gaussian_device_arena_result_name(
                GaussianDeviceArenaResult::quarantine_exceeded) ==
                "QUARANTINE_EXCEEDED",
        "contract result names are stable");
}

} // namespace

int main() {
    CheckContext check;
    test_creation(check);
    test_admission_validation(check);
    test_size_class_rounding(check);
    test_budget_boundaries(check);
    test_fragmentation(check);
    test_atomic_group_preflight(check);
    test_fragmentation_breach_edges(check);
    test_references_and_generation(check);
    test_retirement_and_quarantine(check);
    test_offset_reuse_rules(check);
    test_unsubmitted_discard(check);
    test_staging(check);
    test_result_names(check);
    return check.finish();
}
