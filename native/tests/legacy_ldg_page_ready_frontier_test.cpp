#include "features/gaussian/legacy_ldg_page_ready_frontier.h"

#include <Cesium3DTilesSelection/Tile.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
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

using gdspatial::gaussian::LegacyLdgPageReadyFrontier;
using gdspatial::gaussian::LegacyLdgPublicationResourceView;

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

[[nodiscard]] LegacyLdgPublicationResourceView make_view(
    gdspatial::SpatialContentId content_id,
    const Cesium3DTilesSelection::Tile* tile,
    bool selected,
    bool gpu_ready,
    bool main_prepared = true) {
    LegacyLdgPublicationResourceView view;
    view.tag = make_tag(content_id);
    view.owning_tile = tile;
    view.main_prepared = main_prepared;
    view.retiring = false;
    view.selected = selected;
    view.gpu_ready = gpu_ready;
    return view;
}

// Keep this fixture intentionally small and explicit. It uses the same real
// Cesium Tile parent links as the publication-groups unit; the frontier only
// walks those parent links and never asks Cesium to select or load content.
struct Fixture final {
    Cesium3DTilesSelection::Tile root{nullptr, "root"};

    Fixture() {
        std::vector<Cesium3DTilesSelection::Tile> children;
        children.emplace_back(nullptr, "coverA");
        children.emplace_back(nullptr, "coverB");
        children.emplace_back(nullptr, "reverseAncestor");
        children.emplace_back(nullptr, "addParent");
        children.emplace_back(nullptr, "initialReady");
        children.emplace_back(nullptr, "initialPending");
        children.emplace_back(nullptr, "stale");
        children.emplace_back(nullptr, "conflictOuter");
        root.createChildTiles(std::move(children));

        std::vector<Cesium3DTilesSelection::Tile> cover_a_children;
        cover_a_children.emplace_back(nullptr, "coverALeaf1");
        cover_a_children.emplace_back(nullptr, "coverALeaf2");
        cover_a().setRefine(Cesium3DTilesSelection::TileRefine::Replace);
        cover_a().createChildTiles(std::move(cover_a_children));

        std::vector<Cesium3DTilesSelection::Tile> cover_b_children;
        cover_b_children.emplace_back(nullptr, "coverBLeaf");
        cover_b().setRefine(Cesium3DTilesSelection::TileRefine::Replace);
        cover_b().createChildTiles(std::move(cover_b_children));

        std::vector<Cesium3DTilesSelection::Tile> reverse_children;
        reverse_children.emplace_back(nullptr, "reverseLeaf1");
        reverse_children.emplace_back(nullptr, "reverseLeaf2");
        reverse_ancestor().setRefine(
            Cesium3DTilesSelection::TileRefine::Replace);
        reverse_ancestor().createChildTiles(std::move(reverse_children));

        std::vector<Cesium3DTilesSelection::Tile> add_children;
        add_children.emplace_back(nullptr, "addChild");
        add_parent().setRefine(Cesium3DTilesSelection::TileRefine::Add);
        add_parent().createChildTiles(std::move(add_children));

        std::vector<Cesium3DTilesSelection::Tile> conflict_outer_children;
        conflict_outer_children.emplace_back(nullptr, "conflictInner");
        conflict_outer().setRefine(
            Cesium3DTilesSelection::TileRefine::Replace);
        conflict_outer().createChildTiles(
            std::move(conflict_outer_children));
        std::vector<Cesium3DTilesSelection::Tile> conflict_inner_children;
        conflict_inner_children.emplace_back(nullptr, "conflictLeaf1");
        conflict_inner_children.emplace_back(nullptr, "conflictLeaf2");
        conflict_inner().setRefine(
            Cesium3DTilesSelection::TileRefine::Replace);
        conflict_inner().createChildTiles(
            std::move(conflict_inner_children));
    }

