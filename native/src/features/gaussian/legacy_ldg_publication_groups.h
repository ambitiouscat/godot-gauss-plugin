#pragma once

// v2 PARENT_COVERED_GROUPS branch publication planning for the Legacy LDG
// Gaussian feature adapter
// (see the public refinement rules documented below).
//
// This header is a pure derivation over a per-refresh snapshot: it owns no
// Godot objects, mutates no budget/readiness state and takes no selection
// authority from Cesium. The only Cesium state inspected here is each
// candidate tile's getParent() chain and refine mode, which is exactly the
// boundary the approved v2 design grants the adapter. It never walks
// children, never computes SSE and never requests substitute content.
//
// Group derivation rules (fail-closed, design decisions 2-3):
//
// - A group is keyed by its cover: the nearest displayed, GPU-ready,
//   Cesium-deselected REPLACE ancestor resource on an incoming member's own
//   parent chain. Members enter a group only while the cover is displayed,
//   so a group always contains exactly one complete side at a submitted
//   frame.
// - An incoming leaf with no such cover is not group-publishable. In the
//   explicit hole-tolerant v2 mode only, stable GPU-ready first content
//   below a contentless root may publish by itself. ADD-refinement children
//   and ambiguous parent chains still keep complete selected-set atomic
//   publication.
// - An incoming leaf that still has a displayed descendant (a reverse or
//   mixed refinement, detected by walking each displayed resource's own
//   parent chain upwards) is not group-publishable either: publishing it
//   without its displayed subtree would render parent and children
//   together. It waits for the v1 whole-set gate.

#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <Cesium3DTilesSelection/Tile.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gdspatial::gaussian {

// Minimal projection of one adapter resource used for group derivation.
struct LegacyLdgPublicationResourceView final {
    SpatialContentOwnerTag tag;
    const Cesium3DTilesSelection::Tile* owning_tile = nullptr;
    bool main_prepared = false;
    bool retiring = false;
    // Currently displayed (committed to the paged renderer).
    bool selected = false;
    bool gpu_ready = false;
};

struct LegacyLdgPublicationGroup final {
    static constexpr std::size_t no_cover =
        ~static_cast<std::size_t>(0);

    // Index of the displayed covering ancestor resource. Derived groups
    // always have a real cover; incoming leaves without one are accounted
    // in LegacyLdgPublicationPlan::uncovered_count instead.
    std::size_t cover = no_cover;
    // Incoming selected leaf resource indices covered by `cover`.
    std::vector<std::size_t> members;
    std::size_t ready_count = 0;
    bool all_ready = false;
    // The member set repeated unchanged across two advancing Cesium
    // selection generations (mirrors the v1 two-generation rule, per group).
    bool stable = false;

    [[nodiscard]] bool publishable() const noexcept {
        return all_ready && stable;
    }
};

struct LegacyLdgPublicationPlan final {
    std::vector<LegacyLdgPublicationGroup> groups;
    // Per-resource flip decision applied only while the v1 whole-set gate
    // is closed. When the v1 gate opens it overrides every entry here, so
    // uncovered branches and reverse refinements keep the exact v1 atomic
    // behavior.
    std::vector<bool> flip_allowed;
    std::vector<bool> flip_target;
    // Resource index -> group ordinal for every resource that is a member
    // or the cover of any derived group (publishable or not), or -1. Used
    // to scope a group-level failure rollback to its own branch.
    std::vector<std::ptrdiff_t> member_group_of;
    std::size_t publishable_count = 0;
    // Stable, GPU-ready initial leaves admitted only by the explicit
    // hole-tolerant v2 mode. These have neither a displayed ancestor nor a
    // displayed descendant, so publishing them cannot overlap two levels.
    std::size_t hole_publishable_count = 0;
    // Incoming leaves that cannot publish through a group this refresh:
    // neither GPU-ready nor provably covered by a displayed ancestor,
    // self-covered first content below a contentless root, ADD-refinement
    // children, or reverse/mixed refinements with a displayed descendant.
    // They wait for the v1 whole-set gate unless an eligible initial leaf is
    // counted in `hole_publishable_count` by the explicit v2 mode.
    std::size_t uncovered_count = 0;
    // At least one authoritative selected tag has no resource that can walk
    // its parent chain (for example a tile whose main-thread callback has
    // not run yet). Coverage cannot be proven for that branch, so that
    // branch waits for the v1 whole-set gate. Informational only: proven
    // groups on other branches still publish.
    bool blocked = false;

