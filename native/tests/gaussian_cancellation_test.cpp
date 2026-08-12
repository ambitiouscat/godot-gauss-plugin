#include <gdspatial/gaussian/gaussian_device_arena.h>
#include <gdspatial/gaussian/gaussian_readiness_tracker.h>
#include <gdspatial/gaussian/gaussian_upload_queue.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using gdspatial::gaussian::GaussianArenaPageDefinition;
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
            std::cerr << "[gdspatial-gaussian-cancel] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-cancel] PASS (" << checks_
            << " checks; 100 iterations per cancellation point; zero ready"
               " publications and zero leaked active pages)\n";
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
    config.upload_bytes_per_frame = 1024;
    config.overlap_pairs_per_view = 1024;
    config.sort_workspace_bytes_per_view = 1024;
    config.incremental_transition_workspace_bytes_per_view = 512;
    config.transition_reserve_limit_bytes = 2048;
    config.quarantined_bytes = 8192;
    config.maximum_page_bytes = 8192;
    config.maximum_active_views = 1;
    config.maximum_pending_uploads = 8;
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

// Point A: cancellation before any upload byte is submitted.
void test_pre_upload_cancellation(CheckContext& check) {
    auto arena_creation =
        gdspatial::gaussian::create_gaussian_device_arena(
            "rd0", small_config());
    auto queue_creation =
        gdspatial::gaussian::create_gaussian_upload_queue(
            small_config(), *arena_creation.arena);
    GaussianDeviceArena& arena = *arena_creation.arena;
    GaussianUploadQueue& queue = *queue_creation.queue;
    GaussianReadinessTracker tracker;

    bool iterations_ok = true;
    for (int iteration = 0; iteration < 100; ++iteration) {
        const std::string identity = "pa" + std::to_string(iteration);
        const auto page = arena.admit_page(make_definition(identity, 700));
        if (!page.accepted()) {
            iterations_ok = false;
            break;
        }
        if (queue.enqueue(make_request(identity, 700)) !=
                GaussianUploadQueueResult::accepted ||
            queue.cancel(identity) !=
                GaussianUploadQueueResult::accepted ||
            queue.snapshot().staging_committed_bytes != 0 ||
            !queue.empty()) {
            iterations_ok = false;
            break;
        }
        const auto submission = static_cast<std::uint64_t>(iteration + 1);
        if (arena.retire_page(page.handle, submission) !=
                GaussianDeviceArenaResult::accepted ||
            arena.complete_retirements_up_to(submission).freed_pages != 1 ||
            !arena.empty()) {
            iterations_ok = false;
            break;
        }
    }
    check.expect(iterations_ok, "100 pre-upload cancellations drain fully");
    check.expect(
        queue.snapshot().cancelled_pre_upload_total_count == 100 &&
            queue.snapshot().cancelled_total_count == 100 &&
            queue.snapshot().completed_total_count == 0,
        "pre-upload cancellations counted, none completed");
    check.expect(
        tracker.snapshot().published_total_count == 0 &&
            tracker.empty() && arena.empty() && queue.empty(),
        "pre-upload: zero ready publications, zero leaked active pages");
}

