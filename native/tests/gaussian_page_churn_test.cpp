#include <gdspatial/gaussian/gaussian_device_arena.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using gdspatial::gaussian::GaussianArenaOwnerKind;
using gdspatial::gaussian::GaussianArenaPageDefinition;
using gdspatial::gaussian::GaussianArenaPageHandle;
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
            std::cerr << "[gdspatial-gaussian-churn] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-churn] PASS (" << checks_
            << " checks; unaffected pages upload zero attribute bytes and"
               " keep identity and offset)\n";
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

struct PageState final {
    bool found = false;
    std::uint64_t allocation_id = 0;
    std::uint64_t generation = 0;
    std::uint64_t byte_offset = 0;
    std::uint64_t upload_count = 0;
    std::uint64_t upload_bytes = 0;
};

[[nodiscard]] PageState capture(
    const GaussianDeviceArena& arena,
    std::string_view identity) {
    PageState state;
    const auto snapshot =
        arena.page_snapshot(make_definition(identity, 1).identity);
    if (!snapshot.found) {
        return state;
    }
    state.found = true;
    state.allocation_id = snapshot.handle->allocation_id();
    state.generation = snapshot.handle->generation();
    state.byte_offset = snapshot.handle->byte_offset();
    state.upload_count = snapshot.upload_count;
    state.upload_bytes = snapshot.upload_bytes;
    return state;
}

[[nodiscard]] bool unchanged(const PageState& before, const PageState& after) {
    return before.found && after.found &&
        before.allocation_id == after.allocation_id &&
        before.generation == after.generation &&
        before.byte_offset == after.byte_offset &&
        before.upload_count == after.upload_count &&
        before.upload_bytes == after.upload_bytes;
}

} // namespace

