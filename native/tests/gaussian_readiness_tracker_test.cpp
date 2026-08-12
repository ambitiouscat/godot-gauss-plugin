#include <gdspatial/gaussian/gaussian_readiness_tracker.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using gdspatial::gaussian::GaussianReadinessResult;
using gdspatial::gaussian::GaussianReadinessSubmission;
using gdspatial::gaussian::GaussianReadinessTracker;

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
            std::cerr << "[gdspatial-gaussian-readiness] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-readiness] PASS (" << checks_
            << " checks; render-ready publishes only on matching-generation"
               " GPU completion)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] GaussianReadinessSubmission make_submission(
    std::string_view owner_id,
    std::uint64_t owner_generation,
    std::uint64_t submission_id) {
    GaussianReadinessSubmission submission;
    submission.owner_id = std::string(owner_id);
    submission.owner_generation = owner_generation;
    submission.layout_version = 1;
    submission.submission_id = submission_id;
    return submission;
}

void test_record_validation(CheckContext& check) {
    GaussianReadinessTracker tracker;
    check.expect(tracker.empty(), "fresh tracker is empty");

    check.expect(
        tracker.record_submission(make_submission("o1", 1, 1)) ==
            GaussianReadinessResult::accepted,
        "valid submission recorded");
    check.expect(
        tracker.record_submission(make_submission("", 1, 2)) ==
            GaussianReadinessResult::invalid_identity,
        "empty owner id rejected");
    check.expect(
        tracker.record_submission(make_submission("has space", 1, 2)) ==
            GaussianReadinessResult::invalid_identity,
        "non-printable owner id rejected");
    check.expect(
        tracker.record_submission(make_submission("o2", 0, 2)) ==
            GaussianReadinessResult::invalid_identity,
        "zero owner generation rejected");
    {
        auto submission = make_submission("o2", 1, 2);
        submission.layout_version = 0;
        check.expect(
            tracker.record_submission(submission) ==
                GaussianReadinessResult::invalid_identity,
            "zero layout version rejected");
    }
    check.expect(
        tracker.record_submission(make_submission("o2", 1, 0)) ==
            GaussianReadinessResult::invalid_submission_id,
        "zero submission id rejected");
    check.expect(
        tracker.record_submission(make_submission("o2", 1, 1)) ==
            GaussianReadinessResult::accepted,
        "different owners may share one RenderingDevice frame id");
    check.expect(
        tracker.record_submission(make_submission("o1", 1, 2)) ==
            GaussianReadinessResult::duplicate_submission,
        "duplicate owner generation rejected");
    check.expect(
        tracker.record_submission(make_submission("o1", 2, 2)) ==
            GaussianReadinessResult::accepted,
        "new owner generation recorded");
    check.expect(
        tracker.record_submission(make_submission("o3", 1, 1)) ==
            GaussianReadinessResult::invalid_submission_id,
        "submission frame id cannot regress");
    {
        const auto state = tracker.snapshot();
        check.expect(
            state.pending_submissions == 3 &&
                state.last_submission_id == 2,
            "tracker counts pending submissions");
    }
}

void test_invalidation(CheckContext& check) {
    GaussianReadinessTracker tracker;
    [[maybe_unused]] const auto rec_o1 =
        tracker.record_submission(make_submission("o1", 1, 1));
    [[maybe_unused]] const auto rec_o2 =
        tracker.record_submission(make_submission("o1", 2, 2));

    check.expect(
        tracker.invalidate("missing", 1) ==
            GaussianReadinessResult::unknown_submission,
        "unknown invalidation rejected");
    check.expect(
        tracker.invalidate("", 1) ==
            GaussianReadinessResult::invalid_identity,
        "invalid owner rejected on invalidation");
    check.expect(
        tracker.invalidate("o1", 1) ==
            GaussianReadinessResult::accepted,
        "generation invalidated before completion");
    check.expect(
        tracker.invalidate("o1", 1) ==
                GaussianReadinessResult::accepted &&
            tracker.snapshot().invalidated_total_count == 1,
        "invalidation is idempotent and counted once");

    const auto poll = tracker.complete_up_to(2);
    check.expect(
        poll.accepted() && poll.publications.size() == 1 &&
            poll.publications[0].owner_id == "o1" &&
            poll.publications[0].owner_generation == 2 &&
            poll.publications[0].layout_version == 1 &&
            poll.publications[0].submission_id == 2,
        "only the matching generation publishes on GPU completion");
    check.expect(
        tracker.snapshot().suppressed_total_count == 1 &&
            tracker.snapshot().published_total_count == 1 &&
            tracker.empty() &&
            tracker.snapshot().retained_record_count == 0,
        "resolved generations leave no retained live records");
    check.expect(
        tracker.invalidate("o1", 2) ==
            GaussianReadinessResult::already_published,
        "published generation cannot be invalidated");
}

