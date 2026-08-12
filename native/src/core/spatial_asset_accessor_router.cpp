#include <gdspatial/core/spatial_asset_accessor_router.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#ifndef GDSPATIAL_ASSET_ACCESSOR_ROUTER_ID
#error "GDSPATIAL_ASSET_ACCESSOR_ROUTER_ID must come from the checked accessor router contract"
#endif

namespace gdspatial {
namespace {

[[nodiscard]] bool starts_with_ignore_ascii_case(
    std::string_view value,
    std::string_view prefix) noexcept {
    return value.size() >= prefix.size() &&
        std::equal(
               prefix.begin(),
               prefix.end(),
               value.begin(),
               [](char left, char right) {
                   return std::tolower(static_cast<unsigned char>(left)) ==
                       std::tolower(static_cast<unsigned char>(right));
               });
}

[[nodiscard]] std::string redacted_url(std::string_view url) {
    const std::size_t secret_start = url.find_first_of("?#");
    return std::string(url.substr(0, secret_start));
}

class RouterResponse final : public CesiumAsync::IAssetResponse {
public:
    RouterResponse(std::uint16_t status_code, std::string_view category)
        : status_code_(status_code),
          headers_{{"x-gdspatial-error-category", std::string(category)}} {
        body_.reserve(category.size());
        for (const char character : category) {
            body_.push_back(static_cast<std::byte>(character));
        }
    }

    [[nodiscard]] std::uint16_t statusCode() const override {
        return status_code_;
    }

    [[nodiscard]] std::string contentType() const override {
        return "text/plain";
    }

    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }

    [[nodiscard]] std::span<const std::byte> data() const override {
        return body_;
    }

private:
    std::uint16_t status_code_ = 0;
    CesiumAsync::HttpHeaders headers_;
    std::vector<std::byte> body_;
};

class RouterRequest final : public CesiumAsync::IAssetRequest {
public:
    RouterRequest(
        std::string_view method,
        std::string_view url,
        std::uint16_t status_code,
        std::string_view category)
        : method_(method),
          url_(redacted_url(url)),
          response_(status_code, category) {}

    [[nodiscard]] const std::string& method() const override {
        return method_;
    }

    [[nodiscard]] const std::string& url() const override {
        return url_;
    }

    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }

    [[nodiscard]] const CesiumAsync::IAssetResponse* response() const override {
        return &response_;
    }

private:
    std::string method_;
    std::string url_;
    CesiumAsync::HttpHeaders headers_;
    RouterResponse response_;
};

} // namespace

SpatialAssetAccessorRouter::SpatialAssetAccessorRouter(
    std::shared_ptr<CesiumAsync::IAssetAccessor> project_res_accessor,
    std::shared_ptr<CesiumAsync::IAssetAccessor> remote_http_accessor)
    : project_res_accessor_(std::move(project_res_accessor)),
      remote_http_accessor_(std::move(remote_http_accessor)) {}

CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>>
SpatialAssetAccessorRouter::get(
    const CesiumAsync::AsyncSystem& async_system,
    const std::string& url,
    const std::vector<THeader>& headers) {
    requests_.fetch_add(1, std::memory_order_relaxed);
    const Route route = classify(url);
    record_route(route);
    const std::shared_ptr<CesiumAsync::IAssetAccessor> backend =
        backend_for(route);
    if (!backend) {
        if (route != Route::rejected) {
            missing_backend_requests_.fetch_add(1, std::memory_order_relaxed);
        }
        return reject(
            async_system,
            "GET",
            url,
            route == Route::rejected ? 400U : 503U,
            route == Route::rejected ? "GDSPATIAL_ROUTER_SCHEME_NOT_ALLOWED"
                                     : "GDSPATIAL_ROUTER_BACKEND_UNAVAILABLE");
    }
    return backend->get(async_system, url, headers);
}

CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>>
SpatialAssetAccessorRouter::request(
    const CesiumAsync::AsyncSystem& async_system,
    const std::string& verb,
    const std::string& url,
    const std::vector<THeader>& headers,
    const std::span<const std::byte>& content_payload) {
    requests_.fetch_add(1, std::memory_order_relaxed);
    const Route route = classify(url);
    record_route(route);
    const std::shared_ptr<CesiumAsync::IAssetAccessor> backend =
        backend_for(route);
    if (!backend) {
        if (route != Route::rejected) {
            missing_backend_requests_.fetch_add(1, std::memory_order_relaxed);
        }
        return reject(
            async_system,
            verb,
            url,
            route == Route::rejected ? 400U : 503U,
            route == Route::rejected ? "GDSPATIAL_ROUTER_SCHEME_NOT_ALLOWED"
                                     : "GDSPATIAL_ROUTER_BACKEND_UNAVAILABLE");
    }
    return backend->request(async_system, verb, url, headers, content_payload);
}

CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>>
SpatialAssetAccessorRouter::get_range(
    const CesiumAsync::AsyncSystem& async_system,
    const std::string& url,
    std::uint64_t offset,
    std::uint64_t length,
    const std::vector<THeader>& headers) {
    requests_.fetch_add(1, std::memory_order_relaxed);
    range_requests_.fetch_add(1, std::memory_order_relaxed);
    const Route route = classify(url);
    record_route(route);
    if (route != Route::project_res) {
        rejected_range_requests_.fetch_add(1, std::memory_order_relaxed);
        return reject(
            async_system,
            "GET",
            url,
            route == Route::rejected ? 400U : 403U,
            route == Route::rejected
                ? "GDSPATIAL_ROUTER_SCHEME_NOT_ALLOWED"
                : "GDSPATIAL_ROUTER_RANGE_LOCAL_ONLY");
    }
    const std::shared_ptr<CesiumAsync::IAssetAccessor> backend =
        backend_for(route);
    const std::shared_ptr<SpatialAssetRangeAccessor> range_backend =
        spatial_asset_range_accessor(backend);
    if (!range_backend) {
        missing_backend_requests_.fetch_add(1, std::memory_order_relaxed);
        rejected_range_requests_.fetch_add(1, std::memory_order_relaxed);
        return reject(
            async_system,
            "GET",
            url,
            503,
            "GDSPATIAL_ROUTER_RANGE_BACKEND_UNAVAILABLE");
    }
    return range_backend->get_range(
        async_system,
        url,
        offset,
        length,
        headers);
}

void SpatialAssetAccessorRouter::tick() noexcept {
    ticks_.fetch_add(1, std::memory_order_relaxed);
    if (project_res_accessor_) {
        project_res_accessor_->tick();
    }
    if (remote_http_accessor_ &&
        remote_http_accessor_.get() != project_res_accessor_.get()) {
        remote_http_accessor_->tick();
    }
}

SpatialAssetAccessorRouterSnapshot
SpatialAssetAccessorRouter::snapshot() const noexcept {
    return {
        requests_.load(std::memory_order_relaxed),
        project_res_requests_.load(std::memory_order_relaxed),
        remote_https_requests_.load(std::memory_order_relaxed),
        delegated_http_policy_requests_.load(std::memory_order_relaxed),
        rejected_scheme_requests_.load(std::memory_order_relaxed),
        missing_backend_requests_.load(std::memory_order_relaxed),
        ticks_.load(std::memory_order_relaxed),
        range_requests_.load(std::memory_order_relaxed),
        rejected_range_requests_.load(std::memory_order_relaxed),
    };
}

SpatialAssetAccessorRouter::Route SpatialAssetAccessorRouter::classify(
    std::string_view url) const noexcept {
    if (starts_with_ignore_ascii_case(url, "res://")) {
        return Route::project_res;
    }
    if (starts_with_ignore_ascii_case(url, "https://")) {
        return Route::remote_https;
    }
    if (starts_with_ignore_ascii_case(url, "http://")) {
        // The router does not authorize HTTP. It delegates to the reviewed
        // remote backend, which permits only explicit loopback test mode.
        return Route::delegated_http_policy;
    }
    return Route::rejected;
}

std::shared_ptr<CesiumAsync::IAssetAccessor>
SpatialAssetAccessorRouter::backend_for(Route route) const noexcept {
    switch (route) {
    case Route::project_res:
        return project_res_accessor_;
    case Route::remote_https:
    case Route::delegated_http_policy:
        return remote_http_accessor_;
    case Route::rejected:
        return nullptr;
    }
    return nullptr;
}

CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>>
SpatialAssetAccessorRouter::reject(
    const CesiumAsync::AsyncSystem& async_system,
    std::string_view method,
    std::string_view url,
    std::uint16_t status_code,
    std::string_view category) const {
    std::shared_ptr<CesiumAsync::IAssetRequest> request =
        std::make_shared<RouterRequest>(method, url, status_code, category);
    return async_system.createResolvedFuture(std::move(request));
}

void SpatialAssetAccessorRouter::record_route(Route route) noexcept {
    switch (route) {
    case Route::project_res:
        project_res_requests_.fetch_add(1, std::memory_order_relaxed);
        break;
    case Route::remote_https:
        remote_https_requests_.fetch_add(1, std::memory_order_relaxed);
        break;
    case Route::delegated_http_policy:
        delegated_http_policy_requests_.fetch_add(1, std::memory_order_relaxed);
        break;
    case Route::rejected:
        rejected_scheme_requests_.fetch_add(1, std::memory_order_relaxed);
        break;
    }
}

const SpatialAssetAccessorRouterIdentity&
spatial_asset_accessor_router_identity() noexcept {
    static constexpr SpatialAssetAccessorRouterIdentity identity{
        GDSPATIAL_ASSET_ACCESSOR_ROUTER_ID,
        "res,https",
        true,
        false,
        false,
        false,
        false,
    };
    return identity;
}

} // namespace gdspatial
