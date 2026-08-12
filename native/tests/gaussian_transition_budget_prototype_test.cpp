#include <gdspatial/experimental/gaussian_residency_prototype.h>
#include <gdspatial/experimental/gaussian_transition_budget_prototype.h>

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>

namespace {

using namespace gdspatial::experimental;

constexpr std::uint64_t kPageAUnalignedBytes = 12'228'480;
constexpr std::uint64_t kPageAAlignedBytes = 12'228'608;
constexpr std::uint64_t kPageBBytes = 3'840;
constexpr std::uint64_t kViewAWorkspaceBytes = 409'600;
constexpr std::uint64_t kViewBWorkspaceBytes = 921'600;
constexpr std::uint64_t kOverlapPairBytesPerView = 2'048;
constexpr std::uint64_t kTransitionMetadataBytes = 32;
constexpr std::uint64_t kWorldQuotaBytes = 20'000'000;
constexpr std::uint64_t kSteadyPreSwitchBytes = 13'559'808;
constexpr std::uint64_t kTransitionPreSwitchBytes = 11'808;
constexpr std::uint64_t kRequiredDevicePeakBytes = 13'571'616;
constexpr std::uint64_t kSteadyPostSwitchBytes = 1'335'040;
constexpr std::uint64_t kTransitionPostSwitchBytes = 12'228'608;
constexpr std::uint64_t kPostSwitchDeviceBytes = 13'563'648;

class CheckContext final {
public:
    void expect(bool condition, std::string label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] std::uint64_t checks() const noexcept { return checks_; }

