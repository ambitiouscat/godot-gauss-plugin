#pragma once

// V3 PAGE_READY_FRONTIER derivation over Cesium's current selected set and
// the adapter's immutable page/readiness snapshot. It owns no traversal,
// request, cache or Godot object. Only each selected tile's parent chain is
// inspected to retain or replace an already displayed REPLACE cover.

#include "features/gaussian/legacy_ldg_publication_groups.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gdspatial::gaussian {

struct LegacyLdgPageReadyFrontierGroup final {
    std::vector<std::size_t> incoming;
    std::vector<std::size_t> outgoing;
    bool reverse_refinement = false;
    bool all_incoming_ready = false;
    bool all_outgoing_usable = false;
    bool conflicted = false;

    [[nodiscard]] bool publishable() const noexcept {
        return !conflicted && !incoming.empty() && !outgoing.empty() &&
            all_incoming_ready && all_outgoing_usable;
    }
};

struct LegacyLdgPageReadyFrontierPlan final {
    std::vector<LegacyLdgPageReadyFrontierGroup> groups;
    std::vector<bool> flip_allowed;
    std::vector<bool> flip_target;
    std::vector<std::ptrdiff_t> group_of;
    std::size_t publishable_group_count = 0;
    std::size_t initial_page_count = 0;
    std::size_t removal_count = 0;
    bool blocked = false;

    [[nodiscard]] bool any_publish() const noexcept {
        return publishable_group_count != 0 || initial_page_count != 0 ||
            removal_count != 0;
    }
};

class LegacyLdgPageReadyFrontier final {
public:
    [[nodiscard]] LegacyLdgPageReadyFrontierPlan evaluate(
        const std::vector<LegacyLdgPublicationResourceView>& resources,
        const std::vector<SpatialContentOwnerTag>& selected,
        bool selection_failed) const {
        LegacyLdgPageReadyFrontierPlan plan;
        const std::size_t count = resources.size();
        plan.flip_allowed.assign(count, false);
        plan.flip_target.assign(count, false);
        plan.group_of.assign(count, -1);
        if (selection_failed) {
            plan.blocked = true;
            return plan;
        }

        std::vector<bool> desired(count, false);
        for (const SpatialContentOwnerTag& tag : selected) {
            bool found = false;
            for (std::size_t index = 0; index < count; ++index) {
                if (!resources[index].retiring &&
                    resources[index].tag == tag) {
                    desired[index] = true;
                    found = true;
                    break;
                }
            }
            plan.blocked = plan.blocked || !found;
        }

        std::vector<bool> protected_outgoing(count, false);
        std::vector<std::ptrdiff_t> outgoing_owner(count, -1);
        std::vector<std::ptrdiff_t> incoming_owner(count, -1);

        for (std::size_t index = 0; index < count; ++index) {
            const LegacyLdgPublicationResourceView& view = resources[index];
            if (!desired[index] || view.selected || view.retiring) {
                continue;
            }
            if (view.owning_tile == nullptr) {
                plan.blocked = true;
                continue;
            }

            const std::size_t cover = nearest_replace_cover(
                resources,
                desired,
                *view.owning_tile);
            if (cover != no_index) {
                std::size_t ordinal = plan.groups.size();
                for (std::size_t candidate = 0;
                     candidate < plan.groups.size();
                     ++candidate) {
                    const auto& group = plan.groups[candidate];
                    if (!group.reverse_refinement &&
                        group.outgoing.size() == 1 &&
                        group.outgoing[0] == cover) {
                        ordinal = candidate;
                        break;
                    }
                }
                if (ordinal == plan.groups.size()) {
                    LegacyLdgPageReadyFrontierGroup& group =
                        plan.groups.emplace_back();
                    group.outgoing.push_back(cover);
                }
                plan.groups[ordinal].incoming.push_back(index);
                assign_member(
                    incoming_owner,
                    index,
                    ordinal,
                    plan);
                assign_outgoing(
                    outgoing_owner,
                    protected_outgoing,
                    cover,
                    ordinal,
                    plan);
                continue;
            }

            std::vector<std::size_t> descendants;
            if (view.owning_tile->getRefine() ==
                Cesium3DTilesSelection::TileRefine::Replace) {
                for (std::size_t outgoing = 0; outgoing < count;
                     ++outgoing) {
                    if (!resources[outgoing].selected || desired[outgoing] ||
                        resources[outgoing].retiring ||
                        resources[outgoing].owning_tile == nullptr) {
                        continue;
                    }
                    if (is_descendant_of(
                            *resources[outgoing].owning_tile,
                            *view.owning_tile)) {
                        descendants.push_back(outgoing);
                    }
                }
            }
            if (!descendants.empty()) {
                const std::size_t ordinal = plan.groups.size();
                LegacyLdgPageReadyFrontierGroup& group =
                    plan.groups.emplace_back();
                group.reverse_refinement = true;
                group.incoming.push_back(index);
                group.outgoing = descendants;
                assign_member(
                    incoming_owner,
                    index,
                    ordinal,
                    plan);
                for (const std::size_t outgoing : descendants) {
                    assign_outgoing(
                        outgoing_owner,
                        protected_outgoing,
                        outgoing,
                        ordinal,
                        plan);
                }
                continue;
            }

            // No displayed REPLACE side overlaps this logical member. It is
            // an initial or ADD-authorized page and may publish independently.
            if (view.main_prepared && view.gpu_ready) {
                plan.flip_allowed[index] = true;
                plan.flip_target[index] = true;
                ++plan.initial_page_count;
            }
        }

        for (std::size_t ordinal = 0; ordinal < plan.groups.size();
             ++ordinal) {
            LegacyLdgPageReadyFrontierGroup& group = plan.groups[ordinal];
            group.all_incoming_ready = std::all_of(
                group.incoming.begin(),
                group.incoming.end(),
                [&resources](std::size_t index) {
                    return index < resources.size() &&
                        !resources[index].retiring &&
                        resources[index].main_prepared &&
                        resources[index].gpu_ready;
                });
            group.all_outgoing_usable = std::all_of(
                group.outgoing.begin(),
                group.outgoing.end(),
                [&resources](std::size_t index) {
                    return index < resources.size() &&
                        !resources[index].retiring &&
                        resources[index].selected &&
                        resources[index].main_prepared &&
                        resources[index].gpu_ready;
                });
            if (!group.publishable()) {
                continue;
            }
            ++plan.publishable_group_count;
            for (const std::size_t incoming : group.incoming) {
                plan.flip_allowed[incoming] = true;
                plan.flip_target[incoming] = true;
                plan.group_of[incoming] =
                    static_cast<std::ptrdiff_t>(ordinal);
            }
            for (const std::size_t outgoing : group.outgoing) {
                plan.flip_allowed[outgoing] = true;
                plan.flip_target[outgoing] = false;
                plan.group_of[outgoing] =
                    static_cast<std::ptrdiff_t>(ordinal);
            }
        }

        // A displayed page outside the current Cesium selection can leave
        // independently unless it is the retained side of an incomplete or
        // denied replacement group. When selected evidence is incomplete,
        // removals fail closed while unrelated ready additions may progress.
        if (!plan.blocked) {
            for (std::size_t index = 0; index < count; ++index) {
                if (resources[index].selected && !desired[index] &&
                    !resources[index].retiring &&
                    !protected_outgoing[index]) {
                    plan.flip_allowed[index] = true;
                    plan.flip_target[index] = false;
                    ++plan.removal_count;
                }
            }
        }
        return plan;
    }

private:
    static constexpr std::size_t no_index =
        ~static_cast<std::size_t>(0);

