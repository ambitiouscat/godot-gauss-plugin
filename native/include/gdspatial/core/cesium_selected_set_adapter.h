#pragma once

#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace Cesium3DTilesSelection {
class Tile;
class ViewUpdateResult;
} // namespace Cesium3DTilesSelection

namespace gdspatial {

enum class SpatialCesiumAdapterResult : std::uint8_t {
    accepted,
    already_registered,
    retired,
    invalid_owner,
    invalid_generation,
    stale_selection,
    missing_content,
    duplicate_tile,
    invalid_view_update,
    readiness_rejected,
    not_found,
    invalid_ticket,
    generation_exhausted,
};

struct SpatialContentRegistration final {
    SpatialCesiumAdapterResult result = SpatialCesiumAdapterResult::invalid_owner;
    SpatialContentOwnerTag tag;
    // Non-zero only for an outstanding Core-issued content ticket. It is an
    // identity lease for the prepare callback, not a second Cesium I/O or
    // cancellation domain.
    std::uint64_t claim_serial = 0;
};

struct SpatialCesiumAdapterSnapshot final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialAdapterOwnerId adapter_owner_id = 0;
    SpatialGeneration tileset_generation = 0;
    SpatialGeneration last_selection_generation = 0;
    std::size_t tracked_tile_identities = 0;
    std::size_t registered_content = 0;
    std::size_t fading_content = 0;
    std::size_t reserved_content_tickets = 0;
    std::size_t bound_content_tickets = 0;
    std::size_t terminal_content_tickets = 0;
    std::uint32_t worker_tile_load_queue = 0;
    std::uint32_t main_tile_load_queue = 0;
    std::uint32_t maximum_depth_visited = 0;
    bool selection_load_progress_complete = false;
};

struct SpatialCesiumSelectionAdapterIdentity final {
    std::string_view id;
    bool consumes_exact_view_update_result = false;
    bool traverses_children = true;
};

// Adapts Cesium's authoritative ViewUpdateResult into readiness groups. It
// observes parent links only to preserve ADD/REPLACE boundaries; it never
// walks children, computes SSE, requests content, or owns a second tile cache.
class CesiumSelectedSetAdapter final {
public:
    CesiumSelectedSetAdapter(
        SpatialTilesetOwnerId tileset_owner_id,
        SpatialAdapterOwnerId adapter_owner_id);

    CesiumSelectedSetAdapter(const CesiumSelectedSetAdapter&) = delete;
    CesiumSelectedSetAdapter& operator=(const CesiumSelectedSetAdapter&) = delete;

    [[nodiscard]] SpatialContentRegistration register_content(
        const Cesium3DTilesSelection::Tile& tile,
        SpatialGeneration tileset_generation);
    // Reserves one unique payload ticket immediately before the exact Cesium
    // Tile is bound on the main thread. Worker-only payloads retained by
    // Cesium's CPU cache do not need a Core ticket. Structural selection-group
    // identities are deliberately kept in a separate, stable namespace.
    [[nodiscard]] SpatialContentRegistration reserve_content_ticket(
        SpatialGeneration tileset_generation);
    // Production feature adapters must claim only tickets issued by this
    // adapter. A successful claim binds the payload tag to the exact Cesium
    // tile; a repeated claim is idempotent only for that same tile.
    [[nodiscard]] SpatialContentRegistration claim_reserved_content(
        const Cesium3DTilesSelection::Tile& tile,
        const SpatialContentOwnerTag& tag,
        std::uint64_t claim_serial);
    // Ends a reserved-but-not-yet-bound ticket after worker failure or stale
    // cancellation. Content IDs are never reused in this adapter lifetime.
    [[nodiscard]] SpatialCesiumAdapterResult release_reserved_content(
        const SpatialContentOwnerTag& tag,
        std::uint64_t claim_serial);
    // Compatibility-only binding for existing Core tests and callers. New
    // production feature adapters must use claim_reserved_content().
    [[nodiscard]] SpatialContentRegistration bind_content(
        const Cesium3DTilesSelection::Tile& tile,
        const SpatialContentOwnerTag& tag);
    // Generation rebinding would need to update the matching readiness,
    // work-ledger, and budget records atomically. That cross-owner operation
    // is deliberately unsupported: retire the old payload and reserve a new
    // Core-issued ticket instead.
    [[nodiscard]] SpatialContentRegistration advance_content_generation(
        const Cesium3DTilesSelection::Tile& tile,
        SpatialGeneration tileset_generation);
    [[nodiscard]] SpatialCesiumAdapterResult consume_view_update(
        const Cesium3DTilesSelection::ViewUpdateResult& view_update,
        SpatialGeneration tileset_generation,
        SpatialReadinessOverlay& readiness,
        bool selection_load_progress_complete = true,
        bool forbid_holes = true);
    // Precise async retirement. The payload ticket and its claim serial are
    // required so a delayed callback for an older payload cannot retire a
    // newer payload that Cesium has rebound to the same Tile in the same
    // tileset generation.
    [[nodiscard]] SpatialCesiumAdapterResult retire_content(
        const Cesium3DTilesSelection::Tile& tile,
        const SpatialContentOwnerTag& tag,
        std::uint64_t claim_serial);
    // Compatibility-only broad retirement for non-async legacy callers.
    // It has no payload identity and therefore must not be used by delayed
    // feature load/free callbacks; those must call the precise overload.
    [[nodiscard]] SpatialCesiumAdapterResult retire_content(
        const Cesium3DTilesSelection::Tile& tile,
        SpatialGeneration tileset_generation);
    [[nodiscard]] SpatialCesiumAdapterResult retire_all(
        SpatialGeneration tileset_generation);
    [[nodiscard]] std::vector<SpatialContentOwnerTag>
    fading_content(SpatialGeneration tileset_generation) const;
    [[nodiscard]] SpatialCesiumAdapterSnapshot snapshot() const;

private:
    struct TileRecord final {
        SpatialSelectionGroupId selection_group_id = 0;
        SpatialGeneration tileset_generation = 0;
        SpatialContentOwnerTag content_tag;
    };

