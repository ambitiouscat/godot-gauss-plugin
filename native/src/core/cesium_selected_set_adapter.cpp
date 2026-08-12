#include <gdspatial/core/cesium_selected_set_adapter.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileRefine.h>
#include <Cesium3DTilesSelection/ViewUpdateResult.h>

#include <algorithm>
#include <limits>
#include <unordered_set>
#include <vector>

namespace gdspatial {

CesiumSelectedSetAdapter::CesiumSelectedSetAdapter(
    SpatialTilesetOwnerId tileset_owner_id,
    SpatialAdapterOwnerId adapter_owner_id)
    : tileset_owner_id_(tileset_owner_id), adapter_owner_id_(adapter_owner_id) {}

CesiumSelectedSetAdapter::TileRecord* CesiumSelectedSetAdapter::ensure_identity_locked(
    const Cesium3DTilesSelection::Tile& tile,
    SpatialGeneration tileset_generation) {
    auto existing = records_.find(&tile);
    if (existing != records_.end()) {
        return existing->second.tileset_generation == tileset_generation
            ? &existing->second
            : nullptr;
    }
    if (next_selection_group_id_ == 0 ||
        next_selection_group_id_ ==
            std::numeric_limits<SpatialSelectionGroupId>::max()) {
        return nullptr;
    }
    const SpatialSelectionGroupId selection_group_id =
        next_selection_group_id_;
    try {
        auto [inserted, was_inserted] = records_.emplace(
            &tile,
            TileRecord{selection_group_id, tileset_generation, {}});
        if (!was_inserted) {
            return nullptr;
        }
        ++next_selection_group_id_;
        return &inserted->second;
    } catch (...) {
        // The selected-set bridge is a fallible boundary. Allocation failure
        // must become a deterministic rejected ticket instead of unwinding
        // through a Cesium callback after a worker reservation was issued.
        return nullptr;
    }
}

SpatialContentOwnerTag CesiumSelectedSetAdapter::make_tag_locked(
    const TileRecord& record) const {
    return record.content_tag;
}

bool CesiumSelectedSetAdapter::tag_matches_reservation_locked(
    const ReservationRecord& reservation,
    const SpatialContentOwnerTag& tag,
    std::uint64_t claim_serial) const noexcept {
    return claim_serial != 0 &&
           reservation.claim_serial == claim_serial &&
           reservation.tag == tag;
}

SpatialContentRegistration CesiumSelectedSetAdapter::reserve_content_ticket_locked(
    SpatialGeneration tileset_generation) {
    if (tileset_owner_id_ == 0 || adapter_owner_id_ == 0) {
        return {SpatialCesiumAdapterResult::invalid_owner, {}};
    }
    if (tileset_generation == 0 ||
        (tileset_generation_ != 0 &&
         tileset_generation != tileset_generation_) ||
        (tileset_generation_ == 0 &&
         tileset_generation <= retired_generation_floor_)) {
        return {SpatialCesiumAdapterResult::invalid_generation, {}};
    }
    if (next_content_id_ == 0 ||
        next_content_id_ ==
            std::numeric_limits<SpatialContentId>::max() ||
        next_claim_serial_ == 0 ||
        next_claim_serial_ ==
            std::numeric_limits<std::uint64_t>::max()) {
        return {SpatialCesiumAdapterResult::generation_exhausted, {}};
    }

    const SpatialContentOwnerTag tag{
        tileset_owner_id_,
        adapter_owner_id_,
        next_content_id_,
        tileset_generation,
        1,
    };
    const std::uint64_t claim_serial = next_claim_serial_;
    try {
        const auto [entry, inserted] = reservations_.emplace(
            tag.content_id,
            ReservationRecord{
                tag,
                claim_serial,
                ReservationState::reserved,
                nullptr,
            });
        if (!inserted || entry->second.tag != tag) {
            return {SpatialCesiumAdapterResult::generation_exhausted, {}};
        }
    } catch (...) {
        return {SpatialCesiumAdapterResult::generation_exhausted, {}};
    }
    ++next_content_id_;
    ++next_claim_serial_;
    tileset_generation_ = tileset_generation;
    return {SpatialCesiumAdapterResult::accepted, tag, claim_serial};
}

SpatialContentRegistration CesiumSelectedSetAdapter::register_content(
    const Cesium3DTilesSelection::Tile& tile,
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    if (tileset_owner_id_ == 0 || adapter_owner_id_ == 0) {
        return {SpatialCesiumAdapterResult::invalid_owner, {}};
    }
    if (tileset_generation == 0 ||
        (tileset_generation_ != 0 &&
         tileset_generation != tileset_generation_) ||
        (tileset_generation_ == 0 &&
         tileset_generation <= retired_generation_floor_)) {
        return {SpatialCesiumAdapterResult::invalid_generation, {}};
    }
    TileRecord* record = ensure_identity_locked(tile, tileset_generation);
    if (record == nullptr) {
        return {SpatialCesiumAdapterResult::generation_exhausted, {}};
    }
    if (record->content_tag.valid()) {
        return {SpatialCesiumAdapterResult::already_registered, record->content_tag};
    }
    const SpatialContentRegistration ticket =
        reserve_content_ticket_locked(tileset_generation);
    if (ticket.result != SpatialCesiumAdapterResult::accepted) {
        return ticket;
    }
    return claim_reserved_content_locked(
        tile,
        ticket.tag,
        ticket.claim_serial);
}

SpatialContentRegistration CesiumSelectedSetAdapter::reserve_content_ticket(
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    return reserve_content_ticket_locked(tileset_generation);
}

SpatialContentRegistration CesiumSelectedSetAdapter::bind_content_locked(
    const Cesium3DTilesSelection::Tile& tile,
    const SpatialContentOwnerTag& tag,
    bool advance_external_content_id) {
    if (tileset_owner_id_ == 0 || adapter_owner_id_ == 0 ||
        tag.tileset_owner_id != tileset_owner_id_ ||
        tag.adapter_owner_id != adapter_owner_id_) {
        return {SpatialCesiumAdapterResult::invalid_owner, {}};
    }
    if (!tag.valid() || tag.tileset_generation == 0 ||
        (tileset_generation_ != 0 &&
         tag.tileset_generation != tileset_generation_) ||
        (tileset_generation_ == 0 &&
         tag.tileset_generation <= retired_generation_floor_)) {
        return {SpatialCesiumAdapterResult::invalid_generation, {}};
    }
    if (advance_external_content_id &&
        reservations_.contains(tag.content_id)) {
        // A generic/legacy caller may not steal a ticket which the single
        // Cesium-selected-set owner already issued to a feature callback.
        return {SpatialCesiumAdapterResult::invalid_ticket, {}};
    }

    const auto duplicate_identity = std::any_of(
        records_.begin(),
        records_.end(),
        [&tile, &tag](const auto& entry) {
            return entry.first != &tile &&
                   entry.second.content_tag.valid() &&
                   entry.second.content_tag.content_id == tag.content_id &&
                   entry.second.content_tag.tileset_generation ==
                       tag.tileset_generation;
        });
    if (duplicate_identity) {
        return {SpatialCesiumAdapterResult::duplicate_tile, {}};
    }

    TileRecord* record = ensure_identity_locked(tile, tag.tileset_generation);
    if (record == nullptr) {
        return {SpatialCesiumAdapterResult::generation_exhausted, {}};
    }
    if (record->content_tag.valid()) {
        return record->content_tag == tag
            ? SpatialContentRegistration{
                  SpatialCesiumAdapterResult::already_registered,
                  record->content_tag}
            : SpatialContentRegistration{
                  SpatialCesiumAdapterResult::duplicate_tile,
                  record->content_tag};
    }

    // Hydration writes only the payload ticket. selection_group_id is a
    // stable structural identity and must never depend on async load order.
    record->content_tag = tag;
    tileset_generation_ = tag.tileset_generation;
    if (advance_external_content_id && tag.content_id >= next_content_id_) {
        next_content_id_ = tag.content_id ==
                std::numeric_limits<SpatialContentId>::max()
            ? 0
            : tag.content_id + 1;
    }
    return {SpatialCesiumAdapterResult::accepted, tag};
}

SpatialContentRegistration CesiumSelectedSetAdapter::claim_reserved_content_locked(
    const Cesium3DTilesSelection::Tile& tile,
    const SpatialContentOwnerTag& tag,
    std::uint64_t claim_serial) {
    const auto reservation = reservations_.find(tag.content_id);
    if (reservation == reservations_.end() ||
        !tag_matches_reservation_locked(
            reservation->second,
            tag,
            claim_serial)) {
        return {SpatialCesiumAdapterResult::invalid_ticket, {}};
    }
    if (reservation->second.state == ReservationState::bound) {
        if (reservation->second.bound_tile != &tile) {
            return {SpatialCesiumAdapterResult::duplicate_tile, {}};
        }
        const auto existing = records_.find(&tile);
        if (existing != records_.end() &&
            existing->second.content_tag == tag) {
            return {SpatialCesiumAdapterResult::already_registered, tag};
        }
        return {SpatialCesiumAdapterResult::invalid_ticket, {}};
    }
    if (reservation->second.state != ReservationState::reserved) {
        return {SpatialCesiumAdapterResult::invalid_ticket, {}};
    }

    const SpatialContentRegistration bound =
        bind_content_locked(tile, tag, false);
    if (bound.result != SpatialCesiumAdapterResult::accepted) {
        return bound;
    }
    reservation->second.state = ReservationState::bound;
    reservation->second.bound_tile = &tile;
    return bound;
}

SpatialContentRegistration CesiumSelectedSetAdapter::claim_reserved_content(
    const Cesium3DTilesSelection::Tile& tile,
    const SpatialContentOwnerTag& tag,
    std::uint64_t claim_serial) {
    std::scoped_lock lock(mutex_);
    return claim_reserved_content_locked(tile, tag, claim_serial);
}

SpatialCesiumAdapterResult CesiumSelectedSetAdapter::release_reserved_content(
    const SpatialContentOwnerTag& tag,
    std::uint64_t claim_serial) {
    std::scoped_lock lock(mutex_);
    const auto reservation = reservations_.find(tag.content_id);
    if (reservation == reservations_.end() ||
        !tag_matches_reservation_locked(
            reservation->second,
            tag,
            claim_serial)) {
        return SpatialCesiumAdapterResult::invalid_ticket;
    }
    if (reservation->second.state == ReservationState::reserved) {
        reservation->second.state = ReservationState::released;
        return SpatialCesiumAdapterResult::retired;
    }
    return reservation->second.state == ReservationState::released
        ? SpatialCesiumAdapterResult::already_registered
        : SpatialCesiumAdapterResult::invalid_ticket;
}

SpatialContentRegistration CesiumSelectedSetAdapter::bind_content(
    const Cesium3DTilesSelection::Tile& tile,
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    return bind_content_locked(tile, tag, true);
}

SpatialContentRegistration CesiumSelectedSetAdapter::advance_content_generation(
    const Cesium3DTilesSelection::Tile& tile,
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    if (tileset_owner_id_ == 0 || adapter_owner_id_ == 0) {
        return {SpatialCesiumAdapterResult::invalid_owner, {}};
    }
    const auto existing = records_.find(&tile);
    if (tileset_generation == 0 || existing == records_.end() ||
        existing->second.tileset_generation != tileset_generation ||
        !existing->second.content_tag.valid()) {
        return {SpatialCesiumAdapterResult::not_found, {}};
    }
    // A tag is an identity shared with readiness, work, and budget owners.
    // Rewriting it here alone would orphan those records. The only safe
    // transition is retire + reserve/claim of a fresh payload ticket.
    return {SpatialCesiumAdapterResult::invalid_ticket,
            existing->second.content_tag};
}

SpatialCesiumAdapterResult CesiumSelectedSetAdapter::consume_view_update(
    const Cesium3DTilesSelection::ViewUpdateResult& view_update,
    SpatialGeneration tileset_generation,
    SpatialReadinessOverlay& readiness,
    bool selection_load_progress_complete,
    bool forbid_holes) {
    std::scoped_lock lock(mutex_);
    if (tileset_owner_id_ == 0 || adapter_owner_id_ == 0) {
        return SpatialCesiumAdapterResult::invalid_owner;
    }
    if (tileset_generation == 0 || tileset_generation != tileset_generation_) {
        return SpatialCesiumAdapterResult::invalid_generation;
    }
    if (view_update.frameNumber <= 0) {
        return SpatialCesiumAdapterResult::invalid_view_update;
    }
    const SpatialGeneration selection_generation =
        static_cast<SpatialGeneration>(view_update.frameNumber);
    if (selection_generation <= last_selection_generation_) {
        return SpatialCesiumAdapterResult::stale_selection;
    }

    std::unordered_set<const Cesium3DTilesSelection::Tile*> selected_tiles;
    std::vector<SpatialContentOwnerTag> fading_content;
    std::vector<SpatialSelectionGroup> groups;
    groups.reserve(view_update.tilesToRenderThisFrame.size());

    for (const Cesium3DTilesSelection::Tile::ConstPointer& selected_pointer :
         view_update.tilesToRenderThisFrame) {
        const Cesium3DTilesSelection::Tile* selected_tile = selected_pointer.get();
        if (selected_tile == nullptr || !selected_tiles.insert(selected_tile).second) {
            return SpatialCesiumAdapterResult::duplicate_tile;
        }
        if (!selected_tile->getContent().isRenderContent()) {
            // Cesium may include structural empty/external tiles in its
            // authoritative render set. They have no feature payload or
            // composite render resource, so they do not enter readiness.
            continue;
        }
        const auto selected_record = records_.find(selected_tile);
        if (selected_record == records_.end() ||
            selected_record->second.tileset_generation != tileset_generation ||
            !selected_record->second.content_tag.valid()) {
            return SpatialCesiumAdapterResult::missing_content;
        }
        const SpatialContentOwnerTag selected_tag =
            make_tag_locked(selected_record->second);

        const Cesium3DTilesSelection::Tile* parent = selected_tile->getParent();
        const Cesium3DTilesSelection::TileRefine cesium_refinement =
            parent != nullptr ? parent->getRefine() : selected_tile->getRefine();
        const SpatialRefinementMode refinement =
            cesium_refinement == Cesium3DTilesSelection::TileRefine::Add
                ? SpatialRefinementMode::add
                : SpatialRefinementMode::replace;
        TileRecord* group_identity =
            parent != nullptr && refinement == SpatialRefinementMode::replace
            ? ensure_identity_locked(*parent, tileset_generation)
            : &selected_record->second;
        if (group_identity == nullptr) {
            return SpatialCesiumAdapterResult::generation_exhausted;
        }

        SpatialContentOwnerTag ancestor_tag;
        bool ancestor_available = false;
        TileRecord* parent_record = nullptr;
        if (parent != nullptr) {
            parent_record =
                ensure_identity_locked(*parent, tileset_generation);
        }
        if (parent_record != nullptr &&
            parent_record->content_tag.valid()) {
            ancestor_tag = make_tag_locked(*parent_record);
            ancestor_available = readiness.is_displayable(ancestor_tag);
        }

        auto group = std::find_if(
            groups.begin(),
            groups.end(),
            [group_identity](const SpatialSelectionGroup& candidate) {
                return candidate.group_id ==
                       group_identity->selection_group_id;
            });
        if (group == groups.end()) {
            groups.push_back(SpatialSelectionGroup{
                group_identity->selection_group_id,
                refinement,
                ancestor_available,
                ancestor_tag,
                {},
            });
            group = std::prev(groups.end());
        } else if (group->refinement != refinement ||
                   group->ancestor_available != ancestor_available ||
                   group->ancestor_content != ancestor_tag) {
            return SpatialCesiumAdapterResult::duplicate_tile;
        }
        group->selected_content.push_back(selected_tag);
    }

    fading_content.reserve(view_update.tilesFadingOut.size());
    for (const Cesium3DTilesSelection::Tile::ConstPointer& fading_pointer :
         view_update.tilesFadingOut) {
        const Cesium3DTilesSelection::Tile* fading_tile =
            fading_pointer.get();
        if (fading_tile == nullptr ||
            selected_tiles.contains(fading_tile) ||
            !selected_tiles.insert(fading_tile).second) {
            return SpatialCesiumAdapterResult::duplicate_tile;
        }
        if (!fading_tile->getContent().isRenderContent()) {
            continue;
        }
        const auto record = records_.find(fading_tile);
        if (record == records_.end() ||
            record->second.tileset_generation !=
                tileset_generation ||
            !record->second.content_tag.valid()) {
            return SpatialCesiumAdapterResult::missing_content;
        }
        fading_content.push_back(make_tag_locked(record->second));
    }

    const SpatialReadinessResult readiness_result =
        readiness.consume_cesium_selection_groups(
            tileset_generation,
            selection_generation,
            groups,
            forbid_holes);
    if (readiness_result != SpatialReadinessResult::accepted) {
        return SpatialCesiumAdapterResult::readiness_rejected;
    }
    fading_content_ = std::move(fading_content);
    last_selection_generation_ = selection_generation;
    worker_tile_load_queue_ = static_cast<std::uint32_t>(
        std::max<std::int32_t>(
            0,
            view_update.workerThreadTileLoadQueueLength));
    main_tile_load_queue_ = static_cast<std::uint32_t>(
        std::max<std::int32_t>(
            0,
            view_update.mainThreadTileLoadQueueLength));
    maximum_depth_visited_ = view_update.maxDepthVisited;
    selection_load_progress_complete_ =
        selection_load_progress_complete &&
        worker_tile_load_queue_ == 0 &&
        main_tile_load_queue_ == 0;
    return SpatialCesiumAdapterResult::accepted;
}

SpatialCesiumAdapterResult CesiumSelectedSetAdapter::retire_content(
    const Cesium3DTilesSelection::Tile& tile,
    const SpatialContentOwnerTag& tag,
    std::uint64_t claim_serial) {
    std::scoped_lock lock(mutex_);
    if (tileset_owner_id_ == 0 || adapter_owner_id_ == 0 ||
        tag.tileset_owner_id != tileset_owner_id_ ||
        tag.adapter_owner_id != adapter_owner_id_) {
        return SpatialCesiumAdapterResult::invalid_owner;
    }
    if (!tag.valid() || tag.tileset_generation == 0 ||
        tag.tileset_generation != tileset_generation_) {
        return SpatialCesiumAdapterResult::invalid_generation;
    }

    const auto reservation = reservations_.find(tag.content_id);
    if (reservation == reservations_.end() ||
        !tag_matches_reservation_locked(
            reservation->second,
            tag,
            claim_serial) ||
        reservation->second.state != ReservationState::bound ||
        reservation->second.bound_tile != &tile) {
        return SpatialCesiumAdapterResult::invalid_ticket;
    }

    const auto existing = records_.find(&tile);
    if (existing == records_.end() ||
        existing->second.tileset_generation != tag.tileset_generation ||
        existing->second.content_tag != tag) {
        return SpatialCesiumAdapterResult::invalid_ticket;
    }

    std::erase(fading_content_, tag);
    reservation->second.state = ReservationState::retired;
    reservation->second.bound_tile = nullptr;
    // Keep the zero-content record so its normalized structural group ID
    // remains stable until the whole Cesium tileset generation retires.
    existing->second.content_tag = {};
    return SpatialCesiumAdapterResult::retired;
}

SpatialCesiumAdapterResult CesiumSelectedSetAdapter::retire_content(
    const Cesium3DTilesSelection::Tile& tile,
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    const auto existing = records_.find(&tile);
    if (existing == records_.end()) {
        return SpatialCesiumAdapterResult::not_found;
    }
    if (tileset_generation == 0 ||
        existing->second.tileset_generation != tileset_generation) {
        return SpatialCesiumAdapterResult::invalid_generation;
    }
    const SpatialContentOwnerTag previous_tag =
        existing->second.content_tag;
    if (previous_tag.valid()) {
        std::erase(fading_content_, previous_tag);
        const auto reservation = reservations_.find(previous_tag.content_id);
        if (reservation != reservations_.end() &&
            reservation->second.state == ReservationState::bound &&
            reservation->second.bound_tile == &tile &&
            reservation->second.tag == previous_tag) {
            reservation->second.state = ReservationState::retired;
            reservation->second.bound_tile = nullptr;
        }
        // Keep the zero-content record so its normalized structural group ID
        // remains stable until the whole Cesium tileset generation retires.
        existing->second.content_tag = {};
    }
    return SpatialCesiumAdapterResult::retired;
}

SpatialCesiumAdapterResult CesiumSelectedSetAdapter::retire_all(
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    if (tileset_generation == 0 || tileset_generation != tileset_generation_) {
        return SpatialCesiumAdapterResult::invalid_generation;
    }
    retired_generation_floor_ = std::max(
        retired_generation_floor_,
        tileset_generation);
    records_.clear();
    reservations_.clear();
    fading_content_.clear();
    tileset_generation_ = 0;
    last_selection_generation_ = 0;
    worker_tile_load_queue_ = 0;
    main_tile_load_queue_ = 0;
    maximum_depth_visited_ = 0;
    selection_load_progress_complete_ = false;
    return SpatialCesiumAdapterResult::retired;
}

std::vector<SpatialContentOwnerTag>
CesiumSelectedSetAdapter::fading_content(
    SpatialGeneration tileset_generation) const {
    std::scoped_lock lock(mutex_);
    return tileset_generation != 0 &&
        tileset_generation == tileset_generation_
        ? fading_content_
        : std::vector<SpatialContentOwnerTag>{};
}

SpatialCesiumAdapterSnapshot CesiumSelectedSetAdapter::snapshot() const {
    std::scoped_lock lock(mutex_);
    SpatialCesiumAdapterSnapshot result{
        tileset_owner_id_,
        adapter_owner_id_,
        tileset_generation_,
        last_selection_generation_,
        records_.size(),
        0,
        fading_content_.size(),
        0,
        0,
        0,
        worker_tile_load_queue_,
        main_tile_load_queue_,
        maximum_depth_visited_,
        selection_load_progress_complete_,
    };
    result.registered_content = static_cast<std::size_t>(std::count_if(
        records_.begin(),
        records_.end(),
        [](const auto& entry) {
            return entry.second.content_tag.valid();
        }));
    for (const auto& [content_id, reservation] : reservations_) {
        (void)content_id;
        switch (reservation.state) {
            case ReservationState::reserved:
                ++result.reserved_content_tickets;
                break;
            case ReservationState::bound:
                ++result.bound_content_tickets;
                break;
            case ReservationState::released:
            case ReservationState::retired:
                ++result.terminal_content_tickets;
                break;
        }
    }
    return result;
}

const SpatialCesiumSelectionAdapterIdentity&
cesium_selected_set_adapter_identity() noexcept {
    static constexpr SpatialCesiumSelectionAdapterIdentity identity{
        "gdspatial.cesium.selected_set_adapter.internal.v1",
        true,
        false,
    };
    return identity;
}

} // namespace gdspatial
