#include <gdspatial/gaussian/gaussian_upload_queue.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using gdspatial::gaussian::GaussianRendererBudgetConfig;
using gdspatial::gaussian::GaussianUploadQueue;
using gdspatial::gaussian::GaussianUploadQueueCreation;
using gdspatial::gaussian::GaussianUploadQueueResult;
using gdspatial::gaussian::GaussianUploadPriorityTier;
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
            std::cerr << "[gdspatial-gaussian-upload] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-upload] PASS (" << checks_
            << " checks; bounded FIFO upload queue; per-frame cap holds"
               " exactly; separate staging/queued/submitted/completed"
               " counters)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] GaussianRendererBudgetConfig queue_config() {
    GaussianRendererBudgetConfig config;
    config.total_device_budget_bytes = 33792;
    config.resident_bytes = 16384;
    config.staging_bytes = 8192;
    config.upload_bytes_per_frame = 1024;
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

[[nodiscard]] GaussianRendererBudgetConfig fair_queue_config() {
    constexpr std::uint64_t mebibyte = 1024ULL * 1024ULL;
    auto config = queue_config();
    // Fair scheduling tests use a 16 MiB aggregate frame budget and keep
    // enough staging for one 32 MiB page plus four 8 MiB pages.
    config.total_device_budget_bytes = 130ULL * mebibyte;
    config.resident_bytes = 64ULL * mebibyte;
    config.staging_bytes = 64ULL * mebibyte;
    config.upload_bytes_per_frame = 16ULL * mebibyte;
    config.maximum_pending_uploads = 8;
    return config;
}

[[nodiscard]] GaussianUploadRequest make_request(
    std::string_view upload_id,
    std::uint64_t unaligned_bytes) {
    GaussianUploadRequest request;
    request.upload_id = std::string(upload_id);
    request.page_identity.content_identity = "tile-" + std::string(upload_id);
    request.page_identity.content_hash = "hash-" + std::string(upload_id);
    request.page_identity.layout_version = 1;
    request.page_identity.shader_version = 1;
    request.owner_generation = 1;
    request.unaligned_bytes = unaligned_bytes;
    return request;
}

[[nodiscard]] GaussianUploadRequest make_priority_request(
    std::string_view upload_id,
    std::uint64_t unaligned_bytes,
    GaussianUploadPriorityTier priority,
    std::uint64_t priority_generation) {
    GaussianUploadRequest request = make_request(upload_id, unaligned_bytes);
    request.priority = priority;
    request.priority_generation = priority_generation;
    return request;
}

class QueueHarness final {
public:
    explicit QueueHarness(
        const GaussianRendererBudgetConfig& config = queue_config())
        : arena_(gdspatial::gaussian::create_gaussian_device_arena(
              "rd0", queue_config())),
          queue_(gdspatial::gaussian::create_gaussian_upload_queue(
              config, *arena_.arena)) {}

    [[nodiscard]] GaussianUploadQueueCreation& creation() noexcept {
        return queue_;
    }

    [[nodiscard]] gdspatial::gaussian::GaussianDeviceArena&
    arena() noexcept {
        return *arena_.arena;
    }

private:
    gdspatial::gaussian::GaussianDeviceArenaCreation arena_;
    GaussianUploadQueueCreation queue_;
};

class FairQueueHarness final {
public:
    explicit FairQueueHarness(
        const GaussianRendererBudgetConfig& config = fair_queue_config())
        : arena_(gdspatial::gaussian::create_gaussian_device_arena(
              "rd-fair", config)),
          queue_(gdspatial::gaussian::create_gaussian_upload_queue(
              config, *arena_.arena)) {}

    [[nodiscard]] GaussianUploadQueueCreation& creation() noexcept {
        return queue_;
    }

private:
    gdspatial::gaussian::GaussianDeviceArenaCreation arena_;
    GaussianUploadQueueCreation queue_;
};

void test_creation(CheckContext& check) {
    {
        QueueHarness harness(GaussianRendererBudgetConfig{});
        auto& creation = harness.creation();
        check.expect(
            creation.result ==
                GaussianUploadQueueResult::invalid_budget_configuration,
            "unvalidated budget configuration rejected");
    }
    QueueHarness harness;
    auto& creation = harness.creation();
    check.expect(creation.accepted(), "queue created from valid budget");
    const auto state = creation.queue->snapshot();
    check.expect(
        state.staging_capacity_bytes == 8192 &&
            state.upload_bytes_per_frame == 1024 &&
            state.maximum_pending_uploads == 4 &&
            state.staging_committed_bytes == 0 &&
            state.queued_count == 0,
        "queue capacities wired from the budget");
    check.expect(creation.queue->empty(), "fresh queue is empty");
}

