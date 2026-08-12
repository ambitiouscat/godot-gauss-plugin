#include <gdspatial/gaussian/hierarchical_gaussian_cut_scheduler.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <set>
#include <tuple>

namespace gdspatial::gaussian {
namespace {

[[nodiscard]] bool checked_replace(
    std::uint64_t current,
    std::uint64_t old_value,
    std::uint64_t new_value,
    std::uint64_t& output) noexcept {
    if (old_value > current) {
        return false;
    }
    const std::uint64_t reduced = current - old_value;
    if (new_value > std::numeric_limits<std::uint64_t>::max() - reduced) {
        return false;
    }
    output = reduced + new_value;
    return true;
}

[[nodiscard]] bool valid_chunk(
    const HierarchicalGaussianCutChunk& chunk) noexcept {
    if (chunk.content_identity.empty() || chunk.current_lod >= 5 ||
        !std::isfinite(chunk.viewport_contribution) ||
        chunk.viewport_contribution < 0.0 ||
        !std::isfinite(chunk.conservative_distance) ||
        chunk.conservative_distance < 0.0) {
        return false;
    }
    std::uint32_t previous_splats = 0;
    std::uint64_t previous_pairs = 0;
    for (std::size_t level = 0; level < 5; ++level) {
        if (chunk.cumulative_splats[level] == 0 ||
            chunk.cumulative_splats[level] < previous_splats ||
            chunk.estimated_pairs[level] < previous_pairs ||
            !std::isfinite(chunk.projected_error_pixels[level]) ||
            chunk.projected_error_pixels[level] < 0.0) {
            return false;
        }
        previous_splats = chunk.cumulative_splats[level];
        previous_pairs = chunk.estimated_pairs[level];
    }
    return true;
}

struct Candidate final {
    std::size_t index = 0;
    double error_excess = 0.0;
};

} // namespace

HierarchicalGaussianCutPlan plan_hierarchical_gaussian_cut(
    std::span<const HierarchicalGaussianCutChunk> chunks,
    const HierarchicalGaussianCutBudget& budget) {
    HierarchicalGaussianCutPlan result;
    if (chunks.empty() || budget.maximum_active_splats == 0 ||
        budget.pair_capacity == 0 || budget.maximum_lod_index >= 5 ||
        budget.maximum_upgrade_chunks == 0 ||
        budget.maximum_coarsen_chunks == 0 ||
        !std::isfinite(budget.target_error_pixels) ||
        budget.target_error_pixels <= 0.0 ||
        !std::isfinite(budget.refine_enter_ratio) ||
        budget.refine_enter_ratio <= 1.0 ||
        !std::isfinite(budget.coarsen_exit_ratio) ||
        budget.coarsen_exit_ratio <= 0.0 ||
        budget.coarsen_exit_ratio >= 1.0 ||
        budget.current_active_splats > budget.maximum_active_splats ||
        budget.current_estimated_pairs > budget.pair_capacity) {
        result.diagnostic = "invalid_budget";
        return result;
    }

    std::set<std::pair<std::string, std::uint32_t>> identities;
    try {
        result.selected_lods.reserve(chunks.size());
        for (const HierarchicalGaussianCutChunk& chunk : chunks) {
            if (!valid_chunk(chunk) ||
                !identities.emplace(
                    chunk.content_identity,
                    chunk.chunk_id).second) {
                result.diagnostic = "invalid_chunk";
                result.selected_lods.clear();
                return result;
            }
            result.selected_lods.push_back(chunk.current_lod);
        }
    } catch (...) {
        result.diagnostic = "allocation_failure";
        result.selected_lods.clear();
        return result;
    }

    result.active_splats = budget.current_active_splats;
    result.estimated_pairs = budget.current_estimated_pairs;

    std::vector<std::size_t> coarsen;
    std::vector<Candidate> upgrade;
    try {
        coarsen.reserve(chunks.size());
        upgrade.reserve(chunks.size());
        for (std::size_t index = 0; index < chunks.size(); ++index) {
            const HierarchicalGaussianCutChunk& chunk = chunks[index];
            if (!chunk.visible) {
                // A chunk leaving the view is still released gradually.  Keep
                // this on the same bounded, one-level coarsen path as visible
                // chunks so the frame budget remains deterministic.
                if (chunk.current_lod > 0) {
                    coarsen.push_back(index);
                }
                continue;
            }
            if (chunk.current_lod > budget.maximum_lod_index ||
                (chunk.current_lod > 0 &&
                 chunk.projected_error_pixels[chunk.current_lod - 1] <=
                     budget.target_error_pixels *
                         budget.coarsen_exit_ratio)) {
                coarsen.push_back(index);
                continue;
            }
            if (chunk.current_lod < budget.maximum_lod_index &&
                chunk.projected_error_pixels[chunk.current_lod] >
                    budget.target_error_pixels *
                        budget.refine_enter_ratio) {
                upgrade.push_back({
                    index,
                    chunk.projected_error_pixels[chunk.current_lod] /
                        budget.target_error_pixels,
                });
            }
        }
    } catch (...) {
        result.diagnostic = "allocation_failure";
        return result;
    }

    auto priority_less = [&chunks](std::size_t left, std::size_t right) {
        const auto& a = chunks[left];
        const auto& b = chunks[right];
        return std::tuple{
                   a.visible,
                   a.viewport_contribution,
                   -a.conservative_distance,
                   a.starvation_age,
                   a.content_identity,
                   a.chunk_id} <
            std::tuple{
                   b.visible,
                   b.viewport_contribution,
                   -b.conservative_distance,
                   b.starvation_age,
                   b.content_identity,
                   b.chunk_id};
    };
    std::ranges::sort(coarsen, priority_less);
    if (coarsen.size() > budget.maximum_coarsen_chunks) {
        coarsen.resize(budget.maximum_coarsen_chunks);
    }
    for (std::size_t index : coarsen) {
        const auto& chunk = chunks[index];
        const std::uint32_t from = result.selected_lods[index];
        const std::uint32_t to = from - 1;
        std::uint64_t splats = 0;
        std::uint64_t pairs = 0;
        if (!checked_replace(
                result.active_splats,
                chunk.cumulative_splats[from],
                chunk.cumulative_splats[to],
                splats) ||
            !checked_replace(
                result.estimated_pairs,
                chunk.estimated_pairs[from],
                chunk.estimated_pairs[to],
                pairs)) {
            result.diagnostic = "usage_mismatch";
            return result;
        }
        result.active_splats = splats;
        result.estimated_pairs = pairs;
        result.selected_lods[index] = to;
        result.decisions.push_back({
            index,
            from,
            to,
            HierarchicalGaussianCutDecisionKind::coarsen,
            splats,
            pairs,
        });
    }

    std::ranges::sort(
        upgrade,
        [&chunks](const Candidate& left, const Candidate& right) {
            const auto& a = chunks[left.index];
            const auto& b = chunks[right.index];
            if (left.error_excess != right.error_excess) {
                return left.error_excess > right.error_excess;
            }
            if (a.viewport_contribution != b.viewport_contribution) {
                return a.viewport_contribution > b.viewport_contribution;
            }
            if (a.conservative_distance != b.conservative_distance) {
                return a.conservative_distance < b.conservative_distance;
            }
            if (a.starvation_age != b.starvation_age) {
                return a.starvation_age > b.starvation_age;
            }
            return std::tie(a.content_identity, a.chunk_id) <
                std::tie(b.content_identity, b.chunk_id);
        });

    std::uint32_t admitted_upgrades = 0;
    for (const Candidate& candidate : upgrade) {
        if (admitted_upgrades >= budget.maximum_upgrade_chunks) {
            break;
        }
        const auto& chunk = chunks[candidate.index];
        const std::uint32_t from = result.selected_lods[candidate.index];
        if (from != chunk.current_lod || from >= budget.maximum_lod_index) {
            continue;
        }
        const std::uint32_t to = from + 1;
        std::uint64_t splats = 0;
        std::uint64_t pairs = 0;
        if (!checked_replace(
                result.active_splats,
                chunk.cumulative_splats[from],
                chunk.cumulative_splats[to],
                splats) ||
            !checked_replace(
                result.estimated_pairs,
                chunk.estimated_pairs[from],
                chunk.estimated_pairs[to],
                pairs)) {
            result.diagnostic = "usage_mismatch";
            return result;
        }
        HierarchicalGaussianCutDecisionKind kind =
            HierarchicalGaussianCutDecisionKind::upgrade;
        if (splats > budget.maximum_active_splats) {
            kind = HierarchicalGaussianCutDecisionKind::deny_active_splats;
        } else if (pairs > budget.pair_capacity) {
            kind = HierarchicalGaussianCutDecisionKind::deny_pairs;
        } else {
            result.active_splats = splats;
            result.estimated_pairs = pairs;
            result.selected_lods[candidate.index] = to;
            ++admitted_upgrades;
        }
        result.decisions.push_back({
            candidate.index,
            from,
            to,
            kind,
            splats,
            pairs,
        });
    }

    result.accepted = true;
    result.diagnostic = "accepted";
    return result;
}

const char* hierarchical_gaussian_cut_decision_name(
    HierarchicalGaussianCutDecisionKind kind) noexcept {
    switch (kind) {
        case HierarchicalGaussianCutDecisionKind::coarsen:
            return "coarsen";
        case HierarchicalGaussianCutDecisionKind::upgrade:
            return "upgrade";
        case HierarchicalGaussianCutDecisionKind::deny_active_splats:
            return "deny_active_splats";
        case HierarchicalGaussianCutDecisionKind::deny_pairs:
            return "deny_pairs";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
