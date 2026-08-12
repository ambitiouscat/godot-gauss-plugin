#pragma once

#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_asset_range_accessor.h>
#include <gdspatial/gaussian/hierarchical_gaussian_sidecar.h>
#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <CesiumAsync/IAssetAccessor.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

inline constexpr std::string_view legacy_ldg_asset_accessor_id =
    "gdspatial.gaussian.legacy_ldg_asset_accessor.v1";
inline constexpr std::string_view legacy_ldg_hierarchical_ticket_magic =
    "GDGS_V4_HIERARCHICAL_TICKET_V1\n";

struct LegacyLdgBudgetLease final {
    std::uint64_t ticket_id = 0;
    SpatialBudgetCategory category =
        SpatialBudgetCategory::decoded_cpu;
    std::uint64_t bytes = 0;
    bool retirement_started = false;
};

struct LegacyLdgAssetAccessorSnapshot final {
    bool configured = false;
    bool root_normalized = false;
    bool selected_set_content_failure_latched = false;
    std::uint64_t root_requests = 0;
    std::uint64_t root_normalization_failures = 0;
    std::uint64_t content_requests = 0;
    std::uint64_t content_io_started = 0;
    std::uint64_t successful_ply_body_reads = 0;
    std::uint64_t rejected_before_io = 0;
    std::uint64_t duplicate_content_requests = 0;
    std::uint64_t request_budget_denials = 0;
    std::uint64_t decode_budget_denials = 0;
    std::uint64_t predecode_profile_rejections = 0;
    std::uint64_t predecode_budget_claims = 0;
    std::uint64_t pending_predecode_budget_leases = 0;
    std::uint64_t peak_in_flight_content_requests = 0;
    std::uint64_t pending_predecode_decoded_bytes = 0;
    std::uint64_t pending_predecode_transition_bytes = 0;
    std::uint64_t pending_predecode_staging_bytes = 0;
    std::uint64_t pending_predecode_gpu_bytes = 0;
    std::uint64_t delegated_ticks = 0;
    bool hierarchical_sidecar_required = false;
    bool hierarchical_sidecar_ready = false;
    std::uint64_t hierarchical_sidecar_requests = 0;
    std::uint64_t hierarchical_sidecar_failures = 0;
    std::uint64_t hierarchical_raw_ply_rejections = 0;
    std::uint64_t hierarchical_range_requests = 0;
    std::uint64_t hierarchical_range_verified = 0;
    std::uint64_t hierarchical_range_failures = 0;
    std::string hierarchical_sidecar_uri;
    std::string root_uri;
    std::string primary_diagnostic;
    std::vector<std::string> approved_content_uris;
    std::vector<std::string> delegated_content_uris;
    std::vector<std::string> in_flight_content_uris;
    std::vector<std::string> successful_content_uris;
    LegacyLdgProvenanceEnvelope provenance;
};

