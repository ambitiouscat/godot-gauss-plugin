#pragma once

#include <gdspatial/gaussian/gaussian_device_arena.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

enum class GaussianReadinessResult : std::uint8_t {
    accepted,
    invalid_identity,
    invalid_submission_id,
    duplicate_submission,
    unknown_submission,
    already_published,
};

// One readiness message as carried across the main/render queues: owner,
// generation, layout version and submission id travel together.
struct GaussianReadinessSubmission final {
    std::string owner_id;
    std::uint64_t owner_generation = 0;
    std::uint32_t layout_version = 0;
    std::uint64_t submission_id = 0;
};

struct GaussianReadinessPublication final {
    std::string owner_id;
    std::uint64_t owner_generation = 0;
    std::uint32_t layout_version = 0;
    std::uint64_t submission_id = 0;
};

struct GaussianReadinessPollResult final {
    GaussianReadinessResult result =
        GaussianReadinessResult::invalid_submission_id;
    std::vector<GaussianReadinessPublication> publications;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianReadinessSnapshot final {
    std::uint64_t pending_submissions = 0;
    // Diagnostic live-storage gauge. Resolved publications and suppressed
    // generations must not accumulate in the tracker.
    std::uint64_t retained_record_count = 0;
    // A bounded recent-history tombstone set preserves duplicate-generation
    // and already-published diagnostics without retaining every completed
    // owner forever.
    std::uint64_t resolved_history_count = 0;
    std::uint64_t published_total_count = 0;
    std::uint64_t suppressed_total_count = 0;
    std::uint64_t invalidated_total_count = 0;
    std::uint64_t completion_watermark = 0;
    std::uint64_t last_submission_id = 0;
};

// Render-ready publication gate: a submission publishes only after the GPU
// completion watermark covers its submission id while its owner generation
// is still valid. Multiple owners may share one RenderingDevice frame
// submission id; frame ids themselves never regress. Invalidated generations
// are suppressed permanently; stale completions may retire physically but
// never publish.
class GaussianReadinessTracker final {
public:
    GaussianReadinessTracker();
    ~GaussianReadinessTracker();

    GaussianReadinessTracker(const GaussianReadinessTracker&) = delete;
    GaussianReadinessTracker& operator=(const GaussianReadinessTracker&) =
        delete;
    GaussianReadinessTracker(GaussianReadinessTracker&&) = delete;
    GaussianReadinessTracker& operator=(GaussianReadinessTracker&&) = delete;

    [[nodiscard]] GaussianReadinessResult record_submission(
        const GaussianReadinessSubmission& submission);
    [[nodiscard]] GaussianReadinessResult invalidate(
        std::string_view owner_id,
        std::uint64_t owner_generation);
    // Shutdown primitive: invalidates every pending generation; each is
    // suppressed at the next completion poll instead of publishing.
    [[nodiscard]] std::uint64_t invalidate_all();
    [[nodiscard]] GaussianReadinessPollResult complete_up_to(
        std::uint64_t completed_submission_id);

    [[nodiscard]] GaussianReadinessSnapshot snapshot() const noexcept;
    [[nodiscard]] bool empty() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::string_view gaussian_readiness_result_name(
    GaussianReadinessResult result) noexcept;

} // namespace gdspatial::gaussian
