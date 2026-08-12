#include <gdspatial/gaussian/gaussian_occlusion_render_registry.h>

#include <gdspatial/gaussian/gaussian_occlusion_policy.h>

#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace gdspatial::gaussian {
namespace {

struct OwnerKey final {
    std::uint64_t tileset_node_id = 0;
    std::uint32_t tileset_generation = 0;

    [[nodiscard]] bool operator<(const OwnerKey& other) const noexcept {
        return std::tie(tileset_node_id, tileset_generation) <
            std::tie(other.tileset_node_id, other.tileset_generation);
    }
};

struct RegistryEntry final {
    std::uint32_t occlusion_policy_identity = 0;
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge;
    GaussianOcclusionPolicyConfig policy;
    GaussianOcclusionGeoreferenceIdentity georeference_identity;
    SpatialMatrix4d ecef_to_world{};
    std::optional<GaussianOcclusionPresentedEvidence> presented;
    std::array<double, 16> presented_world_to_view{};
    std::array<double, 16> presented_view_to_clip{};
    std::set<std::uint32_t> pending_callback_batches;
    bool accepting = true;
    bool render_barrier_seen = false;
};

struct Registry final {
    std::mutex mutex;
    std::map<OwnerKey, RegistryEntry> entries;
    GaussianOcclusionRenderRegistrySnapshot counters;
};

Registry registry;

[[nodiscard]] OwnerKey key(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation) noexcept {
    return {tileset_node_id, tileset_generation};
}

[[nodiscard]] GaussianOcclusionGeoreferenceIdentity georeference_identity(
    const SpatialGeoreferenceSnapshot& snapshot) noexcept {
    return {
        snapshot.georeference_generation,
        snapshot.origin_rebase_generation,
        snapshot.world_transform_generation,
    };
}

[[nodiscard]] bool valid_georeference(
    const SpatialGeoreferenceSnapshot& snapshot) noexcept {
    return snapshot.valid &&
        snapshot.state == SpatialGeoreferenceState::ready &&
        georeference_identity(snapshot).valid();
}

[[nodiscard]] SpatialMatrix4d ecef_to_world(
    const SpatialGeoreferenceSnapshot& snapshot) noexcept {
    return spatial_multiply_matrix4d(
        snapshot.georeference_to_world,
        snapshot.ecef_to_rebased_local);
}

void maybe_confirm_drain(RegistryEntry& entry) noexcept {
    if (!entry.accepting && entry.render_barrier_seen &&
        entry.bridge != nullptr) {
        entry.bridge->confirm_render_thread_drain();
    }
}

void finish_owner_on_main_thread(
    const std::int64_t tileset_node_id,
    const std::int64_t tileset_generation) {
    if (tileset_node_id <= 0 || tileset_generation <= 0 ||
        static_cast<std::uint64_t>(tileset_generation) >
            std::numeric_limits<std::uint32_t>::max()) {
        return;
    }
    (void)finish_gaussian_occlusion_render_owner_shutdown(
        static_cast<std::uint64_t>(tileset_node_id),
        static_cast<std::uint32_t>(tileset_generation));
}

void defer_owner_finish(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation) {
    if (godot::gdextension_interface::get_proc_address == nullptr) {
        // Contract tests and early/late lifecycle paths may have no Godot
        // message queue. The caller can retry after its explicit barrier;
        // never invoke call_deferred without an initialized engine.
        (void)finish_gaussian_occlusion_render_owner_shutdown(
            tileset_node_id,
            tileset_generation);
        return;
    }
    callable_mp_static(&finish_owner_on_main_thread)
        .bind(
            static_cast<std::int64_t>(tileset_node_id),
            static_cast<std::int64_t>(tileset_generation))
        .call_deferred();
}

void confirm_owner_on_render_thread(
    const std::int64_t tileset_node_id,
    const std::int64_t tileset_generation) {
    if (tileset_node_id <= 0 || tileset_generation <= 0 ||
        static_cast<std::uint64_t>(tileset_generation) >
            std::numeric_limits<std::uint32_t>::max()) {
        return;
    }
    confirm_gaussian_occlusion_render_owner_drain(
        static_cast<std::uint64_t>(tileset_node_id),
        static_cast<std::uint32_t>(tileset_generation));
    defer_owner_finish(
        static_cast<std::uint64_t>(tileset_node_id),
        static_cast<std::uint32_t>(tileset_generation));
}

} // namespace