void test_enqueue_validation(CheckContext& check) {
    QueueHarness harness;
    auto& creation = harness.creation();
    GaussianUploadQueue& queue = *creation.queue;

    {
        auto request = make_request("r", 0);
        check.expect(
            queue.enqueue(request) ==
                GaussianUploadQueueResult::invalid_request,
            "zero-byte request rejected");
    }
    {
        auto request = make_request("", 100);
        check.expect(
            queue.enqueue(request) ==
                GaussianUploadQueueResult::invalid_request,
            "empty upload id rejected");
    }
    {
        auto request = make_request("has space", 100);
        check.expect(
            queue.enqueue(request) ==
                GaussianUploadQueueResult::invalid_request,
            "non-printable upload id rejected");
    }
    {
        auto request = make_request("r", 100);
        request.owner_generation = 0;
        check.expect(
            queue.enqueue(request) ==
                GaussianUploadQueueResult::invalid_request,
            "zero owner generation rejected");
    }
    {
        auto request = make_request("r", 100);
        request.page_identity.layout_version = 0;
        check.expect(
            queue.enqueue(request) ==
                GaussianUploadQueueResult::invalid_request,
            "zero layout version rejected");
    }

    check.expect(
        queue.enqueue(make_request("r1", 700)) ==
            GaussianUploadQueueResult::accepted,
        "valid request enqueued");
    {
        const auto state = queue.snapshot();
        check.expect(
            state.queued_count == 1 && state.queued_bytes == 700 &&
                state.staging_committed_bytes == 768 &&
                state.enqueued_total_count == 1,
            "enqueue reserves aligned staging and counts queued bytes");
    }
    check.expect(
        queue.enqueue(make_request("r1", 700)) ==
            GaussianUploadQueueResult::duplicate_upload_id,
        "duplicate upload id rejected");
}

void test_queue_bounds(CheckContext& check) {
    QueueHarness harness;
    auto& creation = harness.creation();
    GaussianUploadQueue& queue = *creation.queue;

    for (int index = 0; index < 4; ++index) {
        check.expect(
            queue.enqueue(
                make_request("p" + std::to_string(index), 700)) ==
                GaussianUploadQueueResult::accepted,
            "pending request enqueued");
    }
    check.expect(
        queue.enqueue(make_request("p5", 700)) ==
            GaussianUploadQueueResult::queue_full &&
            queue.snapshot().queue_full_rejection_count == 1,
        "pending-upload cap fails closed");

    const auto frame = queue.begin_frame();
    check.expect(
        frame.accepted() && frame.submitted_bytes == 1024,
        "frame submits within the cap");
    check.expect(
        queue.enqueue(make_request("p5", 700)) ==
            GaussianUploadQueueResult::queue_full,
        "submitted requests still count as pending until completion");
    const auto drained = queue.complete_up_to(1);
    check.expect(
        drained == GaussianUploadQueueResult::accepted &&
            queue.snapshot().completed_total_count == 1,
        "completion releases pending slots");
    check.expect(
        queue.enqueue(make_request("p5", 700)) ==
            GaussianUploadQueueResult::accepted,
        "completion admits new pending uploads");
}

void test_staging_bounds(CheckContext& check) {
    QueueHarness harness;
    auto& creation = harness.creation();
    GaussianUploadQueue& queue = *creation.queue;

    check.expect(
        queue.enqueue(make_request("big1", 4000)) ==
                GaussianUploadQueueResult::accepted &&
            queue.enqueue(make_request("big2", 4000)) ==
                GaussianUploadQueueResult::accepted,
        "two staging reservations accepted");
    check.expect(
        queue.snapshot().staging_committed_bytes == 8192,
        "staging committed exactly to the cap");
    check.expect(
        queue.enqueue(make_request("big3", 4000)) ==
            GaussianUploadQueueResult::staging_exceeded &&
            queue.snapshot().staging_rejection_count == 1,
        "staging overflow fails closed");
    check.expect(
        queue.snapshot().queued_count == 2,
        "staging rejection queues nothing");

    QueueHarness shared_harness;
    auto reservation = shared_harness.arena().allocate_staging(8192);
    check.expect(reservation.accepted(), "shared arena staging filled");
    check.expect(
        shared_harness.creation().queue->enqueue(
            make_request("shared", 700)) ==
                GaussianUploadQueueResult::staging_exceeded,
        "queue cannot reserve a second copy of the arena staging budget");
    check.expect(
        shared_harness.arena().release_staging(
            reservation.reservation.token) ==
            gdspatial::gaussian::GaussianDeviceArenaResult::accepted,
        "shared staging probe released");
}

