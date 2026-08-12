#include <gdspatial/gaussian/gaussian_transition_budget.h>

#include <algorithm>
#include <limits>
#include <unordered_set>
#include <utility>

namespace gdspatial::gaussian {
namespace {

constexpr std::size_t kMaximumIdentityBytes = 256;

[[nodiscard]] bool checked_add(std::uint64_t left, std::uint64_t right,
                               std::uint64_t& result) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

[[nodiscard]] bool
valid_owned_identity(const GaussianTransitionOwnedBytes& value) noexcept {
    if (value.identity.empty() ||
        value.identity.size() > kMaximumIdentityBytes) {
        return false;
    }
    return std::all_of(
        value.identity.begin(), value.identity.end(), [](char character) {
            const auto byte = static_cast<unsigned char>(character);
            return byte >= 0x21U && byte <= 0x7eU;
        });
}

[[nodiscard]] bool
valid_owned_bytes(const GaussianTransitionOwnedBytes& value) noexcept {
    return value.bytes != 0 && valid_owned_identity(value);
}

[[nodiscard]] bool
valid_optional_owned_bytes(
    const GaussianTransitionOwnedBytes& value) noexcept {
    return valid_owned_identity(value);
}

[[nodiscard]] bool
is_view_category(GaussianTransitionBudgetCategory category) noexcept {
    return category ==
               GaussianTransitionBudgetCategory::existing_per_view_workspace ||
           category == GaussianTransitionBudgetCategory::
                           incremental_per_view_transition_workspace;
}

[[nodiscard]] bool append_entry(GaussianTransitionBudgetStageSnapshot& stage,
                                const GaussianTransitionOwnedBytes& owned,
                                GaussianTransitionBudgetCategory category,
                                std::unordered_set<std::string>& identities) {
    if (!valid_owned_bytes(owned) ||
        !identities.insert(owned.identity).second) {
        return false;
    }
    stage.entries.push_back(
        GaussianTransitionBudgetEntry{owned.identity, category, owned.bytes});
    return true;
}

[[nodiscard]] bool append_optional_entry(
    GaussianTransitionBudgetStageSnapshot& stage,
    const GaussianTransitionOwnedBytes& owned,
    GaussianTransitionBudgetCategory category,
    std::unordered_set<std::string>& identities) {
    if (!valid_optional_owned_bytes(owned)) {
        return false;
    }
    if (owned.bytes == 0) {
        return true;
    }
    return append_entry(stage, owned, category, identities);
}

[[nodiscard]] bool
append_entries(GaussianTransitionBudgetStageSnapshot& stage,
               const std::vector<GaussianTransitionOwnedBytes>& values,
               GaussianTransitionBudgetCategory category,
               std::unordered_set<std::string>& identities) {
    return std::all_of(values.begin(), values.end(),
                       [&stage, category, &identities](const auto& value) {
                           return append_entry(stage, value, category,
                                               identities);
                       });
}

[[nodiscard]] bool
finalize_stage(GaussianTransitionBudgetStageSnapshot& stage) {
    for (const GaussianTransitionBudgetEntry& entry : stage.entries) {
        std::uint64_t* category_total = nullptr;
        switch (entry.category) {
            case GaussianTransitionBudgetCategory::retained_active_pages:
                category_total = &stage.retained_active_pages;
                break;
            case GaussianTransitionBudgetCategory::
                other_non_transition_resident_pages:
                category_total = &stage.other_non_transition_resident_pages;
                break;
            case GaussianTransitionBudgetCategory::existing_per_view_workspace:
                category_total = &stage.existing_per_view_workspace;
                break;
            case GaussianTransitionBudgetCategory::incoming_replacement_pages:
                category_total = &stage.incoming_replacement_pages;
                break;
            case GaussianTransitionBudgetCategory::upload_staging_peak:
                category_total = &stage.upload_staging_peak;
                break;
            case GaussianTransitionBudgetCategory::pending_retirement_bytes:
                category_total = &stage.pending_retirement_bytes;
                break;
            case GaussianTransitionBudgetCategory::
                incremental_per_view_transition_workspace:
                category_total =
                    &stage.incremental_per_view_transition_workspace;
                break;
            case GaussianTransitionBudgetCategory::
                transition_alignment_and_metadata:
                category_total = &stage.transition_alignment_and_metadata;
                break;
        }
        if (category_total == nullptr ||
            !checked_add(*category_total, entry.bytes, *category_total)) {
            return false;
        }
        std::uint64_t& owner_total = is_view_category(entry.category)
                                         ? stage.view_bytes
                                         : stage.world_bytes;
        if (!checked_add(owner_total, entry.bytes, owner_total)) {
            return false;
        }
    }

    if (!checked_add(stage.retained_active_pages,
                     stage.other_non_transition_resident_pages,
                     stage.steady_committed) ||
        !checked_add(stage.steady_committed, stage.existing_per_view_workspace,
                     stage.steady_committed)) {
        return false;
    }

    if (!checked_add(stage.incoming_replacement_pages,
                     stage.upload_staging_peak, stage.transition_delta) ||
        !checked_add(stage.transition_delta, stage.pending_retirement_bytes,
                     stage.transition_delta) ||
        !checked_add(stage.transition_delta,
                     stage.incremental_per_view_transition_workspace,
                     stage.transition_delta) ||
        !checked_add(stage.transition_delta,
                     stage.transition_alignment_and_metadata,
                     stage.transition_delta) ||
        !checked_add(stage.steady_committed, stage.transition_delta,
                     stage.required_peak)) {
        return false;
    }

    std::uint64_t owner_total = 0;
    if (!checked_add(stage.world_bytes, stage.view_bytes, owner_total)) {
        return false;
    }
    std::unordered_set<std::string> identities;
    const bool unique_identities =
        std::all_of(stage.entries.begin(), stage.entries.end(),
                    [&identities](const GaussianTransitionBudgetEntry& entry) {
                        return identities.insert(entry.identity).second;
                    });
    stage.mutually_exclusive =
        owner_total == stage.required_peak && unique_identities;
    return stage.mutually_exclusive;
}

[[nodiscard]] GaussianTransitionOwnedBytes
with_identity_suffix(const GaussianTransitionOwnedBytes& source,
                     std::string_view suffix, std::uint64_t bytes) {
    return {
        source.identity + std::string(suffix),
        bytes,
    };
}

[[nodiscard]] const GaussianTransitionBudgetStageSnapshot&
stage_for(const GaussianTransitionBudgetPlan& plan,
          GaussianTransitionBudgetStage stage) noexcept {
    switch (stage) {
        case GaussianTransitionBudgetStage::baseline:
            return plan.baseline;
        case GaussianTransitionBudgetStage::reserved:
        case GaussianTransitionBudgetStage::pre_switch:
            return plan.pre_switch;
        case GaussianTransitionBudgetStage::post_switch:
            return plan.post_switch;
        case GaussianTransitionBudgetStage::settled:
            return plan.settled;
        case GaussianTransitionBudgetStage::closed:
            break;
    }
    static const GaussianTransitionBudgetStageSnapshot empty = [] {
        GaussianTransitionBudgetStageSnapshot value;
        value.stage = GaussianTransitionBudgetStage::closed;
        return value;
    }();
    return empty;
}

[[nodiscard]] std::uint64_t
view_bytes_for(const GaussianTransitionBudgetStageSnapshot& stage,
               bool transition) noexcept {
    return transition ? stage.incremental_per_view_transition_workspace
                      : stage.existing_per_view_workspace;
}

[[nodiscard]] std::uint64_t transition_world_bytes_for(
    const GaussianTransitionBudgetStageSnapshot& stage) noexcept {
    return stage.transition_delta -
           stage.incremental_per_view_transition_workspace;
}

[[nodiscard]] bool
stage_is_consistent(const GaussianTransitionBudgetStageSnapshot& stage,
                    GaussianTransitionBudgetStage expected_stage) {
    GaussianTransitionBudgetStageSnapshot reconstructed;
    reconstructed.stage = expected_stage;
    reconstructed.entries = stage.entries;
    if (stage.stage != expected_stage || !finalize_stage(reconstructed)) {
        return false;
    }
    return reconstructed.retained_active_pages == stage.retained_active_pages &&
           reconstructed.other_non_transition_resident_pages ==
               stage.other_non_transition_resident_pages &&
           reconstructed.existing_per_view_workspace ==
               stage.existing_per_view_workspace &&
           reconstructed.incoming_replacement_pages ==
               stage.incoming_replacement_pages &&
           reconstructed.upload_staging_peak == stage.upload_staging_peak &&
           reconstructed.pending_retirement_bytes ==
               stage.pending_retirement_bytes &&
           reconstructed.incremental_per_view_transition_workspace ==
               stage.incremental_per_view_transition_workspace &&
           reconstructed.transition_alignment_and_metadata ==
               stage.transition_alignment_and_metadata &&
           reconstructed.steady_committed == stage.steady_committed &&
           reconstructed.transition_delta == stage.transition_delta &&
           reconstructed.required_peak == stage.required_peak &&
           reconstructed.world_bytes == stage.world_bytes &&
           reconstructed.view_bytes == stage.view_bytes &&
           stage.mutually_exclusive;
}

} // namespace

bool GaussianTransitionBudgetPlan::valid() const {
    if (result != GaussianTransitionBudgetResult::accepted ||
        !stage_is_consistent(baseline,
                             GaussianTransitionBudgetStage::baseline) ||
        !stage_is_consistent(pre_switch,
                             GaussianTransitionBudgetStage::pre_switch) ||
        !stage_is_consistent(post_switch,
                             GaussianTransitionBudgetStage::post_switch) ||
        !stage_is_consistent(settled, GaussianTransitionBudgetStage::settled) ||
        baseline.transition_delta != 0 || settled.transition_delta != 0) {
        return false;
    }
    const std::uint64_t measured_device_peak =
        std::max({baseline.required_peak, pre_switch.required_peak,
                  post_switch.required_peak, settled.required_peak});
    const std::uint64_t measured_transition_peak =
        std::max({baseline.transition_delta, pre_switch.transition_delta,
                  post_switch.transition_delta, settled.transition_delta});
    return required_device_peak == measured_device_peak &&
           required_transition_reserve == measured_transition_peak &&
           required_device_peak != 0 && required_transition_reserve != 0;
}

GaussianTransitionBudgetPlan build_gaussian_transition_budget_plan(
    const GaussianTransitionBudgetMeasurement& measurement) {
    GaussianTransitionBudgetPlan plan;
    if (!valid_optional_owned_bytes(
            measurement.retained_active_page) ||
        !valid_optional_owned_bytes(
            measurement.outgoing_per_view_workspace) ||
        !valid_optional_owned_bytes(
            measurement.incoming_replacement_page) ||
        !valid_optional_owned_bytes(measurement.upload_staging) ||
        !valid_owned_bytes(measurement.transition_metadata) ||
        measurement.incoming_replacement_aligned_bytes <
            measurement.incoming_replacement_page.bytes) {
        return plan;
    }

    const std::uint64_t alignment_bytes =
        measurement.incoming_replacement_aligned_bytes -
        measurement.incoming_replacement_page.bytes;

    plan.baseline.stage = GaussianTransitionBudgetStage::baseline;
    {
        std::unordered_set<std::string> identities;
        if (!append_optional_entry(
                plan.baseline, measurement.retained_active_page,
                GaussianTransitionBudgetCategory::retained_active_pages,
                identities) ||
            !append_entries(plan.baseline,
                            measurement.other_non_transition_resident_pages,
                            GaussianTransitionBudgetCategory::
                                other_non_transition_resident_pages,
                            identities) ||
            !append_entries(
                plan.baseline, measurement.existing_per_view_workspaces,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !append_optional_entry(
                plan.baseline, measurement.outgoing_per_view_workspace,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !finalize_stage(plan.baseline)) {
            return plan;
        }
    }

    plan.pre_switch.stage = GaussianTransitionBudgetStage::pre_switch;
    {
        std::unordered_set<std::string> identities;
        if (!append_optional_entry(
                plan.pre_switch, measurement.retained_active_page,
                GaussianTransitionBudgetCategory::retained_active_pages,
                identities) ||
            !append_entries(plan.pre_switch,
                            measurement.other_non_transition_resident_pages,
                            GaussianTransitionBudgetCategory::
                                other_non_transition_resident_pages,
                            identities) ||
            !append_entries(
                plan.pre_switch, measurement.existing_per_view_workspaces,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !append_optional_entry(
                plan.pre_switch, measurement.outgoing_per_view_workspace,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !append_entries(
                plan.pre_switch,
                measurement.replacement_per_view_workspaces,
                GaussianTransitionBudgetCategory::
                    incremental_per_view_transition_workspace,
                identities) ||
            !append_optional_entry(
                plan.pre_switch,
                with_identity_suffix(
                    measurement.incoming_replacement_page, ".payload",
                    measurement.incoming_replacement_page.bytes),
                GaussianTransitionBudgetCategory::incoming_replacement_pages,
                identities) ||
            !append_optional_entry(
                plan.pre_switch, measurement.upload_staging,
                GaussianTransitionBudgetCategory::upload_staging_peak,
                identities) ||
            !append_entries(
                plan.pre_switch,
                measurement.incremental_per_view_transition_workspaces,
                GaussianTransitionBudgetCategory::
                    incremental_per_view_transition_workspace,
                identities)) {
            return plan;
        }
        if (alignment_bytes != 0 &&
            !append_entry(
                plan.pre_switch,
                with_identity_suffix(measurement.incoming_replacement_page,
                                     ".alignment", alignment_bytes),
                GaussianTransitionBudgetCategory::
                    transition_alignment_and_metadata,
                identities)) {
            return plan;
        }
        if (!append_entry(plan.pre_switch, measurement.transition_metadata,
                          GaussianTransitionBudgetCategory::
                              transition_alignment_and_metadata,
                          identities) ||
            !finalize_stage(plan.pre_switch)) {
            return plan;
        }
    }

    plan.post_switch.stage = GaussianTransitionBudgetStage::post_switch;
    {
        std::unordered_set<std::string> identities;
        if (!append_optional_entry(
                plan.post_switch,
                with_identity_suffix(
                    measurement.incoming_replacement_page, ".allocation",
                    measurement.incoming_replacement_aligned_bytes),
                GaussianTransitionBudgetCategory::retained_active_pages,
                identities) ||
            !append_entries(plan.post_switch,
                            measurement.other_non_transition_resident_pages,
                            GaussianTransitionBudgetCategory::
                                other_non_transition_resident_pages,
                            identities) ||
            !append_entries(
                plan.post_switch, measurement.existing_per_view_workspaces,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !append_entries(
                plan.post_switch,
                measurement.replacement_per_view_workspaces,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !append_optional_entry(
                plan.post_switch,
                with_identity_suffix(measurement.retained_active_page,
                                     ".retirement",
                                     measurement.retained_active_page.bytes),
                GaussianTransitionBudgetCategory::pending_retirement_bytes,
                identities) ||
            !finalize_stage(plan.post_switch)) {
            return plan;
        }
    }

    plan.settled.stage = GaussianTransitionBudgetStage::settled;
    {
        std::unordered_set<std::string> identities;
        if (!append_optional_entry(
                plan.settled,
                with_identity_suffix(
                    measurement.incoming_replacement_page, ".allocation",
                    measurement.incoming_replacement_aligned_bytes),
                GaussianTransitionBudgetCategory::retained_active_pages,
                identities) ||
            !append_entries(plan.settled,
                            measurement.other_non_transition_resident_pages,
                            GaussianTransitionBudgetCategory::
                                other_non_transition_resident_pages,
                            identities) ||
            !append_entries(
                plan.settled, measurement.existing_per_view_workspaces,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !append_entries(
                plan.settled,
                measurement.replacement_per_view_workspaces,
                GaussianTransitionBudgetCategory::existing_per_view_workspace,
                identities) ||
            !finalize_stage(plan.settled)) {
            return plan;
        }
    }

    plan.required_device_peak =
        std::max({plan.baseline.required_peak, plan.pre_switch.required_peak,
                  plan.post_switch.required_peak, plan.settled.required_peak});
    plan.required_transition_reserve = std::max(
        plan.pre_switch.transition_delta, plan.post_switch.transition_delta);
    plan.result = GaussianTransitionBudgetResult::accepted;
    return plan;
}

GaussianTransitionBudgetLedger::GaussianTransitionBudgetLedger(
    GaussianTransitionBudgetConfig config, GaussianTransitionBudgetPlan plan)
    : config_(config), plan_(std::move(plan)),
      valid_(config_.total_device_budget != 0 &&
             config_.transition_reserve_limit != 0 && plan_.valid()) {
    update_peaks();
}

bool GaussianTransitionBudgetLedger::valid() const noexcept { return valid_; }

GaussianTransitionBudgetResult
GaussianTransitionBudgetLedger::begin_transition() {
    if (!valid_ || stage_ != GaussianTransitionBudgetStage::baseline) {
        return valid_ ? GaussianTransitionBudgetResult::invalid_transition
                      : GaussianTransitionBudgetResult::invalid_plan;
    }
    if (plan_.required_device_peak > config_.total_device_budget ||
        plan_.required_transition_reserve > config_.transition_reserve_limit) {
        return GaussianTransitionBudgetResult::budget_exceeded;
    }
    stage_ = GaussianTransitionBudgetStage::reserved;
    update_peaks();
    return GaussianTransitionBudgetResult::accepted;
}

GaussianTransitionBudgetResult
GaussianTransitionBudgetLedger::commit_pre_switch() {
    if (!valid_ || stage_ != GaussianTransitionBudgetStage::reserved) {
        return GaussianTransitionBudgetResult::invalid_transition;
    }
    stage_ = GaussianTransitionBudgetStage::pre_switch;
    update_peaks();
    return GaussianTransitionBudgetResult::committed;
}

GaussianTransitionBudgetResult
GaussianTransitionBudgetLedger::commit_frame_boundary() {
    if (!valid_ || stage_ != GaussianTransitionBudgetStage::pre_switch) {
        return GaussianTransitionBudgetResult::invalid_transition;
    }
    stage_ = GaussianTransitionBudgetStage::post_switch;
    update_peaks();
    return GaussianTransitionBudgetResult::retirement_started;
}

GaussianTransitionBudgetResult
GaussianTransitionBudgetLedger::finish_retirement() {
    if (!valid_ || stage_ != GaussianTransitionBudgetStage::post_switch) {
        return GaussianTransitionBudgetResult::invalid_transition;
    }
    stage_ = GaussianTransitionBudgetStage::settled;
    update_peaks();
    return GaussianTransitionBudgetResult::released;
}

GaussianTransitionBudgetResult
GaussianTransitionBudgetLedger::cancel_transition() {
    if (!valid_ ||
        (stage_ != GaussianTransitionBudgetStage::reserved &&
         stage_ != GaussianTransitionBudgetStage::pre_switch)) {
        return GaussianTransitionBudgetResult::invalid_transition;
    }
    stage_ = GaussianTransitionBudgetStage::closed;
    return GaussianTransitionBudgetResult::released;
}

GaussianTransitionBudgetResult GaussianTransitionBudgetLedger::close() {
    if (!valid_ || (stage_ != GaussianTransitionBudgetStage::baseline &&
                    stage_ != GaussianTransitionBudgetStage::settled)) {
        return GaussianTransitionBudgetResult::invalid_transition;
    }
    stage_ = GaussianTransitionBudgetStage::closed;
    return GaussianTransitionBudgetResult::released;
}

GaussianTransitionBudgetLedgerSnapshot
GaussianTransitionBudgetLedger::snapshot() const noexcept {
    GaussianTransitionBudgetLedgerSnapshot result;
    result.stage = stage_;
    result.configured_total_device_budget = config_.total_device_budget;
    result.configured_transition_reserve_limit =
        config_.transition_reserve_limit;
    result.peak_device_bytes = peak_device_bytes_;
    result.peak_transition_delta_bytes = peak_transition_delta_bytes_;
    if (stage_ == GaussianTransitionBudgetStage::closed) {
        return result;
    }

    const auto& current = stage_for(plan_, stage_);
    result.device_bytes = current.required_peak;
    result.current_transition_delta = current.transition_delta;

    if (stage_ == GaussianTransitionBudgetStage::reserved) {
        result.reserved_bytes = current.transition_delta;
        result.committed_bytes = current.steady_committed;
        result.world_reserved_bytes = transition_world_bytes_for(current);
        result.world_committed_bytes =
            current.world_bytes - transition_world_bytes_for(current);
        result.view_reserved_bytes = view_bytes_for(current, true);
        result.view_committed_bytes = view_bytes_for(current, false);
        result.active_transitions = 1;
        return result;
    }

    if (stage_ == GaussianTransitionBudgetStage::post_switch) {
        result.committed_bytes = current.steady_committed;
        result.pending_retirement_bytes = current.pending_retirement_bytes;
        result.world_committed_bytes =
            current.world_bytes - current.pending_retirement_bytes;
        result.world_pending_retirement_bytes =
            current.pending_retirement_bytes;
        result.view_committed_bytes = current.view_bytes;
        result.active_transitions = 1;
        return result;
    }

    result.committed_bytes = current.required_peak;
    result.world_committed_bytes = current.world_bytes;
    result.view_committed_bytes = current.view_bytes;
    if (stage_ == GaussianTransitionBudgetStage::pre_switch) {
        result.active_transitions = 1;
    }
    return result;
}

const GaussianTransitionBudgetStageSnapshot&
GaussianTransitionBudgetLedger::current_stage_snapshot() const noexcept {
    return stage_for(plan_, stage_);
}

void GaussianTransitionBudgetLedger::update_peaks() noexcept {
    const auto& current = stage_for(plan_, stage_);
    peak_device_bytes_ = std::max(peak_device_bytes_, current.required_peak);
    peak_transition_delta_bytes_ =
        std::max(peak_transition_delta_bytes_, current.transition_delta);
}

std::string_view gaussian_transition_budget_result_name(
    GaussianTransitionBudgetResult result) noexcept {
    switch (result) {
        case GaussianTransitionBudgetResult::accepted:
            return "ACCEPTED";
        case GaussianTransitionBudgetResult::committed:
            return "COMMITTED";
        case GaussianTransitionBudgetResult::retirement_started:
            return "RETIREMENT_STARTED";
        case GaussianTransitionBudgetResult::released:
            return "RELEASED";
        case GaussianTransitionBudgetResult::budget_exceeded:
            return "BUDGET_EXCEEDED";
        case GaussianTransitionBudgetResult::invalid_plan:
            return "INVALID_PLAN";
        case GaussianTransitionBudgetResult::invalid_transition:
            return "INVALID_TRANSITION";
        case GaussianTransitionBudgetResult::arithmetic_overflow:
            return "ARITHMETIC_OVERFLOW";
    }
    return "UNKNOWN";
}

std::string_view gaussian_transition_budget_category_name(
    GaussianTransitionBudgetCategory category) noexcept {
    switch (category) {
        case GaussianTransitionBudgetCategory::retained_active_pages:
            return "retained_active_pages";
        case GaussianTransitionBudgetCategory::
            other_non_transition_resident_pages:
            return "other_non_transition_resident_pages";
        case GaussianTransitionBudgetCategory::existing_per_view_workspace:
            return "existing_per_view_workspace";
        case GaussianTransitionBudgetCategory::incoming_replacement_pages:
            return "incoming_replacement_pages";
        case GaussianTransitionBudgetCategory::upload_staging_peak:
            return "upload_staging_peak";
        case GaussianTransitionBudgetCategory::pending_retirement_bytes:
            return "pending_retirement_bytes";
        case GaussianTransitionBudgetCategory::
            incremental_per_view_transition_workspace:
            return "incremental_per_view_transition_workspace";
        case GaussianTransitionBudgetCategory::
            transition_alignment_and_metadata:
            return "transition_alignment_and_metadata";
    }
    return "unknown";
}

std::string_view gaussian_transition_budget_stage_name(
    GaussianTransitionBudgetStage stage) noexcept {
    switch (stage) {
        case GaussianTransitionBudgetStage::baseline:
            return "baseline";
        case GaussianTransitionBudgetStage::reserved:
            return "reserved";
        case GaussianTransitionBudgetStage::pre_switch:
            return "pre_switch";
        case GaussianTransitionBudgetStage::post_switch:
            return "post_switch";
        case GaussianTransitionBudgetStage::settled:
            return "settled";
        case GaussianTransitionBudgetStage::closed:
            return "closed";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