GaussianOcclusionRenderRegistryResult
register_gaussian_occlusion_render_owner(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation,
    const std::uint32_t occlusion_policy_identity,
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge,
    const GaussianOcclusionPolicyConfig& policy,
    const SpatialGeoreferenceSnapshot& georeference) noexcept {
    if (tileset_node_id == 0 || tileset_generation == 0 ||
        occlusion_policy_identity == 0 || bridge == nullptr ||
        !bridge->snapshot().configured || !policy.enabled ||
        !valid_georeference(georeference)) {
        return GaussianOcclusionRenderRegistryResult::invalid_input;
    }
    std::scoped_lock lock(registry.mutex);
    const OwnerKey owner = key(tileset_node_id, tileset_generation);
    const auto existing = registry.entries.find(owner);
    if (existing != registry.entries.end()) {
        return existing->second.bridge == bridge &&
                existing->second.occlusion_policy_identity ==
                    occlusion_policy_identity &&
                existing->second.accepting
            ? GaussianOcclusionRenderRegistryResult::unchanged
            : GaussianOcclusionRenderRegistryResult::identity_mismatch;
    }
    RegistryEntry entry;
    entry.occlusion_policy_identity = occlusion_policy_identity;
    entry.bridge = std::move(bridge);
    entry.policy = policy;
    entry.georeference_identity = georeference_identity(georeference);
    entry.ecef_to_world = ecef_to_world(georeference);
    registry.entries.emplace(owner, std::move(entry));
    ++registry.counters.registrations;
    return GaussianOcclusionRenderRegistryResult::accepted;
}

GaussianOcclusionRenderRegistryResult
update_gaussian_occlusion_render_georeference(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation,
    const SpatialGeoreferenceSnapshot& georeference) noexcept {
    if (!valid_georeference(georeference)) {
        return GaussianOcclusionRenderRegistryResult::invalid_input;
    }
    std::scoped_lock lock(registry.mutex);
    const auto found = registry.entries.find(
        key(tileset_node_id, tileset_generation));
    if (found == registry.entries.end()) {
        return GaussianOcclusionRenderRegistryResult::not_found;
    }
    RegistryEntry& entry = found->second;
    if (!entry.accepting) {
        return GaussianOcclusionRenderRegistryResult::shutting_down;
    }
    const GaussianOcclusionGeoreferenceIdentity identity =
        georeference_identity(georeference);
    const SpatialMatrix4d transform = ecef_to_world(georeference);
    if (identity == entry.georeference_identity &&
        transform == entry.ecef_to_world) {
        return GaussianOcclusionRenderRegistryResult::unchanged;
    }
    entry.georeference_identity = identity;
    entry.ecef_to_world = transform;
    entry.presented.reset();
    ++registry.counters.georeference_invalidations;
    return GaussianOcclusionRenderRegistryResult::accepted;
}

std::optional<GaussianOcclusionPresentedEvidence>
gaussian_occlusion_presented_evidence(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation,
    const std::array<double, 16>& current_world_to_view,
    const std::array<double, 16>& current_view_to_clip) noexcept {
    std::scoped_lock lock(registry.mutex);
    const auto found = registry.entries.find(
        key(tileset_node_id, tileset_generation));
    return found != registry.entries.end() && found->second.accepting &&
            found->second.presented.has_value() &&
            found->second.presented_world_to_view == current_world_to_view &&
            found->second.presented_view_to_clip == current_view_to_clip
        ? found->second.presented
        : std::nullopt;
}

