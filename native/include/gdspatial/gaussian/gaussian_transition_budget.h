#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

enum class GaussianTransitionBudgetResult : std::uint8_t {
    accepted,
    committed,
    retirement_started,
    released,
    budget_exceeded,
    invalid_plan,
    invalid_transition,
    arithmetic_overflow,
};

enum class GaussianTransitionBudgetCategory : std::uint8_t {
    retained_active_pages,
    other_non_transition_resident_pages,
    existing_per_view_workspace,
    incoming_replacement_pages,
    upload_staging_peak,
    pending_retirement_bytes,
    incremental_per_view_transition_workspace,
    transition_alignment_and_metadata,
};

enum class GaussianTransitionBudgetStage : std::uint8_t {
    baseline,
    reserved,
    pre_switch,
    post_switch,
    settled,
    closed,
};

struct GaussianTransitionOwnedBytes final {
    std::string identity;
    std::uint64_t bytes = 0;
};

struct GaussianTransitionBudgetMeasurement final {
    GaussianTransitionOwnedBytes retained_active_page;
    std::vector<GaussianTransitionOwnedBytes>
        other_non_transition_resident_pages;
    GaussianTransitionOwnedBytes outgoing_per_view_workspace;
    std::vector<GaussianTransitionOwnedBytes> existing_per_view_workspaces;
    std::vector<GaussianTransitionOwnedBytes>
        replacement_per_view_workspaces;
    GaussianTransitionOwnedBytes incoming_replacement_page;
    std::uint64_t incoming_replacement_aligned_bytes = 0;
    GaussianTransitionOwnedBytes upload_staging;
    std::vector<GaussianTransitionOwnedBytes>
        incremental_per_view_transition_workspaces;
    GaussianTransitionOwnedBytes transition_metadata;
};

struct GaussianTransitionBudgetEntry final {
    std::string identity;
    GaussianTransitionBudgetCategory category =
        GaussianTransitionBudgetCategory::retained_active_pages;
    std::uint64_t bytes = 0;
};

struct GaussianTransitionBudgetStageSnapshot final {
    GaussianTransitionBudgetStage stage =
        GaussianTransitionBudgetStage::baseline;
    std::vector<GaussianTransitionBudgetEntry> entries;
    std::uint64_t retained_active_pages = 0;
    std::uint64_t other_non_transition_resident_pages = 0;
    std::uint64_t existing_per_view_workspace = 0;
    std::uint64_t incoming_replacement_pages = 0;
    std::uint64_t upload_staging_peak = 0;
    std::uint64_t pending_retirement_bytes = 0;
    std::uint64_t incremental_per_view_transition_workspace = 0;
    std::uint64_t transition_alignment_and_metadata = 0;
    std::uint64_t steady_committed = 0;
    std::uint64_t transition_delta = 0;
    std::uint64_t required_peak = 0;
    std::uint64_t world_bytes = 0;
    std::uint64_t view_bytes = 0;
    bool mutually_exclusive = false;
};

struct GaussianTransitionBudgetPlan final {
    GaussianTransitionBudgetResult result =
        GaussianTransitionBudgetResult::invalid_plan;
    GaussianTransitionBudgetStageSnapshot baseline;
    GaussianTransitionBudgetStageSnapshot pre_switch;
    GaussianTransitionBudgetStageSnapshot post_switch;
    GaussianTransitionBudgetStageSnapshot settled;
    std::uint64_t required_device_peak = 0;
    std::uint64_t required_transition_reserve = 0;

    [[nodiscard]] bool valid() const;
};

struct GaussianTransitionBudgetConfig final {
    std::uint64_t total_device_budget = 0;
    std::uint64_t transition_reserve_limit = 0;
};

struct GaussianTransitionBudgetLedgerSnapshot final {
    GaussianTransitionBudgetStage stage =
        GaussianTransitionBudgetStage::baseline;
    std::uint64_t configured_total_device_budget = 0;
    std::uint64_t configured_transition_reserve_limit = 0;
    std::uint64_t reserved_bytes = 0;
    std::uint64_t committed_bytes = 0;
    std::uint64_t pending_retirement_bytes = 0;
    std::uint64_t device_bytes = 0;
    std::uint64_t world_reserved_bytes = 0;
    std::uint64_t world_committed_bytes = 0;
    std::uint64_t world_pending_retirement_bytes = 0;
    std::uint64_t view_reserved_bytes = 0;
    std::uint64_t view_committed_bytes = 0;
    std::uint64_t view_pending_retirement_bytes = 0;
    std::uint64_t current_transition_delta = 0;
    std::uint64_t peak_device_bytes = 0;
    std::uint64_t peak_transition_delta_bytes = 0;
    std::uint64_t active_transitions = 0;
};

[[nodiscard]] GaussianTransitionBudgetPlan
build_gaussian_transition_budget_plan(
    const GaussianTransitionBudgetMeasurement& measurement);

// Internal production ledger for one atomic selected-set replacement.
// Multi-transition device aggregation is layered above this ledger; this type
// owns no GPU allocation and performs admission before the caller allocates.
class GaussianTransitionBudgetLedger final {
public:
    GaussianTransitionBudgetLedger(GaussianTransitionBudgetConfig config,
                                   GaussianTransitionBudgetPlan plan);

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] GaussianTransitionBudgetResult begin_transition();
    [[nodiscard]] GaussianTransitionBudgetResult commit_pre_switch();
    [[nodiscard]] GaussianTransitionBudgetResult commit_frame_boundary();
    [[nodiscard]] GaussianTransitionBudgetResult finish_retirement();
    [[nodiscard]] GaussianTransitionBudgetResult cancel_transition();
    [[nodiscard]] GaussianTransitionBudgetResult close();
    [[nodiscard]] GaussianTransitionBudgetLedgerSnapshot
    snapshot() const noexcept;
    [[nodiscard]] const GaussianTransitionBudgetStageSnapshot&
    current_stage_snapshot() const noexcept;

private:
    void update_peaks() noexcept;

    GaussianTransitionBudgetConfig config_;
    GaussianTransitionBudgetPlan plan_;
    GaussianTransitionBudgetStage stage_ =
        GaussianTransitionBudgetStage::baseline;
    bool valid_ = false;
    std::uint64_t peak_device_bytes_ = 0;
    std::uint64_t peak_transition_delta_bytes_ = 0;
};

[[nodiscard]] std::string_view gaussian_transition_budget_result_name(
    GaussianTransitionBudgetResult result) noexcept;
[[nodiscard]] std::string_view gaussian_transition_budget_category_name(
    GaussianTransitionBudgetCategory category) noexcept;
[[nodiscard]] std::string_view gaussian_transition_budget_stage_name(
    GaussianTransitionBudgetStage stage) noexcept;

} // namespace gdspatial::gaussian
