#pragma once

#include <gdspatial/core/spatial_asset_range_accessor.h>

#include <CesiumAsync/IAssetAccessor.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial {

struct SpatialAssetAccessorRouterSnapshot final {
    std::uint64_t requests = 0;
    std::uint64_t project_res_requests = 0;
    std::uint64_t remote_https_requests = 0;
    std::uint64_t delegated_http_policy_requests = 0;
    std::uint64_t rejected_scheme_requests = 0;
    std::uint64_t missing_backend_requests = 0;
    std::uint64_t ticks = 0;
    std::uint64_t range_requests = 0;
    std::uint64_t rejected_range_requests = 0;
};

struct SpatialAssetAccessorRouterIdentity final {
    std::string_view id;
    std::string_view production_schemes;
    bool delegates_loopback_http_policy;
    bool owns_raw_cache;
    bool owns_credentials;
    bool owns_transport_security_policy;
    bool rewrites_requests;
};

// Thin scheme router for the already-reviewed PCK and HTTP accessors. It owns
// neither backend policy nor cached bytes and forwards request inputs intact.
class SpatialAssetAccessorRouter final : public CesiumAsync::IAssetAccessor,
                                         public SpatialAssetRangeAccessor {
public:
    SpatialAssetAccessorRouter(
        std::shared_ptr<CesiumAsync::IAssetAccessor> project_res_accessor,
        std::shared_ptr<CesiumAsync::IAssetAccessor> remote_http_accessor);

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers = {}) override;

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers = std::vector<THeader>(),
        const std::span<const std::byte>& content_payload = {}) override;

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get_range(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        std::uint64_t offset,
        std::uint64_t length,
        const std::vector<THeader>& headers = {}) override;

    void tick() noexcept override;

    [[nodiscard]] SpatialAssetAccessorRouterSnapshot snapshot() const noexcept;

private:
    enum class Route : std::uint8_t {
        project_res,
        remote_https,
        delegated_http_policy,
        rejected,
    };

    [[nodiscard]] Route classify(std::string_view url) const noexcept;
    [[nodiscard]] std::shared_ptr<CesiumAsync::IAssetAccessor> backend_for(
        Route route) const noexcept;
    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> reject(
        const CesiumAsync::AsyncSystem& async_system,
        std::string_view method,
        std::string_view url,
        std::uint16_t status_code,
        std::string_view category) const;
    void record_route(Route route) noexcept;

    std::shared_ptr<CesiumAsync::IAssetAccessor> project_res_accessor_;
    std::shared_ptr<CesiumAsync::IAssetAccessor> remote_http_accessor_;
    std::atomic<std::uint64_t> requests_{0};
    std::atomic<std::uint64_t> project_res_requests_{0};
    std::atomic<std::uint64_t> remote_https_requests_{0};
    std::atomic<std::uint64_t> delegated_http_policy_requests_{0};
    std::atomic<std::uint64_t> rejected_scheme_requests_{0};
    std::atomic<std::uint64_t> missing_backend_requests_{0};
    std::atomic<std::uint64_t> ticks_{0};
    std::atomic<std::uint64_t> range_requests_{0};
    std::atomic<std::uint64_t> rejected_range_requests_{0};
};

[[nodiscard]] const SpatialAssetAccessorRouterIdentity&
spatial_asset_accessor_router_identity() noexcept;

} // namespace gdspatial