    [[nodiscard]] bool ok() const noexcept { return failures_ == 0; }

private:
    std::uint64_t checks_ = 0;
    std::uint64_t failures_ = 0;
};

[[nodiscard]] bool accepted(GaussianResidencyPrototypeError result) {
    return result == GaussianResidencyPrototypeError::accepted;
}

[[nodiscard]] GaussianTransitionBudgetMeasurement measurement() {
    return {
        {"page-a.allocation", kPageAAlignedBytes},
        {},
        {
            {"view-a.workspace", kViewAWorkspaceBytes},
            {"view-b.workspace", kViewBWorkspaceBytes},
        },
        {"page-b", kPageBBytes},
        kPageBBytes,
        {"page-b.upload-staging", kPageBBytes},
        {
            {"view-a.transition-overlap-pairs", kOverlapPairBytesPerView},
            {"view-b.transition-overlap-pairs", kOverlapPairBytesPerView},
        },
        {"page-b.metadata", kTransitionMetadataBytes},
    };
}

[[nodiscard]] GaussianPrototypePageDefinition page_a_definition() {
    return {
        "page-a",
        "150f080698b476d2ad54433f722d66258f25a7d73d6a87d48ef2f2c43f50d3a4",
        kPageAUnalignedBytes,
        kPageAAlignedBytes,
    };
}

[[nodiscard]] GaussianPrototypePageDefinition page_b_definition() {
    return {
        "page-b",
        "17d79312d4a7a3cea8fc2168d35939e8350ad7bc39e3dcfefe58089571be3898",
        kPageBBytes,
        kPageBBytes,
    };
}

[[nodiscard]] bool stage_has_unique_identities(
    const GaussianTransitionBudgetStageSnapshot& stage) {
    std::unordered_set<std::string> identities;
    for (const auto& entry : stage.entries) {
        if (!identities.insert(entry.identity).second) {
            return false;
        }
    }
    return identities.size() == stage.entries.size();
}

[[nodiscard]] bool
same_ledger_snapshot(const GaussianTransitionBudgetLedgerSnapshot& left,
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
           left.world_reserved_bytes == right.world_reserved_bytes &&
           left.world_committed_bytes == right.world_committed_bytes &&
           left.world_pending_retirement_bytes ==
               right.world_pending_retirement_bytes &&
           left.view_reserved_bytes == right.view_reserved_bytes &&
           left.view_committed_bytes == right.view_committed_bytes &&
           left.view_pending_retirement_bytes ==
               right.view_pending_retirement_bytes &&
           left.current_transition_delta == right.current_transition_delta &&
           left.peak_device_bytes == right.peak_device_bytes &&
           left.peak_transition_delta_bytes ==
               right.peak_transition_delta_bytes &&
           left.active_transitions == right.active_transitions;
}

struct ArenaFixture final {
    GaussianResidencyPrototypeRegistry registry;
    std::shared_ptr<GaussianDeviceResidencyPrototype> arena;
    std::shared_ptr<const GaussianPrototypePageHandle> page_a;
};

[[nodiscard]] ArenaFixture create_retained_a(CheckContext& check) {
    ArenaFixture fixture;
    fixture.arena = fixture.registry.acquire_device("rd-budget-fixture");
    check.expect(fixture.arena &&
                     accepted(fixture.arena->register_world(
                         "world-a", kWorldQuotaBytes)) &&
                     accepted(fixture.arena->register_view(
                         "view-a", "world-a", kViewAWorkspaceBytes)) &&
                     accepted(fixture.arena->register_view(
                         "view-b", "world-a", kViewBWorkspaceBytes)),
                 "baseline world and two view workspaces register");

    const GaussianPrototypeAdmissionResult admission =
        fixture.arena->admit_page(page_a_definition());
    fixture.page_a = admission.handle;
    check.expect(admission.accepted() && admission.uploaded &&
                     admission.upload_bytes == kPageAUnalignedBytes &&
                     accepted(fixture.arena->add_world_reference(
                         "world-a", fixture.page_a)) &&
                     accepted(fixture.arena->add_view_reference(
                         "view-a", fixture.page_a)) &&
                     accepted(fixture.arena->add_view_reference(
                         "view-b", fixture.page_a)),
                 "Page A is the retained usable set");
    return fixture;
}

void teardown_retained_a(CheckContext& check, ArenaFixture& fixture) {
    check.expect(accepted(fixture.arena->remove_view_reference(
                     "view-a", fixture.page_a)) &&
                     accepted(fixture.arena->remove_view_reference(
                         "view-b", fixture.page_a)) &&
                     accepted(fixture.arena->remove_world_reference(
                         "world-a", fixture.page_a)),
                 "negative-case Page A references release");
    check.expect(accepted(fixture.arena->remove_view("view-a")) &&
                     accepted(fixture.arena->remove_view("view-b")) &&
                     accepted(fixture.arena->remove_world("world-a")) &&
                     accepted(fixture.arena->acknowledge_prototype_retirement(
                         fixture.page_a)) &&
                     fixture.arena->empty() &&
                     accepted(fixture.registry.release_empty_device(
                         "rd-budget-fixture")),
                 "negative-case arena returns to zero");
}

void verify_rejected_boundary(CheckContext& check,
                              const GaussianTransitionBudgetPlan& plan,
                              GaussianTransitionBudgetConfig config,
                              std::string_view boundary_name) {
    ArenaFixture fixture = create_retained_a(check);
    GaussianTransitionBudgetLedger ledger(config, plan);
    const GaussianTransitionBudgetLedgerSnapshot before = ledger.snapshot();
    const GaussianPrototypeDeviceSnapshot arena_before =
        fixture.arena->snapshot();

    const GaussianTransitionBudgetResult result = ledger.begin_transition();
    const GaussianTransitionBudgetLedgerSnapshot after = ledger.snapshot();
    const GaussianPrototypeDeviceSnapshot arena_after =
        fixture.arena->snapshot();
    const GaussianPrototypePageSnapshot retained =
        fixture.arena->page_snapshot("page-a");
    const GaussianPrototypePageSnapshot replacement =
        fixture.arena->page_snapshot("page-b");

    check.expect(result == GaussianTransitionBudgetResult::budget_exceeded &&
                     gaussian_transition_budget_result_name(result) ==
                         "BUDGET_EXCEEDED",
                 std::string(boundary_name) +
                     " returns stable pre-allocation BUDGET_EXCEEDED");
    check.expect(same_ledger_snapshot(before, after) &&
                     after.reserved_bytes == 0 && after.active_transitions == 0,
                 std::string(boundary_name) +
                     " reconciles temporary reservations to pre-request");
    check.expect(arena_before.allocation_count ==
                         arena_after.allocation_count &&
                     arena_before.upload_count == arena_after.upload_count &&
                     arena_before.metadata_update_count ==
                         arena_after.metadata_update_count &&
                     !replacement.found,
                 std::string(boundary_name) +
                     " performs no Page B allocation, upload, or publication");
    check.expect(retained.found &&
                     retained.state == GaussianPrototypePageState::active &&
                     retained.world_reference_count == 1 &&
                     retained.view_reference_count == 2,
                 std::string(boundary_name) + " leaves Page A usable");

    teardown_retained_a(check, fixture);
    check.expect(ledger.close() == GaussianTransitionBudgetResult::released &&
                     ledger.snapshot().device_bytes == 0,
                 std::string(boundary_name) +
                     " ledger closes after arena teardown");
}

} // namespace

