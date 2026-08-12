#include "features/gaussian/legacy_ldg_publication_groups.h"

#include <Cesium3DTilesSelection/Tile.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct Check final {
    std::uint64_t total = 0;
    std::uint64_t passed = 0;

    void expect(bool condition, std::string_view message) {
        ++total;
        if (condition) {
            ++passed;
        } else {
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

[[nodiscard]] gdspatial::SpatialContentOwnerTag make_tag(
    gdspatial::SpatialContentId content_id) {
    return gdspatial::SpatialContentOwnerTag{
        101,
        7,
        content_id,
        3,
        3,
    };
}

using gdspatial::gaussian::LegacyLdgPublicationResourceView;

[[nodiscard]] LegacyLdgPublicationResourceView make_view(
    gdspatial::SpatialContentId content_id,
    const Cesium3DTilesSelection::Tile* tile,
    bool selected,
    bool gpu_ready) {
    LegacyLdgPublicationResourceView view;
    view.tag = make_tag(content_id);
    view.owning_tile = tile;
    view.main_prepared = true;
    view.retiring = false;
    view.selected = selected;
    view.gpu_ready = gpu_ready;
    return view;
}

// The fixture tree below mirrors a locked Legacy LDG REPLACE branch layout:
//
//   root (structural, never displayed)
//   ├── branchA (displayed, GPU-ready cover)
//   │   └── midA (not displayed)
//   │       ├── leafA1 (selected, GPU-ready)
//   │       └── leafA2 (selected, still loading)
//   ├── branchB (displayed, GPU-ready cover)
//   │   └── leafB1 (selected, GPU-ready)
//   ├── branchC (displayed, GPU-ready, ADD refinement)
//   │   └── leafC1 (selected, GPU-ready)
//   ├── leafUncovered (selected, still loading, no displayed ancestor)
//   └── leafSelf (selected, GPU-ready, no displayed ancestor)
struct Fixture final {
    Cesium3DTilesSelection::Tile root{nullptr, "root"};

    Fixture() {
        std::vector<Cesium3DTilesSelection::Tile> children;
        children.emplace_back(nullptr, "branchA");
        children.emplace_back(nullptr, "branchB");
        children.emplace_back(nullptr, "branchC");
        children.emplace_back(nullptr, "leafUncovered");
        children.emplace_back(nullptr, "leafSelf");
        root.createChildTiles(std::move(children));

        std::vector<Cesium3DTilesSelection::Tile> mid_a_children;
        mid_a_children.emplace_back(nullptr, "leafA1");
        mid_a_children.emplace_back(nullptr, "leafA2");
        std::vector<Cesium3DTilesSelection::Tile> branch_a_children;
        branch_a_children.emplace_back(nullptr, "midA");
        branch_a_children.back().createChildTiles(
            std::move(mid_a_children));
        branch_a().createChildTiles(
            std::move(branch_a_children));

        std::vector<Cesium3DTilesSelection::Tile> branch_b_children;
        branch_b_children.emplace_back(nullptr, "leafB1");
        branch_b_children.emplace_back(nullptr, "leafB2");
        branch_b().createChildTiles(
            std::move(branch_b_children));

        branch_c().setRefine(
            Cesium3DTilesSelection::TileRefine::Add);
        std::vector<Cesium3DTilesSelection::Tile> branch_c_children;
        branch_c_children.emplace_back(nullptr, "leafC1");
        branch_c().createChildTiles(
            std::move(branch_c_children));
    }

    [[nodiscard]] Cesium3DTilesSelection::Tile& branch_a() {
        return root.getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& branch_b() {
        return root.getChildren()[1];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& branch_c() {
        return root.getChildren()[2];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& leaf_uncovered() {
        return root.getChildren()[3];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& leaf_self() {
        return root.getChildren()[4];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& leaf_a1() {
        return branch_a().getChildren()[0].getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& leaf_a2() {
        return branch_a().getChildren()[0].getChildren()[1];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& leaf_b1() {
        return branch_b().getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& leaf_b2() {
        return branch_b().getChildren()[1];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& leaf_c1() {
        return branch_c().getChildren()[0];
    }
};

constexpr gdspatial::SpatialContentId id_branch_a = 1;
constexpr gdspatial::SpatialContentId id_leaf_a1 = 2;
constexpr gdspatial::SpatialContentId id_leaf_a2 = 3;
constexpr gdspatial::SpatialContentId id_branch_b = 4;
constexpr gdspatial::SpatialContentId id_leaf_b1 = 5;
constexpr gdspatial::SpatialContentId id_leaf_uncovered = 6;
constexpr gdspatial::SpatialContentId id_leaf_self = 7;
constexpr gdspatial::SpatialContentId id_branch_c = 8;
constexpr gdspatial::SpatialContentId id_leaf_c1 = 9;
constexpr gdspatial::SpatialContentId id_leaf_b2 = 10;

[[nodiscard]] std::vector<LegacyLdgPublicationResourceView>
make_base_resources(Fixture& fixture) {
    std::vector<LegacyLdgPublicationResourceView> resources;
    resources.push_back(make_view(
        id_branch_a,
        &fixture.branch_a(),
        true,
        true));
    resources.push_back(make_view(
        id_leaf_a1,
        &fixture.leaf_a1(),
        false,
        true));
    resources.push_back(make_view(
        id_leaf_a2,
        &fixture.leaf_a2(),
        false,
        false));
    resources.push_back(make_view(
        id_branch_b,
        &fixture.branch_b(),
        true,
        true));
    resources.push_back(make_view(
        id_leaf_b1,
        &fixture.leaf_b1(),
        false,
        true));
    resources.push_back(make_view(
        id_leaf_uncovered,
        &fixture.leaf_uncovered(),
        false,
        false));
    resources.push_back(make_view(
        id_leaf_self,
        &fixture.leaf_self(),
        false,
        true));
    resources.push_back(make_view(
        id_branch_c,
        &fixture.branch_c(),
        true,
        true));
    resources.push_back(make_view(
        id_leaf_c1,
        &fixture.leaf_c1(),
        false,
        true));
    return resources;
}

[[nodiscard]] std::vector<gdspatial::SpatialContentOwnerTag>
make_base_selected() {
    return {
        make_tag(id_leaf_a1),
        make_tag(id_leaf_a2),
        make_tag(id_leaf_b1),
        make_tag(id_leaf_uncovered),
        make_tag(id_leaf_self),
        make_tag(id_leaf_c1),
    };
}

constexpr std::size_t index_branch_a = 0;
constexpr std::size_t index_leaf_a1 = 1;
constexpr std::size_t index_leaf_a2 = 2;
constexpr std::size_t index_branch_b = 3;
constexpr std::size_t index_leaf_b1 = 4;
constexpr std::size_t index_leaf_uncovered = 5;
constexpr std::size_t index_leaf_self = 6;
constexpr std::size_t index_branch_c = 7;
constexpr std::size_t index_leaf_c1 = 8;

[[nodiscard]] const gdspatial::gaussian::LegacyLdgPublicationGroup*
find_group_by_cover(
    const gdspatial::gaussian::LegacyLdgPublicationPlan& plan,
    std::size_t cover) {
    for (const auto& group : plan.groups) {
        if (group.cover == cover) {
            return &group;
        }
    }
    return nullptr;
}

// Applies a plan's flip decisions to the simulated display state, exactly
// like the adapter's per-resource publication loop applies them inside one
// refresh (one frame boundary).
void apply_plan(
    const gdspatial::gaussian::LegacyLdgPublicationPlan& plan,
    std::vector<LegacyLdgPublicationResourceView>& resources) {
    for (std::size_t index = 0; index < resources.size(); ++index) {
        if (index < plan.flip_allowed.size() &&
            plan.flip_allowed[index]) {
            resources[index].selected = plan.flip_target[index];
        }
    }
}

// Reads a project source file for the authority-boundary scan. The path is
// injected by CMake so the test runs from any build directory.
[[nodiscard]] std::string read_source_file(const char* path) {
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream content;
    content << stream.rdbuf();
    return content.str();
}

} // namespace

int main() {
    using namespace gdspatial;
    using namespace gdspatial::gaussian;
    Check check;

    Fixture fixture;
    check.expect(
        fixture.leaf_a1().getParent() ==
                &fixture.branch_a().getChildren()[0] &&
            fixture.branch_a().getChildren()[0].getParent() ==
                &fixture.branch_a() &&
            fixture.branch_a().getParent() == &fixture.root,
        "Fixture tile parent chain is not wired");

    LegacyLdgParentCoveredGroupTracker tracker;
    auto resources = make_base_resources(fixture);
    const auto selected = make_base_selected();

    // First observation of a refinement episode: groups are derived but no
    // group may publish before its member set repeats across two advancing
    // Cesium selection generations.
    const auto first = tracker.evaluate(
        resources,
        selected,
        10,
        false);
    check.expect(
        !first.blocked && first.groups.size() == 2,
        "First refresh did not derive exactly the two covered groups");
    check.expect(
        first.uncovered_count == 3,
        "Uncovered, self-covered and ADD leaves were not all accounted "
        "for atomic fallback");
    check.expect(
        first.publishable_count == 0 && !first.any_publish(),
        "A group published inside its first selection generation");

    const auto* first_branch_a_group =
        find_group_by_cover(first, index_branch_a);
    check.expect(
        first_branch_a_group != nullptr &&
            first_branch_a_group->members.size() == 2 &&
            first_branch_a_group->members[0] == index_leaf_a1 &&
            first_branch_a_group->members[1] == index_leaf_a2 &&
            first_branch_a_group->ready_count == 1,
        "Leaves on the same parent chain were not grouped together with "
        "their ready count");
    // member_group_of maps members and covers of every derived group, even
    // before any group is publishable, so failure rollback can be scoped.
    check.expect(
        first_branch_a_group != nullptr &&
            first.member_group_of[index_leaf_a1] == 0 &&
            first.member_group_of[index_leaf_a2] == 0 &&
            first.member_group_of[index_branch_a] == 0 &&
            first.member_group_of[index_leaf_uncovered] == -1 &&
            first.member_group_of[index_leaf_self] == -1 &&
            first.member_group_of[index_leaf_c1] == -1,
        "member_group_of did not scope grouped and ungrouped resources");

    // Second advancing generation with identical selected content: the
    // ready branch publishes, the unready branch retains its ancestor.
    const auto second = tracker.evaluate(
        resources,
        selected,
        11,
        false);
    check.expect(
        !second.blocked && second.groups.size() == 2,
        "Second refresh lost the derived groups");
    const auto* second_branch_a_group =
        find_group_by_cover(second, index_branch_a);
    const auto* second_branch_b_group =
        find_group_by_cover(second, index_branch_b);
    check.expect(
        second_branch_a_group != nullptr &&
            second_branch_a_group->stable &&
            !second_branch_a_group->all_ready &&
            !second_branch_a_group->publishable(),
        "Group with an unready member became publishable");
    check.expect(
        second_branch_b_group != nullptr &&
            second_branch_b_group->stable &&
            second_branch_b_group->all_ready &&
            second_branch_b_group->ready_count == 1 &&
            second_branch_b_group->publishable(),
        "Fully ready group did not publish after two generations");

    // Publish only when the whole group is ready: the ready leaf of the
    // unready group stays hidden with its ancestor displayed.
    check.expect(
        !second.flip_allowed[index_branch_a] &&
            !second.flip_allowed[index_leaf_a1] &&
            !second.flip_allowed[index_leaf_a2],
        "Unready group flipped a member or its ancestor");
    check.expect(
        second.flip_allowed[index_branch_b] &&
            !second.flip_target[index_branch_b] &&
            second.flip_allowed[index_leaf_b1] &&
            second.flip_target[index_leaf_b1],
        "Ready group did not switch ancestor off and leaf on");
    check.expect(
        !second.flip_allowed[index_leaf_uncovered] &&
            !second.flip_allowed[index_leaf_self] &&
            !second.flip_allowed[index_leaf_c1],
        "Uncovered, self-covered or ADD leaf bypassed the atomic fallback");

    // Never parent and child together: apply the frame-boundary switch and
    // verify every group's displayed state is exactly one side.
    auto displayed = resources;
    apply_plan(second, displayed);
    check.expect(
        !displayed[index_branch_b].selected &&
            displayed[index_leaf_b1].selected,
        "Published group did not switch to exactly the leaf side");
    check.expect(
        displayed[index_branch_a].selected &&
            !displayed[index_leaf_a1].selected &&
            !displayed[index_leaf_a2].selected,
        "Unready group lost its displayed ancestor cover");
    check.expect(
        !displayed[index_leaf_self].selected &&
            !displayed[index_leaf_c1].selected &&
            displayed[index_branch_c].selected,
        "Self-covered or ADD leaf published without the whole-set gate");

    // A member change restarts the two-generation stability rule for that
    // group only.
    auto grown_resources = resources;
    grown_resources.push_back(make_view(
        id_leaf_b2,
        &fixture.leaf_b2(),
        false,
        true));
    auto grown_selected = selected;
    grown_selected.push_back(make_tag(id_leaf_b2));
    const auto grown_first = tracker.evaluate(
        grown_resources,
        grown_selected,
        12,
        false);
    const auto* grown_branch_b_group =
        find_group_by_cover(grown_first, index_branch_b);
    check.expect(
        grown_branch_b_group != nullptr &&
            grown_branch_b_group->members.size() == 2 &&
            !grown_branch_b_group->publishable(),
        "A group membership change kept its stale stability");
    const auto grown_second = tracker.evaluate(
        grown_resources,
        grown_selected,
        13,
        false);
    const auto* regrown_branch_b_group =
        find_group_by_cover(grown_second, index_branch_b);
    check.expect(
        regrown_branch_b_group != nullptr &&
            regrown_branch_b_group->publishable(),
        "Changed group did not restabilize after two generations");

    // A latched selected-set failure clears per-group stability; the next
    // episode restarts the two-generation count.
    const auto failed = tracker.evaluate(
        grown_resources,
        grown_selected,
        14,
        true);
    check.expect(
        failed.groups.empty() && failed.publishable_count == 0 &&
            !failed.any_publish(),
        "A failed selection generation still published groups");
    const auto after_failure = tracker.evaluate(
        grown_resources,
        grown_selected,
        15,
        false);
    check.expect(
        !after_failure.any_publish(),
        "Post-failure stability was not restarted");

    // Reverse refinement: the camera zooms out, Cesium re-selects branchB
    // and deselects its displayed leaf. Publishing branchB branch-locally
    // would render it together with its still displayed descendant, so the
    // branch waits for the whole-set gate and nothing flips.
    LegacyLdgParentCoveredGroupTracker reverse_tracker;
    auto reverse_resources = make_base_resources(fixture);
    reverse_resources[index_branch_b].selected = false;
    reverse_resources[index_leaf_b1].selected = true;
    auto reverse_selected = selected;
    for (auto& tag : reverse_selected) {
        if (tag.content_id == id_leaf_b1) {
            tag = make_tag(id_branch_b);
        }
    }
    const auto reverse_first = reverse_tracker.evaluate(
        reverse_resources,
        reverse_selected,
        20,
        false);
    check.expect(
        !reverse_first.blocked &&
            find_group_by_cover(reverse_first, index_leaf_b1) ==
                nullptr &&
            reverse_first.flip_allowed.size() ==
                reverse_resources.size() &&
            !reverse_first.flip_allowed[index_branch_b] &&
            !reverse_first.flip_allowed[index_leaf_b1],
        "Reverse refinement leaked into branch publication");
    bool reverse_member_found = false;
    for (const auto& group : reverse_first.groups) {
        for (const std::size_t member : group.members) {
            reverse_member_found =
                reverse_member_found || member == index_branch_b;
        }
    }
    check.expect(
        !reverse_member_found &&
            reverse_first.member_group_of[index_branch_b] == -1,
        "A leaf with a displayed descendant joined a coverage group");
    const auto reverse_second = reverse_tracker.evaluate(
        reverse_resources,
        reverse_selected,
        21,
        false);
    check.expect(
        !reverse_second.any_publish() ||
            !reverse_second.flip_allowed[index_branch_b],
        "Reverse refinement published after stabilizing");

    // An authoritative selected tag that cannot walk its parent chain
    // fails closed for its own branch only: it is accounted to the atomic
    // fallback while fully proven groups on other branches still publish.
    LegacyLdgParentCoveredGroupTracker blocked_tracker;
    auto blocked_resources = resources;
    blocked_resources[index_leaf_a1].owning_tile = nullptr;
    const auto blocked_first = blocked_tracker.evaluate(
        blocked_resources,
        selected,
        10,
        false);
    check.expect(
        blocked_first.blocked &&
            find_group_by_cover(blocked_first, index_branch_a) !=
                nullptr &&
            find_group_by_cover(blocked_first, index_branch_b) !=
                nullptr,
        "An unprovable branch suppressed the provable groups");
    const auto blocked_second = blocked_tracker.evaluate(
        blocked_resources,
        selected,
        11,
        false);
    check.expect(
        blocked_second.any_publish() &&
            blocked_second.flip_allowed[index_leaf_b1] &&
            !blocked_second.flip_allowed[index_leaf_a1] &&
            !blocked_second.flip_allowed[index_leaf_a2],
        "A selected tile without a parent chain was group-published, or "
        "its branch suppressed the proven groups");

    // Explicit hole-tolerant v2 mode may publish stable, GPU-ready initial
    // content below a contentless root. It must not bypass covered REPLACE
    // groups, ADD-parent relationships, reverse refinement, or readiness.
    LegacyLdgParentCoveredGroupTracker hole_tolerant_tracker;
    const auto holes_first = hole_tolerant_tracker.evaluate(
        resources,
        selected,
        30,
        false,
        true);
    check.expect(
        holes_first.hole_publishable_count == 0 &&
            !holes_first.flip_allowed[index_leaf_self],
        "Hole-tolerant initial content published before two stable "
        "selection generations");
    const auto holes_second = hole_tolerant_tracker.evaluate(
        resources,
        selected,
        31,
        false,
        true);
    check.expect(
        holes_second.hole_publishable_count == 1 &&
            holes_second.flip_allowed[index_leaf_self] &&
            holes_second.flip_target[index_leaf_self],
        "Stable GPU-ready initial content did not publish in explicit "
        "hole-tolerant mode");
    check.expect(
        !holes_second.flip_allowed[index_leaf_uncovered] &&
            !holes_second.flip_allowed[index_leaf_c1] &&
            !holes_second.flip_allowed[index_leaf_a1] &&
            !holes_second.flip_allowed[index_leaf_a2],
        "Hole-tolerant publication bypassed readiness or an existing "
        "parent-cover relationship");

    LegacyLdgParentCoveredGroupTracker covered_only_tracker;
    (void)covered_only_tracker.evaluate(
        resources,
        selected,
        30,
        false,
        false);
    const auto covered_only_second = covered_only_tracker.evaluate(
        resources,
        selected,
        31,
        false,
        false);
    check.expect(
        covered_only_second.hole_publishable_count == 0 &&
            !covered_only_second.flip_allowed[index_leaf_self],
        "forbid_holes=true changed the covered-group atomic fallback");

    // A whole-selected-set transition reservation is only a fallback path
    // under explicit v2 hole tolerance. Its denial must leave decoded page
    // candidates alive so covered groups and stable no-cover pages can still
    // publish independently. v1 and v2 forbid_holes=true retain the existing
    // fail-closed atomic behavior.
    check.expect(
        legacy_ldg_whole_set_budget_denial_is_fatal(false, true),
        "v1 whole-set transition denial stopped failing closed");
    check.expect(
        legacy_ldg_whole_set_budget_denial_is_fatal(true, true),
        "v2 forbid_holes=true whole-set denial stopped failing closed");
    check.expect(
        !legacy_ldg_whole_set_budget_denial_is_fatal(true, false),
        "v2 hole-tolerant whole-set denial still destroys decoded candidates");

    // Authority boundary proof (task 2.3): the group derivation unit must
    // not walk children, compute screen-space error, or drive Cesium
    // loading. Scan the exact source that performs derivation.
    const std::string tracker_source =
        read_source_file(GDSPATIAL_PUBLICATION_GROUPS_HEADER);
    check.expect(
        !tracker_source.empty(),
        "Publication groups header was not readable for the scan");
    const char* forbidden[] = {
        "getChildren(",
        "createChildTiles(",
        "computeScreenSpaceError(",
        "tileScreenSpaceError",
        "getNextTileToLoad(",
        "loadTileContent(",
        "updateView(",
        "requestContent(",
    };
    for (const char* token : forbidden) {
        check.expect(
            tracker_source.find(token) == std::string::npos,
            (std::string("Group derivation touched forbidden Cesium "
                         "authority API: ") +
             token)
                .c_str());
    }

    std::cout
        << "{\"schema\":\"gdspatial-legacy-ldg-publication-groups-test-v1\","
        << "\"checks\":" << check.total
        << ",\"passed\":" << check.passed << "}\n";
    return check.total == check.passed ? 0 : 1;
}
