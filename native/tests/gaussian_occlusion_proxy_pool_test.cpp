#include <gdspatial/gaussian/gaussian_occlusion_proxy_pool.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileOcclusionRendererProxy.h>
#include <CesiumGeometry/BoundingSphere.h>
#include <CesiumGeometry/OrientedBoundingBox.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace {

using Cesium3DTilesSelection::Tile;
using Cesium3DTilesSelection::TileOcclusionRendererProxy;
using Cesium3DTilesSelection::TileOcclusionState;
using gdspatial::gaussian::GaussianOcclusionBatchResult;
using gdspatial::gaussian::GaussianOcclusionBoundStatus;
using gdspatial::gaussian::GaussianOcclusionCompletedDecision;
using gdspatial::gaussian::GaussianOcclusionCompletedState;
using gdspatial::gaussian::GaussianOcclusionCopiedBound;
using gdspatial::gaussian::GaussianOcclusionEvidenceIdentity;
using gdspatial::gaussian::GaussianOcclusionProxyHandle;
using gdspatial::gaussian::GaussianOcclusionProxyPool;
using gdspatial::gaussian::GaussianOcclusionQueryCandidate;
using gdspatial::gaussian::gaussian_occlusion_maximum_live_proxies;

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
            std::cerr << "[gdspatial-gaussian-occlusion-proxy-pool] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-occlusion-proxy-pool] PASS ("
                  << checks_
                  << " checks; production pool bounds, evidence publication, "
                     "fail-open invalidation and reuse)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

[[nodiscard]] GaussianOcclusionEvidenceIdentity make_evidence(
    const std::uint32_t camera_generation) {
    return GaussianOcclusionEvidenceIdentity{
        .tileset_generation = 11,
        .view_group_identity = 17,
        .view_generation = 23,
        .camera_generation = camera_generation,
        .selection_generation = 31,
        .render_publication_serial = 41,
        .visible_target_index = 2,
        .gpu_completion_token = 53,
        .internal_render_width = 1920,
        .internal_render_height = 1080,
        .occlusion_policy_identity = 67,
    };
}

[[nodiscard]] GaussianOcclusionCompletedDecision make_decision(
    const GaussianOcclusionQueryCandidate& candidate,
    const GaussianOcclusionCompletedState state,
    const std::uint32_t batch_serial,
    const std::uint64_t completion_presented_frame) {
    return GaussianOcclusionCompletedDecision{
        candidate.handle,
        candidate.evidence,
        state,
        batch_serial,
        completion_presented_frame,
    };
}

[[nodiscard]] GaussianOcclusionCompletedDecision make_decision(
    const GaussianOcclusionProxyHandle& handle,
    const GaussianOcclusionEvidenceIdentity& evidence,
    const GaussianOcclusionCompletedState state,
    const std::uint32_t batch_serial,
    const std::uint64_t completion_presented_frame) {
    return GaussianOcclusionCompletedDecision{
        handle,
        evidence,
        state,
        batch_serial,
        completion_presented_frame,
    };
}

[[nodiscard]] GaussianOcclusionBatchResult publish(
    GaussianOcclusionProxyPool& pool,
    const std::array<GaussianOcclusionCompletedDecision, 2>& decisions) {
    return pool.publish_completed_batch(
        std::span<const GaussianOcclusionCompletedDecision>(
            decisions.data(), decisions.size()));
}

[[nodiscard]] GaussianOcclusionBatchResult publish(
    GaussianOcclusionProxyPool& pool,
    const GaussianOcclusionCompletedDecision& decision) {
    return pool.publish_completed_batch(
        std::span<const GaussianOcclusionCompletedDecision>(&decision, 1));
}

} // namespace

