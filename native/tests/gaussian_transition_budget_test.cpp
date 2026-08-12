#include <gdspatial/gaussian/gaussian_transition_budget.h>

#include <cstdlib>
#include <iostream>
#include <string_view>
#include <unordered_set>

namespace {

using namespace gdspatial::gaussian;

constexpr std::uint64_t kRetainedBytes = 12'228'608;
constexpr std::uint64_t kIncomingBytes = 3'840;
constexpr std::uint64_t kExistingWorkspaceBytes = 1'331'200;
constexpr std::uint64_t kIncrementalWorkspaceBytes = 4'096;
constexpr std::uint64_t kMetadataBytes = 32;
constexpr std::uint64_t kRequiredDevicePeak = 13'571'616;
constexpr std::uint64_t kRequiredTransitionReserve = 12'228'608;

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
            std::cerr << "[gdspatial-gaussian-transition-budget] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-transition-budget] PASS ("
                  << checks_
                  << " checks; production mutually-exclusive ledger; "
                     "total/reserve ceilings independent)\n";
        return EXIT_SUCCESS;
    }

private:
    std::uint64_t checks_ = 0;
    std::uint64_t failures_ = 0;
};

[[nodiscard]] GaussianTransitionBudgetMeasurement measurement() {
    GaussianTransitionBudgetMeasurement value;
    value.retained_active_page = {
        "page-a.allocation",
        kRetainedBytes,
    };
    value.outgoing_per_view_workspace = {
        "no-outgoing-view-workspace",
        0,
    };
    value.existing_per_view_workspaces = {
        {"view-a.workspace", 409'600},
        {"view-b.workspace", 921'600},
    };
    value.incoming_replacement_page = {
        "page-b",
        kIncomingBytes,
    };
    value.incoming_replacement_aligned_bytes = kIncomingBytes;
    value.upload_staging = {
        "page-b.upload-staging",
        kIncomingBytes,
    };
    value.incremental_per_view_transition_workspaces = {
        {"view-a.transition-workspace", 2'048},
        {"view-b.transition-workspace", 2'048},
    };
    value.transition_metadata = {
        "page-b.metadata",
        kMetadataBytes,
    };
    return value;
}

[[nodiscard]] bool unique_entries(
    const GaussianTransitionBudgetStageSnapshot& stage) {
    std::unordered_set<std::string> identities;
    for (const auto& entry : stage.entries) {
        if (!identities.insert(entry.identity).second) {
            return false;
        }
    }
    return identities.size() == stage.entries.size();
}

[[nodiscard]] bool same_snapshot(
    const GaussianTransitionBudgetLedgerSnapshot& left,
    const GaussianTransitionBudgetLedgerSnapshot& right) {
    return left.stage == right.stage &&
           left.configured_total_device_budget ==
               right.configured_total_device_budget &&
           left.configured_transition_reserve_limit ==
               right.configured_transition_reserve_limit &&
           left.reserved_bytes == right.reserved_bytes &&
           left.committed_bytes == right.committed_bytes &&
           left.pending_retirement_bytes == right.pending_retirement_bytes &&
           left.device_bytes == right.device_bytes &&
           left.current_transition_delta ==
               right.current_transition_delta &&
           left.active_transitions == right.active_transitions;
}

void test_plan(CheckContext& check,
               const GaussianTransitionBudgetPlan& plan) {
    check.expect(plan.valid(), "production transition plan is valid");
    check.expect(
        plan.baseline.steady_committed ==
                kRetainedBytes + kExistingWorkspaceBytes &&
            plan.baseline.transition_delta == 0,
        "baseline contains retained page and existing workspaces");
    check.expect(
        plan.pre_switch.retained_active_pages == kRetainedBytes &&
            plan.pre_switch.existing_per_view_workspace ==
                kExistingWorkspaceBytes &&
            plan.pre_switch.incoming_replacement_pages == kIncomingBytes &&
            plan.pre_switch.upload_staging_peak == kIncomingBytes &&
            plan.pre_switch.incremental_per_view_transition_workspace ==
                kIncrementalWorkspaceBytes &&
            plan.pre_switch.transition_alignment_and_metadata ==
                kMetadataBytes,
        "pre-switch categories contain each physical byte once");
    check.expect(
        plan.post_switch.retained_active_pages == kIncomingBytes &&
            plan.post_switch.pending_retirement_bytes == kRetainedBytes &&
            plan.settled.pending_retirement_bytes == 0,
        "post-switch moves the retained page into pending retirement");
    check.expect(
        plan.required_device_peak == kRequiredDevicePeak &&
            plan.required_transition_reserve ==
                kRequiredTransitionReserve,
        "device and transition maxima are independent");
    check.expect(
        plan.baseline.mutually_exclusive &&
            plan.pre_switch.mutually_exclusive &&
            plan.post_switch.mutually_exclusive &&
            plan.settled.mutually_exclusive &&
            unique_entries(plan.baseline) &&
            unique_entries(plan.pre_switch) &&
            unique_entries(plan.post_switch) &&
            unique_entries(plan.settled),
        "all stages retain unique mutually-exclusive identities");

    auto duplicate = measurement();
    duplicate.incremental_per_view_transition_workspaces[0].identity =
        "view-a.workspace";
    check.expect(
        !build_gaussian_transition_budget_plan(duplicate).valid(),
        "duplicate physical identity is rejected");
    auto invalid_alignment = measurement();
    invalid_alignment.incoming_replacement_aligned_bytes =
        kIncomingBytes - 1;
    check.expect(
        !build_gaussian_transition_budget_plan(invalid_alignment).valid(),
        "aligned allocation smaller than payload is rejected");
}

void test_exact_lifecycle(CheckContext& check,
                          const GaussianTransitionBudgetPlan& plan) {
    GaussianTransitionBudgetLedger ledger(
        {kRequiredDevicePeak, kRequiredTransitionReserve},
        plan);
    check.expect(ledger.valid(), "exact-boundary ledger is valid");
    check.expect(
        ledger.begin_transition() ==
            GaussianTransitionBudgetResult::accepted,
        "exact total and reserve limits admit");
    auto reserved = ledger.snapshot();
    check.expect(
        reserved.stage == GaussianTransitionBudgetStage::reserved &&
            reserved.reserved_bytes ==
                plan.pre_switch.transition_delta &&
            reserved.committed_bytes ==
                plan.pre_switch.steady_committed &&
            reserved.device_bytes == kRequiredDevicePeak &&
            reserved.active_transitions == 1,
        "reservation exposes exact pre-switch accounting");
    check.expect(
        ledger.commit_pre_switch() ==
            GaussianTransitionBudgetResult::committed,
        "pre-switch commit succeeds");
    check.expect(
        ledger.commit_frame_boundary() ==
            GaussianTransitionBudgetResult::retirement_started,
        "frame-boundary switch begins retirement");
    auto retiring = ledger.snapshot();
    check.expect(
        retiring.stage == GaussianTransitionBudgetStage::post_switch &&
            retiring.pending_retirement_bytes == kRetainedBytes &&
            retiring.current_transition_delta == kRetainedBytes &&
            retiring.active_transitions == 1,
        "retirement bytes remain charged to transition");
    check.expect(
        ledger.finish_retirement() ==
            GaussianTransitionBudgetResult::released,
        "completion releases retirement bytes");
    auto settled = ledger.snapshot();
    check.expect(
        settled.stage == GaussianTransitionBudgetStage::settled &&
            settled.pending_retirement_bytes == 0 &&
            settled.current_transition_delta == 0 &&
            settled.active_transitions == 0,
        "settled transition returns live transition counters to zero");
    check.expect(
        ledger.close() == GaussianTransitionBudgetResult::released,
        "settled ledger closes");
    auto closed = ledger.snapshot();
    check.expect(
        closed.stage == GaussianTransitionBudgetStage::closed &&
            closed.device_bytes == 0 && closed.reserved_bytes == 0 &&
            closed.committed_bytes == 0 &&
            closed.pending_retirement_bytes == 0 &&
            closed.active_transitions == 0 &&
            closed.peak_device_bytes == kRequiredDevicePeak &&
            closed.peak_transition_delta_bytes ==
                kRequiredTransitionReserve,
        "close preserves peaks and clears every live category");
}

void test_independent_rejections(
    CheckContext& check,
    const GaussianTransitionBudgetPlan& plan) {
    GaussianTransitionBudgetLedger total_too_small(
        {kRequiredDevicePeak - 1, kRequiredTransitionReserve},
        plan);
    auto total_before = total_too_small.snapshot();
    check.expect(
        total_too_small.begin_transition() ==
                GaussianTransitionBudgetResult::budget_exceeded &&
            same_snapshot(total_before, total_too_small.snapshot()),
        "total minus one rejects without reserving bytes");

    GaussianTransitionBudgetLedger reserve_too_small(
        {kRequiredDevicePeak, kRequiredTransitionReserve - 1},
        plan);
    auto reserve_before = reserve_too_small.snapshot();
    check.expect(
        reserve_too_small.begin_transition() ==
                GaussianTransitionBudgetResult::budget_exceeded &&
            same_snapshot(reserve_before, reserve_too_small.snapshot()),
        "transition reserve minus one rejects without reserving bytes");

    check.expect(
        gaussian_transition_budget_result_name(
            GaussianTransitionBudgetResult::budget_exceeded) ==
            "BUDGET_EXCEEDED",
        "transition cap uses the documented stable error");
}

void test_pre_switch_cancel(
    CheckContext& check,
    const GaussianTransitionBudgetPlan& plan) {
    GaussianTransitionBudgetLedger ledger(
        {kRequiredDevicePeak, kRequiredTransitionReserve},
        plan);
    check.expect(
        ledger.begin_transition() ==
                GaussianTransitionBudgetResult::accepted &&
            ledger.commit_pre_switch() ==
                GaussianTransitionBudgetResult::committed,
        "cancellation fixture reaches pre-switch");
    check.expect(
        ledger.cancel_transition() ==
            GaussianTransitionBudgetResult::released,
        "pre-switch cancellation releases the reservation");
    const auto cancelled = ledger.snapshot();
    check.expect(
        cancelled.stage == GaussianTransitionBudgetStage::closed &&
            cancelled.device_bytes == 0 &&
            cancelled.reserved_bytes == 0 &&
            cancelled.committed_bytes == 0 &&
            cancelled.pending_retirement_bytes == 0 &&
            cancelled.active_transitions == 0,
        "cancelled transition reconciles every live counter to zero");
}

void test_already_resident_replacement(CheckContext& check) {
    GaussianTransitionBudgetMeasurement resident = measurement();
    resident.other_non_transition_resident_pages = {
        {"page-b.already-resident", kIncomingBytes},
    };
    resident.incoming_replacement_page = {
        "page-b.no-new-allocation",
        0,
    };
    resident.incoming_replacement_aligned_bytes = 0;
    resident.upload_staging = {
        "page-b.no-upload-staging",
        0,
    };
    const GaussianTransitionBudgetPlan plan =
        build_gaussian_transition_budget_plan(resident);
    check.expect(
        plan.valid() &&
            plan.pre_switch.incoming_replacement_pages == 0 &&
            plan.pre_switch.upload_staging_peak == 0 &&
            plan.pre_switch.other_non_transition_resident_pages ==
                kIncomingBytes,
        "already-resident selected pages add no incoming or staging bytes");
    check.expect(
        plan.post_switch.pending_retirement_bytes == kRetainedBytes &&
            plan.required_transition_reserve == kRetainedBytes,
        "already-resident replacement still charges parent retirement");
}

void test_replacement_view_workspace_reclassification(
    CheckContext& check) {
    GaussianTransitionBudgetMeasurement replaced = measurement();
    replaced.existing_per_view_workspaces = {
        {"view-stable.workspace", 1'024},
    };
    replaced.outgoing_per_view_workspace = {
        "view-old.workspace",
        2'048,
    };
    replaced.replacement_per_view_workspaces = {
        {"view-new.workspace", 4'096},
    };
    replaced.incremental_per_view_transition_workspaces.clear();
    const GaussianTransitionBudgetPlan plan =
        build_gaussian_transition_budget_plan(replaced);
    check.expect(
        plan.valid() &&
            plan.baseline.existing_per_view_workspace == 3'072 &&
            plan.pre_switch.existing_per_view_workspace == 3'072 &&
            plan.pre_switch
                    .incremental_per_view_transition_workspace ==
                4'096,
        "pre-switch accounts outgoing and replacement workspaces once");
    check.expect(
        plan.post_switch.existing_per_view_workspace == 5'120 &&
            plan.post_switch
                    .incremental_per_view_transition_workspace ==
                0 &&
            plan.settled.existing_per_view_workspace == 5'120,
        "replacement workspace becomes steady when outgoing workspace leaves");
}

} // namespace

int main() {
    CheckContext check;
    const auto plan =
        build_gaussian_transition_budget_plan(measurement());
    test_plan(check, plan);
    test_exact_lifecycle(check, plan);
    test_independent_rejections(check, plan);
    test_pre_switch_cancel(check, plan);
    test_already_resident_replacement(check);
    test_replacement_view_workspace_reclassification(check);
    return check.finish();
}