    enum class ReservationState : std::uint8_t {
        reserved,
        bound,
        released,
        retired,
    };

    struct ReservationRecord final {
        SpatialContentOwnerTag tag;
        std::uint64_t claim_serial = 0;
        ReservationState state = ReservationState::reserved;
        const Cesium3DTilesSelection::Tile* bound_tile = nullptr;
    };

    [[nodiscard]] TileRecord* ensure_identity_locked(
        const Cesium3DTilesSelection::Tile& tile,
        SpatialGeneration tileset_generation);
    [[nodiscard]] SpatialContentOwnerTag make_tag_locked(const TileRecord& record) const;
    [[nodiscard]] SpatialContentRegistration reserve_content_ticket_locked(
        SpatialGeneration tileset_generation);
    [[nodiscard]] SpatialContentRegistration bind_content_locked(
        const Cesium3DTilesSelection::Tile& tile,
        const SpatialContentOwnerTag& tag,
        bool advance_external_content_id);
    [[nodiscard]] SpatialContentRegistration claim_reserved_content_locked(
        const Cesium3DTilesSelection::Tile& tile,
        const SpatialContentOwnerTag& tag,
        std::uint64_t claim_serial);
    [[nodiscard]] bool tag_matches_reservation_locked(
        const ReservationRecord& reservation,
        const SpatialContentOwnerTag& tag,
        std::uint64_t claim_serial) const noexcept;

    mutable std::mutex mutex_;
    SpatialTilesetOwnerId tileset_owner_id_ = 0;
    SpatialAdapterOwnerId adapter_owner_id_ = 0;
    SpatialGeneration tileset_generation_ = 0;
    SpatialGeneration retired_generation_floor_ = 0;
    SpatialGeneration last_selection_generation_ = 0;
    SpatialSelectionGroupId next_selection_group_id_ = 1;
    SpatialContentId next_content_id_ = 1;
    std::uint64_t next_claim_serial_ = 1;
    std::uint32_t worker_tile_load_queue_ = 0;
    std::uint32_t main_tile_load_queue_ = 0;
    std::uint32_t maximum_depth_visited_ = 0;
    bool selection_load_progress_complete_ = false;
    std::unordered_map<const Cesium3DTilesSelection::Tile*, TileRecord> records_;
    std::unordered_map<SpatialContentId, ReservationRecord> reservations_;
    std::vector<SpatialContentOwnerTag> fading_content_;
};

[[nodiscard]] const SpatialCesiumSelectionAdapterIdentity&
cesium_selected_set_adapter_identity() noexcept;

} // namespace gdspatial
