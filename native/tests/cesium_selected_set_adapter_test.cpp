#include <gdspatial/core/cesium_selected_set_adapter.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileRefine.h>
#include <Cesium3DTilesSelection/ViewUpdateResult.h>
#include <CesiumGltf/Model.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <vector>

namespace {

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
            std::cerr << "[gdspatial-cesium-selection] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-cesium-selection] PASS (" << checks_
                  << " checks; real ViewUpdateResult, branch-local ADD/REPLACE)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

void complete(
    CheckContext& check,
    gdspatial::SpatialReadinessOverlay& readiness,
    const gdspatial::SpatialContentOwnerTag& tag,
    std::string_view label) {
    using gdspatial::SpatialReadinessResult;
    check.expect(readiness.mark_decoded(tag) == SpatialReadinessResult::accepted, label);
    check.expect(
        readiness.mark_main_prepared(tag) == SpatialReadinessResult::accepted,
        "content reaches main preparation");
    check.expect(
        readiness.mark_upload_submitted(tag) == SpatialReadinessResult::accepted,
        "content submits its upload");
    check.expect(
        readiness.mark_gpu_completion(tag, true) == SpatialReadinessResult::accepted,
        "content receives matching GPU completion");
}

void make_render_content(Cesium3DTilesSelection::Tile& tile) {
    tile.getContent().setContentKind(
        std::make_unique<
            Cesium3DTilesSelection::TileRenderContent>(
            CesiumGltf::Model{}));
}

} // namespace

