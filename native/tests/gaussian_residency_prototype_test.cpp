#include <gdspatial/experimental/gaussian_residency_prototype.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace gdspatial::experimental;

class CheckContext final {
public:
    void expect(bool condition, std::string label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] std::uint64_t checks() const noexcept {
        return checks_;
    }

    [[nodiscard]] std::uint64_t passed() const noexcept {
        return checks_ - failures_;
    }

    [[nodiscard]] bool ok() const noexcept {
        return failures_ == 0;
    }

private:
    std::uint64_t checks_ = 0;
    std::uint64_t failures_ = 0;
};

struct ExpectedStage final {
    std::uint64_t device_domains;
    std::uint64_t worlds;
    std::uint64_t views;
    std::uint64_t active_pages;
    std::uint64_t pending_pages;
    std::uint64_t active_bytes;
    std::uint64_t pending_bytes;
    std::uint64_t committed_bytes;
    std::uint64_t world_a_references;
    std::uint64_t world_a_bytes;
    std::uint64_t world_b_references;
    std::uint64_t world_b_bytes;
    std::uint64_t view_a_references;
    std::uint64_t view_a_workspace;
    std::uint64_t view_b_references;
    std::uint64_t view_b_workspace;
    std::uint64_t total_workspace;
};

void expect_stage(
    CheckContext& check,
    std::string_view stage,
    const GaussianResidencyPrototypeRegistry& registry,
    const std::shared_ptr<GaussianDeviceResidencyPrototype>& arena,
    const ExpectedStage& expected) {
    const GaussianPrototypeRegistrySnapshot registry_snapshot =
        registry.snapshot();
    const GaussianPrototypeDeviceSnapshot device =
        arena ? arena->snapshot() : GaussianPrototypeDeviceSnapshot{};
    const GaussianPrototypeWorldSnapshot world_a =
        arena ? arena->world_snapshot("world-a")
              : GaussianPrototypeWorldSnapshot{};
    const GaussianPrototypeWorldSnapshot world_b =
        arena ? arena->world_snapshot("world-b")
              : GaussianPrototypeWorldSnapshot{};
    const GaussianPrototypeViewSnapshot view_a =
        arena ? arena->view_snapshot("view-a-orthographic")
              : GaussianPrototypeViewSnapshot{};
    const GaussianPrototypeViewSnapshot view_b =
        arena ? arena->view_snapshot("view-b-perspective")
              : GaussianPrototypeViewSnapshot{};
    const bool matches =
        registry_snapshot.device_domains == expected.device_domains &&
        device.worlds == expected.worlds &&
        device.views == expected.views &&
        device.active_pages == expected.active_pages &&
        device.pending_retirement_pages == expected.pending_pages &&
        device.active_physical_bytes == expected.active_bytes &&
        device.pending_retirement_bytes == expected.pending_bytes &&
        device.committed_device_bytes == expected.committed_bytes &&
        world_a.page_references == expected.world_a_references &&
        world_a.referenced_bytes == expected.world_a_bytes &&
        world_b.page_references == expected.world_b_references &&
        world_b.referenced_bytes == expected.world_b_bytes &&
        view_a.page_references == expected.view_a_references &&
        (view_a.found ? view_a.workspace_bytes : 0) ==
            expected.view_a_workspace &&
        view_b.page_references == expected.view_b_references &&
        (view_b.found ? view_b.workspace_bytes : 0) ==
            expected.view_b_workspace &&
        device.total_view_workspace_bytes == expected.total_workspace;
    check.expect(matches, "topology stage " + std::string(stage));
}

[[nodiscard]] bool accepted(GaussianResidencyPrototypeError error) {
    return error == GaussianResidencyPrototypeError::accepted;
}

} // namespace

