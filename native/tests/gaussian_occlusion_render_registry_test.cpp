#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/gaussian/gaussian_occlusion_render_registry.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileOcclusionRendererProxy.h>
#include <CesiumGeometry/OrientedBoundingBox.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <vector>

namespace {

using gdspatial::SpatialGeodeticPosition;
using gdspatial::SpatialGeoreference;
using gdspatial::SpatialGeoreferenceResult;
using gdspatial::SpatialGeoreferenceSnapshot;
using gdspatial::SpatialMatrix4d;
using gdspatial::spatial_identity_matrix4d;
using gdspatial::gaussian::GaussianOcclusionEvidenceIdentity;
using gdspatial::gaussian::GaussianOcclusionCompletedBatch;
using gdspatial::gaussian::GaussianOcclusionCompletedDecision;
using gdspatial::gaussian::GaussianOcclusionCompletedState;
using gdspatial::gaussian::GaussianOcclusionEncodedQueryBatch;
using gdspatial::gaussian::GaussianOcclusionPresentedEvidence;
using gdspatial::gaussian::GaussianOcclusionPolicyConfig;
using gdspatial::gaussian::GaussianOcclusionProjectionContext;
using gdspatial::gaussian::GaussianOcclusionProxyPool;
using gdspatial::gaussian::GaussianOcclusionRenderAcquireResult;
using gdspatial::gaussian::GaussianOcclusionRenderRegistryResult;
using gdspatial::gaussian::GaussianOcclusionRuntimeBridge;
using gdspatial::gaussian::GaussianOcclusionRuntimeBridgeResult;
using gdspatial::gaussian::gaussian_occlusion_macro_cell_size;
using gdspatial::gaussian::gaussian_occlusion_maximum_queries;
using gdspatial::gaussian::register_gaussian_occlusion_render_owner;
using gdspatial::gaussian::update_gaussian_occlusion_render_georeference;
using gdspatial::gaussian::gaussian_occlusion_presented_evidence;
using gdspatial::gaussian::publish_and_acquire_gaussian_occlusion_queries;
using gdspatial::gaussian::publish_gaussian_occlusion_unavailable;
using gdspatial::gaussian::begin_gaussian_occlusion_render_owner_shutdown;
using gdspatial::gaussian::complete_gaussian_occlusion_render_batch;
using gdspatial::gaussian::confirm_gaussian_occlusion_render_owner_drain;
using gdspatial::gaussian::fail_gaussian_occlusion_render_batch;
using gdspatial::gaussian::finish_gaussian_occlusion_render_owner_shutdown;
using gdspatial::gaussian::gaussian_occlusion_render_registry_snapshot;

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
            std::cerr << "[gdspatial-gaussian-occlusion-render-registry] FAIL ("
                      << failures_ << '/' << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-occlusion-render-registry] PASS ("
                  << checks_
                  << " checks; exact view identity, fail-open and drain)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

[[nodiscard]] GaussianOcclusionPolicyConfig make_policy() {
    GaussianOcclusionPolicyConfig policy;
    policy.enabled = true;
    policy.macro_cell_size_pixels = gaussian_occlusion_macro_cell_size;
    policy.opaque_threshold = 0.99F;
    policy.depth_bias_view_units = 0.1F;
    policy.depth_epsilon_view_units = 0.00001F;
    policy.maximum_result_age_presented_frames = 2;
    policy.maximum_live_proxies = 4096;
    policy.maximum_queries_per_frame = gaussian_occlusion_maximum_queries;
    policy.maximum_pending_result_batches = 2;
    policy.maximum_main_thread_results_per_frame = 256;
    policy.maximum_internal_render_dimension = 4096;
    policy.gpu_transient_bytes_max = 3231872;
    policy.callback_staging_bytes_max = 41088;
    policy.combined_transient_bytes_max = 3272960;
    return policy;
}

[[nodiscard]] GaussianOcclusionEvidenceIdentity make_evidence(
    const std::uint32_t tileset_generation,
    const std::uint32_t policy_identity) {
    return GaussianOcclusionEvidenceIdentity{
        .tileset_generation = tileset_generation,
        .view_group_identity = 17,
        .view_generation = 23,
        .camera_generation = 29,
        .selection_generation = 31,
        .render_publication_serial = 41,
        .visible_target_index = 1,
        .gpu_completion_token = 53,
        .internal_render_width = 64,
        .internal_render_height = 64,
        .occlusion_policy_identity = policy_identity,
    };
}

[[nodiscard]] SpatialMatrix4d translated(const double x) {
    SpatialMatrix4d matrix = spatial_identity_matrix4d();
    matrix[12] = x;
    return matrix;
}

[[nodiscard]] GaussianOcclusionProjectionContext make_context(
    const GaussianOcclusionPresentedEvidence& source) {
    GaussianOcclusionProjectionContext context;
    context.source = source;
    context.ecef_to_world = spatial_identity_matrix4d();
    context.world_to_view = spatial_identity_matrix4d();
    context.view_to_clip = spatial_identity_matrix4d();
    context.near_plane = 0.1F;
    context.width = source.evidence.internal_render_width;
    context.height = source.evidence.internal_render_height;
    return context;
}

[[nodiscard]] GaussianOcclusionCompletedBatch make_completion(
    const GaussianOcclusionEncodedQueryBatch& encoded,
    const GaussianOcclusionPresentedEvidence& source,
    const GaussianOcclusionCompletedState state) {
    GaussianOcclusionCompletedBatch batch;
    batch.batch_serial = encoded.batch_serial;
    batch.decisions.reserve(encoded.records.size());
    for (const auto& record : encoded.records) {
        batch.decisions.push_back(GaussianOcclusionCompletedDecision{
            .handle = {record.query_id_proxy_slot, record.proxy_reuse_generation},
            .evidence = source.evidence,
            .state = state,
            .batch_serial = encoded.batch_serial,
            .completion_presented_frame = source.presented_frame,
        });
    }
    return batch;
}

} // namespace

