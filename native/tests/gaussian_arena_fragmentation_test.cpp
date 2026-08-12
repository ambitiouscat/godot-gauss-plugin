#include <gdspatial/gaussian/gaussian_device_arena.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using gdspatial::gaussian::GaussianArenaPageDefinition;
using gdspatial::gaussian::GaussianDeviceArena;
using gdspatial::gaussian::GaussianDeviceArenaResult;
using gdspatial::gaussian::GaussianDeviceArenaSnapshot;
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
            std::cerr << "[gdspatial-gaussian-fragmentation] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-fragmentation] PASS (" << checks_
            << " checks; aggregate-sufficient class-short requests fail"
               " pre-allocation with zero relocation)\n";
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

struct ActivePageRecord final {
    std::string identity;
    std::uint64_t allocation_id = 0;
    std::uint64_t generation = 0;
    std::uint64_t byte_offset = 0;
    std::uint64_t class_bytes = 0;
};

// The active page set is exactly what a view would submit as the prior
// complete selected/ancestor set; capture it in deterministic order.
[[nodiscard]] std::vector<ActivePageRecord> capture_active_set(
    const GaussianDeviceArena& arena,
    const std::vector<std::string>& identities) {
    std::vector<ActivePageRecord> records;
    for (const auto& identity : identities) {
        const auto snapshot =
            arena.page_snapshot(make_definition(identity, 1).identity);
        if (!snapshot.found) {
            continue;
        }
        ActivePageRecord record;
        record.identity = identity;
        record.allocation_id = snapshot.handle->allocation_id();
        record.generation = snapshot.handle->generation();
        record.byte_offset = snapshot.handle->byte_offset();
        record.class_bytes = snapshot.handle->class_bytes();
        records.push_back(record);
    }
    return records;
}