// Point B: cancellation after bytes were submitted (partial and full).
void test_submitted_cancellation(CheckContext& check) {
    auto arena_creation =
        gdspatial::gaussian::create_gaussian_device_arena(
            "rd0", small_config());
    auto queue_creation =
        gdspatial::gaussian::create_gaussian_upload_queue(
            small_config(), *arena_creation.arena);
    GaussianDeviceArena& arena = *arena_creation.arena;
    GaussianUploadQueue& queue = *queue_creation.queue;
    GaussianReadinessTracker tracker;

    bool iterations_ok = true;
    for (int iteration = 0; iteration < 100; ++iteration) {
        const bool partial = iteration % 2 == 0;
        const std::string identity = "sb" + std::to_string(iteration);
        const auto page = arena.admit_page(make_definition(identity, 700));
        if (!page.accepted()) {
            iterations_ok = false;
            break;
        }
        if (queue.enqueue(make_request(identity, 1500)) !=
            GaussianUploadQueueResult::accepted) {
            iterations_ok = false;
            break;
        }
        const auto frame1 = queue.begin_frame();
        if (frame1.submitted_bytes != 1024) {
            iterations_ok = false;
            break;
        }
        std::uint64_t last_submission = frame1.frame_submission_id;
        if (!partial) {
            const auto frame2 = queue.begin_frame();
            if (frame2.slices.empty() || !frame2.slices[0].final_slice) {
                iterations_ok = false;
                break;
            }
            last_submission = frame2.frame_submission_id;
            if (tracker.record_submission(GaussianReadinessSubmission{
                    identity, 1, 1, last_submission}) !=
                gdspatial::gaussian::GaussianReadinessResult::accepted) {
                iterations_ok = false;
                break;
            }
        }
        if (queue.cancel(identity) !=
                GaussianUploadQueueResult::accepted ||
            queue.snapshot().cancelled_pending_count != 1) {
            iterations_ok = false;
            break;
        }
        if (!partial &&
            tracker.invalidate(identity, 1) !=
                gdspatial::gaussian::GaussianReadinessResult::accepted) {
            iterations_ok = false;
            break;
        }
        const auto poll = tracker.complete_up_to(last_submission);
        if (queue.complete_up_to(last_submission) !=
                GaussianUploadQueueResult::accepted ||
            queue.snapshot().staging_committed_bytes != 0 ||
            !queue.empty() ||
            arena.retire_page(page.handle, last_submission) !=
                GaussianDeviceArenaResult::accepted ||
            arena.complete_retirements_up_to(last_submission)
                    .freed_pages != 1 ||
            !arena.empty() ||
            !poll.publications.empty()) {
            iterations_ok = false;
            break;
        }
    }
    check.expect(
        iterations_ok,
        "100 submitted cancellations (partial and full) reclaim at completion");
    check.expect(
        queue.snapshot().cancelled_submitted_total_count == 100 &&
            queue.snapshot().completed_total_count == 0,
        "submitted cancellations counted, none completed successfully");
    check.expect(
        tracker.snapshot().published_total_count == 0 &&
            tracker.snapshot().suppressed_total_count == 50 &&
            arena.empty() && queue.empty() && tracker.empty(),
        "submitted: zero ready publications, zero leaked active pages");
}

// Point C: cancellation after GPU completion but before publication.
void test_completed_before_publication(CheckContext& check) {
    GaussianReadinessTracker tracker;

    bool iterations_ok = true;
    for (int iteration = 0; iteration < 100; ++iteration) {
        const std::string owner = "oc" + std::to_string(iteration);
        const std::uint64_t stale_submission =
            static_cast<std::uint64_t>(iteration * 2 + 1);
        const std::uint64_t successor_submission =
            static_cast<std::uint64_t>(iteration * 2 + 2);
        if (tracker.record_submission(GaussianReadinessSubmission{
                owner, 1, 1, stale_submission}) !=
                gdspatial::gaussian::GaussianReadinessResult::accepted ||
            tracker.invalidate(owner, 1) !=
                gdspatial::gaussian::GaussianReadinessResult::accepted ||
            tracker.record_submission(GaussianReadinessSubmission{
                owner, 2, 1, successor_submission}) !=
                gdspatial::gaussian::GaussianReadinessResult::accepted) {
            iterations_ok = false;
            break;
        }
        const auto poll = tracker.complete_up_to(successor_submission);
        if (poll.publications.size() != 1 ||
            poll.publications[0].owner_generation != 2 ||
            poll.publications[0].submission_id != successor_submission) {
            iterations_ok = false;
            break;
        }
    }
    check.expect(
        iterations_ok,
        "100 completed-before-publication cancellations suppress stale generations");
    const auto state = tracker.snapshot();
    check.expect(
        state.suppressed_total_count == 100 &&
            state.published_total_count == 100 &&
            state.pending_submissions == 0 &&
            tracker.empty(),
        "only successor generations publish; stale generations never do");
}

} // namespace

int main() {
    CheckContext check;
    test_pre_upload_cancellation(check);
    test_submitted_cancellation(check);
    test_completed_before_publication(check);
    return check.finish();
}
