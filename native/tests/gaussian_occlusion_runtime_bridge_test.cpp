#include <gdspatial/gaussian/gaussian_occlusion_runtime_bridge.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileOcclusionRendererProxy.h>
#include <CesiumGeometry/OrientedBoundingBox.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Cesium3DTilesSelection::Tile;
using Cesium3DTilesSelection::TileOcclusionRendererProxy;
using Cesium3DTilesSelection::TileOcclusionState;
using gdspatial::gaussian::GaussianOcclusionCompletedBatch;
using gdspatial::gaussian::GaussianOcclusionCompletedDecision;
using gdspatial::gaussian::GaussianOcclusionCompletedState;
using gdspatial::gaussian::GaussianOcclusionEvidenceIdentity;
using gdspatial::gaussian::GaussianOcclusionMainThreadIngestion;
using gdspatial::gaussian::GaussianOcclusionQueryBatch;
using gdspatial::gaussian::GaussianOcclusionRuntimeBridge;
using gdspatial::gaussian::GaussianOcclusionRuntimeBridgeResult;
using gdspatial::gaussian::GaussianOcclusionProxyPool;
using gdspatial::gaussian::GaussianOcclusionPresentedEvidence;

class CheckContext final {
public:
    void expect(const bool condition, const std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-gaussian-occlusion-runtime-bridge] FAIL ("
                      << failures_ << '/' << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-occlusion-runtime-bridge] PASS ("
                  << checks_
                  << " checks; identity, bounded handoff, fail-open and teardown)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

[[nodiscard]] GaussianOcclusionEvidenceIdentity make_evidence(
    const std::uint32_t camera_generation,
    const std::uint32_t view_group_identity = 17,
    const std::uint32_t render_publication_serial = 41) {
    return GaussianOcclusionEvidenceIdentity{
        .tileset_generation = 11,
        .view_group_identity = view_group_identity,
        .view_generation = 23,
        .camera_generation = camera_generation,
        .selection_generation = 31,
        .render_publication_serial = render_publication_serial,
        .visible_target_index = 2,
        .gpu_completion_token = 53,
        .internal_render_width = 1920,
        .internal_render_height = 1080,
        .occlusion_policy_identity = 67,
    };
}

[[nodiscard]] GaussianOcclusionPresentedEvidence make_source(
    const GaussianOcclusionEvidenceIdentity& evidence,
    const std::uint64_t presented_frame) {
    return GaussianOcclusionPresentedEvidence{evidence, presented_frame};
}

void set_obb(Tile& tile, const double x) {
    tile.setBoundingVolume(
        CesiumGeometry::OrientedBoundingBox(
            glm::dvec3(x, 20.0, 30.0), glm::dmat3(1.0)));
}

[[nodiscard]] GaussianOcclusionCompletedBatch complete(
    const GaussianOcclusionQueryBatch& query,
    const GaussianOcclusionCompletedState state =
        GaussianOcclusionCompletedState::occluded) {
    GaussianOcclusionCompletedBatch result;
    result.batch_serial = query.batch_serial;
    result.decisions.reserve(query.queries.size());
    for (const auto& candidate : query.queries) {
        result.decisions.push_back(GaussianOcclusionCompletedDecision{
            candidate.handle,
            candidate.evidence,
            state,
            query.batch_serial,
            query.source.presented_frame,
        });
    }
    return result;
}

} // namespace

int main() {
    CheckContext check;

    Tile tile_a(nullptr, "bridge-tile-a");
    Tile tile_b(nullptr, "bridge-tile-b");
    Tile tile_c(nullptr, "bridge-tile-c");
    set_obb(tile_a, 10.0);
    set_obb(tile_b, -10.0);
    set_obb(tile_c, 30.0);

    const GaussianOcclusionEvidenceIdentity evidence_a = make_evidence(29);
    const GaussianOcclusionEvidenceIdentity evidence_b = make_evidence(30);
    check.expect(evidence_a.valid(), "fixture evidence identity is valid");
    check.expect(evidence_a != evidence_b, "camera generation changes identity");

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(1, 1, 2);
        GaussianOcclusionRuntimeBridge invalid_pending(
            pool,
            11,
            67,
            3,
            1);
        check.expect(
            !invalid_pending.snapshot().configured &&
                invalid_pending.snapshot().maximum_pending_result_batches ==
                    0,
            "out-of-contract pending capacity is normalized without indexing slots");

        GaussianOcclusionRuntimeBridge invalid_main_cap(
            pool,
            11,
            67,
            2,
            257);
        check.expect(
            !invalid_main_cap.snapshot().configured &&
                invalid_main_cap.snapshot()
                        .maximum_main_thread_results_per_frame == 0,
            "out-of-contract main-thread capacity is rejected deterministically");
    }

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(2, 2, 2);
        GaussianOcclusionRuntimeBridge bridge(pool, 11, 67, 2, 4);
        const GaussianOcclusionPresentedEvidence source_a =
            make_source(evidence_a, 1);