    [[nodiscard]] bool any_publish() const noexcept {
        return publishable_count != 0 ||
            hole_publishable_count != 0;
    }
};

// The whole-selected-set transition remains the fail-closed authority for
// v1 and for v2 profiles that still forbid holes. Under explicit v2
// PARENT_COVERED_GROUPS hole tolerance it is only a fallback publisher:
// denying that aggregate reservation must not destroy already-decoded page
// candidates, because covered groups and stable no-cover pages can still
// publish independently without that whole-set overlap.
[[nodiscard]] constexpr bool
legacy_ldg_whole_set_budget_denial_is_fatal(
    bool group_publication_policy,
    bool forbid_holes) noexcept {
    return !group_publication_policy || forbid_holes;
}

class LegacyLdgParentCoveredGroupTracker final {
public:
    [[nodiscard]] LegacyLdgPublicationPlan evaluate(
        const std::vector<LegacyLdgPublicationResourceView>& resources,
        const std::vector<SpatialContentOwnerTag>& selected,
        SpatialGeneration selection_generation,
        bool selection_failed,
        bool allow_holes = false) {
        LegacyLdgPublicationPlan plan;
        const std::size_t count = resources.size();
        plan.flip_allowed.assign(count, false);
        plan.flip_target.assign(count, false);
        plan.member_group_of.assign(count, -1);
        if (selection_failed) {
            // A latched selected-set failure restarts per-group stability,
            // mirroring the whole-set gate reset.
            tracks_.clear();
            return plan;
        }

        std::unordered_map<
            const Cesium3DTilesSelection::Tile*,
            std::size_t>
            resource_by_tile;
        // Tiles that are ancestors of a currently displayed resource. An
        // incoming leaf found in this set still has a displayed descendant,
        // which is a reverse or mixed refinement: publishing it branch-
        // locally would render ancestor and descendants together, so it
        // waits for the v1 whole-set gate. Only parent links are walked.
        std::unordered_set<const Cesium3DTilesSelection::Tile*>
            displayed_ancestor_tiles;
        for (std::size_t index = 0; index < count; ++index) {
            const LegacyLdgPublicationResourceView& view =
                resources[index];
            if (view.owning_tile == nullptr || view.retiring) {
                continue;
            }
            resource_by_tile.emplace(view.owning_tile, index);
            if (!view.selected) {
                continue;
            }
            for (const Cesium3DTilesSelection::Tile* parent =
                     view.owning_tile->getParent();
                 parent != nullptr;
                 parent = parent->getParent()) {
                displayed_ancestor_tiles.insert(parent);
            }
        }

        // Every authoritative selected tag should resolve to a resource
        // that can walk its own parent chain. A selected tile that has not
        // reached that point (for example its main-thread callback has not
        // run yet) cannot prove coverage for its own branch, so that branch
        // alone waits for the v1 whole-set gate. The failure is deliberately
        // branch-scoped: fully proven groups on other branches still publish
        // this refresh, which is what keeps refinement progressive while
        // later branches are still arriving.
        for (const SpatialContentOwnerTag& tag : selected) {
            const auto found = std::find_if(
                resources.begin(),
                resources.end(),
                [&tag](
                    const LegacyLdgPublicationResourceView& view) {
                    return view.tag == tag && !view.retiring;
                });
            if (found == resources.end()) {
                ++plan.uncovered_count;
                plan.blocked = true;
                continue;
            }
            if (found->owning_tile == nullptr) {
                // Counted in the derivation loop below as an uncovered
                // incoming leaf; flagged here only as informational.
                plan.blocked = true;
            }
        }

        std::unordered_map<std::size_t, std::size_t> group_by_cover;
        for (std::size_t index = 0; index < count; ++index) {
            const LegacyLdgPublicationResourceView& view =
                resources[index];
            if (view.retiring || !view.tag.valid()) {
                continue;
            }
            const bool active =
                std::find(
                    selected.begin(),
                    selected.end(),
                    view.tag) != selected.end();
            if (active == view.selected) {
                // Already in the desired state; a displayed resource can
                // still serve another leaf as its cover.
                continue;
            }
            if (!active) {
                // Displayed but no longer selected: it leaves only as the
                // cover of a publishing group or through the v1 gate.
                continue;
            }
            // Incoming selected leaf. A reverse or mixed refinement (this
            // leaf still has a displayed descendant) must switch its whole
            // displayed subtree atomically, which is exactly the v1
            // whole-set behavior; branch publication would show two sides.
            if (displayed_ancestor_tiles.contains(
                    view.owning_tile)) {
                ++plan.uncovered_count;
                continue;
            }
            // Its cover is the nearest displayed, GPU-ready,
            // Cesium-deselected ancestor on its own Cesium parent chain.
            // Only REPLACE ancestors cover: under ADD refinement parent and
            // child are meant to render together, so an ADD parent is never
            // deselected by a group.
            std::size_t cover = LegacyLdgPublicationGroup::no_cover;
            bool has_displayed_ancestor = false;
            for (const Cesium3DTilesSelection::Tile* parent =
                     view.owning_tile == nullptr
                     ? nullptr
                     : view.owning_tile->getParent();
                 parent != nullptr;
                 parent = parent->getParent()) {
                const auto found = resource_by_tile.find(parent);
                if (found == resource_by_tile.end()) {
                    continue;
                }
                const LegacyLdgPublicationResourceView& ancestor =
                    resources[found->second];
                has_displayed_ancestor =
                    has_displayed_ancestor || ancestor.selected;
                if (parent->getRefine() !=
                    Cesium3DTilesSelection::TileRefine::Replace) {
                    continue;
                }
                const bool ancestor_active =
                    std::find(
                        selected.begin(),
                        selected.end(),
                        ancestor.tag) != selected.end();
                if (ancestor.selected && !ancestor_active &&
                    ancestor.gpu_ready &&
                    ancestor.main_prepared) {
                    cover = found->second;
                    break;
                }
            }
            if (cover == LegacyLdgPublicationGroup::no_cover) {
                // No usable cover: first content below a contentless root,
                // an ADD-refinement child, or an ambiguous chain. Design
                // decision 3 keeps complete selected-set atomic publication
                // for these branches unless explicit v2 hole tolerance can
                // prove this is initial content with no displayed ancestor.
                ++plan.uncovered_count;
                if (allow_holes &&
                    view.owning_tile != nullptr &&
                    !has_displayed_ancestor) {
                    const std::vector<SpatialContentOwnerTag> member_tags{
                        view.tag,
                    };
                    Track* track = find_track(view.tag);
                    if (track == nullptr) {
                        Track fresh;
                        fresh.key = view.tag;
                        fresh.members = member_tags;
                        fresh.last_generation = selection_generation;
                        fresh.stable_refreshes = 1;
                        fresh.touched = true;
                        tracks_.push_back(std::move(fresh));
                        track = &tracks_.back();
                    } else {
                        track->touched = true;
                        if (track->members != member_tags) {
                            track->members = member_tags;
                            track->last_generation =
                                selection_generation;
                            track->stable_refreshes = 1;
                        } else if (
                            selection_generation >
                            track->last_generation) {
                            track->last_generation =
                                selection_generation;
                            track->stable_refreshes =
                                std::min<std::uint32_t>(
                                    2,
                                    track->stable_refreshes + 1);
                        }
                    }
                    if (track->stable_refreshes >= 2 &&
                        view.main_prepared && view.gpu_ready) {
                        plan.flip_allowed[index] = true;
                        plan.flip_target[index] = true;
                        ++plan.hole_publishable_count;
                    }
                }
                continue;
            }
            std::size_t group_ordinal = 0;
            const auto existing = group_by_cover.find(cover);
            if (existing == group_by_cover.end()) {
                group_ordinal = plan.groups.size();
                group_by_cover.emplace(cover, group_ordinal);
                LegacyLdgPublicationGroup& group =
                    plan.groups.emplace_back();
                group.cover = cover;
            } else {
                group_ordinal = existing->second;
            }
            plan.groups[group_ordinal].members.push_back(index);
            plan.member_group_of[index] =
                static_cast<std::ptrdiff_t>(group_ordinal);
        }

        for (std::size_t ordinal = 0; ordinal < plan.groups.size();
             ++ordinal) {
            LegacyLdgPublicationGroup& group = plan.groups[ordinal];
            plan.member_group_of[group.cover] =
                static_cast<std::ptrdiff_t>(ordinal);
            group.all_ready = true;
            group.ready_count = 0;
            std::vector<SpatialContentOwnerTag> member_tags;
            member_tags.reserve(group.members.size());
            for (const std::size_t member : group.members) {
                const bool member_ready =
                    resources[member].gpu_ready;
                group.all_ready =
                    group.all_ready && member_ready;
                group.ready_count +=
                    member_ready ? std::size_t{1} : std::size_t{0};
                member_tags.push_back(resources[member].tag);
            }
            std::sort(
                member_tags.begin(),
                member_tags.end(),
                tag_less);
            const SpatialContentOwnerTag& key =
                resources[group.cover].tag;
            Track* track = find_track(key);
            if (track == nullptr) {
                Track fresh;
                fresh.key = key;
                fresh.members = std::move(member_tags);
                fresh.last_generation = selection_generation;
                fresh.stable_refreshes = 1;
                fresh.touched = true;
                tracks_.push_back(std::move(fresh));
                track = &tracks_.back();
            } else {
                track->touched = true;
                if (track->members != member_tags) {
                    track->members = std::move(member_tags);
                    track->last_generation = selection_generation;
                    track->stable_refreshes = 1;
                } else if (
                    selection_generation > track->last_generation) {
                    // Repeated refreshes inside one Godot frame observe the
                    // same Cesium frameNumber and must not manufacture
                    // temporal stability; only a later authoritative
                    // selection generation advances the counter, exactly
                    // like the v1 whole-set rule.
                    track->last_generation = selection_generation;
                    track->stable_refreshes =
                        std::min<std::uint32_t>(
                            2,
                            track->stable_refreshes + 1);
                }
            }
            group.stable = track->stable_refreshes >= 2;
        }

        std::erase_if(
            tracks_,
            [](const Track& track) { return !track.touched; });
        for (Track& track : tracks_) {
            track.touched = false;
        }

        for (std::size_t ordinal = 0; ordinal < plan.groups.size();
             ++ordinal) {
            const LegacyLdgPublicationGroup& group =
                plan.groups[ordinal];
            if (!group.publishable()) {
                continue;
            }
            ++plan.publishable_count;
            for (const std::size_t member : group.members) {
                plan.flip_allowed[member] = true;
                plan.flip_target[member] = true;
            }
            plan.flip_allowed[group.cover] = true;
            plan.flip_target[group.cover] = false;
        }
        return plan;
    }

