#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace gdspatial::gaussian {

struct HierarchicalGaussianCutChunk final {
    std::string content_identity;
    std::uint32_t chunk_id = 0;
    std::uint32_t current_lod = 0;
    std::array<std::uint32_t, 5> cumulative_splats{};
    std::array<std::uint64_t, 5> estimated_pairs{};
    std::array<double, 5> projected_error_pixels{};
    double viewport_contribution = 0.0;
    double conservative_distance = 0.0;
    std::uint32_t starvation_age = 0;
    bool visible = false;
};

struct HierarchicalGaussianCutBudget final {
    std::uint64_t current_active_splats = 0;
    std::uint64_t current_estimated_pairs = 0;
    std::uint64_t maximum_active_splats = 0;
    std::uint64_t pair_capacity = 0;
    std::uint32_t maximum_lod_index = 0;
    std::uint32_t maximum_upgrade_chunks = 0;
    std::uint32_t maximum_coarsen_chunks = 0;
    double target_error_pixels = 0.0;
    double refine_enter_ratio = 1.2;
    double coarsen_exit_ratio = 0.8;
};

enum class HierarchicalGaussianCutDecisionKind : std::uint8_t {
    coarsen,
    upgrade,
    deny_active_splats,
    deny_pairs,
};

struct HierarchicalGaussianCutDecision final {
    std::size_t input_index = 0;
    std::uint32_t from_lod = 0;
    std::uint32_t to_lod = 0;
    HierarchicalGaussianCutDecisionKind kind =
        HierarchicalGaussianCutDecisionKind::upgrade;
    std::uint64_t active_splats_after = 0;
    std::uint64_t estimated_pairs_after = 0;
};

struct HierarchicalGaussianCutPlan final {
    bool accepted = false;
    std::string diagnostic;
    std::vector<std::uint32_t> selected_lods;
    std::vector<HierarchicalGaussianCutDecision> decisions;
    std::uint64_t active_splats = 0;
    std::uint64_t estimated_pairs = 0;
};

// Pure deterministic one-frame inner-cut planner. Exact range I/O, GPU count,
// resource publication and cancellation remain owned by the runtime adapter;
// this function only applies the approved error hysteresis and view budgets.
[[nodiscard]] HierarchicalGaussianCutPlan plan_hierarchical_gaussian_cut(
    std::span<const HierarchicalGaussianCutChunk> chunks,
    const HierarchicalGaussianCutBudget& budget);

[[nodiscard]] const char* hierarchical_gaussian_cut_decision_name(
    HierarchicalGaussianCutDecisionKind kind) noexcept;

} // namespace gdspatial::gaussian
