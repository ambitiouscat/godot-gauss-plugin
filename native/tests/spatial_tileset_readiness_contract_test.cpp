#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <cstdlib>
#include <iostream>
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
            std::cerr << "[gdspatial-readiness] FAIL (" << failures_ << "/" << checks_
                      << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-readiness] PASS (" << checks_
                  << " checks; generation-safe ADD/REPLACE readiness)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

gdspatial::SpatialContentOwnerTag make_tag(
    gdspatial::SpatialGeneration tileset_generation,
    gdspatial::SpatialContentId content_id,
    gdspatial::SpatialGeneration content_generation,
    gdspatial::SpatialAdapterOwnerId adapter_owner_id = 7001) {
    return gdspatial::SpatialContentOwnerTag{
        3001,
        adapter_owner_id,
        content_id,
        tileset_generation,
        content_generation,
    };
}

void complete_upload(
    CheckContext& check,
    gdspatial::SpatialReadinessOverlay& overlay,
    const gdspatial::SpatialContentOwnerTag& tag,
    std::string_view label_prefix) {
    using gdspatial::SpatialReadinessResult;
    check.expect(
        overlay.mark_decoded(tag) == SpatialReadinessResult::accepted,
        label_prefix == "replace-a" ? "replacement A decodes" : "content decodes");
    check.expect(
        overlay.mark_main_prepared(tag) == SpatialReadinessResult::accepted,
        label_prefix == "replace-a" ? "replacement A reaches main preparation"
                                     : "content reaches main preparation");
    check.expect(
        overlay.mark_upload_submitted(tag) == SpatialReadinessResult::accepted,
        label_prefix == "replace-a" ? "replacement A submits upload"
                                     : "content submits upload");
    check.expect(
        overlay.mark_gpu_completion(tag, true) == SpatialReadinessResult::accepted,
        label_prefix == "replace-a" ? "replacement A receives completion proof"
                                     : "content receives completion proof");
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialReadinessContractIdentity& identity = spatial_readiness_contract_identity();
    check.expect(
        identity.id == "gdspatial.spatial_core.readiness.internal.v1",
        "compiled readiness identity matches the checked contract");
    check.expect(
        identity.gpu_completion_primitive == "rendering_device_fence_backed_completion",
        "compiled completion primitive is fence-backed");

    SpatialTilesetLifecycle lifecycle(3001);
    const SpatialTilesetLifecycleSnapshot cold = lifecycle.snapshot();
    check.expect(cold.state == SpatialTilesetState::unloaded, "tileset starts unloaded");
    check.expect(cold.active_generation == 0, "scene presence does not create a generation");
    check.expect(!cold.accepting_callbacks, "scene presence does not accept callbacks");
    check.expect(!cold.accepting_view_requests, "view registration cannot imply loading");

    const SpatialLoadRequest load = lifecycle.request_load();
    check.expect(load.result == SpatialTilesetLifecycleResult::accepted, "explicit load is accepted");
    check.expect(load.generation == 1, "first explicit load creates generation one");
    check.expect(
        lifecycle.snapshot().state == SpatialTilesetState::loading_root,
        "explicit load enters root loading");
    check.expect(lifecycle.accepts_callback(load.generation), "current root callback is accepted");
    check.expect(
        lifecycle.mark_root_ready(load.generation + 1) ==
            SpatialTilesetLifecycleResult::stale_generation,
        "future root callback is rejected");
    check.expect(
        lifecycle.mark_root_ready(load.generation) == SpatialTilesetLifecycleResult::accepted,
        "current root metadata enters streaming");
    check.expect(
        lifecycle.snapshot().accepting_view_requests,
        "streaming admits view-driven requests");
    check.expect(
        lifecycle.pause_streaming() == SpatialTilesetLifecycleResult::accepted,
        "pause is explicit");
    check.expect(!lifecycle.snapshot().accepting_view_requests, "pause stops new view requests");
    check.expect(lifecycle.accepts_callback(load.generation), "pause preserves admitted callbacks");
    check.expect(
        lifecycle.pause_streaming() == SpatialTilesetLifecycleResult::already_in_state,
        "repeated pause is idempotent");
    check.expect(
        lifecycle.resume_streaming() == SpatialTilesetLifecycleResult::accepted,
        "resume is explicit");

    SpatialReadinessOverlay preselection_overlay(3001);
    const SpatialContentOwnerTag preselected =
        make_tag(load.generation, 8001, 1);
    check.expect(
        preselection_overlay.admit_content(preselected) ==
            SpatialReadinessResult::accepted,
        "composite worker admission may precede the first Cesium selected set");
    check.expect(
        preselection_overlay.admit_content(preselected) ==
            SpatialReadinessResult::already_applied,
        "pre-selection admission is idempotent for the exact owner tag");
    complete_upload(
        check,
        preselection_overlay,
        preselected,
        "preselected");
    check.expect(
        !preselection_overlay.snapshot().active_selection &&
            preselection_overlay.snapshot().render_ready_content == 1,
        "GPU completion before selection is tracked but not displayable");
    check.expect(
        preselection_overlay.consume_cesium_selection(
            load.generation,
            1,
            SpatialRefinementMode::add,
            false,
            {preselected}) == SpatialReadinessResult::accepted,
        "the real Cesium selection adopts the already prepared content");
    check.expect(
        preselection_overlay.commit_at_frame_boundary(
            load.generation,
            1) == SpatialReadinessResult::committed,
        "pre-selection GPU completion publishes only at the selected frame boundary");
    check.expect(
        preselection_overlay.invalidate_tileset_generation(
            load.generation) == SpatialReadinessResult::accepted &&
            preselection_overlay.retire_all(load.generation) ==
                SpatialReadinessResult::accepted,
        "pre-selection path invalidates and retires to zero");

    SpatialReadinessOverlay overlay(3001);
    const SpatialContentOwnerTag replacement_a = make_tag(load.generation, 8101, 1);
    const SpatialContentOwnerTag replacement_b = make_tag(load.generation, 8102, 1);
    check.expect(
        overlay.consume_cesium_selection(
            load.generation,
            1,
            SpatialRefinementMode::replace,
            true,
            {replacement_a, replacement_b}) == SpatialReadinessResult::accepted,
        "overlay consumes the current Cesium replacement set");

    SpatialReadinessSnapshot readiness = overlay.snapshot();
    check.expect(readiness.active_selection, "replacement selection is active");
    check.expect(readiness.selected_content == 2, "two Cesium-selected contents are tracked");
    check.expect(readiness.ancestor_displayable, "ancestor starts displayable");
    check.expect(readiness.displayable_content == 0, "children do not publish on admission");
    check.expect(
        overlay.commit_at_frame_boundary(load.generation, 1) ==
            SpatialReadinessResult::incomplete,
        "admission alone cannot commit replacement");
    check.expect(
        overlay.mark_gpu_completion(replacement_a, true) ==
            SpatialReadinessResult::invalid_order,
        "GPU completion before upload submission is rejected");

    complete_upload(check, overlay, replacement_a, "replace-a");
    readiness = overlay.snapshot();
    check.expect(readiness.render_ready_content == 1, "one completed child is render-ready");
    check.expect(readiness.displayable_content == 0, "partial REPLACE set remains hidden");
    check.expect(readiness.ancestor_displayable, "partial REPLACE keeps the ancestor");
    check.expect(
        overlay.commit_at_frame_boundary(load.generation, 1) ==
            SpatialReadinessResult::incomplete,
        "partial REPLACE cannot commit at a frame boundary");

    // v2/allow-holes expectation: an explicit forbid_holes=false selection
    // may publish the first matching-generation ready page from a partial
    // REPLACE set only for a contentless-root initial group with no displayed
    // ancestor cover. The v1 overlay above remains atomic and keeps its
    // ancestor until every selected replacement page is ready. The trailing
    // policy argument is the smallest extension needed by this readiness
    // fixture and stays defaulted to true for every existing v1 caller.
    SpatialReadinessOverlay allow_holes_overlay(3001);
    check.expect(
        allow_holes_overlay.consume_cesium_selection(
            load.generation,
            1,
            SpatialRefinementMode::replace,
            false,
            {replacement_a, replacement_b},
            false) == SpatialReadinessResult::accepted,
        "v2 allow-holes REPLACE selection is accepted");
    complete_upload(
        check,
        allow_holes_overlay,
        replacement_a,
        "replace-a");
    check.expect(
        allow_holes_overlay.commit_at_frame_boundary(
            load.generation,
            1) == SpatialReadinessResult::committed,
        "v2 allow-holes publishes the first ready REPLACE page");
    const SpatialReadinessSnapshot allow_holes_readiness =
        allow_holes_overlay.snapshot();
    check.expect(
        allow_holes_readiness.render_ready_content == 1 &&
            allow_holes_readiness.displayable_content == 1 &&
            !allow_holes_readiness.ancestor_displayable &&
            allow_holes_overlay.is_displayable(replacement_a) &&
            !allow_holes_overlay.is_displayable(replacement_b),
        "v2 allow-holes exposes only the ready page from a partial set");

    SpatialReadinessOverlay covered_allow_holes_overlay(3001);
    check.expect(
        covered_allow_holes_overlay.consume_cesium_selection(
            load.generation,
            1,
            SpatialRefinementMode::replace,
            true,
            {replacement_a, replacement_b},
            false) == SpatialReadinessResult::accepted,
        "covered v2 allow-holes REPLACE selection is accepted");
    complete_upload(
        check,
        covered_allow_holes_overlay,
        replacement_a,
        "replace-a");
    const SpatialReadinessSnapshot covered_partial =
        covered_allow_holes_overlay.snapshot();
    check.expect(
        covered_partial.render_ready_content == 1 &&
            covered_partial.displayable_content == 0 &&
            covered_partial.ancestor_displayable &&
            !covered_allow_holes_overlay.is_displayable(replacement_a) &&
            covered_allow_holes_overlay.commit_at_frame_boundary(
                load.generation,
                1) == SpatialReadinessResult::incomplete,
        "covered v2 allow-holes keeps a partial REPLACE child behind its ancestor");
    complete_upload(
        check,
        covered_allow_holes_overlay,
        replacement_b,
        "replace-b");
    check.expect(
        covered_allow_holes_overlay.commit_at_frame_boundary(
            load.generation,
            1) == SpatialReadinessResult::committed,
        "covered v2 allow-holes commits only after the full REPLACE set is ready");

    SpatialContentOwnerTag wrong_adapter = replacement_b;
    wrong_adapter.adapter_owner_id = 7999;
    check.expect(
        overlay.mark_decoded(wrong_adapter) == SpatialReadinessResult::owner_mismatch,
        "adapter owner mismatch is rejected");
    SpatialContentOwnerTag stale_content = replacement_b;
    stale_content.content_generation = 99;
    check.expect(
        overlay.mark_decoded(stale_content) == SpatialReadinessResult::stale_generation,
        "stale content generation is rejected");

    complete_upload(check, overlay, replacement_b, "replace-b");
    readiness = overlay.snapshot();
    check.expect(readiness.render_ready_content == 2, "the complete replacement set is ready");
    check.expect(readiness.displayable_content == 0, "GPU completion is not frame publication");
    check.expect(readiness.ancestor_displayable, "ancestor survives until frame commit");
    check.expect(
        overlay.commit_at_frame_boundary(load.generation, 1) ==
            SpatialReadinessResult::committed,
        "complete replacement set commits at a frame boundary");
    readiness = overlay.snapshot();
    check.expect(readiness.replacement_committed, "replacement commit is recorded");
    check.expect(!readiness.ancestor_displayable, "committed REPLACE hides the ancestor");
    check.expect(readiness.displayable_content == 2, "committed REPLACE publishes all children");
    check.expect(
        overlay.commit_at_frame_boundary(load.generation, 1) ==
            SpatialReadinessResult::already_applied,
        "repeated frame commit is idempotent");
    check.expect(
        lifecycle.mark_first_content_ready(load.generation) ==
            SpatialTilesetLifecycleResult::accepted,
        "first content readiness is a distinct lifecycle event");
    check.expect(
        lifecycle.mark_first_content_ready(load.generation) ==
            SpatialTilesetLifecycleResult::already_in_state,
        "first content readiness emits once per generation");
    check.expect(
        lifecycle.mark_view_quiescent(load.generation) ==
            SpatialTilesetLifecycleResult::accepted,
        "view quiescence is independently observable");
    check.expect(
        lifecycle.mark_streaming_stats_changed(load.generation) ==
            SpatialTilesetLifecycleResult::accepted,
        "streaming statistics are independently observable");

    const SpatialContentOwnerTag add_ready = make_tag(load.generation, 8201, 1);
    const SpatialContentOwnerTag add_denied = make_tag(load.generation, 8202, 1);
    check.expect(
        overlay.consume_cesium_selection(
            load.generation,
            2,
            SpatialRefinementMode::add,
            true,
            {add_ready, add_denied}) == SpatialReadinessResult::accepted,
        "overlay consumes a newer Cesium ADD set");
    check.expect(
        overlay.deny_content_by_budget(add_denied) == SpatialReadinessResult::accepted,
        "budget denial is terminal without publication");
    check.expect(
        overlay.mark_gpu_completion(add_ready, false) == SpatialReadinessResult::invalid_order,
        "proof cannot bypass the ADD upload sequence");
    complete_upload(check, overlay, add_ready, "add-ready");
    check.expect(
        overlay.commit_at_frame_boundary(load.generation, 2) ==
            SpatialReadinessResult::committed,
        "ready ADD child publishes at a frame boundary");
    readiness = overlay.snapshot();
    check.expect(readiness.ancestor_displayable, "ADD always retains its available parent");
    check.expect(readiness.displayable_content == 1, "ADD publishes only the ready child");
    check.expect(readiness.terminal_content == 1, "denied ADD child remains terminal");
    check.expect(
        overlay.commit_at_frame_boundary(load.generation, 1) ==
            SpatialReadinessResult::stale_generation,
        "old selection frame commit is rejected");

    SpatialReadinessOverlay rollback_overlay(3001);
    const SpatialContentOwnerTag rollback_a = make_tag(load.generation, 8251, 1);
    const SpatialContentOwnerTag rollback_b = make_tag(load.generation, 8252, 1);
    check.expect(
        rollback_overlay.consume_cesium_selection(
            load.generation,
            1,
            SpatialRefinementMode::replace,
            true,
            {rollback_a, rollback_b}) == SpatialReadinessResult::accepted,
        "rollback fixture consumes a replacement set");
    complete_upload(check, rollback_overlay, rollback_a, "rollback-a");
    complete_upload(check, rollback_overlay, rollback_b, "rollback-b");
    check.expect(
        rollback_overlay.commit_at_frame_boundary(load.generation, 1) ==
            SpatialReadinessResult::committed,
        "rollback fixture commits its complete set");
    check.expect(
        rollback_overlay.fail_content(rollback_a) == SpatialReadinessResult::accepted,
        "post-commit replacement failure is accepted");
    const SpatialReadinessSnapshot rolled_back = rollback_overlay.snapshot();
    check.expect(rolled_back.ancestor_displayable, "post-commit failure restores the ancestor");
    check.expect(!rolled_back.replacement_committed, "post-commit failure clears group commit");
    check.expect(rolled_back.displayable_content == 0, "post-commit failure hides the whole group");
    check.expect(
        rollback_overlay.consume_cesium_selection(
            load.generation,
            2,
            static_cast<SpatialRefinementMode>(99),
            true,
            {rollback_a}) == SpatialReadinessResult::invalid_selection,
        "unknown refinement mode fails closed");

    SpatialReadinessOverlay isolation_overlay(3001);
    const SpatialContentOwnerTag prior_selection = make_tag(load.generation, 8261, 1);
    const SpatialContentOwnerTag current_selection = make_tag(load.generation, 8262, 1);
    check.expect(
        isolation_overlay.consume_cesium_selection(
            load.generation,
            1,
            SpatialRefinementMode::replace,
            true,
            {prior_selection}) == SpatialReadinessResult::accepted,
        "selection-isolation fixture admits its prior set");
    check.expect(
        isolation_overlay.consume_cesium_selection(
            load.generation,
            2,
            SpatialRefinementMode::replace,
            true,
            {current_selection}) == SpatialReadinessResult::accepted,
        "selection-isolation fixture advances to the current set");
    complete_upload(check, isolation_overlay, current_selection, "isolation-current");
    check.expect(
        isolation_overlay.commit_at_frame_boundary(load.generation, 2) ==
            SpatialReadinessResult::committed,
        "selection-isolation fixture commits the current set");
    check.expect(
        isolation_overlay.fail_content(prior_selection) == SpatialReadinessResult::accepted,
        "late failure of unselected content remains recordable");
    const SpatialReadinessSnapshot isolated = isolation_overlay.snapshot();
    check.expect(isolated.replacement_committed, "unselected failure does not undo current commit");
    check.expect(!isolated.ancestor_displayable, "unselected failure does not restore old fallback");
    check.expect(isolated.displayable_content == 1, "unselected failure leaves current content visible");

    const SpatialContentOwnerTag pending = make_tag(load.generation, 8301, 1);
    check.expect(
        overlay.consume_cesium_selection(
            load.generation,
            3,
            SpatialRefinementMode::replace,
            true,
            {pending}) == SpatialReadinessResult::accepted,
        "a later replacement selection is accepted");
    check.expect(
        overlay.mark_decoded(pending) == SpatialReadinessResult::accepted,
        "pending replacement decodes");
    check.expect(
        overlay.mark_main_prepared(pending) == SpatialReadinessResult::accepted,
        "pending replacement reaches main thread");
    check.expect(
        overlay.mark_upload_submitted(pending) == SpatialReadinessResult::accepted,
        "pending replacement submits upload");
    check.expect(
        lifecycle.begin_unload() == SpatialTilesetLifecycleResult::accepted,
        "unload enters stopping and invalidates lifecycle callbacks");
    check.expect(!lifecycle.accepts_callback(load.generation), "old lifecycle generation is closed");
    check.expect(
        overlay.invalidate_tileset_generation(load.generation) ==
            SpatialReadinessResult::accepted,
        "logical cancellation invalidates overlay publication");
    check.expect(
        overlay.mark_gpu_completion(pending, true) ==
            SpatialReadinessResult::stale_generation,
        "late GPU completion cannot publish after invalidation");
    readiness = overlay.snapshot();
    check.expect(readiness.ignored_callbacks >= 3, "ignored callback telemetry is retained");
    check.expect(readiness.ancestor_displayable, "unload invalidation preserves ancestor fallback");
    check.expect(readiness.displayable_content == 0, "unload invalidation hides all children");
    check.expect(
        lifecycle.finish_unload(false) == SpatialTilesetLifecycleResult::drain_pending,
        "owned work blocks unload completion");
    const SpatialContentOwnerTag premature_next_generation =
        make_tag(load.generation + 1, 8302, 1);
    check.expect(
        overlay.consume_cesium_selection(
            load.generation + 1,
            1,
            SpatialRefinementMode::replace,
            true,
            {premature_next_generation}) == SpatialReadinessResult::invalid_order,
        "new tileset generation waits for old content retirement");
    check.expect(
        overlay.retire_all(load.generation) == SpatialReadinessResult::accepted,
        "content records retire after invalidation");
    check.expect(overlay.snapshot().tracked_content == 0, "retirement reconciles content to zero");
    check.expect(
        lifecycle.finish_unload(true) == SpatialTilesetLifecycleResult::accepted,
        "drained unload reaches unloaded");
    check.expect(
        lifecycle.snapshot().state == SpatialTilesetState::unloaded,
        "tileset returns to unloaded");

    const std::vector<SpatialTilesetEvent> first_events = lifecycle.consume_events();
    check.expect(first_events.size() == 5, "root/content/view/stats/unload events stay distinct");
    check.expect(first_events[0].kind == SpatialTilesetEventKind::root_ready, "root event is first");
    check.expect(
        first_events[1].kind == SpatialTilesetEventKind::first_content_ready,
        "content event is distinct from root readiness");
    check.expect(first_events[2].kind == SpatialTilesetEventKind::view_quiescent, "view event is distinct");
    check.expect(
        first_events[3].kind == SpatialTilesetEventKind::streaming_stats_changed,
        "statistics event is distinct");
    check.expect(first_events[4].kind == SpatialTilesetEventKind::unloaded, "unload event is last");

    const SpatialLoadRequest reload = lifecycle.request_load();
    check.expect(reload.result == SpatialTilesetLifecycleResult::accepted, "explicit reload is accepted");
    check.expect(reload.generation > load.generation, "reload receives a newer generation");
    check.expect(
        lifecycle.mark_root_ready(load.generation) ==
            SpatialTilesetLifecycleResult::stale_generation,
        "old root callback cannot enter the new generation");
    check.expect(
        lifecycle.fail(reload.generation) == SpatialTilesetLifecycleResult::accepted,
        "current setup failure enters failed");
    check.expect(lifecycle.snapshot().state == SpatialTilesetState::failed, "failure state is explicit");
    check.expect(!lifecycle.accepts_callback(reload.generation), "failure invalidates callbacks");
    const SpatialLoadRequest retry = lifecycle.request_load();
    check.expect(retry.result == SpatialTilesetLifecycleResult::accepted, "failure requires explicit retry");
    check.expect(retry.generation > reload.generation, "retry receives another generation");
    const std::vector<SpatialTilesetEvent> retry_events = lifecycle.consume_events();
    check.expect(retry_events.size() == 1, "retry preserves an unconsumed failure event");
    check.expect(
        retry_events[0].kind == SpatialTilesetEventKind::failure,
        "preserved retry event remains a failure");

    SpatialReadinessOverlay proof_failure_overlay(3001);
    const SpatialContentOwnerTag proof_failure = make_tag(retry.generation, 8401, 1);
    check.expect(
        proof_failure_overlay.consume_cesium_selection(
            retry.generation,
            1,
            SpatialRefinementMode::replace,
            true,
            {proof_failure}) == SpatialReadinessResult::accepted,
        "proof-failure fixture consumes selection");
    check.expect(
        proof_failure_overlay.mark_decoded(proof_failure) == SpatialReadinessResult::accepted,
        "proof-failure fixture decodes");
    check.expect(
        proof_failure_overlay.mark_main_prepared(proof_failure) ==
            SpatialReadinessResult::accepted,
        "proof-failure fixture reaches main preparation");
    check.expect(
        proof_failure_overlay.mark_upload_submitted(proof_failure) ==
            SpatialReadinessResult::accepted,
        "proof-failure fixture submits upload");
    check.expect(
        proof_failure_overlay.mark_gpu_completion(proof_failure, false) ==
            SpatialReadinessResult::completion_proof_rejected,
        "invalid completion proof fails closed");
    check.expect(
        proof_failure_overlay.commit_at_frame_boundary(retry.generation, 1) ==
            SpatialReadinessResult::incomplete,
        "failed completion proof cannot commit replacement");
    check.expect(
        proof_failure_overlay.snapshot().ancestor_displayable,
        "proof failure retains the ancestor");

    return check.finish();
}