void test_frame_cap_slicing(CheckContext& check) {
    QueueHarness harness;
    auto& creation = harness.creation();
    GaussianUploadQueue& queue = *creation.queue;

    check.expect(
        queue.enqueue(make_request("a1", 700)) ==
                GaussianUploadQueueResult::accepted &&
            queue.enqueue(make_request("a2", 700)) ==
                GaussianUploadQueueResult::accepted &&
            queue.enqueue(make_request("a3", 700)) ==
                GaussianUploadQueueResult::accepted,
        "three requests enqueued");

    const auto frame1 = queue.begin_frame();
    check.expect(
        frame1.accepted() && frame1.frame_submission_id == 1 &&
            frame1.submitted_bytes == 1024 &&
            frame1.slices.size() == 2 &&
            frame1.slices[0].upload_id == "a1" &&
            frame1.slices[0].source_offset_bytes == 0 &&
            frame1.slices[0].slice_bytes == 700 &&
            frame1.slices[0].final_slice &&
            frame1.slices[1].upload_id == "a2" &&
            frame1.slices[1].source_offset_bytes == 0 &&
            frame1.slices[1].slice_bytes == 324 &&
            !frame1.slices[1].final_slice,
        "frame 1 submits exactly the cap in FIFO slices");
    check.expect(
        queue.snapshot().queued_bytes == 1076 &&
            queue.snapshot().queued_count == 2,
        "unsent remainder stays queued");

    const auto frame2 = queue.begin_frame();
    check.expect(
            frame2.accepted() && frame2.submitted_bytes == 1024 &&
            frame2.slices.size() == 2 &&
            frame2.slices[0].source_offset_bytes == 324 &&
            frame2.slices[0].slice_bytes == 376 &&
            frame2.slices[0].final_slice &&
            frame2.slices[1].source_offset_bytes == 0 &&
            frame2.slices[1].slice_bytes == 648 &&
            !frame2.slices[1].final_slice,
        "frame 2 completes the second request and slices the third");

    const auto frame3 = queue.begin_frame();
    check.expect(
        frame3.accepted() && frame3.submitted_bytes == 52 &&
            frame3.slices.size() == 1 && frame3.slices[0].final_slice,
        "frame 3 submits only the remainder");
    check.expect(
        queue.snapshot().frames_submitted == 3 &&
            queue.snapshot().peak_frame_submitted_bytes == 1024 &&
            queue.snapshot().last_frame_submitted_bytes == 52 &&
            queue.snapshot().submitted_count == 3 &&
            queue.snapshot().submitted_bytes == 2100,
        "every frame stayed at or below the cap");

    const auto idle = queue.begin_frame();
    check.expect(
        idle.accepted() && idle.submitted_bytes == 0 &&
            idle.slices.empty() && idle.frame_submission_id == 0 &&
            queue.snapshot().frames_submitted == 3,
        "idle frames submit nothing and allocate no submission id");
}

void test_multi_frame_request(CheckContext& check) {
    QueueHarness harness;
    auto& creation = harness.creation();
    GaussianUploadQueue& queue = *creation.queue;

    [[maybe_unused]] const auto enq_b1 = queue.enqueue(make_request("b1", 2560));
    const auto frame1 = queue.begin_frame();
    const auto frame2 = queue.begin_frame();
    const auto frame3 = queue.begin_frame();
    check.expect(
        frame1.submitted_bytes == 1024 && frame2.submitted_bytes == 1024 &&
            frame3.submitted_bytes == 512 &&
            frame1.slices[0].source_offset_bytes == 0 &&
            frame2.slices[0].source_offset_bytes == 1024 &&
            frame3.slices[0].source_offset_bytes == 2048 &&
            !frame1.slices[0].final_slice &&
            !frame2.slices[0].final_slice &&
            frame3.slices[0].final_slice,
        "multi-frame request slices across frames under the cap");
    check.expect(
        queue.snapshot().submitted_count == 1 &&
            queue.snapshot().submitted_bytes == 2560,
        "multi-frame request submitted after its final slice");

    check.expect(
        queue.complete_up_to(0) ==
            GaussianUploadQueueResult::invalid_submission_id,
        "zero completion id rejected");
    check.expect(
        queue.complete_up_to(2) ==
                GaussianUploadQueueResult::accepted &&
            queue.snapshot().submitted_count == 1,
        "earlier watermark does not complete the request");
    check.expect(
        queue.complete_up_to(3) ==
                GaussianUploadQueueResult::accepted &&
            queue.snapshot().completed_total_count == 1 &&
            queue.snapshot().completed_total_bytes == 2560 &&
            queue.snapshot().staging_committed_bytes == 0 &&
            queue.empty(),
        "matching watermark completes and releases staging");
    const std::uint64_t retirement_marker =
        queue.reserve_completion_submission();
    check.expect(
        retirement_marker == 4 &&
            queue.snapshot().last_allocated_submission_id == 4 &&
            queue.complete_up_to(retirement_marker) ==
                GaussianUploadQueueResult::accepted,
        "completion marker shares the upload submission sequence");
    check.expect(
        queue.complete_up_to(2) ==
            GaussianUploadQueueResult::invalid_submission_id,
        "regressing watermark rejected");
    check.expect(
        queue.complete_up_to(retirement_marker) ==
                GaussianUploadQueueResult::accepted &&
            queue.snapshot().completed_total_count == 1,
        "repeated watermark completion is a benign no-op");
}