int main() {
    using namespace Cesium3DTilesSelection;
    using namespace gdspatial;

    CheckContext check;
    constexpr SpatialTilesetOwnerId tileset_owner = 3001;
    constexpr SpatialAdapterOwnerId adapter_owner = 7001;
    constexpr SpatialGeneration tileset_generation = 1;

    Tile root(nullptr, "root");
    std::vector<Tile> branches;
    branches.emplace_back(nullptr, "add-parent");
    branches.back().setRefine(TileRefine::Add);
    branches.emplace_back(nullptr, "replace-parent");
    branches.back().setRefine(TileRefine::Replace);
    root.createChildTiles(std::move(branches));

    Tile& add_parent = root.getChildren()[0];
    Tile& replace_parent = root.getChildren()[1];
    std::vector<Tile> add_children;
    add_children.emplace_back(nullptr, "add-child");
    add_parent.createChildTiles(std::move(add_children));
    std::vector<Tile> replace_children;
    replace_children.emplace_back(nullptr, "replace-child-a");
    replace_children.emplace_back(nullptr, "replace-child-b");
    replace_parent.createChildTiles(std::move(replace_children));

    Tile& add_child = add_parent.getChildren()[0];
    Tile& replace_child_a = replace_parent.getChildren()[0];
    Tile& replace_child_b = replace_parent.getChildren()[1];
    make_render_content(add_parent);
    make_render_content(replace_parent);
    make_render_content(add_child);
    make_render_content(replace_child_a);
    make_render_content(replace_child_b);

    CesiumSelectedSetAdapter adapter(tileset_owner, adapter_owner);
    SpatialReadinessOverlay readiness(tileset_owner);
    const SpatialContentRegistration add_parent_registration =
        adapter.register_content(add_parent, tileset_generation);
    const SpatialContentRegistration replace_parent_registration =
        adapter.register_content(replace_parent, tileset_generation);
    const SpatialContentRegistration add_child_registration =
        adapter.register_content(add_child, tileset_generation);
    const SpatialContentRegistration replace_a_registration =
        adapter.register_content(replace_child_a, tileset_generation);
    const SpatialContentRegistration replace_b_registration =
        adapter.register_content(replace_child_b, tileset_generation);
    Tile externally_tagged(nullptr, "externally-tagged");
    const SpatialContentOwnerTag external_tag{
        tileset_owner,
        adapter_owner,
        9001,
        tileset_generation,
        1,
    };
    check.expect(
        adapter.bind_content(externally_tagged, external_tag).result ==
            SpatialCesiumAdapterResult::accepted,
        "composite may bind a worker-assigned owner tag to the exact Cesium tile");
    check.expect(
        adapter.bind_content(externally_tagged, external_tag).result ==
            SpatialCesiumAdapterResult::already_registered,
        "exact external tile binding is idempotent");

    // A parent can first enter the adapter as a structural identity while
    // Cesium selects a loaded child. When that parent content later arrives,
    // the worker-issued ticket must hydrate that placeholder rather than being
    // rejected as a duplicate tile. This is the real ordering exercised by
    // lazy nested legacy-LDG tilesets.
    Tile reconciliation_root(nullptr, "reconciliation-root");
    std::vector<Tile> reconciliation_children;
    reconciliation_children.emplace_back(nullptr, "reconciliation-child");
    reconciliation_root.createChildTiles(std::move(reconciliation_children));
    Tile& reconciliation_child = reconciliation_root.getChildren()[0];
    make_render_content(reconciliation_child);
    CesiumSelectedSetAdapter reconciliation_adapter(
        tileset_owner,
        adapter_owner + 1);
    SpatialReadinessOverlay reconciliation_readiness(tileset_owner);
    const SpatialContentRegistration reconciliation_child_registration =
        reconciliation_adapter.register_content(
            reconciliation_child,
            tileset_generation);
    ViewUpdateResult reconciliation_view;
    reconciliation_view.frameNumber = 1;
    reconciliation_view.tilesToRenderThisFrame.emplace_back(
        &reconciliation_child);
    check.expect(
        reconciliation_adapter.consume_view_update(
            reconciliation_view,
            tileset_generation,
            reconciliation_readiness) ==
            SpatialCesiumAdapterResult::accepted,
        "child selection creates a parent structural identity");
    const SpatialContentRegistration deferred_parent_ticket =
        reconciliation_adapter.reserve_content_ticket(
            tileset_generation);
    check.expect(
        deferred_parent_ticket.result ==
                SpatialCesiumAdapterResult::accepted &&
            deferred_parent_ticket.tag.content_id ==
                reconciliation_child_registration.tag.content_id + 1,
        "structural parent identity does not consume the content-ticket namespace");
    check.expect(
        reconciliation_adapter.claim_reserved_content(
            reconciliation_root,
            deferred_parent_ticket.tag,
            deferred_parent_ticket.claim_serial + 1).result ==
            SpatialCesiumAdapterResult::invalid_ticket,
        "a forged claim serial cannot bind a reserved payload ticket");
    Tile compatibility_claim_target(nullptr, "compatibility-claim-target");
    check.expect(
        reconciliation_adapter.bind_content(
            compatibility_claim_target,
            deferred_parent_ticket.tag).result ==
            SpatialCesiumAdapterResult::invalid_ticket,
        "compatibility binding cannot steal an outstanding Core-issued ticket");
    check.expect(
        reconciliation_adapter.claim_reserved_content(
            reconciliation_root,
            deferred_parent_ticket.tag,
            deferred_parent_ticket.claim_serial).result ==
            SpatialCesiumAdapterResult::accepted,
        "late parent content hydrates its structural identity");
    check.expect(
        reconciliation_adapter.claim_reserved_content(
            reconciliation_root,
            deferred_parent_ticket.tag,
            deferred_parent_ticket.claim_serial).result ==
            SpatialCesiumAdapterResult::already_registered,
        "hydrated parent identity remains idempotent");
    Tile forged_claim_target(nullptr, "forged-claim-target");
    check.expect(
        reconciliation_adapter.claim_reserved_content(
            forged_claim_target,
            deferred_parent_ticket.tag,
            deferred_parent_ticket.claim_serial).result ==
            SpatialCesiumAdapterResult::duplicate_tile,
        "a bound ticket cannot be rebound to a different Cesium tile");
    const SpatialContentRegistration released_ticket =
        reconciliation_adapter.reserve_content_ticket(
            tileset_generation);
    check.expect(
        released_ticket.result == SpatialCesiumAdapterResult::accepted &&
            reconciliation_adapter.release_reserved_content(
                released_ticket.tag,
                released_ticket.claim_serial) ==
                SpatialCesiumAdapterResult::retired,
        "a pre-bind worker failure releases its Core-issued ticket");
    Tile released_claim_target(nullptr, "released-claim-target");
    check.expect(
        reconciliation_adapter.claim_reserved_content(
            released_claim_target,
            released_ticket.tag,
            released_ticket.claim_serial).result ==
            SpatialCesiumAdapterResult::invalid_ticket,
        "a released ticket cannot publish a late stale callback");
    check.expect(
        reconciliation_adapter.snapshot().reserved_content_tickets == 0 &&
            reconciliation_adapter.snapshot().bound_content_tickets == 2 &&
            reconciliation_adapter.snapshot().terminal_content_tickets == 1,
        "ticket lease accounting distinguishes bound and terminal tickets");
    const SpatialContentRegistration forbidden_generation_advance =
        reconciliation_adapter.advance_content_generation(
            reconciliation_root,
            tileset_generation);
    check.expect(
        forbidden_generation_advance.result ==
                SpatialCesiumAdapterResult::invalid_ticket &&
            forbidden_generation_advance.tag == deferred_parent_ticket.tag &&
            reconciliation_adapter.claim_reserved_content(
                reconciliation_root,
                deferred_parent_ticket.tag,
                deferred_parent_ticket.claim_serial).result ==
                SpatialCesiumAdapterResult::already_registered,
        "generation rebinding fails closed without orphaning the owning ticket");
    check.expect(
        reconciliation_adapter.retire_content(
            reconciliation_root,
            tileset_generation) == SpatialCesiumAdapterResult::retired &&
            reconciliation_adapter.claim_reserved_content(
                reconciliation_root,
                deferred_parent_ticket.tag,
                deferred_parent_ticket.claim_serial).result ==
                SpatialCesiumAdapterResult::invalid_ticket,
        "a retired payload ticket rejects late replay without changing its structural identity");

    // Reproduce a same-tile/same-generation reuse: a delayed free callback
    // for A must not be allowed to retire B after Cesium has rebound the
    // physical Tile to B's newer payload ticket.
    Tile rebind_tile(nullptr, "rebind-tile");
    CesiumSelectedSetAdapter rebind_adapter(
        tileset_owner,
        adapter_owner + 2);
    const SpatialContentRegistration rebind_a =
        rebind_adapter.reserve_content_ticket(tileset_generation);
    check.expect(
        rebind_a.result == SpatialCesiumAdapterResult::accepted &&
            rebind_adapter.claim_reserved_content(
                rebind_tile,
                rebind_a.tag,
                rebind_a.claim_serial).result ==
                SpatialCesiumAdapterResult::accepted,
        "A claims the initial same-tile payload ticket");
    check.expect(
        rebind_adapter.retire_content(
            rebind_tile,
            rebind_a.tag,
            rebind_a.claim_serial) == SpatialCesiumAdapterResult::retired,
        "A retires before the same Cesium tile is rebound");
    const SpatialContentRegistration rebind_b =
        rebind_adapter.reserve_content_ticket(tileset_generation);
    check.expect(
        rebind_b.result == SpatialCesiumAdapterResult::accepted &&
            rebind_b.tag != rebind_a.tag &&
            rebind_adapter.claim_reserved_content(
                rebind_tile,
                rebind_b.tag,
                rebind_b.claim_serial).result ==
                SpatialCesiumAdapterResult::accepted,
        "B reclaims the same Cesium tile with a fresh payload ticket");
    check.expect(
        rebind_adapter.retire_content(
            rebind_tile,
            rebind_a.tag,
            rebind_a.claim_serial) == SpatialCesiumAdapterResult::invalid_ticket,
        "late A retirement cannot retire B after same-tile same-generation rebind");
    check.expect(
        rebind_adapter.claim_reserved_content(
            rebind_tile,
            rebind_b.tag,
            rebind_b.claim_serial).result ==
            SpatialCesiumAdapterResult::already_registered &&
            rebind_adapter.snapshot().registered_content == 1,
        "B remains bound after A's stale retirement callback");

    check.expect(
        add_parent_registration.result == SpatialCesiumAdapterResult::accepted,
        "first content registration is accepted");
    check.expect(
        adapter.register_content(add_parent, tileset_generation).result ==
            SpatialCesiumAdapterResult::already_registered,
        "content registration is stable and idempotent");
    check.expect(
        replace_parent_registration.result == SpatialCesiumAdapterResult::accepted &&
            add_child_registration.result == SpatialCesiumAdapterResult::accepted &&
            replace_a_registration.result == SpatialCesiumAdapterResult::accepted &&
            replace_b_registration.result == SpatialCesiumAdapterResult::accepted,
        "all real Cesium tiles receive owner tags");

    ViewUpdateResult initial_view;
    initial_view.frameNumber = 1;
    initial_view.tilesToRenderThisFrame.emplace_back(&add_parent);
    initial_view.tilesToRenderThisFrame.emplace_back(&replace_parent);
    check.expect(
        adapter.consume_view_update(
            initial_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::accepted,
        "adapter consumes Cesium's initial selected set");
    complete(check, readiness, add_parent_registration.tag, "ADD parent decodes");
    complete(check, readiness, replace_parent_registration.tag, "REPLACE parent decodes");
    check.expect(
        readiness.commit_at_frame_boundary(tileset_generation, 1) ==
            SpatialReadinessResult::committed,
        "initial selected set publishes at one frame boundary");
    check.expect(
        readiness.displayable_content().size() == 2,
        "both initial Cesium-selected parents are displayable");

    ViewUpdateResult mixed_view;
    mixed_view.frameNumber = 2;
    mixed_view.tilesToRenderThisFrame.emplace_back(&add_child);
    mixed_view.tilesToRenderThisFrame.emplace_back(&replace_child_a);
    mixed_view.tilesToRenderThisFrame.emplace_back(&replace_child_b);
    check.expect(
        adapter.consume_view_update(
            mixed_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::accepted,
        "adapter consumes one mixed ADD/REPLACE frame without a second traversal");

    SpatialReadinessSnapshot snapshot = readiness.snapshot();
    check.expect(snapshot.selection_groups == 2, "parent boundaries produce two readiness groups");
    check.expect(snapshot.mixed_refinement, "mixed Cesium refinement is represented explicitly");
    check.expect(
        snapshot.displayable_ancestor_groups == 2,
        "both previously displayable parents remain available as fallbacks");

    complete(check, readiness, add_child_registration.tag, "ADD child decodes");
    check.expect(
        readiness.commit_at_frame_boundary(tileset_generation, 2) ==
            SpatialReadinessResult::committed,
        "ready ADD branch publishes while unrelated REPLACE remains pending");
    snapshot = readiness.snapshot();
    check.expect(snapshot.displayable_content == 1, "only the ready ADD child is newly visible");
    check.expect(
        snapshot.displayable_ancestor_groups == 2,
        "ADD parent and pending REPLACE parent both remain visible");

    ViewUpdateResult repeated_mixed_view;
    repeated_mixed_view.frameNumber = 3;
    repeated_mixed_view.tilesToRenderThisFrame.emplace_back(&add_child);
    repeated_mixed_view.tilesToRenderThisFrame.emplace_back(&replace_child_a);
    repeated_mixed_view.tilesToRenderThisFrame.emplace_back(&replace_child_b);
    check.expect(
        adapter.consume_view_update(
            repeated_mixed_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::accepted,
        "a continuing Cesium selection advances without inventing a second generation");
    snapshot = readiness.snapshot();
    check.expect(
        snapshot.displayable_ancestor_groups == 2,
        "fallback ancestors survive across consecutive pending selection frames");
    check.expect(
        readiness.commit_at_frame_boundary(tileset_generation, 3) ==
            SpatialReadinessResult::committed,
        "already-ready ADD content republishes for the new frame while REPLACE stays pending");

    complete(check, readiness, replace_a_registration.tag, "first REPLACE child decodes");
    check.expect(
        readiness.commit_at_frame_boundary(tileset_generation, 3) ==
            SpatialReadinessResult::incomplete,
        "partial REPLACE group cannot publish");
    check.expect(
        readiness.snapshot().displayable_content == 1,
        "partial REPLACE never suppresses the independent ADD result");

    complete(check, readiness, replace_b_registration.tag, "second REPLACE child decodes");
    check.expect(
        readiness.commit_at_frame_boundary(tileset_generation, 3) ==
            SpatialReadinessResult::committed,
        "complete REPLACE group switches atomically");
    snapshot = readiness.snapshot();
    check.expect(snapshot.committed_replacement_groups == 1, "one REPLACE group is committed");
    check.expect(
        snapshot.displayable_ancestor_groups == 1,
        "REPLACE hides only its parent while ADD retains its parent");
    check.expect(snapshot.displayable_content == 3, "ADD child and both REPLACE children are visible");
    check.expect(
        readiness.displayable_content().size() == 4,
        "submission set contains three children plus the retained ADD parent");

    check.expect(
        readiness.fail_content(replace_a_registration.tag) == SpatialReadinessResult::accepted,
        "post-commit failure is routed to its exact owner tag");
    snapshot = readiness.snapshot();
    check.expect(snapshot.displayable_content == 1, "REPLACE rollback hides only its own siblings");
    check.expect(
        snapshot.displayable_ancestor_groups == 2,
        "REPLACE rollback restores its parent without disturbing ADD");

    check.expect(
        adapter.consume_view_update(
            mixed_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::stale_selection,
        "replayed Cesium selection generation is rejected");

    ViewUpdateResult duplicate_view;
    duplicate_view.frameNumber = 4;
    duplicate_view.tilesToRenderThisFrame.emplace_back(&add_child);
    duplicate_view.tilesToRenderThisFrame.emplace_back(&add_child);
    check.expect(
        adapter.consume_view_update(
            duplicate_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::duplicate_tile,
        "duplicate tile in a Cesium result fails closed");

    Tile unregistered(nullptr, "unregistered");
    make_render_content(unregistered);
    ViewUpdateResult missing_view;
    missing_view.frameNumber = 4;
    missing_view.tilesToRenderThisFrame.emplace_back(&unregistered);
    check.expect(
        adapter.consume_view_update(
            missing_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::missing_content,
        "selected content without the composite owner's tag is rejected");

    ViewUpdateResult fading_view;
    fading_view.frameNumber = 4;
    fading_view.tilesFadingOut.emplace(&add_child);
    check.expect(
        adapter.consume_view_update(fading_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::accepted &&
            adapter.fading_content(tileset_generation).size() == 1,
        "Cesium fading content is retained as a distinct retirement render set");

    ViewUpdateResult invalid_view;
    check.expect(
        adapter.consume_view_update(invalid_view, tileset_generation, readiness) ==
            SpatialCesiumAdapterResult::invalid_view_update,
        "a caller cannot invent selection generation outside Cesium's frame number");

    const SpatialCesiumAdapterSnapshot adapter_snapshot = adapter.snapshot();
    check.expect(adapter_snapshot.tracked_tile_identities == 7, "six contents plus one root identity are tracked");
    check.expect(adapter_snapshot.registered_content == 6, "metadata-only root identity is not content");
    check.expect(
        adapter.retire_content(add_child, tileset_generation) ==
            SpatialCesiumAdapterResult::retired,
        "explicit Cesium free retires the tile identity");
    check.expect(
        adapter.retire_all(tileset_generation) == SpatialCesiumAdapterResult::retired,
        "tileset teardown retires the remaining identity registry");
    check.expect(adapter.snapshot().tracked_tile_identities == 0, "adapter teardown reaches zero");

    return check.finish();
}