GaussianOcclusionRenderAcquireResult
publish_and_acquire_gaussian_occlusion_queries(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation,
    const GaussianOcclusionProjectionContext& presented_context) noexcept {
    GaussianOcclusionRenderAcquireResult result;
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge;
    GaussianOcclusionPolicyConfig policy;
    SpatialMatrix4d transform{};
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found == registry.entries.end()) {
            return result;
        }
        RegistryEntry& entry = found->second;
        if (!entry.accepting) {
            result.result =
                GaussianOcclusionRenderRegistryResult::shutting_down;
            return result;
        }
        if (!presented_context.source.valid() ||
            presented_context.source.evidence.tileset_generation !=
                tileset_generation ||
            presented_context.source.evidence.occlusion_policy_identity !=
                entry.occlusion_policy_identity) {
            entry.presented.reset();
            ++registry.counters.stale_publications;
            result.result =
                GaussianOcclusionRenderRegistryResult::identity_mismatch;
            return result;
        }
        entry.presented = presented_context.source;
        entry.presented_world_to_view = presented_context.world_to_view;
        entry.presented_view_to_clip = presented_context.view_to_clip;
        bridge = entry.bridge;
        policy = entry.policy;
        transform = entry.ecef_to_world;
        ++registry.counters.publications;
    }

    std::optional<GaussianOcclusionQueryBatch> batch =
        bridge->acquire_query_batch();
    if (!batch.has_value()) {
        result.result =
            GaussianOcclusionRenderRegistryResult::no_query_batch;
        return result;
    }
    if (batch->source != presented_context.source) {
        (void)bridge->fail_batch(batch->batch_serial, false);
        result.result =
            GaussianOcclusionRenderRegistryResult::identity_mismatch;
        return result;
    }
    GaussianOcclusionProjectionContext context = presented_context;
    context.ecef_to_world = transform;
    result.encoded = encode_gaussian_occlusion_query_batch(
        *batch,
        context,
        policy);
    if (result.encoded.result !=
        GaussianOcclusionQueryEncodingResult::accepted) {
        (void)bridge->fail_batch(batch->batch_serial, false);
        result.result =
            GaussianOcclusionRenderRegistryResult::encoding_failed;
        return result;
    }
    result.opaque_threshold = policy.opaque_threshold;
    result.depth_epsilon_view_units = policy.depth_epsilon_view_units;
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found == registry.entries.end() || !found->second.accepting ||
            found->second.pending_callback_batches.size() >=
                gaussian_occlusion_maximum_pending_result_batches) {
            (void)bridge->fail_batch(batch->batch_serial, false);
            result.encoded = {};
            result.result = found == registry.entries.end()
                ? GaussianOcclusionRenderRegistryResult::not_found
                : GaussianOcclusionRenderRegistryResult::shutting_down;
            return result;
        }
        const bool inserted = found->second.pending_callback_batches
                                  .insert(batch->batch_serial)
                                  .second;
        if (!inserted) {
            (void)bridge->fail_batch(batch->batch_serial, false);
            result.encoded = {};
            result.result =
                GaussianOcclusionRenderRegistryResult::identity_mismatch;
            return result;
        }
        ++registry.counters.query_batches_acquired;
    }
    result.result = GaussianOcclusionRenderRegistryResult::accepted;
    return result;
}

GaussianOcclusionRenderRegistryResult
publish_gaussian_occlusion_unavailable(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation) noexcept {
    std::scoped_lock lock(registry.mutex);
    const auto found = registry.entries.find(
        key(tileset_node_id, tileset_generation));
    if (found == registry.entries.end()) {
        return GaussianOcclusionRenderRegistryResult::not_found;
    }
    found->second.presented.reset();
    ++registry.counters.unavailable_publications;
    return found->second.accepting
        ? GaussianOcclusionRenderRegistryResult::accepted
        : GaussianOcclusionRenderRegistryResult::shutting_down;
}

GaussianOcclusionRenderRegistryResult
complete_gaussian_occlusion_render_batch(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation,
    GaussianOcclusionCompletedBatch batch) noexcept {
    const std::uint32_t batch_serial = batch.batch_serial;
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge;
    bool retiring = false;
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found == registry.entries.end()) {
            return GaussianOcclusionRenderRegistryResult::not_found;
        }
        bridge = found->second.bridge;
    }
    const GaussianOcclusionRuntimeBridgeResult staged =
        bridge->stage_completed_batch(std::move(batch));
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found != registry.entries.end()) {
            if (found->second.pending_callback_batches.erase(
                    batch_serial) != 0) {
                ++registry.counters.query_batches_completed;
            }
            maybe_confirm_drain(found->second);
            retiring = !found->second.accepting;
        }
    }
    if (retiring) {
        defer_owner_finish(tileset_node_id, tileset_generation);
    }
    return staged == GaussianOcclusionRuntimeBridgeResult::accepted
        ? GaussianOcclusionRenderRegistryResult::accepted
        : GaussianOcclusionRenderRegistryResult::identity_mismatch;
}

GaussianOcclusionRenderRegistryResult
fail_gaussian_occlusion_render_batch(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation,
    const std::uint32_t batch_serial,
    const bool device_unavailable) noexcept {
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge;
    bool retiring = false;
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found == registry.entries.end()) {
            return GaussianOcclusionRenderRegistryResult::not_found;
        }
        bridge = found->second.bridge;
    }
    const GaussianOcclusionRuntimeBridgeResult failed =
        bridge->fail_batch(batch_serial, device_unavailable);
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found != registry.entries.end()) {
            if (found->second.pending_callback_batches.erase(
                    batch_serial) != 0) {
                ++registry.counters.query_batches_failed;
            }
            maybe_confirm_drain(found->second);
            retiring = !found->second.accepting;
        }
    }
    if (retiring) {
        defer_owner_finish(tileset_node_id, tileset_generation);
    }
    return failed == GaussianOcclusionRuntimeBridgeResult::accepted ||
            failed == GaussianOcclusionRuntimeBridgeResult::device_unavailable
        ? GaussianOcclusionRenderRegistryResult::accepted
        : GaussianOcclusionRenderRegistryResult::identity_mismatch;
}