void test_exact_boundary(CheckContext& check) {
    QueueHarness harness;
    auto& creation = harness.creation();
    GaussianUploadQueue& queue = *creation.queue;

    [[maybe_unused]] const auto enq_e1 = queue.enqueue(make_request("e1", 2048));
    const auto frame1 = queue.begin_frame();
    const auto frame2 = queue.begin_frame();
    check.expect(
        frame1.submitted_bytes == 1024 && frame2.submitted_bytes == 1024 &&
            frame2.slices[0].final_slice,
        "exact-boundary request fills two frames exactly");
}

void test_explicit_frame_cap(CheckContext& check) {
    QueueHarness harness;
    GaussianUploadQueue& queue = *harness.creation().queue;

    check.expect(
        queue.enqueue(make_request("bounded", 700)) ==
            GaussianUploadQueueResult::accepted,
        "explicit-cap request enqueued");
    const auto rejected = queue.begin_frame(0);
    check.expect(
        rejected.result == GaussianUploadQueueResult::invalid_request &&
            rejected.frame_submission_id == 0 &&
            rejected.submitted_bytes == 0 &&
            queue.snapshot().last_allocated_submission_id == 0,
        "zero explicit frame cap fails closed without consuming an id");

    const auto frame1 = queue.begin_frame(300);
    const auto frame2 = queue.begin_frame(300);
    const auto frame3 = queue.begin_frame(300);
    const auto state = queue.snapshot();
    check.expect(
        frame1.submitted_bytes == 300 &&
            frame2.submitted_bytes == 300 &&
            frame3.submitted_bytes == 100 &&
            frame1.slices.size() == 1 &&
            frame2.slices.size() == 1 &&
            frame3.slices.size() == 1 &&
            frame1.slices[0].source_offset_bytes == 0 &&
            frame2.slices[0].source_offset_bytes == 300 &&
            frame3.slices[0].source_offset_bytes == 600 &&
            frame3.slices[0].final_slice,
        "positive explicit cap slices one upload deterministically");
    check.expect(
        state.upload_bytes_per_frame == 1024 &&
            state.frames_submitted == 3 &&
            state.peak_frame_submitted_bytes == 300 &&
            state.last_frame_submitted_bytes == 100,
        "explicit cap leaves the configured hard ceiling unchanged");

    QueueHarness clamped_harness;
    GaussianUploadQueue& clamped_queue =
        *clamped_harness.creation().queue;
    check.expect(
        clamped_queue.enqueue(make_request("clamped", 1500)) ==
            GaussianUploadQueueResult::accepted,
        "hard-cap request enqueued");
    const auto clamped = clamped_queue.begin_frame(2048);
    check.expect(
        clamped.accepted() &&
            clamped.submitted_bytes == 1024 &&
            clamped_queue.snapshot().peak_frame_submitted_bytes == 1024,
        "explicit cap cannot exceed configured upload_bytes_per_frame");
}