int main() {
    CheckContext check;

    constexpr std::uint64_t node_id = 0xA001;
    constexpr std::uint32_t tileset_generation = 11;
    constexpr std::uint32_t policy_identity = 67;

    auto pool = std::make_shared<GaussianOcclusionProxyPool>(1, 1, 2);
    auto bridge = std::make_shared<GaussianOcclusionRuntimeBridge>(
        pool,
        tileset_generation,
        policy_identity,
        2,
        256);
    const GaussianOcclusionPolicyConfig policy = make_policy();

    SpatialGeoreference georeference(100, 200, "../SpatialGeoreference3D");
    check.expect(
        georeference.configure_wgs84_origin(
            SpatialGeodeticPosition{116.18418608646236, 40.232498008481, 0.0}) ==
            SpatialGeoreferenceResult::accepted,
        "fixture georeference reaches ready state");
    const SpatialGeoreferenceSnapshot initial_georeference =
        georeference.snapshot();
    check.expect(
        initial_georeference.valid &&
            initial_georeference.georeference_generation != 0,
        "fixture georeference snapshot is valid");
    check.expect(bridge->snapshot().configured, "fixture bridge is configured");

    check.expect(
        register_gaussian_occlusion_render_owner(
            node_id,
            tileset_generation,
            policy_identity,
            bridge,
            policy,
            initial_georeference) == GaussianOcclusionRenderRegistryResult::accepted,
        "registry accepts one owner identity");

    const GaussianOcclusionPresentedEvidence source{
        make_evidence(tileset_generation, policy_identity),
        7,
    };
    check.expect(source.valid(), "fixture presented evidence is valid");
    const GaussianOcclusionProjectionContext context = make_context(source);

    const auto publication = publish_and_acquire_gaussian_occlusion_queries(
        node_id,
        tileset_generation,
        context);
    check.expect(
        publication.result == GaussianOcclusionRenderRegistryResult::no_query_batch,
        "publication records evidence even when no Cesium query batch is queued");

    const auto exact_presented = gaussian_occlusion_presented_evidence(
        node_id,
        tileset_generation,
        context.world_to_view,
        context.view_to_clip);
    check.expect(
        exact_presented.has_value() && *exact_presented == source,
        "exact node, generation and presented matrices return evidence");

    const std::array<double, 16> changed_view = [&] {
        auto matrix = context.world_to_view;
        matrix[0] += 1e-9;
        return matrix;
    }();
    check.expect(
        !gaussian_occlusion_presented_evidence(
             node_id,
             tileset_generation,
             changed_view,
             context.view_to_clip)
             .has_value(),
        "any exact world_to_view change fails open");

    const std::array<double, 16> changed_projection = [&] {
        auto matrix = context.view_to_clip;
        matrix[5] += 1e-9;
        return matrix;
    }();
    check.expect(
        !gaussian_occlusion_presented_evidence(
             node_id,
             tileset_generation,
             context.world_to_view,
             changed_projection)
             .has_value(),
        "any exact view_to_clip change fails open");
    check.expect(
        !gaussian_occlusion_presented_evidence(
             node_id + 1,
             tileset_generation,
             context.world_to_view,
             context.view_to_clip)
             .has_value() &&
            !gaussian_occlusion_presented_evidence(
                 node_id,
                 tileset_generation + 1,
                 context.world_to_view,
                 context.view_to_clip)
                 .has_value(),
        "wrong tileset node or generation fails open");

    check.expect(
        georeference.set_georeference_to_world(translated(25.0)) ==
            SpatialGeoreferenceResult::accepted,
        "fixture georeference changes world transform");
    check.expect(
        update_gaussian_occlusion_render_georeference(
            node_id,
            tileset_generation,
            georeference.snapshot()) == GaussianOcclusionRenderRegistryResult::accepted,
        "registry accepts georeference update");
    check.expect(
        !gaussian_occlusion_presented_evidence(
             node_id,
             tileset_generation,
             context.world_to_view,
             context.view_to_clip)
             .has_value(),
        "georeference invalidation clears previously presented evidence");

    check.expect(
        publish_and_acquire_gaussian_occlusion_queries(
            node_id,
            tileset_generation,
            context)
                .result == GaussianOcclusionRenderRegistryResult::no_query_batch,
        "changed georeference can publish a fresh exact target");
    check.expect(
        publish_gaussian_occlusion_unavailable(node_id, tileset_generation) ==
            GaussianOcclusionRenderRegistryResult::accepted,
        "unavailable publication is accepted while owner is active");
    check.expect(
        !gaussian_occlusion_presented_evidence(
             node_id,
             tileset_generation,
             context.world_to_view,
             context.view_to_clip)
             .has_value(),
        "unavailable publication fails open and clears evidence");

    check.expect(
        publish_and_acquire_gaussian_occlusion_queries(
            node_id,
            tileset_generation,
            context)
                .result == GaussianOcclusionRenderRegistryResult::no_query_batch,
        "owner can publish again before shutdown");
    begin_gaussian_occlusion_render_owner_shutdown(node_id, tileset_generation);
    check.expect(
        !gaussian_occlusion_presented_evidence(
             node_id,
             tileset_generation,
             context.world_to_view,
             context.view_to_clip)
             .has_value(),
        "shutdown immediately fails open and clears evidence");
    confirm_gaussian_occlusion_render_owner_drain(node_id, tileset_generation);
    check.expect(
        finish_gaussian_occlusion_render_owner_shutdown(
            node_id,
            tileset_generation) == GaussianOcclusionRenderRegistryResult::drained,
        "confirmed shutdown drains the owner");
    check.expect(
        finish_gaussian_occlusion_render_owner_shutdown(
            node_id,
            tileset_generation) == GaussianOcclusionRenderRegistryResult::not_found,
        "drained owner no longer exposes registry evidence");

    {
        constexpr std::uint64_t batch_node_id = 0xA002;
        constexpr std::uint32_t batch_tileset_generation = 12;
        constexpr std::uint32_t batch_policy_identity = 68;

        auto batch_pool = std::make_shared<GaussianOcclusionProxyPool>(2, 1, 2);
        auto batch_bridge = std::make_shared<GaussianOcclusionRuntimeBridge>(
            batch_pool,
            batch_tileset_generation,
            batch_policy_identity,
            2,
            256);
        check.expect(
            register_gaussian_occlusion_render_owner(
                batch_node_id,
                batch_tileset_generation,
                batch_policy_identity,
                batch_bridge,
                policy,
                initial_georeference) == GaussianOcclusionRenderRegistryResult::accepted,
            "registry accepts the two-in-flight batch fixture");

        const GaussianOcclusionPresentedEvidence batch_source{
            make_evidence(batch_tileset_generation, batch_policy_identity),
            71,
        };
        check.expect(
            batch_bridge->begin_main_frame(batch_source, 1, batch_source.presented_frame).result ==
                GaussianOcclusionRuntimeBridgeResult::no_completed_batches,
            "two-in-flight fixture installs one authoritative evidence source");

        Cesium3DTilesSelection::Tile batch_tile_a(nullptr, "registry-batch-a");
        Cesium3DTilesSelection::Tile batch_tile_b(nullptr, "registry-batch-b");
        batch_tile_a.setBoundingVolume(
            CesiumGeometry::OrientedBoundingBox(
                glm::dvec3(0.0, 0.0, -5.0), glm::dmat3(1.0)));
        batch_tile_b.setBoundingVolume(
            CesiumGeometry::OrientedBoundingBox(
                glm::dvec3(1.0, 0.0, -5.0), glm::dmat3(1.0)));
        const Cesium3DTilesSelection::TileOcclusionRendererProxy* batch_proxy_a =
            batch_pool->fetchOcclusionProxyForTile(batch_tile_a);
        const Cesium3DTilesSelection::TileOcclusionRendererProxy* batch_proxy_b =
            batch_pool->fetchOcclusionProxyForTile(batch_tile_b);
        check.expect(
            batch_proxy_a != nullptr && batch_proxy_b != nullptr,
            "two-in-flight fixture obtains two bounded proxies");
        if (batch_proxy_a != nullptr && batch_proxy_b != nullptr) {
            (void)batch_proxy_a->getOcclusionState();
            (void)batch_proxy_b->getOcclusionState();
            check.expect(
                batch_bridge->collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "first proxy candidate queues the first batch");

            const GaussianOcclusionProjectionContext batch_context =
                make_context(batch_source);
            const GaussianOcclusionRenderAcquireResult first_acquire =
                publish_and_acquire_gaussian_occlusion_queries(
                    batch_node_id,
                    batch_tileset_generation,
                    batch_context);
            check.expect(
                first_acquire.result == GaussianOcclusionRenderRegistryResult::accepted &&
                    first_acquire.encoded.records.size() == 1,
                "first query batch is acquired and registered as pending");

            // The second proxy could not queue while the per-frame pool limit
            // was occupied. Consuming the first batch frees that limit while
            // retaining the same evidence identity, so this remains a second
            // genuinely in-flight batch rather than a stale replacement.
            (void)batch_proxy_b->getOcclusionState();
            check.expect(
                batch_bridge->collect_query_candidates() ==
                    GaussianOcclusionRuntimeBridgeResult::accepted,
                "second proxy candidate queues without changing evidence");
            const GaussianOcclusionRenderAcquireResult second_acquire =
                publish_and_acquire_gaussian_occlusion_queries(
                    batch_node_id,
                    batch_tileset_generation,
                    batch_context);
            check.expect(
                second_acquire.result == GaussianOcclusionRenderRegistryResult::accepted &&
                    second_acquire.encoded.records.size() == 1 &&
                    second_acquire.encoded.batch_serial !=
                        first_acquire.encoded.batch_serial,
                "second query batch is acquired beside the first");

            auto pending = gaussian_occlusion_render_registry_snapshot();
            check.expect(
                pending.pending_callbacks == 2 &&
                    batch_bridge->snapshot().in_flight_batches == 2,
                "registry retains both batch serial ownerships");

            check.expect(
                complete_gaussian_occlusion_render_batch(
                    batch_node_id,
                    batch_tileset_generation,
                    make_completion(
                        first_acquire.encoded,
                        batch_source,
                        GaussianOcclusionCompletedState::not_occluded)) ==
                    GaussianOcclusionRenderRegistryResult::accepted,
                "first serial reaches a terminal staged state");
            pending = gaussian_occlusion_render_registry_snapshot();
            check.expect(
                pending.pending_callbacks == 1 &&
                    batch_bridge->snapshot().in_flight_batches == 1 &&
                    batch_bridge->snapshot().staged_completion_batches == 1,
                "first completion releases only its own pending ownership");

            check.expect(
                complete_gaussian_occlusion_render_batch(
                    batch_node_id,
                    batch_tileset_generation,
                    make_completion(
                        first_acquire.encoded,
                        batch_source,
                        GaussianOcclusionCompletedState::not_occluded)) ==
                    GaussianOcclusionRenderRegistryResult::identity_mismatch,
                "duplicate old completion is rejected without touching the second serial");
            check.expect(
                fail_gaussian_occlusion_render_batch(
                    batch_node_id,
                    batch_tileset_generation,
                    first_acquire.encoded.batch_serial,
                    false) == GaussianOcclusionRenderRegistryResult::accepted,
                "repeated failure of the old serial is harmless");
            pending = gaussian_occlusion_render_registry_snapshot();
            check.expect(
                pending.pending_callbacks == 1 &&
                    batch_bridge->snapshot().in_flight_batches == 1,
                "stale terminal operations cannot decrement the second serial");

            begin_gaussian_occlusion_render_owner_shutdown(
                batch_node_id,
                batch_tileset_generation);
            check.expect(
                finish_gaussian_occlusion_render_owner_shutdown(
                    batch_node_id,
                    batch_tileset_generation) ==
                    GaussianOcclusionRenderRegistryResult::drain_pending,
                "shutdown cannot drain while the second batch is in flight");

            check.expect(
                complete_gaussian_occlusion_render_batch(
                    batch_node_id,
                    batch_tileset_generation,
                    make_completion(
                        second_acquire.encoded,
                        batch_source,
                        GaussianOcclusionCompletedState::not_occluded)) ==
                    GaussianOcclusionRenderRegistryResult::identity_mismatch,
                "second callback reaches a terminal suppressed state during shutdown");
            check.expect(
                finish_gaussian_occlusion_render_owner_shutdown(
                    batch_node_id,
                    batch_tileset_generation) ==
                    GaussianOcclusionRenderRegistryResult::drain_pending,
                "terminal callback still waits for the render barrier");
            confirm_gaussian_occlusion_render_owner_drain(
                batch_node_id,
                batch_tileset_generation);
            check.expect(
                finish_gaussian_occlusion_render_owner_shutdown(
                    batch_node_id,
                    batch_tileset_generation) ==
                    GaussianOcclusionRenderRegistryResult::drained,
                "render barrier after both serials drain releases the owner");
        }
    }

    return check.finish();
}