    void reset() noexcept { tracks_.clear(); }

    // Tags of every member of the given group ordinal in the plan, used to
    // scope a group-level failure rollback to its own branch.
    [[nodiscard]] static std::vector<SpatialContentOwnerTag>
    group_member_tags(
        const LegacyLdgPublicationPlan& plan,
        std::size_t group_ordinal,
        const std::vector<LegacyLdgPublicationResourceView>&
            resources) {
        std::vector<SpatialContentOwnerTag> tags;
        if (group_ordinal >= plan.groups.size()) {
            return tags;
        }
        for (const std::size_t member :
             plan.groups[group_ordinal].members) {
            tags.push_back(resources[member].tag);
        }
        return tags;
    }

private:
    struct Track final {
        SpatialContentOwnerTag key;
        std::vector<SpatialContentOwnerTag> members;
        SpatialGeneration last_generation = 0;
        std::uint32_t stable_refreshes = 0;
        bool touched = false;
    };

    [[nodiscard]] static bool tag_less(
        const SpatialContentOwnerTag& left,
        const SpatialContentOwnerTag& right) noexcept {
        return std::tie(
                   left.tileset_owner_id,
                   left.adapter_owner_id,
                   left.content_id,
                   left.tileset_generation,
                   left.content_generation) <
               std::tie(
                   right.tileset_owner_id,
                   right.adapter_owner_id,
                   right.content_id,
                   right.tileset_generation,
                   right.content_generation);
    }

    [[nodiscard]] Track* find_track(
        const SpatialContentOwnerTag& key) noexcept {
        const auto found = std::find_if(
            tracks_.begin(),
            tracks_.end(),
            [&key](const Track& track) {
                return track.key == key;
            });
        return found == tracks_.end() ? nullptr : &*found;
    }

    std::vector<Track> tracks_;
};

} // namespace gdspatial::gaussian
