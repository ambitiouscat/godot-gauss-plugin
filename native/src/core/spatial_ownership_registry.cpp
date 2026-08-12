#include <gdspatial/core/spatial_ownership_registry.h>

#ifndef GDSPATIAL_OWNERSHIP_CONTRACT_ID
#error "GDSPATIAL_OWNERSHIP_CONTRACT_ID must come from the checked ownership contract"
#endif

#ifndef GDSPATIAL_PROCESS_OWNER_ID
#error "GDSPATIAL_PROCESS_OWNER_ID must come from the checked ownership contract"
#endif

namespace gdspatial {

namespace {

constexpr SpatialOwnerId process_owner_id = GDSPATIAL_PROCESS_OWNER_ID;

} // namespace

SpatialOwnershipRegistry::SpatialOwnershipRegistry() {
    owners_.emplace(
        process_owner_id,
        OwnerRecord{SpatialOwnerKind::process, 0});
}

SpatialOwnershipResult SpatialOwnershipRegistry::register_rendering_device(
    SpatialOwnerId device_id) {
    return register_child(
        SpatialOwnerKind::rendering_device,
        device_id,
        process_owner_id,
        SpatialOwnerKind::process);
}

SpatialOwnershipResult SpatialOwnershipRegistry::register_world(
    SpatialOwnerId world_id,
    SpatialOwnerId device_id) {
    return register_child(
        SpatialOwnerKind::world,
        world_id,
        device_id,
        SpatialOwnerKind::rendering_device);
}

SpatialOwnershipResult SpatialOwnershipRegistry::register_tileset(
    SpatialOwnerId tileset_id,
    SpatialOwnerId world_id) {
    return register_child(
        SpatialOwnerKind::tileset,
        tileset_id,
        world_id,
        SpatialOwnerKind::world);
}

SpatialOwnershipResult SpatialOwnershipRegistry::register_view(
    SpatialOwnerId view_id,
    SpatialOwnerId world_id) {
    return register_child(
        SpatialOwnerKind::view,
        view_id,
        world_id,
        SpatialOwnerKind::world);
}

SpatialOwnershipResult SpatialOwnershipRegistry::register_child(
    SpatialOwnerKind kind,
    SpatialOwnerId owner_id,
    SpatialOwnerId parent_id,
    SpatialOwnerKind required_parent_kind) {
    std::lock_guard lock(mutex_);
    if (!accepting_registrations_ || !process_alive_) {
        return SpatialOwnershipResult::admission_closed;
    }
    if (owner_id == 0 || owner_id == process_owner_id || parent_id == 0 || owner_id == parent_id) {
        return SpatialOwnershipResult::invalid_id;
    }

    const auto existing = owners_.find(owner_id);
    if (existing != owners_.end()) {
        if (existing->second.kind == kind && existing->second.parent_id == parent_id) {
            return SpatialOwnershipResult::already_registered;
        }
        return SpatialOwnershipResult::identity_conflict;
    }

    const auto parent = owners_.find(parent_id);
    if (parent == owners_.end()) {
        return SpatialOwnershipResult::missing_parent;
    }
    if (parent->second.kind != required_parent_kind) {
        return SpatialOwnershipResult::parent_kind_mismatch;
    }

    owners_.emplace(owner_id, OwnerRecord{kind, parent_id});
    return SpatialOwnershipResult::registered;
}

bool SpatialOwnershipRegistry::has_live_child(SpatialOwnerId owner_id) const {
    for (const auto& [candidate_id, record] : owners_) {
        if (candidate_id != owner_id && record.parent_id == owner_id) {
            return true;
        }
    }
    return false;
}

SpatialOwnershipResult SpatialOwnershipRegistry::remove(SpatialOwnerId owner_id) {
    std::lock_guard lock(mutex_);
    if (owner_id == process_owner_id) {
        return SpatialOwnershipResult::process_not_empty;
    }
    const auto owner = owners_.find(owner_id);
    if (owner == owners_.end()) {
        return SpatialOwnershipResult::not_found;
    }
    if (has_live_child(owner_id)) {
        return SpatialOwnershipResult::live_children;
    }
    owners_.erase(owner);
    return SpatialOwnershipResult::removed;
}

void SpatialOwnershipRegistry::begin_shutdown() {
    std::lock_guard lock(mutex_);
    accepting_registrations_ = false;
}

SpatialOwnershipResult SpatialOwnershipRegistry::release_process() {
    std::lock_guard lock(mutex_);
    if (!process_alive_) {
        return SpatialOwnershipResult::process_released;
    }
    if (owners_.size() != 1 || owners_.find(process_owner_id) == owners_.end()) {
        return SpatialOwnershipResult::process_not_empty;
    }
    owners_.erase(process_owner_id);
    process_alive_ = false;
    accepting_registrations_ = false;
    return SpatialOwnershipResult::removed;
}

SpatialOwnershipSnapshot SpatialOwnershipRegistry::snapshot() const {
    std::lock_guard lock(mutex_);
    SpatialOwnershipSnapshot result{
        process_alive_,
        accepting_registrations_,
        0,
        0,
        0,
        0,
    };
    for (const auto& [owner_id, record] : owners_) {
        (void)owner_id;
        switch (record.kind) {
            case SpatialOwnerKind::rendering_device:
                ++result.rendering_devices;
                break;
            case SpatialOwnerKind::world:
                ++result.worlds;
                break;
            case SpatialOwnerKind::tileset:
                ++result.tilesets;
                break;
            case SpatialOwnerKind::view:
                ++result.views;
                break;
            case SpatialOwnerKind::process:
                break;
        }
    }
    return result;
}

const SpatialOwnershipContractIdentity& spatial_ownership_contract_identity() noexcept {
    static constexpr SpatialOwnershipContractIdentity identity{
        GDSPATIAL_OWNERSHIP_CONTRACT_ID,
        process_owner_id,
    };
    return identity;
}

} // namespace gdspatial
