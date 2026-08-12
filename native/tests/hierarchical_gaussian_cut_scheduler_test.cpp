#include <gdspatial/gaussian/hierarchical_gaussian_cut_scheduler.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using gdspatial::gaussian::HierarchicalGaussianCutBudget;
using gdspatial::gaussian::HierarchicalGaussianCutChunk;
using gdspatial::gaussian::HierarchicalGaussianCutDecisionKind;

struct TestState final {
    std::uint32_t checks = 0;
    std::uint32_t passed = 0;

    void expect(bool condition, const char* message) {
        ++checks;
        if (condition) {
            ++passed;
        } else {
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

[[nodiscard]] HierarchicalGaussianCutChunk chunk(
    std::string identity,
    std::uint32_t id,
    std::uint32_t current,
    double error,
    double contribution,
    double distance) {
    HierarchicalGaussianCutChunk value;
    value.content_identity = std::move(identity);
    value.chunk_id = id;
    value.current_lod = current;
    value.cumulative_splats = {10, 50, 250, 500, 1000};
    value.estimated_pairs = {20, 100, 500, 1000, 2000};
    value.projected_error_pixels = {
        error,
        error * 0.45,
        error * 0.2,
        error * 0.1,
        0.0,
    };
    value.viewport_contribution = contribution;
    value.conservative_distance = distance;
    value.visible = true;
    return value;
}

[[nodiscard]] HierarchicalGaussianCutBudget budget() {
    HierarchicalGaussianCutBudget value;
    value.current_active_splats = 20;
    value.current_estimated_pairs = 40;
    value.maximum_active_splats = 1000;
    value.pair_capacity = 2000;
    value.maximum_lod_index = 4;
    value.maximum_upgrade_chunks = 2;
    value.maximum_coarsen_chunks = 4;
    value.target_error_pixels = 16.0;
    return value;
}

} // namespace

int main() {
    TestState state;
    {
        const std::array chunks{
            chunk("b", 2, 0, 64.0, 0.5, 20.0),
            chunk("a", 1, 0, 64.0, 0.8, 30.0),
            chunk("a", 0, 0, 32.0, 0.8, 10.0),
        };
        auto limits = budget();
        limits.current_active_splats = 30;
        limits.current_estimated_pairs = 60;
        const auto plan =
            gdspatial::gaussian::plan_hierarchical_gaussian_cut(
                chunks,
                limits);
        state.expect(plan.accepted, "valid cut accepted");
        state.expect(
            plan.decisions.size() == 2,
            "per-frame upgrade bound enforced");
        state.expect(
            plan.decisions[0].input_index == 1 &&
                plan.decisions[1].input_index == 0,
            "priority uses error then viewport contribution");
        state.expect(
            plan.active_splats == 110 &&
                plan.estimated_pairs == 220,
            "admitted deltas update both independent budgets");
    }
    {
        const std::array chunks{
            chunk("near", 0, 0, 64.0, 1.0, 1.0),
            chunk("far", 0, 0, 48.0, 0.1, 100.0),
        };
        auto limits = budget();
        limits.maximum_active_splats = 60;
        const auto plan =
            gdspatial::gaussian::plan_hierarchical_gaussian_cut(
                chunks,
                limits);
        state.expect(plan.accepted, "budget denial is a valid plan");
        state.expect(
            plan.decisions.size() == 2 &&
                plan.decisions[0].kind ==
                    HierarchicalGaussianCutDecisionKind::upgrade &&
                plan.decisions[1].kind ==
                    HierarchicalGaussianCutDecisionKind::deny_active_splats,
            "denial retains old chunk while another upgrade remains valid");
        state.expect(
            plan.selected_lods[0] == 1 &&
                plan.selected_lods[1] == 0,
            "denied refinement never creates a hole");
    }
    {
        auto value = chunk("interactive", 0, 3, 1.0, 1.0, 1.0);
        const std::array chunks{value};
        auto limits = budget();
        limits.current_active_splats = 500;
        limits.current_estimated_pairs = 1000;
        limits.maximum_lod_index = 1;
        const auto plan =
            gdspatial::gaussian::plan_hierarchical_gaussian_cut(
                chunks,
                limits);
        state.expect(
            plan.accepted && plan.selected_lods[0] == 2 &&
                plan.decisions[0].kind ==
                    HierarchicalGaussianCutDecisionKind::coarsen,
            "interactive preemption coarsens one prefix per bounded pass");
        state.expect(
            plan.active_splats == 250 &&
                plan.estimated_pairs == 500,
            "coarsen releases view usage in the plan");
    }
    {
        auto value = chunk("stable", 0, 1, 10.0, 1.0, 1.0);
        value.projected_error_pixels[0] = 12.0;
        const std::array chunks{value};
        auto limits = budget();
        limits.current_active_splats = 50;
        limits.current_estimated_pairs = 100;
        const auto plan =
            gdspatial::gaussian::plan_hierarchical_gaussian_cut(
                chunks,
                limits);
        state.expect(
            plan.accepted && plan.decisions.size() == 1 &&
                plan.selected_lods[0] == 0,
            "coarsen exit hysteresis is deterministic");
    }
    {
        auto hidden_high = chunk("hidden", 0, 2, 256.0, 0.9, 5.0);
        hidden_high.visible = false;
        auto hidden_low = chunk("hidden", 1, 1, 256.0, 0.1, 100.0);
        hidden_low.visible = false;
        auto hidden_base = chunk("hidden", 2, 0, 256.0, 1.0, 1.0);
        hidden_base.visible = false;
        const auto visible = chunk("visible", 0, 0, 64.0, 0.5, 10.0);
        const std::array chunks{
            hidden_high,
            hidden_low,
            hidden_base,
            visible,
        };
        auto limits = budget();
        limits.current_active_splats = 320;
        limits.current_estimated_pairs = 640;
        limits.maximum_coarsen_chunks = 1;
        limits.maximum_upgrade_chunks = 1;
        const auto plan =
            gdspatial::gaussian::plan_hierarchical_gaussian_cut(
                chunks,
                limits);
        state.expect(
            plan.accepted && plan.decisions.size() == 2,
            "offscreen release and visible refinement share bounded decisions");
        state.expect(
            plan.decisions[0].input_index == 1 &&
                plan.decisions[0].kind ==
                    HierarchicalGaussianCutDecisionKind::coarsen &&
                plan.selected_lods[1] == 0,
            "highest-priority offscreen chunk coarsens by one level");
        state.expect(
            plan.selected_lods[0] == 2 && plan.selected_lods[1] == 0 &&
                plan.selected_lods[2] == 0 &&
                plan.decisions[1].input_index == 3 &&
                plan.decisions[1].kind ==
                    HierarchicalGaussianCutDecisionKind::upgrade,
            "offscreen chunks never upgrade and coarsen cap is enforced");
    }
    {
        const std::array chunks{
            chunk("near", 0, 1, 10.0, 0.5, 1.0),
            chunk("far", 0, 1, 10.0, 0.5, 100.0),
        };
        auto limits = budget();
        limits.current_active_splats = 100;
        limits.current_estimated_pairs = 200;
        limits.maximum_coarsen_chunks = 1;
        const auto plan =
            gdspatial::gaussian::plan_hierarchical_gaussian_cut(
                chunks,
                limits);
        state.expect(
            plan.accepted && plan.decisions.size() == 1 &&
                plan.decisions[0].input_index == 1 &&
                plan.decisions[0].kind ==
                    HierarchicalGaussianCutDecisionKind::coarsen &&
                plan.selected_lods[0] == 1 && plan.selected_lods[1] == 0,
            "equal-contribution coarsening prefers the farther visible chunk");
    }
    {
        const std::array chunks{
            chunk("same", 1, 0, 64.0, 1.0, 1.0),
            chunk("same", 1, 0, 64.0, 1.0, 1.0),
        };
        const auto plan =
            gdspatial::gaussian::plan_hierarchical_gaussian_cut(
                chunks,
                budget());
        state.expect(
            !plan.accepted && plan.diagnostic == "invalid_chunk",
            "duplicate chunk identity fails closed");
    }

    std::cout << "{\"schema\":\"gdgs-hierarchical-cut-scheduler-test-v1\","
              << "\"checks\":" << state.checks << ','
              << "\"passed\":" << state.passed << "}\n";
    return state.checks == state.passed ? 0 : 1;
}