// Per-tileset policy wrapper. It owns no scheduler, transport, raw cache,
// decoded cache, or cancellation domain; every approved request is delegated
// to the Core accessor. The root response is normalized in memory before
// Cesium sees it, and only the exact approved content closure may reach I/O.
class LegacyLdgNormalizingAssetAccessor final
    : public CesiumAsync::IAssetAccessor,
      public SpatialAssetRangeAccessor {
public:
    LegacyLdgNormalizingAssetAccessor(
        std::shared_ptr<CesiumAsync::IAssetAccessor> delegate,
        std::string root_uri,
        LegacyLdgMode mode = LegacyLdgMode::compatibility,
        LegacyLdgCoordinatePolicy coordinate_policy =
            LegacyLdgCoordinatePolicy::wgs84,
        const LegacyLdgCoordinateProvider* provider = nullptr,
        SpatialBudgetCoordinator* budget_coordinator = nullptr,
        std::uint64_t world_owner_id = 0,
        std::string security_partition_id = {},
        bool require_hierarchical_sidecar = false);

    ~LegacyLdgNormalizingAssetAccessor() override = default;

    [[nodiscard]] bool valid() const noexcept;

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers = {}) override;

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers =
            std::vector<THeader>(),
        const std::span<const std::byte>& content_payload = {}) override;

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get_range(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        std::uint64_t offset,
        std::uint64_t length,
        const std::vector<THeader>& headers = {}) override;

    void tick() noexcept override;

    [[nodiscard]] LegacyLdgAssetAccessorSnapshot
    snapshot() const;

    [[nodiscard]] bool hierarchical_sidecar_ready() const noexcept;

    [[nodiscard]] std::optional<HierarchicalGaussianContent>
    hierarchical_content(std::string_view absolute_source_uri) const;

    [[nodiscard]] std::optional<std::string>
    hierarchical_payload_uri(
        std::string_view absolute_source_uri) const;

    [[nodiscard]] bool claim_predecode_budget(
        std::string_view converter_content_identity,
        std::string_view partitioned_content_identity,
        std::vector<LegacyLdgBudgetLease>& destination);

    void release_predecode_budget(
        std::string_view converter_content_identity) noexcept;

    void mark_selected_set_content_failure() noexcept;

    [[nodiscard]] bool occupy_load_admissions_for_test(
        std::uint32_t count) noexcept;

    // Shared only so async continuations outlive the accessor call stack.
    // This remains an internal implementation type, not a public ABI.
    struct State final {
        ~State();

        mutable std::mutex mutex;
        std::string root_uri;
        LegacyLdgMode mode = LegacyLdgMode::compatibility;
        LegacyLdgCoordinatePolicy coordinate_policy =
            LegacyLdgCoordinatePolicy::wgs84;
        LegacyLdgCoordinateProvider provider;
        bool has_provider = false;
        bool root_normalized = false;
        bool hierarchical_sidecar_required = false;
        bool hierarchical_sidecar_ready = false;
        bool selected_set_content_failure_latched = false;
        std::uint64_t root_requests = 0;
        std::uint64_t root_normalization_failures = 0;
        std::uint64_t content_requests = 0;
        std::uint64_t content_io_started = 0;
        std::uint64_t successful_ply_body_reads = 0;
        std::uint64_t rejected_before_io = 0;
        std::uint64_t duplicate_content_requests = 0;
        std::uint64_t request_budget_denials = 0;
        std::uint64_t decode_budget_denials = 0;
        std::uint64_t predecode_profile_rejections = 0;
        std::uint64_t predecode_budget_claims = 0;
        std::uint64_t peak_in_flight_content_requests = 0;
        std::uint64_t delegated_ticks = 0;
        std::uint64_t hierarchical_sidecar_requests = 0;
        std::uint64_t hierarchical_sidecar_failures = 0;
        std::uint64_t hierarchical_raw_ply_rejections = 0;
        std::uint64_t hierarchical_range_requests = 0;
        std::uint64_t hierarchical_range_verified = 0;
        std::uint64_t hierarchical_range_failures = 0;
        std::string hierarchical_sidecar_uri;
        HierarchicalGaussianSidecar hierarchical_sidecar;
        std::map<std::string, std::size_t, std::less<>>
            hierarchical_payload_indices;
        std::string primary_diagnostic;
        std::set<std::string> approved_content_uris;
        std::set<std::string> delegated_content_uris;
        std::set<std::string> admitting_content_uris;
        std::set<std::string> terminal_content_uris;
        std::set<std::string> in_flight_content_uris;
        std::set<std::string> successful_content_uris;
        SpatialBudgetCoordinator* budget_coordinator = nullptr;
        std::uint64_t world_owner_id = 0;
        std::string security_partition_id;
        std::map<
            std::string,
            std::pair<
                std::string,
                std::vector<LegacyLdgBudgetLease>>,
            std::less<>>
            pending_predecode_budget;
        std::vector<std::uint64_t>
            test_occupied_load_admissions;
        LegacyLdgProvenanceEnvelope provenance;
    };

private:
    std::shared_ptr<CesiumAsync::IAssetAccessor> delegate_;
    std::shared_ptr<State> state_;
};

} // namespace gdspatial::gaussian