    [[nodiscard]] static bool is_descendant_of(
        const Cesium3DTilesSelection::Tile& tile,
        const Cesium3DTilesSelection::Tile& ancestor) noexcept {
        for (const Cesium3DTilesSelection::Tile* parent = tile.getParent();
             parent != nullptr;
             parent = parent->getParent()) {
            if (parent == &ancestor) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] static std::size_t nearest_replace_cover(
        const std::vector<LegacyLdgPublicationResourceView>& resources,
        const std::vector<bool>& desired,
        const Cesium3DTilesSelection::Tile& incoming) noexcept {
        for (const Cesium3DTilesSelection::Tile* parent = incoming.getParent();
             parent != nullptr;
             parent = parent->getParent()) {
            for (std::size_t index = 0; index < resources.size(); ++index) {
                const auto& resource = resources[index];
                if (resource.owning_tile != parent || desired[index] ||
                    !resource.selected || resource.retiring) {
                    continue;
                }
                if (parent->getRefine() ==
                        Cesium3DTilesSelection::TileRefine::Replace &&
                    resource.main_prepared && resource.gpu_ready) {
                    return index;
                }
                // A displayed but unusable or ADD ancestor is not a safe
                // replacement cover; keep walking for an outer REPLACE cover.
                break;
            }
        }
        return no_index;
    }

    static void assign_member(
        std::vector<std::ptrdiff_t>& owners,
        std::size_t index,
        std::size_t ordinal,
        LegacyLdgPageReadyFrontierPlan& plan) {
        if (owners[index] >= 0 &&
            owners[index] != static_cast<std::ptrdiff_t>(ordinal)) {
            plan.groups[static_cast<std::size_t>(owners[index])].conflicted =
                true;
            plan.groups[ordinal].conflicted = true;
            plan.blocked = true;
            return;
        }
        owners[index] = static_cast<std::ptrdiff_t>(ordinal);
    }

    static void assign_outgoing(
        std::vector<std::ptrdiff_t>& owners,
        std::vector<bool>& protected_outgoing,
        std::size_t index,
        std::size_t ordinal,
        LegacyLdgPageReadyFrontierPlan& plan) {
        protected_outgoing[index] = true;
        if (owners[index] >= 0 &&
            owners[index] != static_cast<std::ptrdiff_t>(ordinal)) {
            plan.groups[static_cast<std::size_t>(owners[index])].conflicted =
                true;
            plan.groups[ordinal].conflicted = true;
            plan.blocked = true;
            return;
        }
        owners[index] = static_cast<std::ptrdiff_t>(ordinal);
    }
};

} // namespace gdspatial::gaussian
