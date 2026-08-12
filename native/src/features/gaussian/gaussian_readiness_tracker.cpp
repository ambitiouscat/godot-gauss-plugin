#include <gdspatial/gaussian/gaussian_readiness_tracker.h>

#include <algorithm>
#include <deque>
#include <map>
#include <utility>

namespace gdspatial::gaussian {
namespace {

[[nodiscard]] bool valid_identity(std::string_view value) noexcept {
    if (value.empty() ||
        value.size() > gaussian_device_arena_max_identity_bytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
    });
}

} // namespace

bool GaussianReadinessPollResult::accepted() const noexcept {
    return result == GaussianReadinessResult::accepted;
}

class GaussianReadinessTracker::Impl final {
public:
    using SubmissionKey = std::pair<std::string, std::uint64_t>;
    static constexpr std::size_t resolved_history_capacity = 1024;

    struct SubmissionRecord final {
        GaussianReadinessSubmission submission;
        bool invalidated = false;
    };

    [[nodiscard]] static SubmissionKey key_of(
        std::string_view owner_id,
        std::uint64_t owner_generation) {
        return {std::string(owner_id), owner_generation};
    }

    void remember_resolved(const SubmissionKey& key, bool published) {
        resolved.emplace(key, published);
        resolved_order.push_back(key);
        while (resolved_order.size() > resolved_history_capacity) {
            resolved.erase(resolved_order.front());
            resolved_order.pop_front();
        }
    }

    std::map<SubmissionKey, SubmissionRecord> records;
    std::map<SubmissionKey, bool> resolved;
    std::deque<SubmissionKey> resolved_order;
    std::uint64_t last_submission_id = 0;
    std::uint64_t completion_watermark = 0;
    std::uint64_t published_total_count = 0;
    std::uint64_t suppressed_total_count = 0;
    std::uint64_t invalidated_total_count = 0;
};

GaussianReadinessTracker::GaussianReadinessTracker()
    : impl_(std::make_unique<Impl>()) {}

GaussianReadinessTracker::~GaussianReadinessTracker() = default;

GaussianReadinessResult GaussianReadinessTracker::record_submission(
    const GaussianReadinessSubmission& submission) {
    if (!valid_identity(submission.owner_id) ||
        submission.owner_generation == 0 ||
        submission.layout_version == 0) {
        return GaussianReadinessResult::invalid_identity;
    }
    if (submission.submission_id == 0 ||
        submission.submission_id < impl_->last_submission_id) {
        return GaussianReadinessResult::invalid_submission_id;
    }
    const auto key =
        Impl::key_of(submission.owner_id, submission.owner_generation);
    if (impl_->records.find(key) != impl_->records.end() ||
        impl_->resolved.find(key) != impl_->resolved.end()) {
        return GaussianReadinessResult::duplicate_submission;
    }
    Impl::SubmissionRecord record;
    record.submission = submission;
    impl_->records.emplace(key, std::move(record));
    impl_->last_submission_id = submission.submission_id;
    return GaussianReadinessResult::accepted;
}

GaussianReadinessResult GaussianReadinessTracker::invalidate(
    std::string_view owner_id,
    std::uint64_t owner_generation) {
    if (!valid_identity(owner_id) || owner_generation == 0) {
        return GaussianReadinessResult::invalid_identity;
    }
    const auto key = Impl::key_of(owner_id, owner_generation);
    const auto iterator = impl_->records.find(key);
    if (iterator == impl_->records.end()) {
        const auto resolved = impl_->resolved.find(key);
        if (resolved != impl_->resolved.end()) {
            return resolved->second
                ? GaussianReadinessResult::already_published
                : GaussianReadinessResult::accepted;
        }
        return GaussianReadinessResult::unknown_submission;
    }
    Impl::SubmissionRecord& record = iterator->second;
    if (record.invalidated) {
        // Logical cancellation is idempotent and counted once.
        return GaussianReadinessResult::accepted;
    }
    record.invalidated = true;
    ++impl_->invalidated_total_count;
    return GaussianReadinessResult::accepted;
}

std::uint64_t GaussianReadinessTracker::invalidate_all() {
    std::uint64_t invalidated = 0;
    for (auto& [key, record] : impl_->records) {
        if (record.invalidated) {
            continue;
        }
        record.invalidated = true;
        ++impl_->invalidated_total_count;
        ++invalidated;
    }
    return invalidated;
}

GaussianReadinessPollResult GaussianReadinessTracker::complete_up_to(
    std::uint64_t completed_submission_id) {
    GaussianReadinessPollResult poll;
    if (completed_submission_id == 0 ||
        completed_submission_id < impl_->completion_watermark) {
        poll.result = GaussianReadinessResult::invalid_submission_id;
        return poll;
    }
    impl_->completion_watermark = completed_submission_id;

    for (auto iterator = impl_->records.begin();
         iterator != impl_->records.end();) {
        const auto& key = iterator->first;
        Impl::SubmissionRecord& record = iterator->second;
        if (record.submission.submission_id > completed_submission_id) {
            ++iterator;
            continue;
        }
        if (record.invalidated) {
            // Stale generations retire physically but never publish.
            ++impl_->suppressed_total_count;
            impl_->remember_resolved(key, false);
            iterator = impl_->records.erase(iterator);
            continue;
        }
        ++impl_->published_total_count;
        GaussianReadinessPublication publication;
        publication.owner_id = record.submission.owner_id;
        publication.owner_generation = record.submission.owner_generation;
        publication.layout_version = record.submission.layout_version;
        publication.submission_id = record.submission.submission_id;
        poll.publications.push_back(std::move(publication));
        impl_->remember_resolved(key, true);
        iterator = impl_->records.erase(iterator);
    }
    std::sort(
        poll.publications.begin(),
        poll.publications.end(),
        [](const GaussianReadinessPublication& left,
           const GaussianReadinessPublication& right) {
            if (left.submission_id != right.submission_id) {
                return left.submission_id < right.submission_id;
            }
            if (left.owner_id != right.owner_id) {
                return left.owner_id < right.owner_id;
            }
            return left.owner_generation < right.owner_generation;
        });
    poll.result = GaussianReadinessResult::accepted;
    return poll;
}

GaussianReadinessSnapshot GaussianReadinessTracker::snapshot()
    const noexcept {
    GaussianReadinessSnapshot state;
    state.retained_record_count = impl_->records.size();
    state.pending_submissions = impl_->records.size();
    state.resolved_history_count = impl_->resolved.size();
    state.published_total_count = impl_->published_total_count;
    state.suppressed_total_count = impl_->suppressed_total_count;
    state.invalidated_total_count = impl_->invalidated_total_count;
    state.completion_watermark = impl_->completion_watermark;
    state.last_submission_id = impl_->last_submission_id;
    return state;
}

bool GaussianReadinessTracker::empty() const noexcept {
    return snapshot().pending_submissions == 0;
}

std::string_view gaussian_readiness_result_name(
    GaussianReadinessResult result) noexcept {
    switch (result) {
        case GaussianReadinessResult::accepted:
            return "ACCEPTED";
        case GaussianReadinessResult::invalid_identity:
            return "INVALID_IDENTITY";
        case GaussianReadinessResult::invalid_submission_id:
            return "INVALID_SUBMISSION_ID";
        case GaussianReadinessResult::duplicate_submission:
            return "DUPLICATE_SUBMISSION";
        case GaussianReadinessResult::unknown_submission:
            return "UNKNOWN_SUBMISSION";
        case GaussianReadinessResult::already_published:
            return "ALREADY_PUBLISHED";
    }
    return "UNKNOWN";
}

} // namespace gdspatial::gaussian