int main() {
    CheckContext check;
    const GaussianTransitionBudgetPlan plan =
        build_gaussian_transition_budget_plan(measurement());
    check.expect(plan.valid() &&
                     plan.result == GaussianTransitionBudgetResult::accepted,
                 "measured transition plan is valid");
    check.expect(plan.baseline.steady_committed == kSteadyPreSwitchBytes &&
                     plan.baseline.transition_delta == 0 &&
                     plan.baseline.required_peak == kSteadyPreSwitchBytes,
                 "baseline contains Page A and existing view workspaces only");
    check.expect(
        plan.pre_switch.retained_active_pages == kPageAAlignedBytes &&
            plan.pre_switch.existing_per_view_workspace ==
                kViewAWorkspaceBytes + kViewBWorkspaceBytes &&
            plan.pre_switch.incoming_replacement_pages == kPageBBytes &&
            plan.pre_switch.upload_staging_peak == kPageBBytes &&
            plan.pre_switch.pending_retirement_bytes == 0 &&
            plan.pre_switch.incremental_per_view_transition_workspace ==
                kOverlapPairBytesPerView * 2 &&
            plan.pre_switch.transition_alignment_and_metadata ==
                kTransitionMetadataBytes &&
            plan.pre_switch.steady_committed == kSteadyPreSwitchBytes &&
            plan.pre_switch.transition_delta == kTransitionPreSwitchBytes &&
            plan.pre_switch.required_peak == kRequiredDevicePeakBytes,
        "pre-switch categories match measured physical bytes");
    check.expect(
        plan.post_switch.retained_active_pages == kPageBBytes &&
            plan.post_switch.pending_retirement_bytes == kPageAAlignedBytes &&
            plan.post_switch.steady_committed == kSteadyPostSwitchBytes &&
            plan.post_switch.transition_delta == kTransitionPostSwitchBytes &&
            plan.post_switch.required_peak == kPostSwitchDeviceBytes,
        "frame-boundary stage moves A out of active before pending");
    check.expect(plan.settled.steady_committed == kSteadyPostSwitchBytes &&
                     plan.settled.transition_delta == 0 &&
                     plan.settled.required_peak == kSteadyPostSwitchBytes,
                 "settled stage retains B and existing workspaces only");
    check.expect(plan.required_device_peak == kRequiredDevicePeakBytes &&
                     plan.required_transition_reserve ==
                         kTransitionPostSwitchBytes,
                 "device and transition ceilings use independent stage maxima");
    check.expect(plan.baseline.mutually_exclusive &&
                     plan.pre_switch.mutually_exclusive &&
                     plan.post_switch.mutually_exclusive &&
                     plan.settled.mutually_exclusive &&
                     stage_has_unique_identities(plan.baseline) &&
                     stage_has_unique_identities(plan.pre_switch) &&
                     stage_has_unique_identities(plan.post_switch) &&
                     stage_has_unique_identities(plan.settled),
                 "each stage assigns every identity to exactly one category");
    check.expect(plan.pre_switch.world_bytes == 12'236'320 &&
                     plan.pre_switch.view_bytes == 1'335'296 &&
                     plan.pre_switch.world_bytes + plan.pre_switch.view_bytes ==
                         plan.pre_switch.required_peak,
                 "world and view owner counters close to device bytes");

    GaussianTransitionBudgetMeasurement duplicate = measurement();
    duplicate.incremental_per_view_transition_workspaces[0].identity =
        "view-a.workspace";
    GaussianTransitionBudgetPlan tampered = plan;
    --tampered.required_device_peak;
    check.expect(
        !build_gaussian_transition_budget_plan(duplicate).valid() &&
            !tampered.valid() &&
            !GaussianTransitionBudgetLedger(
                 {plan.required_device_peak, plan.required_transition_reserve},
                 tampered)
                 .valid(),
        "duplicate identities and tampered peak plans are rejected");

    ArenaFixture fixture = create_retained_a(check);
    GaussianTransitionBudgetLedger exact(
        {plan.required_device_peak, plan.required_transition_reserve}, plan);
    const GaussianTransitionBudgetLedgerSnapshot baseline = exact.snapshot();
    check.expect(exact.valid() &&
                     baseline.committed_bytes == kSteadyPreSwitchBytes &&
                     baseline.reserved_bytes == 0 &&
                     baseline.pending_retirement_bytes == 0 &&
                     baseline.device_bytes == kSteadyPreSwitchBytes &&
                     baseline.world_committed_bytes == kPageAAlignedBytes &&
                     baseline.view_committed_bytes ==
                         kViewAWorkspaceBytes + kViewBWorkspaceBytes,
                 "exact gate starts from measured committed baseline");
    check.expect(!fixture.arena->page_snapshot("page-b").found &&
                     exact.begin_transition() ==
                         GaussianTransitionBudgetResult::accepted,
                 "exact limits admit before Page B allocation");

    const GaussianTransitionBudgetLedgerSnapshot reserved = exact.snapshot();
    check.expect(
        reserved.stage == GaussianTransitionBudgetStage::reserved &&
            reserved.reserved_bytes == kTransitionPreSwitchBytes &&
            reserved.committed_bytes == kSteadyPreSwitchBytes &&
            reserved.device_bytes == kRequiredDevicePeakBytes &&
            reserved.world_reserved_bytes == 7'712 &&
            reserved.view_reserved_bytes == 4'096 &&
            reserved.world_committed_bytes == kPageAAlignedBytes &&
            reserved.view_committed_bytes ==
                kViewAWorkspaceBytes + kViewBWorkspaceBytes &&
            reserved.active_transitions == 1,
        "reservation counters are owner-complete without reserve double-count");

    const GaussianPrototypeAdmissionResult page_b_admission =
        fixture.arena->admit_page(page_b_definition());
    const auto page_b = page_b_admission.handle;
    check.expect(
        page_b_admission.accepted() && page_b_admission.uploaded &&
            page_b_admission.upload_bytes == kPageBBytes &&
            exact.commit_pre_switch() ==
                GaussianTransitionBudgetResult::committed,
        "Page B allocates only after admission and commits pre-switch");

    const GaussianTransitionBudgetLedgerSnapshot pre_switch = exact.snapshot();
    const GaussianPrototypePageSnapshot retained_before_ready =
        fixture.arena->page_snapshot("page-a");
    const GaussianPrototypePageSnapshot replacement_before_ready =
        fixture.arena->page_snapshot("page-b");
    check.expect(
        retained_before_ready.found &&
            retained_before_ready.state == GaussianPrototypePageState::active &&
            retained_before_ready.world_reference_count == 1 &&
            retained_before_ready.view_reference_count == 2 &&
            replacement_before_ready.found &&
            replacement_before_ready.world_reference_count == 0 &&
            replacement_before_ready.view_reference_count == 0,
        "A remains published while admitted B is not yet render-ready");
    check.expect(pre_switch.reserved_bytes == 0 &&
                     pre_switch.committed_bytes == kRequiredDevicePeakBytes &&
                     pre_switch.pending_retirement_bytes == 0 &&
                     pre_switch.device_bytes == kRequiredDevicePeakBytes &&
                     pre_switch.peak_device_bytes == kRequiredDevicePeakBytes,
                 "pre-switch commit reaches the exact device peak");

    const bool page_b_render_ready = true;
    check.expect(page_b_render_ready,
                 "accepted completion marks B render-ready before publication");
    check.expect(
        accepted(
            fixture.arena->remove_view_reference("view-a", fixture.page_a)) &&
            accepted(fixture.arena->remove_view_reference("view-b",
                                                          fixture.page_a)) &&
            accepted(fixture.arena->remove_world_reference("world-a",
                                                           fixture.page_a)) &&
            accepted(fixture.arena->add_world_reference("world-a", page_b)) &&
            accepted(fixture.arena->add_view_reference("view-a", page_b)) &&
            accepted(fixture.arena->add_view_reference("view-b", page_b)) &&
            accepted(fixture.arena->publish_active_page_metadata({page_b})) &&
            exact.commit_frame_boundary() ==
                GaussianTransitionBudgetResult::retirement_started,
        "frame-boundary switch moves A out of active and publishes B");

    const GaussianPrototypePageSnapshot page_a_pending =
        fixture.arena->page_snapshot("page-a");
    const GaussianPrototypePageSnapshot page_b_active =
        fixture.arena->page_snapshot("page-b");
    const GaussianPrototypeDeviceSnapshot arena_post_switch =
        fixture.arena->snapshot();
    const GaussianTransitionBudgetLedgerSnapshot post_switch = exact.snapshot();
    check.expect(
        page_a_pending.found &&
            page_a_pending.state ==
                GaussianPrototypePageState::pending_retirement &&
            page_b_active.found &&
            page_b_active.state == GaussianPrototypePageState::active &&
            arena_post_switch.active_physical_bytes == kPageBBytes &&
            arena_post_switch.pending_retirement_bytes == kPageAAlignedBytes,
        "residency arena matches mutually exclusive post-switch pages");
    check.expect(
        post_switch.committed_bytes == kSteadyPostSwitchBytes &&
            post_switch.pending_retirement_bytes ==
                kTransitionPostSwitchBytes &&
            post_switch.device_bytes == kPostSwitchDeviceBytes &&
            post_switch.world_committed_bytes == kPageBBytes &&
            post_switch.world_pending_retirement_bytes == kPageAAlignedBytes &&
            post_switch.view_committed_bytes ==
                kViewAWorkspaceBytes + kViewBWorkspaceBytes &&
            post_switch.peak_transition_delta_bytes ==
                kTransitionPostSwitchBytes,
        "pending-retirement, device, world, view, and peak counters close");

    check.expect(accepted(fixture.arena->acknowledge_prototype_retirement(
                     fixture.page_a)) &&
                     exact.finish_retirement() ==
                         GaussianTransitionBudgetResult::released,
                 "A storage releases only after retirement completion");
    const GaussianTransitionBudgetLedgerSnapshot settled = exact.snapshot();
    check.expect(
        settled.stage == GaussianTransitionBudgetStage::settled &&
            settled.committed_bytes == kSteadyPostSwitchBytes &&
            settled.pending_retirement_bytes == 0 &&
            settled.device_bytes == kSteadyPostSwitchBytes &&
            settled.peak_device_bytes == kRequiredDevicePeakBytes &&
            settled.peak_transition_delta_bytes == kTransitionPostSwitchBytes &&
            settled.active_transitions == 0,
        "settled counters preserve measured peaks and release transition");

    check.expect(
        accepted(fixture.arena->remove_view_reference("view-a", page_b)) &&
            accepted(fixture.arena->remove_view_reference("view-b", page_b)) &&
            accepted(
                fixture.arena->remove_world_reference("world-a", page_b)) &&
            accepted(fixture.arena->remove_view("view-a")) &&
            accepted(fixture.arena->remove_view("view-b")) &&
            accepted(fixture.arena->remove_world("world-a")) &&
            accepted(fixture.arena->acknowledge_prototype_retirement(page_b)) &&
            fixture.arena->empty() &&
            accepted(
                fixture.registry.release_empty_device("rd-budget-fixture")),
        "exact arena teardown returns all residency counters to zero");
    check.expect(exact.close() == GaussianTransitionBudgetResult::released,
                 "exact ledger closes");
    const GaussianTransitionBudgetLedgerSnapshot closed = exact.snapshot();
    check.expect(
        closed.configured_total_device_budget == kRequiredDevicePeakBytes &&
            closed.configured_transition_reserve_limit ==
                kTransitionPostSwitchBytes &&
            closed.reserved_bytes == 0 && closed.committed_bytes == 0 &&
            closed.pending_retirement_bytes == 0 && closed.device_bytes == 0 &&
            closed.world_reserved_bytes == 0 &&
            closed.world_committed_bytes == 0 &&
            closed.world_pending_retirement_bytes == 0 &&
            closed.view_reserved_bytes == 0 &&
            closed.view_committed_bytes == 0 &&
            closed.view_pending_retirement_bytes == 0 &&
            closed.active_transitions == 0 &&
            closed.peak_device_bytes == kRequiredDevicePeakBytes &&
            closed.peak_transition_delta_bytes == kTransitionPostSwitchBytes,
        "configured limits persist while all live counters close to zero");

    verify_rejected_boundary(
        check, plan,
        {plan.required_device_peak - 1, plan.required_transition_reserve},
        "total budget minus one byte");
    verify_rejected_boundary(
        check, plan,
        {plan.required_device_peak, plan.required_transition_reserve - 1},
        "transition reserve minus one byte");

    if (!check.ok()) {
        return EXIT_FAILURE;
    }
    std::cout << "Gaussian transition budget spike: PASS (" << check.checks()
              << " checks; required_device_peak=" << plan.required_device_peak
              << "; required_transition_reserve="
              << plan.required_transition_reserve
              << "; exact_admission=1; total_minus_one=BUDGET_EXCEEDED"
              << "; reserve_minus_one=BUDGET_EXCEEDED"
              << "; final_device_bytes=0)\n";
    return EXIT_SUCCESS;
}