void test_fair_frame_scheduling(CheckContext& check) {
    constexpr std::uint64_t mebibyte = 1024ULL * 1024ULL;
    constexpr std::uint64_t aggregate_cap = 16ULL * mebibyte;
    constexpr std::uint64_t page_slice = 4ULL * mebibyte;

    // The legacy FIFO entry point remains capped and slices only its front
    // request; fair scheduling is an additive API.
    {
        QueueHarness legacy_harness;
        GaussianUploadQueue& legacy = *legacy_harness.creation().queue;
        check.expect(
            legacy.enqueue(make_request("legacy-a", 700)) ==
                    GaussianUploadQueueResult::accepted &&
                legacy.enqueue(make_request("legacy-b", 700)) ==
                    GaussianUploadQueueResult::accepted,
            "legacy FIFO requests enqueued alongside fair API coverage");
        const auto legacy_frame = legacy.begin_frame();
        check.expect(
            legacy_frame.submitted_bytes == 1024 &&
                legacy_frame.slices.size() == 2 &&
                legacy_frame.slices[0].upload_id == "legacy-a" &&
                legacy_frame.slices[0].slice_bytes == 700 &&
                legacy_frame.slices[1].upload_id == "legacy-b" &&
                legacy_frame.slices[1].slice_bytes == 324,
            "legacy begin_frame remains FIFO and keeps its configured cap");
    }

    // Four pages each receive one 4 MiB slice in a 16 MiB frame. No page is
    // visited twice, and no page slice (or aggregate) exceeds its limit.
    {
        FairQueueHarness harness;
        GaussianUploadQueue& queue = *harness.creation().queue;
        for (int index = 0; index < 4; ++index) {
            check.expect(
                queue.enqueue(make_request(
                                  "fair-" + std::to_string(index),
                                  8ULL * mebibyte)) ==
                    GaussianUploadQueueResult::accepted,
                "fair page enqueued");
        }
        const auto frame1 = queue.begin_frame_fair(
            aggregate_cap, page_slice);
        bool frame1_slices_bounded = frame1.submitted_bytes <= aggregate_cap;
        for (const auto& slice : frame1.slices) {
            frame1_slices_bounded = frame1_slices_bounded &&
                slice.slice_bytes <= page_slice;
        }
        check.expect(
            frame1.accepted() && frame1.frame_submission_id == 1 &&
                frame1.submitted_bytes == aggregate_cap &&
                frame1.slices.size() == 4 && frame1_slices_bounded,
            "fair frame serves multiple pages within aggregate and page caps");
        check.expect(
            frame1.slices[0].upload_id == "fair-0" &&
                frame1.slices[1].upload_id == "fair-1" &&
                frame1.slices[2].upload_id == "fair-2" &&
                frame1.slices[3].upload_id == "fair-3" &&
                frame1.slices[0].source_offset_bytes == 0 &&
                frame1.slices[1].source_offset_bytes == 0 &&
                frame1.slices[2].source_offset_bytes == 0 &&
                frame1.slices[3].source_offset_bytes == 0 &&
                !frame1.slices[0].final_slice &&
                !frame1.slices[1].final_slice &&
                !frame1.slices[2].final_slice &&
                !frame1.slices[3].final_slice,
            "fair frame emits one deterministic slice per page");
        const auto frame2 = queue.begin_frame_fair(
            aggregate_cap, page_slice);
        check.expect(
            frame2.accepted() && frame2.frame_submission_id == 2 &&
                frame2.submitted_bytes == aggregate_cap &&
                frame2.slices.size() == 4 &&
                frame2.slices[0].source_offset_bytes == page_slice &&
                frame2.slices[1].source_offset_bytes == page_slice &&
                frame2.slices[2].source_offset_bytes == page_slice &&
                frame2.slices[3].source_offset_bytes == page_slice &&
                frame2.slices[0].final_slice && frame2.slices[1].final_slice &&
                frame2.slices[2].final_slice && frame2.slices[3].final_slice,
            "fair second frame advances each page exactly one slice");
        check.expect(
            queue.complete_up_to(frame2.frame_submission_id) ==
                    GaussianUploadQueueResult::accepted &&
                queue.snapshot().completed_total_count == 4 &&
                queue.snapshot().completed_total_bytes == 32ULL * mebibyte &&
                queue.snapshot().staging_committed_bytes == 0 && queue.empty(),
            "fair fully submitted pages complete and release staging");
    }

    // Leave one page unvisited in frame 1, then verify that deque rotation
    // brings it to the front in frame 2 rather than starving behind a large
    // page. Cancellation of that large page still reclaims at its watermark.
    {
        FairQueueHarness harness;
        GaussianUploadQueue& queue = *harness.creation().queue;
        check.expect(
            queue.enqueue(make_request("big", 32ULL * mebibyte)) ==
                    GaussianUploadQueueResult::accepted,
            "large fair page enqueued");
        for (int index = 1; index <= 4; ++index) {
            check.expect(
                queue.enqueue(make_request(
                                  "small-" + std::to_string(index),
                                  8ULL * mebibyte)) ==
                    GaussianUploadQueueResult::accepted,
                "small fair page enqueued");
        }

        const auto frame1 = queue.begin_frame_fair(
            aggregate_cap, page_slice);
        check.expect(
            frame1.submitted_bytes == aggregate_cap &&
                frame1.slices.size() == 4 &&
                frame1.slices[0].upload_id == "big" &&
                frame1.slices[1].upload_id == "small-1" &&
                frame1.slices[2].upload_id == "small-2" &&
                frame1.slices[3].upload_id == "small-3",
            "fair first pass visits each page at most once");
        const auto frame2 = queue.begin_frame_fair(
            aggregate_cap, page_slice);
        check.expect(
            frame2.submitted_bytes == aggregate_cap &&
                frame2.slices.size() == 4 &&
                frame2.slices[0].upload_id == "small-4" &&
                frame2.slices[0].source_offset_bytes == 0 &&
                frame2.slices[1].upload_id == "big" &&
                frame2.slices[1].source_offset_bytes == page_slice,
            "fair rotation serves the previously skipped small page");

        check.expect(
            queue.cancel("big") == GaussianUploadQueueResult::accepted &&
                queue.snapshot().cancelled_pending_count == 1 &&
                queue.snapshot().staging_committed_bytes == 64ULL * mebibyte,
            "fair partial cancellation defers staging reclaim");
        const auto frame3 = queue.begin_frame_fair(
            aggregate_cap, page_slice);
        bool frame3_contains_big = false;
        for (const auto& slice : frame3.slices) {
            frame3_contains_big = frame3_contains_big ||
                slice.upload_id == "big";
        }
        check.expect(
            !frame3_contains_big && frame3.submitted_bytes <= aggregate_cap,
            "cancelled fair page contributes no further slices");
        const auto fair_cancel_completion =
            queue.complete_up_to(frame2.frame_submission_id);
        const auto fair_cancel_state = queue.snapshot();
        check.expect(
            fair_cancel_completion == GaussianUploadQueueResult::accepted,
            "fair cancellation completion watermark accepted");
        check.expect(
            fair_cancel_state.cancelled_pending_count == 0 &&
                fair_cancel_state.staging_committed_bytes ==
                    16ULL * mebibyte,
            "fair cancellation reclaims at the last sliced watermark");
        check.expect(
            queue.complete_up_to(frame3.frame_submission_id) ==
                    GaussianUploadQueueResult::accepted && queue.empty() &&
                queue.snapshot().completed_total_count == 4 &&
                queue.snapshot().completed_total_bytes == 32ULL * mebibyte,
            "remaining fair pages complete after cancelled page drains");
    }
}