        check.expect(
            bridge.begin_main_frame(source_a, 1, 1).result ==
                GaussianOcclusionRuntimeBridgeResult::no_completed_batches,
            "initial frame installs exact source identity");
        const TileOcclusionRendererProxy* proxy_a =
            pool->fetchOcclusionProxyForTile(tile_a);
        const TileOcclusionRendererProxy* proxy_b =
            pool->fetchOcclusionProxyForTile(tile_b);
        check.expect(proxy_a != nullptr && proxy_b != nullptr, "identity fixture allocates two proxies");
        if (proxy_a != nullptr && proxy_b != nullptr) {
            check.expect(
                proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded &&
                    proxy_b->getOcclusionState() == TileOcclusionState::NotOccluded,
                "identity fixture starts fail-open");
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "query candidates enter the bounded bridge");
            const auto query = bridge.acquire_query_batch();
            check.expect(query.has_value() && query->queries.size() == 2, "two candidates form one immutable batch");
            if (query.has_value()) {
                GaussianOcclusionCompletedBatch invalid = complete(*query);
                invalid.decisions.back().evidence = evidence_b;
                check.expect(
                    bridge.stage_completed_batch(std::move(invalid)) ==
                        GaussianOcclusionRuntimeBridgeResult::invalid_batch,
                    "mixed evidence rejects the whole completion batch");
                check.expect(
                    bridge.snapshot().staged_completion_batches == 0 &&
                        proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded &&
                        proxy_b->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "invalid identity publishes no partial decision");

                (void)bridge.begin_main_frame(source_a, 1, 2);
                (void)proxy_a->getOcclusionState();
                (void)proxy_b->getOcclusionState();
                check.expect(
                    bridge.collect_query_candidates() ==
                        GaussianOcclusionRuntimeBridgeResult::accepted,
                    "same identity can retry after rejected batch");
                const auto retry = bridge.acquire_query_batch();
                check.expect(retry.has_value(), "retry acquires a fresh batch serial");
                if (retry.has_value()) {
                    GaussianOcclusionCompletedBatch valid = complete(*retry);
                    check.expect(
                        bridge.stage_completed_batch(std::move(valid)) ==
                            GaussianOcclusionRuntimeBridgeResult::accepted,
                        "exact identity completion stages atomically");
                    const GaussianOcclusionMainThreadIngestion report =
                        bridge.begin_main_frame(source_a, 1, 2);
                    check.expect(
                        report.result == GaussianOcclusionRuntimeBridgeResult::accepted &&
                            report.batches == 1 && report.results == 2,
                        "main thread ingests the complete batch");
                    check.expect(
                        proxy_a->getOcclusionState() == TileOcclusionState::Occluded &&
                            proxy_b->getOcclusionState() == TileOcclusionState::Occluded,
                        "both exact-identity decisions become public together");
                }
            }
        }
    }

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(1, 1, 2);
        GaussianOcclusionRuntimeBridge bridge(pool, 11, 67, 2, 4);
        const GaussianOcclusionPresentedEvidence source_a =
            make_source(evidence_a, 1);
        const GaussianOcclusionPresentedEvidence source_b =
            make_source(evidence_b, 2);
        (void)bridge.begin_main_frame(source_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            pool->fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "identity-change fixture allocates proxy");
        if (proxy != nullptr) {
            (void)proxy->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "old identity query is admitted");
            const auto old_query = bridge.acquire_query_batch();
            check.expect(old_query.has_value(), "old identity query enters flight");
            if (old_query.has_value()) {
                check.expect(
                    bridge.begin_main_frame(source_b, 1, 2).result ==
                        GaussianOcclusionRuntimeBridgeResult::no_completed_batches,
                    "new identity invalidates old in-flight work");
                check.expect(
                    bridge.snapshot().expected_evidence_available &&
                        bridge.snapshot().in_flight_batches == 1,
                    "new identity is active while the old slot remains occupied");
                GaussianOcclusionCompletedBatch stale = complete(*old_query);
                check.expect(
                    bridge.stage_completed_batch(std::move(stale)) ==
                        GaussianOcclusionRuntimeBridgeResult::stale_identity,
                    "old in-flight completion cannot publish after identity change");
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "identity change remains fail-open");
            }
        }
    }

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(1, 1, 2);
        GaussianOcclusionRuntimeBridge bridge(pool, 11, 67, 2, 4);
        const GaussianOcclusionPresentedEvidence source_a =
            make_source(evidence_a, 1);
        (void)bridge.begin_main_frame(source_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            pool->fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "multi-view fixture allocates proxy");
        if (proxy != nullptr) {
            (void)proxy->getOcclusionState();
            check.expect(
                bridge.begin_main_frame(source_a, 2, 2).result ==
                    GaussianOcclusionRuntimeBridgeResult::no_completed_batches,
                "two authoritative views enter fail-open path");
            const auto bridge_state = bridge.snapshot();
            const auto pool_state = pool->snapshot();
            check.expect(
                !bridge_state.expected_evidence_available,
                "multi-view frame clears expected bridge evidence");
            check.expect(
                pool_state.multi_view_fail_open_count == 1 &&
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                "multi-view state is globally fail-open");
        }
    }

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(3, 1, 2);
        GaussianOcclusionRuntimeBridge bridge(pool, 11, 67, 2, 4);
        const GaussianOcclusionPresentedEvidence source_a =
            make_source(evidence_a, 1);
        (void)bridge.begin_main_frame(source_a, 1, 1);
        const TileOcclusionRendererProxy* proxy_a =
            pool->fetchOcclusionProxyForTile(tile_a);
        const TileOcclusionRendererProxy* proxy_b =
            pool->fetchOcclusionProxyForTile(tile_b);
        const TileOcclusionRendererProxy* proxy_c =
            pool->fetchOcclusionProxyForTile(tile_c);
        check.expect(
            proxy_a != nullptr && proxy_b != nullptr && proxy_c != nullptr,
            "pending-capacity fixture allocates three proxies");
        if (proxy_a != nullptr && proxy_b != nullptr && proxy_c != nullptr) {
            (void)proxy_a->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "first batch is queued");
            check.expect(bridge.acquire_query_batch().has_value(), "first batch is in flight");

            (void)bridge.begin_main_frame(source_a, 1, 2);
            (void)proxy_b->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "second batch is queued");
            check.expect(bridge.acquire_query_batch().has_value(), "second batch is in flight");

            (void)bridge.begin_main_frame(source_a, 1, 3);
            (void)proxy_c->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::pending_capacity_denied,
                "third batch is denied at the exact pending ceiling");
            const auto state = bridge.snapshot();
            check.expect(
                state.in_flight_batches == 2 && state.occupied_batch_slots == 2 &&
                    state.pending_capacity_denied == 1,
                "pending=2 accounts for both in-flight slots");
        }
    }

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(2, 1, 2);
        GaussianOcclusionRuntimeBridge bridge(pool, 11, 67, 2, 1);
        const GaussianOcclusionPresentedEvidence source_a =
            make_source(evidence_a, 1);
        (void)bridge.begin_main_frame(source_a, 1, 1);
        const TileOcclusionRendererProxy* proxy_a =
            pool->fetchOcclusionProxyForTile(tile_a);
        const TileOcclusionRendererProxy* proxy_b =
            pool->fetchOcclusionProxyForTile(tile_b);
        check.expect(proxy_a != nullptr && proxy_b != nullptr, "main-thread cap fixture allocates proxies");
        if (proxy_a != nullptr && proxy_b != nullptr) {
            (void)proxy_a->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "first result batch is queued");
            const std::optional<GaussianOcclusionQueryBatch> first_query =
                bridge.acquire_query_batch();
            check.expect(first_query.has_value(), "first result batch acquires");

            (void)bridge.begin_main_frame(source_a, 1, 2);
            (void)proxy_b->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "second result batch is queued");
            const std::optional<GaussianOcclusionQueryBatch> second_query =
                bridge.acquire_query_batch();
            check.expect(second_query.has_value(), "second result batch acquires");

            if (first_query.has_value() && second_query.has_value()) {
                check.expect(
                    bridge.stage_completed_batch(complete(*first_query)) ==
                        GaussianOcclusionRuntimeBridgeResult::accepted,
                    "first render callback is staged");
                check.expect(
                    bridge.stage_completed_batch(complete(*second_query)) ==
                        GaussianOcclusionRuntimeBridgeResult::accepted,
                    "second render callback is staged");
            }

            const GaussianOcclusionMainThreadIngestion delayed =
                bridge.begin_main_frame(source_a, 1, 2);
            check.expect(
                delayed.result ==
                        GaussianOcclusionRuntimeBridgeResult::
                            main_thread_capacity_deferred &&
                    delayed.batches == 1 && delayed.results == 1,
                "main-thread result cap defers the second complete batch");
            check.expect(
                proxy_a->getOcclusionState() == TileOcclusionState::Occluded &&
                    bridge.snapshot().staged_completion_batches == 1,
                "first result publishes while second remains staged");

            const GaussianOcclusionMainThreadIngestion next_frame =
                bridge.begin_main_frame(source_a, 1, 3);
            check.expect(
                next_frame.result == GaussianOcclusionRuntimeBridgeResult::accepted &&
                    next_frame.batches == 1 && next_frame.results == 1,
                "deferred result publishes on a later main frame");
            check.expect(
                proxy_b->getOcclusionState() == TileOcclusionState::Occluded &&
                    bridge.snapshot().occupied_batch_slots == 0,
                "all staged results are drained without partial publication");
        }
    }

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(1, 1, 2);
        GaussianOcclusionRuntimeBridge bridge(pool, 11, 67, 2, 4);
        const GaussianOcclusionPresentedEvidence source_a =
            make_source(evidence_a, 1);
        (void)bridge.begin_main_frame(source_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            pool->fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "device failure fixture allocates proxy");
        if (proxy != nullptr) {
            (void)proxy->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "device failure fixture queues a batch");
            const auto query = bridge.acquire_query_batch();
            check.expect(query.has_value(), "device failure fixture acquires a batch");
            if (query.has_value()) {
                check.expect(
                    bridge.fail_batch(query->batch_serial, true) ==
                        GaussianOcclusionRuntimeBridgeResult::device_unavailable,
                    "device loss retires the exact pending slot");
                const auto state = bridge.snapshot();
                check.expect(
                    !state.device_available && !state.expected_evidence_available &&
                        !state.accepting_queries && state.device_unavailable_count == 1,
                    "device loss latches unavailable and invalidates evidence");
                check.expect(
                    bridge.stage_completed_batch(complete(*query)) ==
                        GaussianOcclusionRuntimeBridgeResult::batch_not_found,
                    "completion after device loss cannot publish");
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "device failure remains fail-open");
            }
        }
    }

    {
        auto pool = std::make_shared<GaussianOcclusionProxyPool>(1, 1, 2);
        GaussianOcclusionRuntimeBridge bridge(pool, 11, 67, 2, 4);
        const GaussianOcclusionPresentedEvidence source_a =
            make_source(evidence_a, 1);
        (void)bridge.begin_main_frame(source_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            pool->fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "shutdown fixture allocates proxy");
        if (proxy != nullptr) {
            (void)proxy->getOcclusionState();
            check.expect(
                bridge.collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "shutdown fixture queues a callback-owned batch");
            const auto query = bridge.acquire_query_batch();
            check.expect(query.has_value(), "shutdown fixture leaves a batch in flight");
            const auto before = pool->snapshot();
            bridge.begin_shutdown();
            const auto started = bridge.snapshot();
            check.expect(
                started.shutdown_started && !started.pool_shutdown &&
                    started.occupied_batch_slots == 1 &&
                    before.created_proxies == 1,
                "shutdown closes admission but waits for render drain");
            check.expect(
                bridge.finish_shutdown() ==
                    GaussianOcclusionRuntimeBridgeResult::drain_pending,
                "pool shutdown is blocked before render drain");
            bridge.confirm_render_thread_drain();
            const auto drained = bridge.snapshot();
            check.expect(
                drained.render_thread_drain_confirmed &&
                    drained.occupied_batch_slots == 0,
                "render drain clears all callback-owned slots");
            check.expect(
                bridge.finish_shutdown() ==
                    GaussianOcclusionRuntimeBridgeResult::drained,
                "pool shutdown follows confirmed render drain");
            const auto terminal = bridge.snapshot();
            const auto pool_terminal = pool->snapshot();
            check.expect(
                terminal.pool_shutdown && terminal.safe_to_destroy &&
                    pool_terminal.shutting_down && pool_terminal.live_proxies == 0 &&
                    pool_terminal.destroyed_proxies == pool_terminal.created_proxies,
                "shutdown reaches terminal zero with balanced pool destruction");
            bridge.begin_shutdown();
            bridge.confirm_render_thread_drain();
            check.expect(
                bridge.finish_shutdown() ==
                    GaussianOcclusionRuntimeBridgeResult::drained,
                "repeated teardown remains idempotent");
            check.expect(
                bridge.snapshot().shutdown_count == 1 &&
                    pool->snapshot().destroyed_proxies == pool_terminal.destroyed_proxies,
                "repeated teardown performs no second destruction");
            if (query.has_value()) {
                check.expect(
                    bridge.stage_completed_batch(complete(*query)) ==
                        GaussianOcclusionRuntimeBridgeResult::batch_not_found,
                    "late callback after terminal teardown is ignored");
            }
        }
    }

    return check.finish();
}