void test_publication_gating(CheckContext& check) {
    GaussianReadinessTracker tracker;
    [[maybe_unused]] const auto rec_a =
        tracker.record_submission(make_submission("a", 1, 1));
    [[maybe_unused]] const auto rec_b =
        tracker.record_submission(make_submission("b", 1, 2));
    [[maybe_unused]] const auto rec_c =
        tracker.record_submission(make_submission("c", 1, 3));

    const auto early = tracker.complete_up_to(1);
    check.expect(
        early.accepted() && early.publications.size() == 1 &&
            early.publications[0].owner_id == "a",
        "completion publishes only covered submissions");
    check.expect(
        tracker.complete_up_to(0).result ==
            GaussianReadinessResult::invalid_submission_id,
        "zero completion id rejected");
    check.expect(
        tracker.complete_up_to(1).accepted() &&
            tracker.complete_up_to(1).publications.empty(),
        "repeated watermark is a benign no-op");
    check.expect(
        tracker.snapshot().pending_submissions == 2,
        "uncovered submissions stay pending");

    const auto rest = tracker.complete_up_to(3);
    check.expect(
        rest.accepted() && rest.publications.size() == 2 &&
            rest.publications[0].submission_id == 2 &&
            rest.publications[1].submission_id == 3,
        "publications arrive in submission order");
    check.expect(tracker.empty(), "all submissions resolved");
    check.expect(
        tracker.snapshot().retained_record_count == 0,
        "published submissions are erased from live storage");
}

void test_shared_frame_publication(CheckContext& check) {
    GaussianReadinessTracker tracker;
    check.expect(
        tracker.record_submission(make_submission("page-b", 2, 7)) ==
                GaussianReadinessResult::accepted &&
            tracker.record_submission(make_submission("page-a", 1, 7)) ==
                GaussianReadinessResult::accepted,
        "two page generations record against one physical frame");
    const auto completed = tracker.complete_up_to(7);
    check.expect(
        completed.accepted() && completed.publications.size() == 2 &&
            completed.publications[0].owner_id == "page-a" &&
            completed.publications[1].owner_id == "page-b" &&
            tracker.empty(),
        "one completion publishes every owner in the frame deterministically");
}

void test_stale_never_republishes(CheckContext& check) {
    GaussianReadinessTracker tracker;
    [[maybe_unused]] const auto rec_x1 =
        tracker.record_submission(make_submission("x", 1, 1));
    [[maybe_unused]] const auto inv_x1 = tracker.invalidate("x", 1);
    [[maybe_unused]] const auto rec_x2 =
        tracker.record_submission(make_submission("x", 2, 2));

    const auto first = tracker.complete_up_to(2);
    check.expect(
        first.accepted() && first.publications.size() == 1 &&
            first.publications[0].owner_generation == 2,
        "superseded generation publishes only its successor");
    const auto later = tracker.complete_up_to(100);
    check.expect(
        later.accepted() && later.publications.empty() &&
            tracker.snapshot().suppressed_total_count == 1 &&
            tracker.snapshot().published_total_count == 1 &&
            tracker.snapshot().retained_record_count == 0,
        "stale completions never republish or retain history records");
}

void test_resolved_history_is_bounded(CheckContext& check) {
    GaussianReadinessTracker tracker;
    bool iterations_ok = true;
    for (std::uint64_t index = 1; index <= 4096; ++index) {
        const std::string owner = "stress-" + std::to_string(index);
        if (tracker.record_submission(
                make_submission(owner, 1, index)) !=
                GaussianReadinessResult::accepted) {
            iterations_ok = false;
            break;
        }
        const auto completion = tracker.complete_up_to(index);
        const auto state = tracker.snapshot();
        if (!completion.accepted() ||
            completion.publications.size() != 1 ||
            state.pending_submissions != 0 ||
            state.retained_record_count != 0 ||
            state.resolved_history_count > 1024) {
            iterations_ok = false;
            break;
        }
    }
    check.expect(
        iterations_ok,
        "4096 completed owners keep live storage at zero and history bounded");
    check.expect(
        tracker.snapshot().resolved_history_count == 1024,
        "resolved tombstone history stops at its fixed capacity");
}

void test_result_names(CheckContext& check) {
    bool all_named = true;
    for (int value = 0;
         value <=
         static_cast<int>(GaussianReadinessResult::already_published);
         ++value) {
        if (gdspatial::gaussian::gaussian_readiness_result_name(
                static_cast<GaussianReadinessResult>(value)) ==
            "UNKNOWN") {
            all_named = false;
        }
    }
    check.expect(all_named, "every readiness result has a stable name");
}

} // namespace

int main() {
    CheckContext check;
    test_record_validation(check);
    test_invalidation(check);
    test_publication_gating(check);
    test_shared_frame_publication(check);
    test_stale_never_republishes(check);
    test_resolved_history_is_bounded(check);
    test_result_names(check);
    return check.finish();
}