void test_priority_scheduling(CheckContext& check) {
    constexpr std::uint64_t mebibyte = 1024ULL * 1024ULL;
    constexpr std::uint64_t frame_cap = 8ULL * mebibyte;
    constexpr std::uint64_t page_slice = 4ULL * mebibyte;
    using Tier = GaussianUploadPriorityTier;

    FairQueueHarness harness;
    GaussianUploadQueue& queue = *harness.creation().queue;
    check.expect(
        queue.enqueue(make_priority_request(
            "preload", page_slice, Tier::approved_ancestor_preload, 7)) ==
                GaussianUploadQueueResult::accepted &&
            queue.enqueue(make_priority_request(
                "enhancement",
                page_slice,
                Tier::current_frontier_enhancement,
                7)) == GaussianUploadQueueResult::accepted &&
            queue.enqueue(make_priority_request(
                "replacement",
                page_slice,
                Tier::covered_replacement_base,
                7)) == GaussianUploadQueueResult::accepted &&
            queue.enqueue(make_priority_request(
                "current",
                page_slice,
                Tier::current_frontier_missing_base,
                7)) == GaussianUploadQueueResult::accepted,
        "v3 priority fixtures enqueue in reverse tier order");

    const auto frame1 = queue.begin_frame_fair(frame_cap, page_slice);
    const auto after_frame1 = queue.snapshot();
    check.expect(
        frame1.accepted() && frame1.slices.size() == 2 &&
            frame1.slices[0].upload_id == "current" &&
            frame1.slices[0].priority ==
                Tier::current_frontier_missing_base &&
            frame1.slices[1].upload_id == "replacement" &&
            frame1.slices[1].priority ==
                Tier::covered_replacement_base,
        "current-frontier and covered replacement base outrank quality work");
    check.expect(
        after_frame1.oldest_queue_age_frames_by_priority[
            static_cast<std::size_t>(
                Tier::current_frontier_enhancement)] == 1 &&
            after_frame1.oldest_queue_age_frames_by_priority[
                static_cast<std::size_t>(
                    Tier::approved_ancestor_preload)] == 1 &&
            after_frame1.starved_frame_count_by_priority[
                static_cast<std::size_t>(
                    Tier::current_frontier_enhancement)] == 1 &&
            after_frame1.starved_frame_count_by_priority[
                static_cast<std::size_t>(
                    Tier::approved_ancestor_preload)] == 1,
        "deferred tiers expose deterministic age and starvation telemetry");

    const auto frame2 = queue.begin_frame_fair(frame_cap, page_slice);
    check.expect(
        frame2.accepted() && frame2.slices.size() == 2 &&
            frame2.slices[0].upload_id == "enhancement" &&
            frame2.slices[1].upload_id == "preload",
        "enhancement outranks preload after base tiers drain");
    check.expect(
        queue.complete_up_to(frame2.frame_submission_id) ==
                GaussianUploadQueueResult::accepted &&
            queue.empty(),
        "prioritized frame completion releases every staging owner");

    FairQueueHarness update_harness;
    GaussianUploadQueue& update_queue = *update_harness.creation().queue;
    check.expect(
        update_queue.enqueue(make_priority_request(
            "promote",
            8ULL * mebibyte,
            Tier::approved_ancestor_preload,
            10)) == GaussianUploadQueueResult::accepted &&
            update_queue.update_priority(
                "promote",
                Tier::current_frontier_missing_base,
                11) == GaussianUploadQueueResult::accepted &&
            update_queue.update_priority(
                "promote",
                Tier::approved_ancestor_preload,
                10) ==
                GaussianUploadQueueResult::stale_priority_generation &&
            update_queue.update_priority(
                "promote",
                Tier::covered_replacement_base,
                11) ==
                GaussianUploadQueueResult::priority_generation_conflict,
        "priority rebuild accepts only newer immutable Cesium evidence");
    const auto update_state = update_queue.snapshot();
    check.expect(
        update_state.priority_update_count == 1 &&
            update_state.stale_priority_update_count == 1 &&
            update_state.conflicting_priority_update_count == 1 &&
            update_state.queued_count_by_priority[
                static_cast<std::size_t>(
                    Tier::current_frontier_missing_base)] == 1,
        "priority mutation counters reconcile to the live tier");
    check.expect(
        update_queue.enqueue(make_priority_request(
            "current-peer",
            page_slice,
            Tier::current_frontier_missing_base,
            11)) == GaussianUploadQueueResult::accepted,
        "current-frontier peer enqueues after priority rebuild");
    const auto promoted_frame =
        update_queue.begin_frame_fair(page_slice, page_slice);
    check.expect(
        promoted_frame.accepted() &&
            promoted_frame.slices.size() == 1 &&
            promoted_frame.slices[0].upload_id == "promote",
        "newer Cesium evidence rebuilds the promoted page into fair tier order");

    FairQueueHarness cancelled_harness;
    GaussianUploadQueue& cancelled_queue =
        *cancelled_harness.creation().queue;
    check.expect(
        cancelled_queue.enqueue(make_priority_request(
            "cancelled-priority",
            8ULL * mebibyte,
            Tier::approved_ancestor_preload,
            20)) == GaussianUploadQueueResult::accepted,
        "priority cancellation fixture enqueues");
    const auto cancelled_frame =
        cancelled_queue.begin_frame_fair(page_slice, page_slice);
    check.expect(
        cancelled_frame.accepted() &&
            cancelled_queue.cancel("cancelled-priority") ==
                GaussianUploadQueueResult::accepted &&
            cancelled_queue.update_priority(
                "cancelled-priority",
                Tier::current_frontier_missing_base,
                21) == GaussianUploadQueueResult::cancel_not_allowed,
        "cancelled uploads reject later priority mutations");
}

