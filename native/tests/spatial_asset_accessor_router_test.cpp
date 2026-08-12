#include <gdspatial/core/spatial_asset_accessor_router.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-accessor-router] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-accessor-router] PASS (" << checks_
                  << " checks; res/PCK + HTTPS route; backend policy retained)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        task();
    }
};

class TestResponse final : public CesiumAsync::IAssetResponse {
public:
    explicit TestResponse(std::uint16_t status_code)
        : status_code_(status_code) {}

    [[nodiscard]] std::uint16_t statusCode() const override {
        return status_code_;
    }
    [[nodiscard]] std::string contentType() const override {
        return "application/octet-stream";
    }
    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }
    [[nodiscard]] std::span<const std::byte> data() const override {
        return {};
    }

private:
    std::uint16_t status_code_ = 0;
    CesiumAsync::HttpHeaders headers_;
};

class TestRequest final : public CesiumAsync::IAssetRequest {
public:
    TestRequest(std::string method, std::string url, std::uint16_t status_code)
        : method_(std::move(method)),
          url_(std::move(url)),
          response_(status_code) {}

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
    TestResponse response_;
};

class RecordingAccessor final : public CesiumAsync::IAssetAccessor,
                                public gdspatial::SpatialAssetRangeAccessor {
public:
    explicit RecordingAccessor(std::uint16_t status_code)
        : status_code_(status_code) {}

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers) override {
        return record(async_system, "GET", url, headers, {});
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers,
        const std::span<const std::byte>& content_payload) override {
        return record(async_system, verb, url, headers, content_payload);
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get_range(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        std::uint64_t offset,
        std::uint64_t length,
        const std::vector<THeader>& headers) override {
        ++range_calls;
        last_range_offset = offset;
        last_range_length = length;
        return record(async_system, "GET", url, headers, {});
    }

    void tick() noexcept override {
        ++ticks;
    }

    std::string last_method;
    std::string last_url;
    std::vector<THeader> last_headers;
    std::vector<std::byte> last_payload;
    std::uint64_t calls = 0;
    std::uint64_t ticks = 0;
    std::uint64_t range_calls = 0;
    std::uint64_t last_range_offset = 0;
    std::uint64_t last_range_length = 0;

private:
    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> record(
        const CesiumAsync::AsyncSystem& async_system,
        std::string_view method,
        const std::string& url,
        const std::vector<THeader>& headers,
        const std::span<const std::byte>& content_payload) {
        ++calls;
        last_method.assign(method);
        last_url = url;
        last_headers = headers;
        last_payload.assign(content_payload.begin(), content_payload.end());
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            std::make_shared<TestRequest>(last_method, url, status_code_);
        return async_system.createResolvedFuture(std::move(request));
    }

    std::uint16_t status_code_ = 0;
};