int main() {
    CheckContext check;

    Tile tile_a(nullptr, "tile-a");
    Tile tile_b(nullptr, "tile-b");
    Tile tile_c(nullptr, "tile-c");
    Tile unsupported_tile(nullptr, "unsupported");
    Tile invalid_tile(nullptr, "invalid");

    const glm::dvec3 box_center(10.0, 20.0, 30.0);
    glm::dmat3 box_half_axes(1.0);
    box_half_axes[0][0] = 1.0;
    box_half_axes[1][1] = 2.0;
    box_half_axes[2][2] = 3.0;
    tile_a.setBoundingVolume(
        CesiumGeometry::OrientedBoundingBox(box_center, box_half_axes));
    tile_b.setBoundingVolume(
        CesiumGeometry::OrientedBoundingBox(
            glm::dvec3(-4.0, 5.0, 6.0), glm::dmat3(1.0)));
    tile_c.setBoundingVolume(
        CesiumGeometry::OrientedBoundingBox(
            glm::dvec3(4.0, -5.0, 6.0), glm::dmat3(1.0)));
    unsupported_tile.setBoundingVolume(
        CesiumGeometry::BoundingSphere(glm::dvec3(0.0), 10.0));
    const double nan = std::numeric_limits<double>::quiet_NaN();
    invalid_tile.setBoundingVolume(
        CesiumGeometry::OrientedBoundingBox(
            glm::dvec3(nan, 0.0, 0.0), glm::dmat3(1.0)));

    const GaussianOcclusionEvidenceIdentity evidence_a = make_evidence(29);
    const GaussianOcclusionEvidenceIdentity evidence_b = make_evidence(30);
    check.expect(evidence_a.valid(), "test evidence identity is valid");
    check.expect(
        evidence_a != evidence_b,
        "camera generation makes evidence identities distinct");

    {
        GaussianOcclusionProxyPool zero_pool(0, 1, 1);
        const auto zero_snapshot = zero_pool.snapshot();
        check.expect(zero_snapshot.capacity == 0, "zero capacity is retained as zero");
        check.expect(
            zero_pool.fetchOcclusionProxyForTile(tile_a) == nullptr,
            "zero capacity allocates no proxy");

        GaussianOcclusionProxyPool oversized_pool(
            gaussian_occlusion_maximum_live_proxies + 1, 1, 1);
        const auto oversized_snapshot = oversized_pool.snapshot();
        check.expect(
            oversized_snapshot.capacity == 0,
            "oversized capacity normalizes to zero");
        check.expect(
            oversized_pool.fetchOcclusionProxyForTile(tile_a) == nullptr,
            "oversized capacity remains fail-open");
    }

    {
        GaussianOcclusionProxyPool bounded_pool(2, 2, 2);
        const auto before = bounded_pool.snapshot();
        check.expect(before.live_proxies == 0, "proxy allocation is lazy");
        check.expect(before.created_proxies == 0, "lazy pool creates no proxies initially");

        const TileOcclusionRendererProxy* proxy_a =
            bounded_pool.fetchOcclusionProxyForTile(tile_a);
        const TileOcclusionRendererProxy* proxy_b =
            bounded_pool.fetchOcclusionProxyForTile(tile_b);
        const TileOcclusionRendererProxy* proxy_c =
            bounded_pool.fetchOcclusionProxyForTile(tile_c);
        check.expect(proxy_a != nullptr, "first slot is allocated on demand");
        check.expect(proxy_b != nullptr, "second slot is allocated on demand");
        check.expect(proxy_c == nullptr, "third tile is denied at exact capacity");
        const auto bounded_snapshot = bounded_pool.snapshot();
        check.expect(
            bounded_snapshot.live_proxies == 2 &&
                bounded_snapshot.assigned_proxies == 2,
            "exact capacity bounds live and assigned proxies");
        check.expect(
            bounded_snapshot.created_proxies == 2,
            "exact capacity creates exactly two proxies");
    }

    {
        GaussianOcclusionProxyPool creation_failure_pool(1, 1, 1);
        creation_failure_pool.fail_next_creation_for_test();
        check.expect(
            creation_failure_pool.fetchOcclusionProxyForTile(tile_a) == nullptr,
            "injected creation failure returns no proxy");
        check.expect(
            creation_failure_pool.snapshot().live_proxies == 0,
            "injected creation failure leaves no live proxy");
        const TileOcclusionRendererProxy* retry =
            creation_failure_pool.fetchOcclusionProxyForTile(tile_a);
        check.expect(retry != nullptr, "creation failure is retryable");
        check.expect(
            retry->getOcclusionState() == TileOcclusionState::NotOccluded,
            "creation failure and retry remain fail-open without evidence");
    }

    {
        GaussianOcclusionProxyPool bound_pool(1, 1, 2);
        bound_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            bound_pool.fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "OBB fixture obtains a proxy");
        check.expect(
            proxy != nullptr &&
                proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
            "OBB proxy initially fails open");
        const std::vector<GaussianOcclusionQueryCandidate> candidates =
            bound_pool.consume_query_candidates();
        check.expect(candidates.size() == 1, "supported OBB queues one query candidate");
        if (candidates.size() == 1) {
            const GaussianOcclusionCopiedBound& bound = candidates.front().bound;
            const std::array<double, 24> expected_corners{{
                9.0, 18.0, 27.0,
                9.0, 18.0, 33.0,
                9.0, 22.0, 27.0,
                9.0, 22.0, 33.0,
                11.0, 18.0, 27.0,
                11.0, 18.0, 33.0,
                11.0, 22.0, 27.0,
                11.0, 22.0, 33.0,
            }};
            check.expect(
                bound.status == GaussianOcclusionBoundStatus::supported_oriented_box,
                "OBB candidate reports supported bound");
            check.expect(
                bound.corners == expected_corners,
                "OBB candidate copies all eight corners in stable order");
            check.expect(
                candidates.front().evidence == evidence_a &&
                    candidates.front().handle.valid(),
                "candidate carries exact evidence and proxy generation");
        }
    }

    {
        GaussianOcclusionProxyPool bound_pool(2, 2, 2);
        bound_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* unsupported_proxy =
            bound_pool.fetchOcclusionProxyForTile(unsupported_tile);
        const TileOcclusionRendererProxy* invalid_proxy =
            bound_pool.fetchOcclusionProxyForTile(invalid_tile);
        check.expect(
            unsupported_proxy != nullptr &&
                unsupported_proxy->getOcclusionState() ==
                    TileOcclusionState::NotOccluded,
            "unsupported bounds fail open");
        check.expect(
            invalid_proxy != nullptr &&
                invalid_proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
            "invalid bounds fail open");
        check.expect(
            bound_pool.consume_query_candidates().empty(),
            "unsupported and invalid bounds never queue a query");
        const auto bound_snapshot = bound_pool.snapshot();
        check.expect(
            bound_snapshot.unsupported_bound_decisions >= 1,
            "unsupported bound decision is counted");
        check.expect(
            bound_snapshot.invalid_bound_decisions >= 1,
            "invalid bound decision is counted");
    }

    {
        GaussianOcclusionProxyPool batch_pool(2, 2, 2);
        batch_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* proxy_a =
            batch_pool.fetchOcclusionProxyForTile(tile_a);
        const TileOcclusionRendererProxy* proxy_b =
            batch_pool.fetchOcclusionProxyForTile(tile_b);
        check.expect(proxy_a != nullptr && proxy_b != nullptr, "batch fixture obtains both proxies");
        if (proxy_a != nullptr && proxy_b != nullptr) {
            check.expect(
                proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded,
                "first batch proxy queues from fail-open state");
            check.expect(
                proxy_b->getOcclusionState() == TileOcclusionState::NotOccluded,
                "second batch proxy queues from fail-open state");
            const std::vector<GaussianOcclusionQueryCandidate> candidates =
                batch_pool.consume_query_candidates();
            check.expect(candidates.size() == 2, "batch collects both exact candidates");
            if (candidates.size() == 2) {
                const std::array<GaussianOcclusionCompletedDecision, 2> accepted{
                    make_decision(
                        candidates[0],
                        GaussianOcclusionCompletedState::not_occluded,
                        1,
                        1),
                    make_decision(
                        candidates[1],
                        GaussianOcclusionCompletedState::occluded,
                        1,
                        1),
                };
                check.expect(
                    publish(batch_pool, accepted) == GaussianOcclusionBatchResult::accepted,
                    "exact evidence and proxy generations publish atomically");
                check.expect(
                    proxy_b->getOcclusionState() == TileOcclusionState::Occluded,
                    "accepted occluded decision is observable");
                check.expect(
                    proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "accepted visible decision remains fail-open visible");

                const std::array<GaussianOcclusionCompletedDecision, 2> unknown_state{
                    make_decision(
                        candidates[0],
                        GaussianOcclusionCompletedState::occluded,
                        2,
                        1),
                    make_decision(
                        candidates[1],
                        static_cast<GaussianOcclusionCompletedState>(99),
                        2,
                        1),
                };
                check.expect(
                    publish(batch_pool, unknown_state) ==
                        GaussianOcclusionBatchResult::invalid_batch,
                    "unknown completed enum rejects the whole batch");
                check.expect(
                    proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded &&
                        proxy_b->getOcclusionState() == TileOcclusionState::Occluded,
                    "unknown enum rejection publishes no partial decisions");

                GaussianOcclusionCompletedDecision mixed_b = make_decision(
                    candidates[1],
                    GaussianOcclusionCompletedState::occluded,
                    3,
                    1);
                mixed_b.evidence = evidence_b;
                const std::array<GaussianOcclusionCompletedDecision, 2> mixed_identity{
                    make_decision(
                        candidates[0],
                        GaussianOcclusionCompletedState::occluded,
                        3,
                        1),
                    mixed_b,
                };
                check.expect(
                    publish(batch_pool, mixed_identity) ==
                        GaussianOcclusionBatchResult::stale_identity,
                    "mixed evidence identity rejects the whole batch");
                check.expect(
                    proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded &&
                        proxy_b->getOcclusionState() == TileOcclusionState::Occluded,
                    "mixed identity rejection publishes no partial decisions");

                const std::array<GaussianOcclusionCompletedDecision, 2> duplicate_slot{
                    make_decision(
                        candidates[0],
                        GaussianOcclusionCompletedState::occluded,
                        4,
                        1),
                    make_decision(
                        candidates[0],
                        GaussianOcclusionCompletedState::not_occluded,
                        4,
                        1),
                };
                check.expect(
                    publish(batch_pool, duplicate_slot) ==
                        GaussianOcclusionBatchResult::stale_proxy,
                    "duplicate proxy slot rejects the whole batch");
                check.expect(
                    proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded &&
                        proxy_b->getOcclusionState() == TileOcclusionState::Occluded,
                    "duplicate rejection publishes no partial decisions");

                GaussianOcclusionProxyHandle stale_handle = candidates[0].handle;
                ++stale_handle.reuse_generation;
                const std::array<GaussianOcclusionCompletedDecision, 2> stale_proxy{
                    make_decision(
                        stale_handle,
                        evidence_a,
                        GaussianOcclusionCompletedState::occluded,
                        5,
                        1),
                    make_decision(
                        candidates[1],
                        GaussianOcclusionCompletedState::not_occluded,
                        5,
                        1),
                };
                check.expect(
                    publish(batch_pool, stale_proxy) ==
                        GaussianOcclusionBatchResult::stale_proxy,
                    "stale proxy generation rejects the whole batch");
                check.expect(
                    proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded &&
                        proxy_b->getOcclusionState() == TileOcclusionState::Occluded,
                    "stale proxy rejection publishes no partial decisions");

                const std::array<GaussianOcclusionCompletedDecision, 2> old_batch{
                    make_decision(
                        candidates[0],
                        GaussianOcclusionCompletedState::occluded,
                        1,
                        1),
                    make_decision(
                        candidates[1],
                        GaussianOcclusionCompletedState::not_occluded,
                        1,
                        1),
                };
                check.expect(
                    publish(batch_pool, old_batch) ==
                        GaussianOcclusionBatchResult::invalid_batch,
                    "old batch serial is rejected");
                check.expect(
                    proxy_a->getOcclusionState() == TileOcclusionState::NotOccluded &&
                        proxy_b->getOcclusionState() == TileOcclusionState::Occluded,
                    "old batch rejection publishes no partial decisions");
            }
        }
    }

    {
        GaussianOcclusionProxyPool age_pool(1, 1, 1);
        age_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            age_pool.fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "result-age fixture obtains a proxy");
        if (proxy != nullptr) {
            proxy->getOcclusionState();
            const std::vector<GaussianOcclusionQueryCandidate> candidates =
                age_pool.consume_query_candidates();
            check.expect(candidates.size() == 1, "result-age fixture queues one candidate");
            if (candidates.size() == 1) {
                const GaussianOcclusionCompletedDecision completed = make_decision(
                    candidates.front(),
                    GaussianOcclusionCompletedState::occluded,
                    1,
                    1);
                check.expect(
                    publish(age_pool, completed) == GaussianOcclusionBatchResult::accepted,
                    "result-age fixture accepts its completion");
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::Occluded,
                    "fresh result reports Occluded");
                age_pool.begin_frame(evidence_a, 1, 2);
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::Occluded,
                    "result remains valid at its maximum age");
                age_pool.begin_frame(evidence_a, 1, 3);
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "expired result fails open");
                check.expect(
                    age_pool.consume_query_candidates().size() == 1,
                    "expired result queues fresh evidence");
            }
        }
    }

    {
        GaussianOcclusionProxyPool identity_pool(1, 1, 2);
        identity_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            identity_pool.fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "identity invalidation fixture obtains a proxy");
        if (proxy != nullptr) {
            proxy->getOcclusionState();
            const std::vector<GaussianOcclusionQueryCandidate> first =
                identity_pool.consume_query_candidates();
            check.expect(first.size() == 1, "identity fixture queues initial evidence");
            if (first.size() == 1) {
                check.expect(
                    publish(
                        identity_pool,
                        make_decision(
                            first.front(),
                            GaussianOcclusionCompletedState::occluded,
                            1,
                            1)) == GaussianOcclusionBatchResult::accepted,
                    "identity fixture accepts initial result");
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::Occluded,
                    "identity fixture starts occluded");
                identity_pool.begin_frame(evidence_b, 1, 2);
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "camera identity change invalidates prior result");
                const std::vector<GaussianOcclusionQueryCandidate> second =
                    identity_pool.consume_query_candidates();
                check.expect(
                    second.size() == 1 && second.front().evidence == evidence_b,
                    "camera identity change queues only current evidence");
                identity_pool.invalidate();
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "explicit invalidation fails open");
                check.expect(
                    identity_pool.consume_query_candidates().empty(),
                    "explicit invalidation clears queued evidence");
                identity_pool.begin_frame(
                    GaussianOcclusionEvidenceIdentity{},
                    1,
                    3);
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "invalid evidence identity fails open");
                check.expect(
                    !identity_pool.snapshot().expected_evidence_available,
                    "invalid evidence identity is not admitted");
                check.expect(
                    identity_pool.snapshot().invalidation_count >= 2,
                    "identity and explicit invalidation are counted");
            }
        }
    }

    {
        GaussianOcclusionProxyPool multi_view_pool(1, 1, 2);
        multi_view_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* proxy =
            multi_view_pool.fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy != nullptr, "multi-view fixture obtains a proxy");
        if (proxy != nullptr) {
            proxy->getOcclusionState();
            const std::vector<GaussianOcclusionQueryCandidate> candidates =
                multi_view_pool.consume_query_candidates();
            check.expect(candidates.size() == 1, "multi-view fixture queues one candidate");
            if (candidates.size() == 1) {
                check.expect(
                    publish(
                        multi_view_pool,
                        make_decision(
                            candidates.front(),
                            GaussianOcclusionCompletedState::occluded,
                            1,
                            1)) == GaussianOcclusionBatchResult::accepted,
                    "multi-view fixture accepts initial result");
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::Occluded,
                    "multi-view fixture starts occluded");
                multi_view_pool.begin_frame(evidence_a, 2, 2);
                check.expect(
                    proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
                    "two authoritative views globally fail open");
                check.expect(
                    multi_view_pool.consume_query_candidates().empty(),
                    "two-view fail-open clears pending queries");
                check.expect(
                    multi_view_pool.snapshot().multi_view_fail_open_count == 1,
                    "two-view fail-open is counted");
            }
        }
    }

    {
        GaussianOcclusionProxyPool reuse_pool(1, 1, 2);
        reuse_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* proxy_a =
            reuse_pool.fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy_a != nullptr, "reuse fixture obtains its first proxy");
        if (proxy_a != nullptr) {
            proxy_a->getOcclusionState();
            const std::vector<GaussianOcclusionQueryCandidate> first =
                reuse_pool.consume_query_candidates();
            check.expect(first.size() == 1, "reuse fixture queues its first candidate");
            if (first.size() == 1) {
                reuse_pool.pruneOcclusionProxyMappings();
                reuse_pool.pruneOcclusionProxyMappings();
                const TileOcclusionRendererProxy* proxy_b =
                    reuse_pool.fetchOcclusionProxyForTile(tile_b);
                check.expect(proxy_b == proxy_a, "prune returns the slot for reuse");
                if (proxy_b != nullptr) {
                    proxy_b->getOcclusionState();
                    const std::vector<GaussianOcclusionQueryCandidate> second =
                        reuse_pool.consume_query_candidates();
                    check.expect(second.size() == 1, "reused proxy queues a fresh candidate");
                    if (second.size() == 1) {
                        check.expect(
                            second.front().handle.slot == first.front().handle.slot,
                            "reused proxy retains its bounded slot");
                        check.expect(
                            second.front().handle.reuse_generation >
                                first.front().handle.reuse_generation,
                            "prune and reuse increase proxy generation");
                        check.expect(
                            publish(
                                reuse_pool,
                                make_decision(
                                    first.front().handle,
                                    evidence_a,
                                    GaussianOcclusionCompletedState::occluded,
                                    1,
                                    1)) == GaussianOcclusionBatchResult::stale_proxy,
                            "old handle cannot publish to a reused slot");
                        check.expect(
                            proxy_b->getOcclusionState() == TileOcclusionState::NotOccluded,
                            "stale reuse result fails open");
                    }
                }
            }
        }
    }

    {
        GaussianOcclusionProxyPool overflow_pool(1, 1, 2);
        overflow_pool.begin_frame(evidence_a, 1, 1);
        const TileOcclusionRendererProxy* proxy_a =
            overflow_pool.fetchOcclusionProxyForTile(tile_a);
        check.expect(proxy_a != nullptr, "overflow fixture obtains its first proxy");
        if (proxy_a != nullptr) {
            proxy_a->getOcclusionState();
            const std::vector<GaussianOcclusionQueryCandidate> first =
                overflow_pool.consume_query_candidates();
            check.expect(first.size() == 1, "overflow fixture queues its first candidate");
            if (first.size() == 1) {
                check.expect(
                    overflow_pool.force_reuse_generation_for_test(
                        first.front().handle,
                        std::numeric_limits<std::uint32_t>::max()),
                    "overflow seam sets the uint32 generation ceiling");
                overflow_pool.pruneOcclusionProxyMappings();
                overflow_pool.pruneOcclusionProxyMappings();
                const TileOcclusionRendererProxy* proxy_b =
                    overflow_pool.fetchOcclusionProxyForTile(tile_b);
                check.expect(proxy_b != nullptr, "overflow slot remains a proxy object");
                if (proxy_b != nullptr) {
                    check.expect(
                        proxy_b->getOcclusionState() == TileOcclusionState::NotOccluded,
                        "uint32 generation overflow permanently fails open");
                    check.expect(
                        overflow_pool.consume_query_candidates().empty(),
                        "overflow proxy cannot queue an invalid generation");
                    check.expect(
                        overflow_pool.snapshot().assigned_proxies == 0,
                        "overflow proxy is never assigned after wrap prevention");
                    overflow_pool.pruneOcclusionProxyMappings();
                    overflow_pool.pruneOcclusionProxyMappings();
                    const TileOcclusionRendererProxy* proxy_c =
                        overflow_pool.fetchOcclusionProxyForTile(tile_c);
                    check.expect(proxy_c != nullptr, "overflow slot can be revisited safely");
                    check.expect(
                        proxy_c != nullptr &&
                            proxy_c->getOcclusionState() == TileOcclusionState::NotOccluded,
                        "revisited overflow slot remains fail-open");
                    check.expect(
                        overflow_pool.snapshot().proxy_reuse_overflow_count >= 2,
                        "repeated overflow attempts remain observable");
                }
            }
        }
    }

    {
        GaussianOcclusionProxyPool shutdown_pool(2, 2, 2);
        shutdown_pool.begin_frame(evidence_a, 1, 1);
        shutdown_pool.fetchOcclusionProxyForTile(tile_a);
        shutdown_pool.fetchOcclusionProxyForTile(tile_b);
        const auto before_shutdown = shutdown_pool.snapshot();
        check.expect(
            before_shutdown.created_proxies == 2,
            "shutdown fixture creates its bounded proxies");
        shutdown_pool.shutdown();
        const auto after_shutdown = shutdown_pool.snapshot();
        check.expect(after_shutdown.live_proxies == 0, "shutdown destroys every live proxy");
        check.expect(
            after_shutdown.created_proxies == after_shutdown.destroyed_proxies,
            "shutdown balances created and destroyed proxies");
        check.expect(after_shutdown.shutting_down, "shutdown state is observable");
        shutdown_pool.shutdown();
        const auto repeated_shutdown = shutdown_pool.snapshot();
        check.expect(
            repeated_shutdown.destroyed_proxies == after_shutdown.destroyed_proxies,
            "shutdown is idempotent");
        check.expect(
            shutdown_pool.fetchOcclusionProxyForTile(tile_c) == nullptr,
            "shutdown prevents later proxy allocation");
        check.expect(
            shutdown_pool.publish_completed_batch(
                std::span<const GaussianOcclusionCompletedDecision>{}) ==
                GaussianOcclusionBatchResult::shutting_down,
            "shutdown rejects completed batches");
    }

    return check.finish();
}