void test_cancellation(CheckContext& check) {
    QueueHarness harness;
    auto& creation = harness.creation();
    GaussianUploadQueue& queue = *creation.queue;

    [[maybe_unused]] const auto enq_c1 = queue.enqueue(make_request("c1", 700));
    check.expect(
        queue.cancel("c1") == GaussianUploadQueueResult::accepted &&
            queue.snapshot().staging_committed_bytes == 0 &&
            queue.snapshot().cancelled_total_count == 1 &&
            queue.empty(),
        "pre-upload cancellation releases staging");
    check.expect(
        queue.cancel("missing") ==
            GaussianUploadQueueResult::unknown_upload,
        "unknown upload cancellation rejected");

    [[maybe_unused]] const auto enq_c2 = queue.enqueue(make_request("c2", 1500));
    const auto frame1 = queue.begin_frame();
    check.expect(
        frame1.submitted_bytes == 1024 &&
            queue.cancel("c2") == GaussianUploadQueueResult::accepted &&
            queue.snapshot().cancelled_submitted_total_count == 1 &&
            queue.snapshot().cancelled_pending_count == 1,
        "partial-submission cancellation marks and defers reclaim");
    const auto frame2 = queue.begin_frame();
    check.expect(
        frame2.submitted_bytes == 0 &&
            queue.snapshot().queued_bytes == 476 &&
            queue.snapshot().cancelled_pending_count == 1,
        "cancelled request submits no further slices");
    check.expect(
        queue.complete_up_to(1) ==
                GaussianUploadQueueResult::accepted &&
            queue.snapshot().staging_committed_bytes == 0 &&
            queue.snapshot().completed_total_count == 0 &&
            queue.snapshot().cancelled_pending_count == 0 &&
            queue.empty(),
        "cancelled staging reclaims at the completion watermark");

    [[maybe_unused]] const auto enq_d1 = queue.enqueue(make_request("d1", 700));
    const auto frame3 = queue.begin_frame();
    check.expect(
        frame3.slices.size() == 1 && frame3.slices[0].final_slice,
        "later request submits independently");
    check.expect(
        queue.enqueue(make_request("d1", 700)) ==
            GaussianUploadQueueResult::duplicate_upload_id,
        "duplicate id rejected while awaiting completion");

    QueueHarness late_cancel_harness;
    auto& late_cancel_creation = late_cancel_harness.creation();
    GaussianUploadQueue& late_cancel_queue = *late_cancel_creation.queue;
    [[maybe_unused]] const auto enq_late =
        late_cancel_queue.enqueue(make_request("late", 1500));
    const auto partial = late_cancel_queue.begin_frame();
    check.expect(
        partial.frame_submission_id == 1 &&
            late_cancel_queue.complete_up_to(1) ==
                GaussianUploadQueueResult::accepted,
        "partial upload completion watermark may arrive before cancellation");
    check.expect(
        late_cancel_queue.cancel("late") ==
                GaussianUploadQueueResult::accepted &&
            late_cancel_queue.snapshot().staging_committed_bytes == 0 &&
            late_cancel_queue.empty(),
        "late cancellation immediately reclaims already-completed staging");
}