[[nodiscard]] std::string error_category(
    const CesiumAsync::IAssetRequest& request) {
    const CesiumAsync::IAssetResponse* response = request.response();
    if (!response) {
        return {};
    }
    const auto entry =
        response->headers().find("x-gdspatial-error-category");
    return entry == response->headers().end() ? std::string() : entry->second;
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialAssetAccessorRouterIdentity& identity =
        spatial_asset_accessor_router_identity();
    check.expect(
        identity.id == "gdspatial.core.asset_accessor_router.internal.v1",
        "router identity");
    check.expect(identity.production_schemes == "res,https", "production routes fixed");
    check.expect(identity.delegates_loopback_http_policy, "HTTP policy delegated");
    check.expect(
        !identity.owns_raw_cache && !identity.owns_credentials &&
            !identity.owns_transport_security_policy && !identity.rewrites_requests,
        "router owns no backend security or cache policy");

    const auto processor = std::make_shared<InlineTaskProcessor>();
    CesiumAsync::AsyncSystem async_system(processor);
    const auto project = std::make_shared<RecordingAccessor>(210);
    const auto remote = std::make_shared<RecordingAccessor>(220);
    SpatialAssetAccessorRouter router(project, remote);
    check.expect(
        router.snapshot().requests == 0 && project->calls == 0 && remote->calls == 0,
        "router construction performs no I/O");

    const auto local = router
                           .get(async_system, "res://tiles/root.json", {{"X-Test", "local"}})
                           .wait();
    check.expect(
        local->response()->statusCode() == 210 && project->calls == 1 &&
            remote->calls == 0,
        "res request routes only to project backend");
    check.expect(
        project->last_url == "res://tiles/root.json" &&
            project->last_headers ==
                std::vector<CesiumAsync::IAssetAccessor::THeader>{{"X-Test", "local"}},
        "local URL and headers forwarded unchanged");

    const auto local_range = router
                                 .get_range(
                                     async_system,
                                     "res://tiles/payload.bin",
                                     64,
                                     128,
                                     {{"X-Test", "range"}})
                                 .wait();
    check.expect(
        local_range->response()->statusCode() == 210 &&
            project->range_calls == 1 && project->calls == 2 &&
            project->last_range_offset == 64 &&
            project->last_range_length == 128 &&
            project->last_headers ==
                std::vector<CesiumAsync::IAssetAccessor::THeader>{
                    {"X-Test", "range"}},
        "bounded res range routes through the existing project backend owner");

    const auto https = router
                           .get(
                               async_system,
                               "https://tiles.example/root.json?token=secret",
                               {{"Authorization", "Bearer secret"}})
                           .wait();
    check.expect(
        https->response()->statusCode() == 220 && remote->calls == 1,
        "HTTPS request routes only to remote backend");
    check.expect(
        remote->last_url == "https://tiles.example/root.json?token=secret" &&
            remote->last_headers.front().second == "Bearer secret",
        "remote URL and credentials forwarded unchanged to reviewed backend");

    const std::vector<std::byte> payload{
        std::byte{0x01},
        std::byte{0x02},
        std::byte{0x03},
    };
    const auto posted = router
                            .request(
                                async_system,
                                "POST",
                                "res://tiles/upload",
                                {{"Content-Type", "application/octet-stream"}},
                                payload)
                            .wait();
    check.expect(
        posted->response()->statusCode() == 210 && project->last_method == "POST" &&
            project->last_payload == payload,
        "method and payload forwarded unchanged");

    const auto loopback =
        router.get(async_system, "http://127.0.0.1:1234/test", {}).wait();
    check.expect(
        loopback->response()->statusCode() == 220 && remote->calls == 2,
        "HTTP is delegated to remote backend policy instead of authorized by router");

    const auto denied_remote_range = router
                                         .get_range(
                                             async_system,
                                             "https://tiles.example/payload.bin",
                                             0,
                                             64,
                                             {})
                                         .wait();
    check.expect(
        denied_remote_range->response()->statusCode() == 403 &&
            error_category(*denied_remote_range) ==
                "GDSPATIAL_ROUTER_RANGE_LOCAL_ONLY" &&
            remote->calls == 2,
        "v4 range extension remains local-only and bypasses the HTTP backend");

    const auto denied = router
                            .get(
                                async_system,
                                "ftp://tiles.example/root.json?token=must-not-escape",
                                {})
                            .wait();
    check.expect(
        denied->response()->statusCode() == 400 &&
            error_category(*denied) == "GDSPATIAL_ROUTER_SCHEME_NOT_ALLOWED",
        "unknown scheme rejected stably");
    check.expect(
        denied->url() == "ftp://tiles.example/root.json" &&
            denied->url().find("must-not-escape") == std::string::npos,
        "router rejection redacts query secrets");
    check.expect(
        project->calls == 3 && remote->calls == 2,
        "rejected scheme reaches no backend");

    router.tick();
    check.expect(
        project->ticks == 1 && remote->ticks == 1 && router.snapshot().ticks == 1,
        "tick reaches each distinct backend exactly once");
    const SpatialAssetAccessorRouterSnapshot snapshot = router.snapshot();
    check.expect(
        snapshot.requests == 7 && snapshot.project_res_requests == 3 &&
            snapshot.remote_https_requests == 2 &&
            snapshot.delegated_http_policy_requests == 1 &&
            snapshot.rejected_scheme_requests == 1 &&
            snapshot.missing_backend_requests == 0 &&
            snapshot.range_requests == 2 &&
            snapshot.rejected_range_requests == 1,
        "route counters reconcile exactly");

    SpatialAssetAccessorRouter missing(nullptr, remote);
    const auto unavailable =
        missing.get(async_system, "res://tiles/root.json?secret=hidden", {}).wait();
    check.expect(
        unavailable->response()->statusCode() == 503 &&
            error_category(*unavailable) == "GDSPATIAL_ROUTER_BACKEND_UNAVAILABLE" &&
            unavailable->url() == "res://tiles/root.json",
        "missing backend fails stably with redacted URL");
    check.expect(
        missing.snapshot().missing_backend_requests == 1 && project->calls == 3,
        "missing backend is counted without fallback");
    const auto unavailable_range = missing
                                       .get_range(
                                           async_system,
                                           "res://tiles/payload.bin",
                                           0,
                                           64,
                                           {})
                                       .wait();
    check.expect(
        unavailable_range->response()->statusCode() == 503 &&
            error_category(*unavailable_range) ==
                "GDSPATIAL_ROUTER_RANGE_BACKEND_UNAVAILABLE" &&
            missing.snapshot().missing_backend_requests == 2 &&
            missing.snapshot().range_requests == 1 &&
            missing.snapshot().rejected_range_requests == 1,
        "missing local range backend fails closed without whole-file fallback");

    SpatialAssetAccessorRouter shared_backend(project, project);
    shared_backend.tick();
    check.expect(project->ticks == 2, "shared backend is ticked once, not twice");
    return check.finish();
}