    [[nodiscard]] Cesium3DTilesSelection::Tile& cover_a() {
        return root.getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& cover_b() {
        return root.getChildren()[1];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& reverse_ancestor() {
        return root.getChildren()[2];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& add_parent() {
        return root.getChildren()[3];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& initial_ready() {
        return root.getChildren()[4];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& initial_pending() {
        return root.getChildren()[5];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& stale() {
        return root.getChildren()[6];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& conflict_outer() {
        return root.getChildren()[7];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& cover_a_leaf1() {
        return cover_a().getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& cover_a_leaf2() {
        return cover_a().getChildren()[1];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& cover_b_leaf() {
        return cover_b().getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& reverse_leaf1() {
        return reverse_ancestor().getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& reverse_leaf2() {
        return reverse_ancestor().getChildren()[1];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& add_child() {
        return add_parent().getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& conflict_inner() {
        return conflict_outer().getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& conflict_leaf1() {
        return conflict_inner().getChildren()[0];
    }
    [[nodiscard]] Cesium3DTilesSelection::Tile& conflict_leaf2() {
        return conflict_inner().getChildren()[1];
    }
};

constexpr gdspatial::SpatialContentId id_cover_a = 1;
constexpr gdspatial::SpatialContentId id_cover_a_leaf1 = 2;
constexpr gdspatial::SpatialContentId id_cover_a_leaf2 = 3;
constexpr gdspatial::SpatialContentId id_cover_b = 4;
constexpr gdspatial::SpatialContentId id_cover_b_leaf = 5;
constexpr gdspatial::SpatialContentId id_reverse_ancestor = 6;
constexpr gdspatial::SpatialContentId id_reverse_leaf1 = 7;
constexpr gdspatial::SpatialContentId id_reverse_leaf2 = 8;
constexpr gdspatial::SpatialContentId id_add_parent = 9;
constexpr gdspatial::SpatialContentId id_add_child = 10;
constexpr gdspatial::SpatialContentId id_initial_ready = 11;
constexpr gdspatial::SpatialContentId id_initial_pending = 12;
constexpr gdspatial::SpatialContentId id_stale = 13;
constexpr gdspatial::SpatialContentId id_conflict_outer = 14;
constexpr gdspatial::SpatialContentId id_conflict_inner = 15;
constexpr gdspatial::SpatialContentId id_conflict_leaf1 = 16;
constexpr gdspatial::SpatialContentId id_conflict_leaf2 = 17;

[[nodiscard]] std::vector<gdspatial::SpatialContentOwnerTag> tags(
    std::initializer_list<gdspatial::SpatialContentId> ids) {
    std::vector<gdspatial::SpatialContentOwnerTag> result;
    result.reserve(ids.size());
    for (const auto id : ids) {
        result.push_back(make_tag(id));
    }
    return result;
}

} // namespace

int main() {
    using Cesium3DTilesSelection::TileRefine;
    Check check;
    LegacyLdgPageReadyFrontier frontier;

    // Two first-content pages below the root have no displayed cover. A
    // ready page can advance by itself while its unready sibling remains off.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(
                id_initial_ready,
                &fixture.initial_ready(),
                false,
                true),
            make_view(
                id_initial_pending,
                &fixture.initial_pending(),
                false,
                false),
        };
        const auto plan = frontier.evaluate(
            resources,
            tags({id_initial_ready, id_initial_pending}),
            false);
        check.expect(
            !plan.blocked && plan.initial_page_count == 1,
            "Ready no-cover initial page was not admitted independently");
        check.expect(
            plan.flip_allowed[0] && plan.flip_target[0] &&
                !plan.flip_allowed[1],
            "Unready no-cover sibling was published with its ready peer");
    }

    // A forward REPLACE group is atomic: one missing GPU completion keeps its
    // ancestor displayed; once all members are ready, the same boundary flips
    // the ancestor off and every child on.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(id_cover_a, &fixture.cover_a(), true, true),
            make_view(
                id_cover_a_leaf1,
                &fixture.cover_a_leaf1(),
                false,
                true),
            make_view(
                id_cover_a_leaf2,
                &fixture.cover_a_leaf2(),
                false,
                false),
        };
        const auto incomplete = frontier.evaluate(
            resources,
            tags({id_cover_a_leaf1, id_cover_a_leaf2}),
            false);
        check.expect(
            incomplete.groups.size() == 1 &&
                !incomplete.groups[0].reverse_refinement &&
                !incomplete.groups[0].publishable(),
            "Incomplete REPLACE subgroup became publishable");
        check.expect(
            !incomplete.flip_allowed[0] &&
                !incomplete.flip_allowed[1] &&
                !incomplete.flip_allowed[2],
            "Incomplete REPLACE subgroup did not retain its ancestor");

        resources[2].gpu_ready = true;
        const auto complete = frontier.evaluate(
            resources,
            tags({id_cover_a_leaf1, id_cover_a_leaf2}),
            false);
        check.expect(
            complete.publishable_group_count == 1 &&
                complete.flip_allowed[0] && !complete.flip_target[0] &&
                complete.flip_allowed[1] && complete.flip_target[1] &&
                complete.flip_allowed[2] && complete.flip_target[2],
            "Complete REPLACE subgroup did not switch its one boundary");
    }

    // Reverse refinement is also one atomic group: a ready incoming ancestor
    // replaces all currently displayed descendants together.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(
                id_reverse_ancestor,
                &fixture.reverse_ancestor(),
                false,
                true),
            make_view(
                id_reverse_leaf1,
                &fixture.reverse_leaf1(),
                true,
                true),
            make_view(
                id_reverse_leaf2,
                &fixture.reverse_leaf2(),
                true,
                true),
        };
        const auto plan = frontier.evaluate(
            resources,
            tags({id_reverse_ancestor}),
            false);
        check.expect(
            plan.groups.size() == 1 &&
                plan.groups[0].reverse_refinement &&
                plan.groups[0].outgoing.size() == 2 &&
                plan.publishable_group_count == 1,
            "Ready reverse refinement did not group all descendants");
        check.expect(
            plan.flip_allowed[0] && plan.flip_target[0] &&
                plan.flip_allowed[1] && !plan.flip_target[1] &&
                plan.flip_allowed[2] && !plan.flip_target[2],
            "Reverse refinement did not replace descendants atomically");
    }

    // A displayed page that is neither selected nor protected as a REPLACE
    // cover may leave independently.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(id_stale, &fixture.stale(), true, true),
        };
        const auto plan = frontier.evaluate(resources, {}, false);
        check.expect(
            !plan.blocked && plan.removal_count == 1 &&
                plan.flip_allowed[0] && !plan.flip_target[0],
            "Unprotected deselected page did not leave independently");
    }

    // Missing selected evidence fails closed for removals, but an unrelated
    // ready no-cover addition is still safe to expose.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(
                id_initial_ready,
                &fixture.initial_ready(),
                false,
                true),
            make_view(id_stale, &fixture.stale(), true, true),
        };
        const auto plan = frontier.evaluate(
            resources,
            tags({id_initial_ready, 999}),
            false);
        check.expect(
            plan.blocked && plan.initial_page_count == 1 &&
                plan.flip_allowed[0] && plan.flip_target[0],
            "Missing selected resource blocked an unrelated ready addition");
        check.expect(
            plan.removal_count == 0 && !plan.flip_allowed[1],
            "Missing selected resource allowed a fail-open removal");
    }

    // A selection failure is an authority failure, so no page may flip even
    // when its immutable resource snapshot is otherwise ready.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(
                id_initial_ready,
                &fixture.initial_ready(),
                false,
                true),
        };
        const auto plan = frontier.evaluate(
            resources,
            tags({id_initial_ready}),
            true);
        check.expect(
            plan.blocked && !plan.any_publish() &&
                !plan.flip_allowed[0] && !plan.flip_target[0],
            "Selection failure produced a page flip");
    }

    // ADD children retain their displayed ADD parent. They are not a
    // replaceable cover group, but Cesium ADD semantics permit the ready child
    // to publish independently while the parent remains displayed.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(id_add_parent, &fixture.add_parent(), true, true),
            make_view(id_add_child, &fixture.add_child(), false, true),
        };
        check.expect(
            fixture.add_parent().getRefine() == TileRefine::Add,
            "ADD fixture did not retain Cesium ADD refinement");
        const auto plan = frontier.evaluate(
            resources,
            tags({id_add_parent, id_add_child}),
            false);
        check.expect(
            plan.initial_page_count == 1 && plan.flip_allowed[1] &&
                plan.flip_target[1] && !plan.flip_allowed[0],
            "ADD child did not publish independently with parent retained");
    }

    // Two overlapping reverse groups claim the same displayed descendants.
    // The conflict is fail-closed: neither group is publishable and no side
    // flips are emitted.
    {
        Fixture fixture;
        std::vector<LegacyLdgPublicationResourceView> resources{
            make_view(
                id_conflict_outer,
                &fixture.conflict_outer(),
                false,
                true),
            make_view(
                id_conflict_inner,
                &fixture.conflict_inner(),
                false,
                true),
            make_view(
                id_conflict_leaf1,
                &fixture.conflict_leaf1(),
                true,
                true),
            make_view(
                id_conflict_leaf2,
                &fixture.conflict_leaf2(),
                true,
                true),
        };
        const auto plan = frontier.evaluate(
            resources,
            tags({id_conflict_outer, id_conflict_inner}),
            false);
        check.expect(
            plan.blocked && plan.groups.size() == 2 &&
                plan.groups[0].conflicted && plan.groups[1].conflicted &&
                plan.publishable_group_count == 0,
            "Overlapping reverse groups were not marked conflicted");
        check.expect(
            !plan.any_publish() &&
                std::all_of(
                    plan.flip_allowed.begin(),
                    plan.flip_allowed.end(),
                    [](bool allowed) { return !allowed; }),
            "Conflicted reverse groups emitted a partial flip");
    }

    std::cout
        << "{\"schema\":\"gdspatial-legacy-ldg-page-ready-frontier-test-v1\","
        << "\"checks\":" << check.total
        << ",\"passed\":" << check.passed << "}\n";
    return check.total == check.passed ? 0 : 1;
}