void begin_gaussian_occlusion_render_owner_shutdown(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation) noexcept {
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge;
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found == registry.entries.end()) {
            return;
        }
        found->second.accepting = false;
        found->second.presented.reset();
        found->second.render_barrier_seen = false;
        bridge = found->second.bridge;
    }
    bridge->begin_shutdown();
}

void request_gaussian_occlusion_render_owner_drain(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation) noexcept {
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    if (server == nullptr) {
        confirm_gaussian_occlusion_render_owner_drain(
            tileset_node_id,
            tileset_generation);
        (void)finish_gaussian_occlusion_render_owner_shutdown(
            tileset_node_id,
            tileset_generation);
        return;
    }
    server->call_on_render_thread(
        callable_mp_static(&confirm_owner_on_render_thread)
            .bind(
                static_cast<std::int64_t>(tileset_node_id),
                static_cast<std::int64_t>(tileset_generation)));
}

void confirm_gaussian_occlusion_render_owner_drain(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation) noexcept {
    std::scoped_lock lock(registry.mutex);
    const auto found = registry.entries.find(
        key(tileset_node_id, tileset_generation));
    if (found == registry.entries.end()) {
        return;
    }
    found->second.render_barrier_seen = true;
    maybe_confirm_drain(found->second);
}

GaussianOcclusionRenderRegistryResult
finish_gaussian_occlusion_render_owner_shutdown(
    const std::uint64_t tileset_node_id,
    const std::uint32_t tileset_generation) noexcept {
    std::shared_ptr<GaussianOcclusionRuntimeBridge> bridge;
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found == registry.entries.end()) {
            return GaussianOcclusionRenderRegistryResult::not_found;
        }
        if (found->second.accepting ||
            !found->second.pending_callback_batches.empty()) {
            return GaussianOcclusionRenderRegistryResult::drain_pending;
        }
        bridge = found->second.bridge;
    }
    if (bridge->finish_shutdown() !=
        GaussianOcclusionRuntimeBridgeResult::drained) {
        return GaussianOcclusionRenderRegistryResult::drain_pending;
    }
    {
        std::scoped_lock lock(registry.mutex);
        const auto found = registry.entries.find(
            key(tileset_node_id, tileset_generation));
        if (found == registry.entries.end() ||
            !found->second.pending_callback_batches.empty() ||
            !found->second.bridge->snapshot().safe_to_destroy) {
            return GaussianOcclusionRenderRegistryResult::drain_pending;
        }
        registry.entries.erase(found);
    }
    return GaussianOcclusionRenderRegistryResult::drained;
}

GaussianOcclusionRenderRegistrySnapshot
gaussian_occlusion_render_registry_snapshot() noexcept {
    std::scoped_lock lock(registry.mutex);
    GaussianOcclusionRenderRegistrySnapshot result = registry.counters;
    for (const auto& [owner, entry] : registry.entries) {
        (void)owner;
        if (entry.accepting) {
            ++result.active_owners;
        } else {
            ++result.retiring_owners;
        }
        if (entry.presented.has_value()) {
            ++result.presented_sources;
        }
        result.pending_callbacks += entry.pending_callback_batches.size();
    }
    return result;
}

const char* gaussian_occlusion_render_registry_result_name(
    const GaussianOcclusionRenderRegistryResult result) noexcept {
    switch (result) {
    case GaussianOcclusionRenderRegistryResult::accepted:
        return "accepted";
    case GaussianOcclusionRenderRegistryResult::unchanged:
        return "unchanged";
    case GaussianOcclusionRenderRegistryResult::no_query_batch:
        return "no_query_batch";
    case GaussianOcclusionRenderRegistryResult::not_found:
        return "not_found";
    case GaussianOcclusionRenderRegistryResult::identity_mismatch:
        return "identity_mismatch";
    case GaussianOcclusionRenderRegistryResult::invalid_input:
        return "invalid_input";
    case GaussianOcclusionRenderRegistryResult::encoding_failed:
        return "encoding_failed";
    case GaussianOcclusionRenderRegistryResult::shutting_down:
        return "shutting_down";
    case GaussianOcclusionRenderRegistryResult::drain_pending:
        return "drain_pending";
    case GaussianOcclusionRenderRegistryResult::drained:
        return "drained";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