void test_result_names(CheckContext& check) {
    bool all_named = true;
    for (int value = 0;
         value <=
         static_cast<int>(
             GaussianUploadQueueResult::priority_generation_conflict);
         ++value) {
        if (gdspatial::gaussian::gaussian_upload_queue_result_name(
                static_cast<GaussianUploadQueueResult>(value)) ==
            "UNKNOWN") {
            all_named = false;
        }
    }
    check.expect(all_named, "every queue result has a stable name");
    check.expect(
        gdspatial::gaussian::gaussian_upload_queue_result_name(
            GaussianUploadQueueResult::queue_full) == "QUEUE_FULL" &&
            gdspatial::gaussian::gaussian_upload_queue_result_name(
                GaussianUploadQueueResult::staging_exceeded) ==
                "STAGING_EXCEEDED",
        "budget rejection names are stable");
    GaussianUploadPriorityTier parsed =
        GaussianUploadPriorityTier::approved_ancestor_preload;
    check.expect(
        gdspatial::gaussian::parse_gaussian_upload_priority_tier(
            "covered_replacement_base", parsed) &&
            parsed == GaussianUploadPriorityTier::covered_replacement_base &&
            gdspatial::gaussian::gaussian_upload_priority_tier_name(
                parsed) == "covered_replacement_base" &&
            !gdspatial::gaussian::parse_gaussian_upload_priority_tier(
                "unknown", parsed),
        "priority tier names round-trip and reject unknown contracts");
}

} // namespace

int main() {
    CheckContext check;
    test_creation(check);
    test_enqueue_validation(check);
    test_queue_bounds(check);
    test_staging_bounds(check);
    test_frame_cap_slicing(check);
    test_multi_frame_request(check);
    test_exact_boundary(check);
    test_explicit_frame_cap(check);
    test_fair_frame_scheduling(check);
    test_priority_scheduling(check);
    test_cancellation(check);
    test_result_names(check);
    return check.finish();
}