int main() {
    using namespace gdspatial::gaussian;
    CheckContext check;

    auto creation = create_gaussian_device_arena("rd0", small_config());
    check.expect(creation.accepted(), "churn arena created");
    GaussianDeviceArena& arena = *creation.arena;

    // Four resident pages with distinct identities.
    for (const char* identity : {"a", "b", "c", "d"}) {
        const auto admitted = arena.admit_page(make_definition(identity, 700));
        check.expect(admitted.accepted(), "resident page admitted");
    }
    check.expect(
        arena.snapshot().upload_count == 4 &&
            arena.snapshot().upload_bytes == 2800,
        "four resident pages upload exactly their own attribute bytes");
    check.expect(
        capture(arena, "a").byte_offset == 0 &&
            capture(arena, "b").byte_offset == 1024 &&
            capture(arena, "c").byte_offset == 2048 &&
            capture(arena, "d").byte_offset == 3072,
        "resident pages hold deterministic offsets");

    check.expect(
        arena.add_reference(
            GaussianArenaOwnerKind::world, "w1",
            arena.page_snapshot(make_definition("a", 1).identity).handle) ==
                GaussianDeviceArenaResult::accepted &&
            arena.add_reference(
                GaussianArenaOwnerKind::world, "w1",
                arena.page_snapshot(make_definition("c", 1).identity).handle) ==
                GaussianDeviceArenaResult::accepted,
        "world references attached to two resident pages");
    check.expect(
        arena.snapshot().upload_count == 4 &&
            arena.snapshot().upload_bytes == 2800,
        "reference changes upload zero attribute bytes");

    const PageState a_before = capture(arena, "a");
    const PageState b_before = capture(arena, "b");
    const PageState c_before = capture(arena, "c");
    const PageState d_before = capture(arena, "d");

    // Add a fifth page: the four residents must not re-upload.
    const auto e = arena.admit_page(make_definition("e", 700));
    check.expect(
        e.accepted() && e.handle->byte_offset() == 4096,
        "fifth page admitted");
    check.expect(
        arena.snapshot().upload_count == 5 &&
            arena.snapshot().upload_bytes == 3500,
        "device upload grows only by the new page's bytes");
    check.expect(
        unchanged(a_before, capture(arena, "a")) &&
            unchanged(b_before, capture(arena, "b")) &&
            unchanged(c_before, capture(arena, "c")) &&
            unchanged(d_before, capture(arena, "d")),
        "adding a page uploads zero attribute bytes for each unaffected page");
    check.expect(
        unchanged(a_before, capture(arena, "a")) &&
            unchanged(b_before, capture(arena, "b")) &&
            unchanged(c_before, capture(arena, "c")) &&
            unchanged(d_before, capture(arena, "d")),
        "unaffected pages preserve identity and offset on add");

    // Remove one of the residents (b): retire and drain its completion.
    const auto b_handle =
        arena.page_snapshot(make_definition("b", 1).identity).handle;
    check.expect(
        arena.retire_page(b_handle, 1) ==
            GaussianDeviceArenaResult::accepted,
        "resident page retired");
    check.expect(
        arena.snapshot().upload_count == 5 &&
            arena.snapshot().upload_bytes == 3500,
        "retirement uploads zero attribute bytes");
    const auto drained = arena.complete_retirements_up_to(1);
    check.expect(
        drained.accepted() && drained.freed_pages == 1 &&
            arena.snapshot().upload_count == 5 &&
            arena.snapshot().upload_bytes == 3500,
        "physical retirement uploads zero attribute bytes");
    check.expect(
        unchanged(a_before, capture(arena, "a")) &&
            unchanged(c_before, capture(arena, "c")) &&
            unchanged(d_before, capture(arena, "d")),
        "removing a page uploads zero attribute bytes for each unaffected page");
    check.expect(
        unchanged(a_before, capture(arena, "a")) &&
            unchanged(c_before, capture(arena, "c")) &&
            unchanged(d_before, capture(arena, "d")) &&
            capture(arena, "e").byte_offset == 4096,
        "unaffected pages preserve identity and offset on remove");

    // Re-admit the removed identity: it becomes a fresh generation while the
    // remaining residents stay untouched.
    const auto b_again = arena.admit_page(make_definition("b", 700));
    check.expect(
        b_again.accepted() && b_again.handle->byte_offset() == 1024 &&
            b_again.handle->generation() != b_before.generation,
        "re-admitted page takes the freed offset with a new generation");
    check.expect(
        arena.snapshot().upload_count == 6 &&
            arena.snapshot().upload_bytes == 4200,
        "re-admission uploads only its own attribute bytes");
    check.expect(
        unchanged(a_before, capture(arena, "a")) &&
            unchanged(c_before, capture(arena, "c")) &&
            unchanged(d_before, capture(arena, "d")) &&
            capture(arena, "e").upload_count == 1,
        "re-admission uploads zero attribute bytes for each unaffected page");

    // Remove one of the original four again: still no side effects.
    const auto d_handle =
        arena.page_snapshot(make_definition("d", 1).identity).handle;
    check.expect(
        arena.remove_reference(
            GaussianArenaOwnerKind::world, "w1",
            arena.page_snapshot(make_definition("a", 1).identity).handle) ==
            GaussianDeviceArenaResult::accepted,
        "reference removal before retirement");
    [[maybe_unused]] const auto retire_d = arena.retire_page(d_handle, 2);
    const auto second_drain = arena.complete_retirements_up_to(2);
    check.expect(
        second_drain.accepted() && second_drain.freed_pages == 1 &&
            arena.snapshot().upload_count == 6 &&
            arena.snapshot().upload_bytes == 4200,
        "second removal still uploads zero attribute bytes");
    check.expect(
        unchanged(a_before, capture(arena, "a")) &&
            unchanged(c_before, capture(arena, "c")) &&
            capture(arena, "b").byte_offset == 1024 &&
            capture(arena, "e").byte_offset == 4096,
        "remaining pages preserve identity and offset after churn");
    check.expect(
        arena.snapshot().active_pages == 4 &&
            arena.snapshot().quarantined_pages == 0,
        "churn leaves exactly the expected resident set");

    return check.finish();
}