int main() {
    constexpr std::uint64_t page_a_unaligned = 12'228'480;
    constexpr std::uint64_t page_a_aligned = 12'228'608;
    constexpr std::uint64_t page_b_bytes = 3'840;
    constexpr std::uint64_t world_quota = 20'000'000;

    CheckContext check;
    GaussianResidencyPrototypeRegistry registry;
    std::shared_ptr<GaussianDeviceResidencyPrototype> arena;
    expect_stage(
        check,
        "empty",
        registry,
        arena,
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});

    arena = registry.acquire_device("rd-fixture-1");
    const auto same_arena =
        registry.acquire_device("rd-fixture-1");
    check.expect(
        arena && same_arena == arena &&
            arena->device_identity() == "rd-fixture-1",
        "one arena is returned per RenderingDevice identity");
    check.expect(
        accepted(arena->register_world("world-a", world_quota)) &&
            accepted(arena->register_world("world-b", world_quota)) &&
            accepted(arena->register_view(
                "view-a-orthographic", "world-a", 409'600)) &&
            accepted(arena->register_view(
                "view-b-perspective", "world-a", 921'600)),
        "two worlds and two independent views register");
    check.expect(
        arena->view_snapshot("view-a-orthographic").world_identity ==
                "world-a" &&
            arena->view_snapshot("view-b-perspective").world_identity ==
                "world-a" &&
            arena->view_snapshot("view-a-orthographic").workspace_bytes !=
                arena->view_snapshot("view-b-perspective").workspace_bytes,
        "view workspace ownership remains distinct");
    expect_stage(
        check,
        "register_topology",
        registry,
        arena,
        {1,
         2,
         2,
         0,
         0,
         0,
         0,
         0,
         0,
         0,
         0,
         0,
         0,
         409'600,
         0,
         921'600,
         1'331'200});

    const GaussianPrototypePageDefinition page_a{
        "page-a",
        "150f080698b476d2ad54433f722d66258f25a7d73d6a87d48ef2f2c43f50d3a4",
        page_a_unaligned,
        page_a_aligned};
    const GaussianPrototypePageDefinition page_b{
        "page-b",
        "17d79312d4a7a3cea8fc2168d35939e8350ad7bc39e3dcfefe58089571be3898",
        page_b_bytes,
        page_b_bytes};

    GaussianPrototypePageDefinition invalid_alignment = page_b;
    invalid_alignment.aligned_bytes += 1;
    check.expect(
        arena->admit_page(invalid_alignment).error ==
            GaussianResidencyPrototypeError::invalid_page_definition,
        "misaligned page definition fails before allocation");

    const GaussianPrototypeAdmissionResult page_a_admission =
        arena->admit_page(page_a);
    const GaussianPrototypeAdmissionResult page_a_duplicate =
        arena->admit_page(page_a);
    check.expect(
        page_a_admission.accepted() && page_a_admission.uploaded &&
            page_a_admission.upload_bytes == page_a_unaligned &&
            page_a_duplicate.accepted() &&
            !page_a_duplicate.uploaded &&
            page_a_duplicate.handle == page_a_admission.handle,
        "Page A allocates and uploads exactly once");
    const auto page_a_handle = page_a_admission.handle;
    check.expect(
        page_a_handle->allocation_id() == 1 &&
            page_a_handle->generation() == 1 &&
            page_a_handle->byte_offset() == 0 &&
            page_a_handle->byte_length() == page_a_aligned,
        "Page A handle is generation-tagged and aligned");

    auto forged_page_a =
        std::make_shared<const GaussianPrototypePageHandle>(
            page_a_handle->allocation_id(),
            page_a_handle->generation() + 1,
            page_a_handle->byte_offset(),
            page_a_handle->byte_length(),
            std::string(page_a_handle->identity()),
            std::string(page_a_handle->content_hash()));
    check.expect(
        arena->add_world_reference("world-a", forged_page_a) ==
            GaussianResidencyPrototypeError::generation_mismatch,
        "forged generation cannot acquire a world reference");
    check.expect(
        arena->add_view_reference(
            "view-a-orthographic", page_a_handle) ==
            GaussianResidencyPrototypeError::
                view_world_reference_missing,
        "view cannot bypass its world registry");

    check.expect(
        accepted(arena->add_world_reference("world-a", page_a_handle)) &&
            accepted(arena->add_world_reference("world-b", page_a_handle)) &&
            accepted(arena->add_view_reference(
                "view-a-orthographic", page_a_handle)) &&
            accepted(arena->add_view_reference(
                "view-b-perspective", page_a_handle)),
        "Page A is shared by two worlds and two views");
    expect_stage(
        check,
        "share_page_a",
        registry,
        arena,
        {1,
         2,
         2,
         1,
         0,
         page_a_aligned,
         0,
         page_a_aligned,
         1,
         page_a_aligned,
         1,
         page_a_aligned,
         1,
         409'600,
         1,
         921'600,
         1'331'200});
    check.expect(
        arena->snapshot().active_physical_bytes == page_a_aligned &&
            arena->world_snapshot("world-a").referenced_bytes +
                    arena->world_snapshot("world-b").referenced_bytes ==
                page_a_aligned * 2,
        "world quota observations do not duplicate device bytes");

    const std::uint64_t page_a_allocation =
        page_a_handle->allocation_id();
    const std::uint64_t page_a_generation =
        page_a_handle->generation();
    const std::uint64_t page_a_offset =
        page_a_handle->byte_offset();
    const std::string page_a_hash(page_a_handle->content_hash());
    const GaussianPrototypeAdmissionResult page_b_admission =
        arena->admit_page(page_b);
    const auto page_b_handle = page_b_admission.handle;
    check.expect(
        page_b_admission.accepted() && page_b_admission.uploaded &&
            page_b_admission.upload_bytes == page_b_bytes &&
            page_b_handle->allocation_id() == 2 &&
            page_b_handle->generation() == 2 &&
            page_b_handle->byte_offset() == page_a_aligned,
        "Page B uses only its own allocation and upload");
    check.expect(
        accepted(arena->add_world_reference("world-a", page_b_handle)) &&
            accepted(arena->add_view_reference(
                "view-a-orthographic", page_b_handle)) &&
            accepted(arena->add_view_reference(
                "view-b-perspective", page_b_handle)),
        "Page B joins World A views");
    expect_stage(
        check,
        "add_page_b_to_world_a_views",
        registry,
        arena,
        {1,
         2,
         2,
         2,
         0,
         page_a_aligned + page_b_bytes,
         0,
         page_a_aligned + page_b_bytes,
         2,
         page_a_aligned + page_b_bytes,
         1,
         page_a_aligned,
         2,
         409'600,
         2,
         921'600,
         1'331'200});
    const GaussianPrototypePageSnapshot page_a_after_b =
        arena->page_snapshot("page-a");
    check.expect(
        page_a_after_b.handle == page_a_handle &&
            page_a_after_b.handle->allocation_id() ==
                page_a_allocation &&
            page_a_after_b.handle->generation() ==
                page_a_generation &&
            page_a_after_b.handle->byte_offset() == page_a_offset &&
            page_a_after_b.handle->content_hash() == page_a_hash &&
            page_a_after_b.upload_count == 1 &&
            arena->snapshot().upload_count == 2 &&
            arena->snapshot().upload_bytes ==
                page_a_unaligned + page_b_bytes,
        "adding Page B leaves Page A identity and upload unchanged");

    check.expect(
        accepted(arena->remove_view_reference(
            "view-a-orthographic", page_b_handle)),
        "Page B leaves only View A");
    expect_stage(
        check,
        "remove_page_b_from_view_a",
        registry,
        arena,
        {1,
         2,
         2,
         2,
         0,
         page_a_aligned + page_b_bytes,
         0,
         page_a_aligned + page_b_bytes,
         2,
         page_a_aligned + page_b_bytes,
         1,
         page_a_aligned,
         1,
         409'600,
         2,
         921'600,
         1'331'200});

    check.expect(
        accepted(arena->remove_view_reference(
            "view-b-perspective", page_b_handle)) &&
            accepted(arena->remove_world_reference(
                "world-a", page_b_handle)),
        "Page B final owner moves it to pending retirement");
    expect_stage(
        check,
        "retire_page_b_after_final_owner",
        registry,
        arena,
        {1,
         2,
         2,
         1,
         1,
         page_a_aligned,
         page_b_bytes,
         page_a_aligned + page_b_bytes,
         1,
         page_a_aligned,
         1,
         page_a_aligned,
         1,
         409'600,
         1,
         921'600,
         1'331'200});
    check.expect(
        arena->acknowledge_prototype_retirement(page_a_handle) ==
            GaussianResidencyPrototypeError::
                page_not_pending_retirement,
        "active Page A cannot be acknowledged as retired");

    const GaussianPrototypeDeviceSnapshot before_metadata =
        arena->snapshot();
    check.expect(
        accepted(arena->publish_active_page_metadata({page_a_handle})),
        "active metadata updates without a merged payload");
    const GaussianPrototypeDeviceSnapshot after_metadata =
        arena->snapshot();
    check.expect(
        after_metadata.metadata_update_count ==
                before_metadata.metadata_update_count + 1 &&
            after_metadata.metadata_update_bytes ==
                before_metadata.metadata_update_bytes +
                    kGaussianPrototypeMetadataRecordBytes &&
            after_metadata.last_metadata_payload_bytes == 0 &&
            after_metadata.upload_count == before_metadata.upload_count &&
            after_metadata.upload_bytes == before_metadata.upload_bytes &&
            arena->page_snapshot("page-a").handle == page_a_handle,
        "metadata mutation is bounded and leaves Page A payload untouched");

    check.expect(
        accepted(arena->remove_view_reference(
            "view-a-orthographic", page_a_handle)) &&
            accepted(arena->remove_view_reference(
                "view-b-perspective", page_a_handle)) &&
            accepted(arena->remove_view("view-a-orthographic")) &&
            accepted(arena->remove_view("view-b-perspective")) &&
            accepted(arena->remove_world_reference(
                "world-a", page_a_handle)),
        "World A views and Page A reference release");
    expect_stage(
        check,
        "release_world_a_views_and_references",
        registry,
        arena,
        {1,
         2,
         0,
         1,
         1,
         page_a_aligned,
         page_b_bytes,
         page_a_aligned + page_b_bytes,
         0,
         0,
         1,
         page_a_aligned,
         0,
         0,
         0,
         0,
         0});
    check.expect(
        arena->page_snapshot("page-a").handle == page_a_handle &&
            arena->page_snapshot("page-a").world_reference_count == 1,
        "World B alone keeps the same physical Page A alive");

    check.expect(
        accepted(arena->acknowledge_prototype_retirement(
            page_b_handle)),
        "CPU oracle acknowledges Page B retirement");
    expect_stage(
        check,
        "complete_page_b_retirement",
        registry,
        arena,
        {1,
         2,
         0,
         1,
         0,
         page_a_aligned,
         0,
         page_a_aligned,
         0,
         0,
         1,
         page_a_aligned,
         0,
         0,
         0,
         0,
         0});

    check.expect(
        accepted(arena->remove_world_reference(
            "world-b", page_a_handle)) &&
            accepted(arena->remove_world("world-b")) &&
            accepted(arena->remove_world("world-a")),
        "final World B release retires Page A and removes worlds");
    expect_stage(
        check,
        "release_world_b_and_retire_page_a",
        registry,
        arena,
        {1,
         0,
         0,
         0,
         1,
         0,
         page_a_aligned,
         page_a_aligned,
         0,
         0,
         0,
         0,
         0,
         0,
         0,
         0,
         0});

    check.expect(
        accepted(arena->acknowledge_prototype_retirement(
            page_a_handle)) &&
            arena->empty() &&
            accepted(registry.release_empty_device("rd-fixture-1")),
        "prototype teardown releases Page A and the device domain");
    expect_stage(
        check,
        "complete_device_teardown",
        registry,
        arena,
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});

    const bool released_arena_rejects_mutation =
        arena->register_world("orphan-world", world_quota) ==
        GaussianResidencyPrototypeError::unknown_device;
    const auto reacquired_arena =
        registry.acquire_device("rd-fixture-1");
    check.expect(
        released_arena_rejects_mutation &&
            reacquired_arena == arena && reacquired_arena->empty() &&
            registry.snapshot().device_domains == 1 &&
            accepted(registry.release_empty_device("rd-fixture-1")) &&
            registry.snapshot().device_domains == 0,
        "released device cannot form an orphan or duplicate live arena");

    const GaussianPrototypeDeviceSnapshot final_snapshot =
        arena->snapshot();
    check.expect(
        final_snapshot.allocation_count == 2 &&
            final_snapshot.upload_count == 2 &&
            final_snapshot.upload_bytes ==
                page_a_unaligned + page_b_bytes &&
            final_snapshot.metadata_update_count == 1 &&
            final_snapshot.metadata_update_bytes ==
                kGaussianPrototypeMetadataRecordBytes,
        "historical mutation counters prove independent Page A/B work");

    const bool ok = check.ok();
    std::cout
        << std::boolalpha
        << "{\"schema\":\"gdspatial-gaussian-residency-prototype-result-v1\","
        << "\"ok\":" << ok << ','
        << "\"checks\":" << check.checks() << ','
        << "\"checks_passed\":" << check.passed() << ','
        << "\"topology_stages\":10,"
        << "\"allocations\":"
        << final_snapshot.allocation_count << ','
        << "\"uploads\":" << final_snapshot.upload_count << ','
        << "\"upload_bytes\":" << final_snapshot.upload_bytes << ','
        << "\"metadata_updates\":"
        << final_snapshot.metadata_update_count << ','
        << "\"metadata_bytes\":"
        << final_snapshot.metadata_update_bytes << ','
        << "\"metadata_payload_bytes\":"
        << final_snapshot.last_metadata_payload_bytes << ','
        << "\"final_device_domains\":"
        << registry.snapshot().device_domains
        << "}\n";
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
