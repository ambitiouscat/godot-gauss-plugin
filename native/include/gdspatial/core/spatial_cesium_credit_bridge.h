#pragma once

#include <gdspatial/core/spatial_credit_aggregator.h>

#include <cstdint>
#include <memory>
#include <string_view>

namespace CesiumUtility {
class CreditSource;
class CreditSystem;
} // namespace CesiumUtility

namespace gdspatial {

enum class SpatialCesiumCreditBridgeResult : std::uint8_t {
    accepted,
    unchanged,
    registered,
    removed,
    invalid_configuration,
    invalid_owner,
    not_found,
    identity_conflict,
    aggregation_failure,
    stopping,
};

struct SpatialCesiumCreditBridgeSnapshot final {
    bool valid = false;
    std::uint64_t registered_tileset_sources = 0;
    std::uint64_t refreshes = 0;
    std::uint64_t last_upstream_current_credits = 0;
    std::uint64_t last_unbound_active_credits = 0;
    std::uint64_t aggregation_failures = 0;
};

struct SpatialCesiumCreditBridgeIdentity final {
    std::string_view id;
    std::string_view source_binding;
    std::string_view snapshot_filtering;
    bool owns_credit_system;
    bool mutates_upstream_references;
    bool exposes_unbound_active_credit_telemetry;
};

// Main-thread bridge from the one process Cesium CreditSystem into the neutral
// process aggregator. Cesium view groups remain the only reference-count owner.
class SpatialCesiumCreditBridge final {
public:
    SpatialCesiumCreditBridge(
        std::shared_ptr<CesiumUtility::CreditSystem> credit_system,
        SpatialCreditAggregator& aggregator);
    ~SpatialCesiumCreditBridge();

    SpatialCesiumCreditBridge(const SpatialCesiumCreditBridge&) = delete;
    SpatialCesiumCreditBridge& operator=(
        const SpatialCesiumCreditBridge&) = delete;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] SpatialCesiumCreditBridgeResult register_tileset_source(
        SpatialCreditOwnerId owner_id,
        const CesiumUtility::CreditSource& source);
    [[nodiscard]] SpatialCesiumCreditBridgeResult unregister_tileset_source(
        SpatialCreditOwnerId owner_id);
    [[nodiscard]] SpatialCesiumCreditBridgeResult refresh();
    [[nodiscard]] SpatialCesiumCreditBridgeSnapshot snapshot() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const SpatialCesiumCreditBridgeIdentity&
spatial_cesium_credit_bridge_identity() noexcept;

} // namespace gdspatial
