#include <gdspatial/gaussian/gaussian_device_arena.h>
#include <gdspatial/gaussian/gaussian_readiness_tracker.h>
#include <gdspatial/gaussian/gaussian_upload_queue.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using gdspatial::gaussian::GaussianArenaPageDefinition;
using gdspatial::gaussian::GaussianArenaPageState;
using gdspatial::gaussian::GaussianDeviceArena;
using gdspatial::gaussian::GaussianDeviceArenaResult;
using gdspatial::gaussian::GaussianReadinessSubmission;
using gdspatial::gaussian::GaussianReadinessTracker;
using gdspatial::gaussian::GaussianRendererBudgetConfig;
using gdspatial::gaussian::GaussianUploadQueue;
using gdspatial::gaussian::GaussianUploadQueueResult;
using gdspatial::gaussian::GaussianUploadRequest;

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
            std::cerr << "[gdspatial-gaussian-quarantine] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-quarantine] PASS (" << checks_
            << " checks; unloaded offset locked for a three-frame delayed"
               " completion and reusable afterward)\n";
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

[[nodiscard]] GaussianRendererBudgetConfig frame_config() {
    GaussianRendererBudgetConfig config = small_config();
    config.upload_bytes_per_frame = 700;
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

[[nodiscard]] GaussianUploadRequest make_request(
    std::string_view upload_id,
    std::uint64_t unaligned_bytes) {
    GaussianUploadRequest request;
    request.upload_id = std::string(upload_id);
    request.page_identity.content_identity =
        "tile-" + std::string(upload_id);
    request.page_identity.content_hash = "hash-" + std::string(upload_id);
    request.page_identity.layout_version = 1;
    request.page_identity.shader_version = 1;
    request.owner_generation = 1;
    request.unaligned_bytes = unaligned_bytes;
    return request;
}

// Scenario: an unloaded page's offset stays quarantined while its GPU
// completion is delayed by three frames, and becomes reusable afterward.
void test_delayed_completion_offset_lock(CheckContext& check) {
    auto creation =
        gdspatial::gaussian::create_gaussian_device_arena(
            "rd0", small_config());
    check.expect(creation.accepted(), "quarantine arena created");
    GaussianDeviceArena& arena = *creation.arena;

    for (const auto& [identity, bytes] :
         {std::pair<std::string_view, std::uint64_t>{"a", 4096},
          {"b", 4096},
          {"c", 4096},
          {"d", 1500},
          {"e", 700}}) {
        check.expect(
            arena.admit_page(make_definition(identity, bytes)).accepted(),
            "fixture page admitted");
    }
    check.expect(
        arena.snapshot().total_free_bytes == 1024,
        "arena filled except one 1024 block");

    // b unloads; its last GPU read is submission 100, three frames away.
    const auto b_handle =
        arena.page_snapshot(make_definition("b", 1).identity).handle;
    check.expect(
        b_handle->byte_offset() == 4096 &&
            arena.retire_page(b_handle, 100) ==
                GaussianDeviceArenaResult::accepted,
        "page retired with a completion three frames out");

    // Frame 1 (watermark 97): a new page may only take the free block,
    // never the quarantined offset.
    [[maybe_unused]] const auto drain_97 =
        arena.complete_retirements_up_to(97);
    const auto n1 = arena.admit_page(make_definition("n1", 700));
    check.expect(
        n1.accepted() && n1.handle->byte_offset() == 15360,
        "frame 1: admission lands on the free block, not the quarantined one");

    // Frames 2 and 3 (watermarks 98, 99): the arena is full apart from the
    // quarantined block, which stays locked even under admission pressure.
    [[maybe_unused]] const auto drain_98 =
        arena.complete_retirements_up_to(98);
    check.expect(
        arena.admit_page(make_definition("n2", 700)).result ==
            GaussianDeviceArenaResult::budget_exceeded,
        "frame 2: quarantined offset is never reassigned before completion");
    [[maybe_unused]] const auto drain_99 =
        arena.complete_retirements_up_to(99);
    check.expect(
        arena.admit_page(make_definition("n2", 700)).result ==
            GaussianDeviceArenaResult::budget_exceeded &&
            arena.page_snapshot(make_definition("b", 1).identity).state ==
                GaussianArenaPageState::quarantined &&
            arena.page_snapshot(make_definition("b", 1).identity)
                    .handle->byte_offset() == 4096,
        "frame 3: offset still locked, page still quarantined");

    // Frame 4: the delayed completion arrives; the offset is freed.
    const auto drained = arena.complete_retirements_up_to(100);
    check.expect(
        drained.accepted() && drained.freed_pages == 1 &&
            arena.snapshot().quarantined_pages == 0,
        "frame 4: delayed completion frees the offset");

    // After completion the offset is reusable.
    const auto n2 = arena.admit_page(make_definition("n2", 700));
    check.expect(
        n2.accepted() && n2.handle->byte_offset() == 4096,
        "after completion the offset is reusable");
}

// Scenario: one GPU completion watermark drives arena retirement, upload
// staging release and readiness publication together.
void test_unified_completion_watermark(CheckContext& check) {
    auto arena_creation =
        gdspatial::gaussian::create_gaussian_device_arena(
            "rd0", small_config());
    auto queue_creation =
        gdspatial::gaussian::create_gaussian_upload_queue(
            frame_config(), *arena_creation.arena);
    check.expect(
        arena_creation.accepted() && queue_creation.accepted(),
        "arena and upload queue created");
    GaussianDeviceArena& arena = *arena_creation.arena;
    GaussianUploadQueue& queue = *queue_creation.queue;
    GaussianReadinessTracker tracker;

    const auto page = arena.admit_page(make_definition("p", 4096));
    check.expect(page.accepted(), "page admitted");
    for (const char* upload_id : {"u1", "u2", "u3", "u4"}) {
        [[maybe_unused]] const auto enqueued =
            queue.enqueue(make_request(upload_id, 700));
    }
    // The 700-byte frame cap submits one upload per frame, so u4 lands in
    // frame submission 4 — the delayed unit shared by all three subsystems.
    for (int frame_index = 0; frame_index < 3; ++frame_index) {
        [[maybe_unused]] const auto submitted = queue.begin_frame();
    }
    const auto frame4 = queue.begin_frame();
    check.expect(
        frame4.accepted() && frame4.frame_submission_id == 4 &&
            frame4.slices.size() == 1 && frame4.slices[0].upload_id == "u4",
        "delayed upload lands in frame submission 4");
    const std::uint64_t completion_id = frame4.frame_submission_id;
    [[maybe_unused]] const auto recorded =
        tracker.record_submission(
        GaussianReadinessSubmission{
            "owner-p",
            1,
            1,
            completion_id,
        });
    check.expect(
        arena.retire_page(page.handle, completion_id) ==
            GaussianDeviceArenaResult::accepted,
        "page retired with the upload submission id");

    // Three frames below the completion watermark: the delayed unit
    // completes nowhere.
    for (std::uint64_t watermark = 1;
         watermark < completion_id;
         ++watermark) {
        [[maybe_unused]] const auto arena_poll =
            arena.complete_retirements_up_to(watermark);
        [[maybe_unused]] const auto queue_poll =
            queue.complete_up_to(watermark);
        [[maybe_unused]] const auto tracker_poll =
            tracker.complete_up_to(watermark);
    }
    check.expect(
        arena.page_snapshot(make_definition("p", 1).identity).state ==
            GaussianArenaPageState::quarantined &&
            queue.snapshot().submitted_count == 1 &&
            queue.snapshot().completed_total_count == 3 &&
            tracker.snapshot().pending_submissions == 1,
        "three frames below the watermark complete the delayed unit nowhere");

    // The completion frame: all three subsystems advance together.
    const auto arena_drain =
        arena.complete_retirements_up_to(completion_id);
    const auto queue_result = queue.complete_up_to(completion_id);
    const auto poll = tracker.complete_up_to(completion_id);
    check.expect(
        arena_drain.freed_pages == 1 &&
            queue_result == GaussianUploadQueueResult::accepted &&
            queue.snapshot().completed_total_count == 4 &&
            poll.publications.size() == 1 &&
            poll.publications[0].owner_id == "owner-p" &&
            poll.publications[0].submission_id == completion_id,
        "one completion watermark retires, releases and publishes together");
}

} // namespace

int main() {
    CheckContext check;
    test_delayed_completion_offset_lock(check);
    test_unified_completion_watermark(check);
    return check.finish();
}