[[nodiscard]] bool same_active_set(
    const std::vector<ActivePageRecord>& before,
    const std::vector<ActivePageRecord>& after) {
    if (before.size() != after.size()) {
        return false;
    }
    for (std::size_t index = 0; index < before.size(); ++index) {
        if (before[index].allocation_id != after[index].allocation_id ||
            before[index].generation != after[index].generation ||
            before[index].byte_offset != after[index].byte_offset ||
            before[index].class_bytes != after[index].class_bytes) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool same_topology(
    const GaussianDeviceArenaSnapshot& before,
    const GaussianDeviceArenaSnapshot& after) {
    return before.active_pages == after.active_pages &&
        before.quarantined_pages == after.quarantined_pages &&
        before.active_bytes == after.active_bytes &&
        before.quarantined_bytes == after.quarantined_bytes &&
        before.total_free_bytes == after.total_free_bytes &&
        before.largest_free_block_bytes == after.largest_free_block_bytes &&
        before.free_block_count == after.free_block_count &&
        before.external_fragmentation_ratio_scaled ==
            after.external_fragmentation_ratio_scaled &&
        before.allocation_count == after.allocation_count &&
        before.upload_count == after.upload_count &&
        before.upload_bytes == after.upload_bytes &&
        before.retired_page_count == after.retired_page_count;
}

void admit_or_fail(
    GaussianDeviceArena& arena,
    CheckContext& check,
    std::string_view identity,
    std::uint64_t unaligned_bytes) {
    check.expect(
        arena.admit_page(make_definition(identity, unaligned_bytes))
            .accepted(),
        "fixture page admitted");
}

} // namespace

int main() {
    using namespace gdspatial::gaussian;
    CheckContext check;

    // Scenario A: aggregate free bytes exceed the request while every
    // compatible block is too small. Keepers sit between every freed page
    // so no two free blocks can coalesce.
    auto creation = create_gaussian_device_arena("rd0", small_config());
    check.expect(creation.accepted(), "fragmentation arena created");
    GaussianDeviceArena& arena = *creation.arena;

    admit_or_fail(arena, check, "a1", 4096);
    admit_or_fail(arena, check, "k1", 700);
    admit_or_fail(arena, check, "a2", 4096);
    admit_or_fail(arena, check, "k2", 700);
    admit_or_fail(arena, check, "a3", 700);
    admit_or_fail(arena, check, "k3", 700);
    admit_or_fail(arena, check, "a4", 1500);
    admit_or_fail(arena, check, "k4", 700);
    // Quarantine is capped at two 4096-class pages here, so each retirement
    // is drained before the next, matching per-frame completion.
    const char* freed_identities[] = {"a1", "a2", "a3", "a4"};
    for (int index = 0; index < 4; ++index) {
        const auto handle =
            arena.page_snapshot(
                     make_definition(freed_identities[index], 1).identity)
                .handle;
        [[maybe_unused]] const auto retired =
            arena.retire_page(handle, static_cast<std::uint64_t>(index + 1));
        const auto drained =
            arena.complete_retirements_up_to(
                static_cast<std::uint64_t>(index + 1));
        check.expect(
            retired == GaussianDeviceArenaResult::accepted &&
                drained.freed_pages == 1,
            "alternating retirements drained");
    }

    auto topology = arena.snapshot();
    check.expect(
        topology.total_free_bytes == 12288 &&
            topology.largest_free_block_bytes == 4096 &&
            topology.free_block_count == 5,
        "forced fragmentation: aggregate 12288 in five blocks of at most 4096");

    const std::vector<std::string> survivors = {"k1", "k2", "k3", "k4"};
    const auto prior_set = capture_active_set(arena, survivors);
    check.expect(prior_set.size() == 4, "prior complete set captured");

    const auto rejected =
        arena.admit_page(make_definition("candidate", 5000));
    check.expect(
        rejected.result == GaussianDeviceArenaResult::arena_fragmented,
        "aggregate-sufficient class-short request fails as ARENA_FRAGMENTED");
    check.expect(
        arena.snapshot().fragmented_rejection_count == 1,
        "fragmentation rejection counted");
    check.expect(
        same_topology(topology, arena.snapshot()),
        "rejection is pre-allocation: topology byte-identical");
    check.expect(
        same_active_set(prior_set, capture_active_set(arena, survivors)),
        "prior complete selected/ancestor submission unchanged");

    for (int iteration = 0; iteration < 100; ++iteration) {
        [[maybe_unused]] const auto spam =
            arena.admit_page(
                make_definition("spam" + std::to_string(iteration), 5000));
    }
    check.expect(
        arena.snapshot().fragmented_rejection_count == 101,
        "repeated rejections stay atomic");
    check.expect(
        same_topology(topology, arena.snapshot()) &&
            same_active_set(prior_set, capture_active_set(arena, survivors)),
        "100 rejections cause zero relocation and zero compaction");

    // A compatible request still admits into the surviving 4096 block.
    const auto fitting = arena.admit_page(make_definition("fitting", 3000));
    check.expect(
        fitting.accepted() && fitting.handle->byte_offset() == 0 &&
            fitting.handle->class_bytes() == 4096,
        "class-compatible request admits without moving any page");
    check.expect(
        arena.page_snapshot(make_definition("k1", 1).identity)
                    .handle->byte_offset() == 4096 &&
            arena.page_snapshot(make_definition("k2", 1).identity)
                    .handle->byte_offset() == 9216 &&
            arena.page_snapshot(make_definition("k3", 1).identity)
                    .handle->byte_offset() == 11264,
        "existing page offsets unchanged after compatible admission");

    // Scenario B: two blocks summing to the request are each too small for
    // the rounded page class.
    auto second = create_gaussian_device_arena("rd1", small_config());
    GaussianDeviceArena& arena_b = *second.arena;
    admit_or_fail(arena_b, check, "x1", 4096);
    admit_or_fail(arena_b, check, "x2", 4096);
    admit_or_fail(arena_b, check, "x3", 4096);
    admit_or_fail(arena_b, check, "x4", 700);
    admit_or_fail(arena_b, check, "x5", 700);
    admit_or_fail(arena_b, check, "x6", 700);
    admit_or_fail(arena_b, check, "x7", 700);
    const auto x4_handle =
        arena_b.page_snapshot(make_definition("x4", 1).identity).handle;
    const auto x6_handle =
        arena_b.page_snapshot(make_definition("x6", 1).identity).handle;
    [[maybe_unused]] const auto retire_x4 = arena_b.retire_page(x4_handle, 1);
    [[maybe_unused]] const auto retire_x6 = arena_b.retire_page(x6_handle, 2);
    [[maybe_unused]] const auto drain_x = arena_b.complete_retirements_up_to(2);
    check.expect(
        arena_b.snapshot().total_free_bytes == 2048 &&
            arena_b.snapshot().largest_free_block_bytes == 1024,
        "two 1024 blocks sum to the 2048-class request");
    const auto class_rejected =
        arena_b.admit_page(make_definition("classy", 1025));
    check.expect(
        class_rejected.result == GaussianDeviceArenaResult::arena_fragmented,
        "class-rounded request rejects despite equal aggregate free bytes");
    check.expect(
        arena_b.snapshot().active_pages == 5,
        "scenario B rejection leaves the active set intact");

    // Scenario C: recovery after coalescing — rejection is not sticky.
    const char* keeper_identities[] = {"k1", "k2", "k3", "k4", "fitting"};
    for (int index = 0; index < 5; ++index) {
        const auto handle =
            arena.page_snapshot(
                     make_definition(keeper_identities[index], 1).identity)
                .handle;
        [[maybe_unused]] const auto retired =
            arena.retire_page(handle, static_cast<std::uint64_t>(index + 5));
        [[maybe_unused]] const auto drained =
            arena.complete_retirements_up_to(
                static_cast<std::uint64_t>(index + 5));
    }
    check.expect(
        arena.snapshot().total_free_bytes ==
                arena.snapshot().resident_capacity_bytes &&
            arena.snapshot().largest_free_block_bytes ==
                arena.snapshot().resident_capacity_bytes &&
            arena.empty(),
        "all pages drained and coalesced");
    const auto large = arena.admit_page(make_definition("large", 5000));
    check.expect(
        large.accepted() && large.handle->byte_offset() == 0 &&
            large.handle->class_bytes() == 8192,
        "coalesced arena admits the previously rejected class");

    return check.finish();
}
