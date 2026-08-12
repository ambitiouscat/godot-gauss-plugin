#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace gdspatial {

using SpatialOwnerId = std::uint64_t;

enum class SpatialOwnerKind {
    process,
    rendering_device,
    world,
    tileset,
    view,
};

enum class SpatialOwnershipResult {
    registered,
    already_registered,
    removed,
    invalid_id,
    missing_parent,
    parent_kind_mismatch,
    identity_conflict,
    live_children,
    admission_closed,
    not_found,
    process_not_empty,
    process_released,
};

struct SpatialOwnershipSnapshot final {
    bool process_alive;
    bool accepting_registrations;
    std::size_t rendering_devices;
    std::size_t worlds;
    std::size_t tilesets;
    std::size_t views;
};

struct SpatialOwnershipContractIdentity final {
    std::string_view id;
    SpatialOwnerId process_owner_id;
};

class SpatialOwnershipRegistry final {
public:
    SpatialOwnershipRegistry();

    SpatialOwnershipRegistry(const SpatialOwnershipRegistry&) = delete;
    SpatialOwnershipRegistry& operator=(const SpatialOwnershipRegistry&) = delete;

    [[nodiscard]] SpatialOwnershipResult register_rendering_device(SpatialOwnerId device_id);
    [[nodiscard]] SpatialOwnershipResult register_world(
        SpatialOwnerId world_id,
        SpatialOwnerId device_id);
    [[nodiscard]] SpatialOwnershipResult register_tileset(
        SpatialOwnerId tileset_id,
        SpatialOwnerId world_id);
    [[nodiscard]] SpatialOwnershipResult register_view(
        SpatialOwnerId view_id,
        SpatialOwnerId world_id);
    [[nodiscard]] SpatialOwnershipResult remove(SpatialOwnerId owner_id);
    void begin_shutdown();
    [[nodiscard]] SpatialOwnershipResult release_process();
    [[nodiscard]] SpatialOwnershipSnapshot snapshot() const;

private:
    struct OwnerRecord final {
        SpatialOwnerKind kind;
        SpatialOwnerId parent_id;
    };

    [[nodiscard]] SpatialOwnershipResult register_child(
        SpatialOwnerKind kind,
        SpatialOwnerId owner_id,
        SpatialOwnerId parent_id,
        SpatialOwnerKind required_parent_kind);
    [[nodiscard]] bool has_live_child(SpatialOwnerId owner_id) const;

    mutable std::mutex mutex_;
    std::unordered_map<SpatialOwnerId, OwnerRecord> owners_;
    bool accepting_registrations_ = true;
    bool process_alive_ = true;
};

[[nodiscard]] const SpatialOwnershipContractIdentity& spatial_ownership_contract_identity() noexcept;

} // namespace gdspatial
