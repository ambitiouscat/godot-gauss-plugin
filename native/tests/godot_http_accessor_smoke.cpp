#include <gdspatial/core/godot_http_asset_accessor.h>
#include <gdspatial/core/spatial_asset_accessor_router.h>
#include <gdspatial/core/spatial_raw_byte_budget.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>

#include <godot_cpp/classes/ip.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace gdspatial::test {
namespace {

constexpr std::string_view secret = "GDSPATIAL_HTTP_SMOKE_SECRET";

class ThreadTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        std::thread(std::move(task)).detach();
    }
};

[[nodiscard]] std::string response_text(
    const CesiumAsync::IAssetResponse& response) {
    const std::span<const std::byte> data = response.data();
    return {
        reinterpret_cast<const char*>(data.data()),
        data.size(),
    };
}

[[nodiscard]] std::string error_category(
    const CesiumAsync::IAssetResponse& response) {
    const auto found = response.headers().find("x-gdspatial-error-category");
    return found == response.headers().end() ? std::string() : found->second;
}

[[nodiscard]] bool response_is(
    const std::shared_ptr<CesiumAsync::IAssetRequest>& request,
    std::uint16_t status,
    std::string_view category,
    std::string_view body = {}) {
    return request && request->response() != nullptr &&
           request->response()->statusCode() == status &&
           error_category(*request->response()) == category &&
           response_text(*request->response()) == body;
}

} // namespace

class GodotHttpAccessorSmoke final : public godot::Node {
    GDCLASS(GodotHttpAccessorSmoke, godot::Node)

public:
    void _ready() override {
        const GodotHttpAssetAccessorContract& contract =
            godot_http_asset_accessor_contract();
        if (contract.id !=
                "gdspatial.core.godot_http_asset_accessor.internal.v1" ||
            contract.threat_model_id != "spatial-core-accessor-threat-model-v1" ||
            contract.backend !=
                "libcurl via approved Cesium Native dependency graph" ||
            contract.max_uri_bytes != 8192 ||
            contract.max_response_header_bytes != 65536 ||
            contract.max_single_content_bytes != 536870912 ||
            contract.max_process_inflight_raw_bytes != 1073741824 ||
            contract.connect_timeout_ms != 10000 ||
            contract.idle_timeout_ms != 30000 ||
            contract.total_timeout_ms != 120000 || contract.max_retries != 2 ||
            contract.max_redirects != 5 || !contract.production_https_only ||
            !contract.production_origin_allowlist_required ||
            !contract.tls_peer_verification_required ||
            contract.https_to_http_downgrade_allowed ||
            !contract.logical_cancel_must_block_publication ||
            !contract.decode_cancel_owned_by_feature ||
            contract.transport_abort_supported ||
            contract.max_in_memory_raw_cache_bytes != 268435456 ||
            contract.max_in_memory_raw_cache_entries != 256 ||
            contract.max_in_memory_freshness_seconds != 300 ||
            contract.cache_identity_fields !=
                "canonical_final_uri_redacted,method,representation,"
                "credential_partition,content_encoding,relevant_vary_values,etag" ||
            !contract.in_memory_request_coalescing ||
            !contract.credential_partitioned_raw_cache ||
            contract.persistent_cache_supported) {
            fail("HTTP accessor contract drifted");
            return;
        }

        godot::OS* os = godot::OS::get_singleton();
        const std::string origin_a =
            os->get_environment("GDSPATIAL_HTTP_SMOKE_ORIGIN_A").utf8().get_data();
        const std::string origin_b =
            os->get_environment("GDSPATIAL_HTTP_SMOKE_ORIGIN_B").utf8().get_data();
        const std::string origin_tls =
            os->get_environment("GDSPATIAL_HTTP_SMOKE_ORIGIN_TLS").utf8().get_data();
        const std::string ca_bundle =
            os->get_environment("GDSPATIAL_HTTP_SMOKE_CA_BUNDLE").utf8().get_data();
        if (!origin_a.starts_with("http://127.0.0.1:") ||
            !origin_b.starts_with("http://127.0.0.1:") || origin_a == origin_b ||
            !origin_tls.starts_with("https://127.0.0.1:") || ca_bundle.empty()) {
            fail("loopback fixture origins are missing");
            return;
        }

        auto processor = std::make_shared<ThreadTaskProcessor>();
        CesiumAsync::AsyncSystem async_system(processor);
        const auto router = std::make_shared<SpatialAssetAccessorRouter>(
            nullptr,
            make_godot_http_asset_accessor({
                {origin_a, origin_b},
                "tenant-a",
                true,
            }));
        std::shared_ptr<CesiumAsync::IAssetAccessor> accessor = router;
        const std::vector<CesiumAsync::IAssetAccessor::THeader> authenticated{
            {"Authorization", std::string("Bearer ") + std::string(secret)},
            {"Accept-Language", "zh-CN"},
        };
        std::vector<std::shared_ptr<CesiumAsync::IAssetRequest>> held;

        auto get = [&](std::string url,
                       const std::vector<CesiumAsync::IAssetAccessor::THeader>&
                           headers = {}) {
            return accessor->get(async_system, url, headers).wait();
        };

        std::shared_ptr<CesiumAsync::IAssetRequest> root =
            get(origin_a + "/ok", authenticated);
        if (!response_is(root, 200, "NONE", "ROOT") || !root->headers().empty() ||
            root->response()->headers().find("etag") ==
                root->response()->headers().end() ||
            root->response()->headers().find("vary") ==
                root->response()->headers().end()) {
            fail("bounded root response or identity headers drifted");
            return;
        }
        held.push_back(root);

        std::shared_ptr<CesiumAsync::IAssetRequest> same =
            get(origin_a + "/redirect-same", authenticated);
        if (!response_is(same, 200, "NONE", "auth=present")) {
            fail("same-origin redirect did not retain caller-owned credentials");
            return;
        }
        held.push_back(same);

        std::shared_ptr<CesiumAsync::IAssetRequest> cross =
            get(origin_a + "/redirect-cross", authenticated);
        if (!response_is(cross, 200, "NONE", "auth=absent")) {
            fail("cross-origin redirect retained a sensitive header");
            return;
        }
        held.push_back(cross);

        const std::shared_ptr<CesiumAsync::IAssetRequest>
            disallowed_redirect =
                get(origin_a + "/redirect-disallowed", authenticated);
        if (!response_is(
                disallowed_redirect,
                403,
                "GDSPATIAL_HTTP_ORIGIN_NOT_ALLOWED") ||
            disallowed_redirect->url().find(secret) != std::string::npos ||
            disallowed_redirect->url().find("=REDACTED") ==
                std::string::npos) {
            fail(
                "disallowed redirect origin was not rejected and redacted "
                "before the next hop");
            return;
        }

        std::shared_ptr<CesiumAsync::IAssetRequest> retried =
            get(origin_a + "/retry");
        if (!response_is(retried, 200, "NONE", "retried")) {
            fail("bounded retry did not recover on the third attempt");
            return;
        }
        held.push_back(retried);

        if (!response_is(
                get(origin_a + "/loop"),
                508,
                "GDSPATIAL_HTTP_REDIRECT_LIMIT") ||
            !response_is(
                get(origin_a + "/oversized-header"),
                502,
                "GDSPATIAL_HTTP_RESPONSE_HEADER_LIMIT") ||
            !response_is(
                get(origin_a + "/oversized-content"),
                413,
                "GDSPATIAL_HTTP_SINGLE_CONTENT_LIMIT") ||
            !response_is(
                get(origin_a + "/truncated"),
                502,
                "GDSPATIAL_HTTP_TRUNCATED_RESPONSE")) {
            fail("redirect/header/content/truncation rejection changed");
            return;
        }

        const std::size_t port_separator = origin_a.find_last_of(':');
        const int disallowed_port =
            std::stoi(origin_a.substr(port_separator + 1)) + 20;
        if (!response_is(
                get("http://127.0.0.1:" + std::to_string(disallowed_port) + "/ok"),
                403,
                "GDSPATIAL_HTTP_ORIGIN_NOT_ALLOWED")) {
            fail("origin allowlist rejection changed");
            return;
        }

        const std::string secret_query_url =
            origin_a + "/query?%74oken=" + std::string(secret) + "&value=ok";
        std::shared_ptr<CesiumAsync::IAssetRequest> query = get(secret_query_url);
        if (!response_is(query, 200, "NONE", "query") ||
            query->url().find(secret) != std::string::npos ||
            query->url().find("=REDACTED") == std::string::npos) {
            fail("secret query redaction changed");
            return;
        }
        held.push_back(query);

        if (!response_is(
                get(
                    origin_a + "/ok",
                    {{"X-Bad", "value\r\nInjected: true"}}),
                400,
                "GDSPATIAL_HTTP_INVALID_REQUEST_HEADER")) {
            fail("request header injection was not rejected");
            return;
        }

        const SpatialRawByteBudgetSnapshot before_saturation =
            spatial_raw_byte_budget_snapshot();
        const std::uint64_t saturation_bytes =
            before_saturation.limit_bytes - before_saturation.inflight_bytes;
        if (saturation_bytes == 0 ||
            !spatial_raw_byte_budget_try_reserve(saturation_bytes)) {
            fail("shared process raw-byte budget could not be saturated");
            return;
        }
        const std::shared_ptr<CesiumAsync::IAssetRequest> budget_denied =
            get(origin_a + "/ok");
        spatial_raw_byte_budget_release(saturation_bytes);
        if (!response_is(
                budget_denied,
                429,
                "GDSPATIAL_HTTP_PROCESS_RAW_BUDGET")) {
            fail("HTTP transport bypassed the shared PCK/HTTP raw-byte budget");
            return;
        }

        std::shared_ptr<CesiumAsync::IAssetAccessor> production_only =
            make_godot_http_asset_accessor({
                {"https://example.com"},
                "anonymous",
                false,
            });
        if (!response_is(
                production_only->get(async_system, origin_a + "/ok", {}).wait(),
                403,
                "GDSPATIAL_HTTP_SCHEME_NOT_ALLOWED")) {
            fail("production accessor accepted development HTTP");
            return;
        }

#ifdef GDSPATIAL_HTTP_TEST_HOOKS
        std::string private_tls_origin = origin_tls;
        private_tls_origin.replace(
            private_tls_origin.find("127.0.0.1"),
            std::string_view("127.0.0.1").size(),
            "localhost");
        std::shared_ptr<CesiumAsync::IAssetAccessor> private_tls =
            make_godot_http_asset_accessor({
                {private_tls_origin},
                "tenant-tls-private",
                false,
            });
        if (!response_is(
                private_tls->get(async_system, private_tls_origin + "/ok", {}).wait(),
                403,
                "GDSPATIAL_HTTP_PRIVATE_ADDRESS_DENIED")) {
            fail("expanded IPv6 loopback was not denied by production policy");
            return;
        }

        std::shared_ptr<CesiumAsync::IAssetAccessor> untrusted_tls =
            make_godot_http_asset_accessor({
                {origin_tls},
                "tenant-tls-untrusted",
                false,
                true,
                "",
                0,
                0,
                0,
            });
        const std::shared_ptr<CesiumAsync::IAssetRequest> untrusted_request =
            untrusted_tls->get(async_system, origin_tls + "/ok", {}).wait();
        if (!response_is(
                untrusted_request,
                502,
                "GDSPATIAL_HTTP_TLS_FAILURE")) {
            const std::uint16_t actual_status =
                untrusted_request && untrusted_request->response()
                    ? untrusted_request->response()->statusCode()
                    : 0;
            const std::string actual_category =
                untrusted_request && untrusted_request->response()
                    ? error_category(*untrusted_request->response())
                    : "NO_RESPONSE";
            std::string resolved_addresses;
            if (godot::IP* ip = godot::IP::get_singleton(); ip != nullptr) {
                const godot::PackedStringArray resolved =
                    ip->resolve_hostname_addresses("localhost", godot::IP::TYPE_ANY);
                for (std::int64_t index = 0; index < resolved.size(); ++index) {
                    if (!resolved_addresses.empty()) {
                        resolved_addresses += ",";
                    }
                    resolved_addresses += resolved[index].utf8().get_data();
                }
            }
            fail(
                "self-signed TLS verification failure changed status=" +
                std::to_string(actual_status) + " category=" + actual_category +
                " localhost=" + resolved_addresses);
            return;
        }

        std::shared_ptr<CesiumAsync::IAssetAccessor> trusted_tls =
            make_godot_http_asset_accessor({
                {origin_tls, origin_a},
                "tenant-tls-trusted",
                true,
                true,
                ca_bundle,
                250,
                250,
                250,
            });
        const std::shared_ptr<CesiumAsync::IAssetRequest>
            downgrade_request =
                trusted_tls
                    ->get(
                        async_system,
                        origin_tls + "/redirect-downgrade",
                        authenticated)
                    .wait();
        const std::shared_ptr<CesiumAsync::IAssetRequest>
            timeout_request =
                trusted_tls
                    ->get(
                        async_system,
                        origin_tls + "/stall",
                        {})
                    .wait();
        if (!response_is(
                downgrade_request,
                403,
                "GDSPATIAL_HTTP_HTTPS_DOWNGRADE") ||
            !response_is(
                timeout_request,
                504,
                "GDSPATIAL_HTTP_TIMEOUT")) {
            const auto request_status = [](
                const std::shared_ptr<CesiumAsync::IAssetRequest>&
                    request) {
                return request && request->response()
                    ? std::to_string(
                          request->response()->statusCode())
                    : std::string("NO_RESPONSE");
            };
            const auto request_category = [](
                const std::shared_ptr<CesiumAsync::IAssetRequest>&
                    request) {
                return request && request->response()
                    ? error_category(*request->response())
                    : std::string("NO_RESPONSE");
            };
            fail(
                "TLS downgrade or bounded timeout rejection changed "
                "downgrade=" +
                request_status(downgrade_request) + "/" +
                request_category(downgrade_request) + " timeout=" +
                request_status(timeout_request) + "/" +
                request_category(timeout_request));
            return;
        }
#else
        fail("HTTP TLS smoke requires compile-time test hooks");
        return;
#endif

        const GodotHttpAssetAccessorSnapshot held_snapshot =
            godot_http_asset_accessor_snapshot();
        const SpatialAssetAccessorRouterSnapshot routed = router->snapshot();
        if (held_snapshot.requests != 18 || held_snapshot.successful_requests != 5 ||
            held_snapshot.rejected_requests != 13 || held_snapshot.retries != 4 ||
            held_snapshot.redirects != 7 ||
            held_snapshot.cross_origin_sensitive_headers_stripped != 1 ||
            held_snapshot.inflight_raw_bytes == 0 ||
            held_snapshot.peak_inflight_raw_bytes <
                held_snapshot.inflight_raw_bytes ||
            held_snapshot.tls_failures != 1 ||
            held_snapshot.timeout_failures != 1 ||
            held_snapshot.transport_abort_supported || routed.requests == 0 ||
            routed.delegated_http_policy_requests != routed.requests ||
            routed.remote_https_requests != 0 ||
            routed.rejected_scheme_requests != 0 ||
            routed.missing_backend_requests != 0) {
            fail("HTTP telemetry or shared raw-byte budget drifted");
            return;
        }
        held.clear();
        root.reset();
        same.reset();
        cross.reset();
        retried.reset();
        query.reset();
        const GodotHttpAssetAccessorSnapshot released =
            godot_http_asset_accessor_snapshot();
        if (released.inflight_raw_bytes != 0 ||
            released.bytes_served != held_snapshot.bytes_served) {
            fail("HTTP response destruction did not release the process raw-byte budget");
            return;
        }

#ifdef GDSPATIAL_HTTP_TEST_HOOKS
        const GodotHttpAssetAccessorSnapshot before_cache =
            godot_http_asset_accessor_snapshot();
        if (before_cache.raw_cache_entries != 0 || before_cache.raw_cache_bytes != 0 ||
            before_cache.raw_cache_stores != 0) {
            fail("HTTP raw cache was not empty before the partition fixture");
            return;
        }

        std::shared_ptr<CesiumAsync::IAssetAccessor> cache_tenant_a =
            make_godot_http_asset_accessor({
                {origin_a},
                "cache-tenant-a",
                true,
            });
        std::shared_ptr<CesiumAsync::IAssetAccessor> cache_tenant_b =
            make_godot_http_asset_accessor({
                {origin_a},
                "cache-tenant-b",
                true,
            });
        const std::vector<CesiumAsync::IAssetAccessor::THeader> tenant_a_zh{
            {"Authorization", "Bearer cache-tenant-a-secret"},
            {"Accept-Language", "zh-CN"},
        };
        const std::vector<CesiumAsync::IAssetAccessor::THeader> tenant_a_en{
            {"Authorization", "Bearer cache-tenant-a-secret"},
            {"Accept-Language", "en-US"},
        };
        const std::vector<CesiumAsync::IAssetAccessor::THeader> tenant_b_zh{
            {"Authorization", "Bearer cache-tenant-b-secret"},
            {"Accept-Language", "zh-CN"},
        };

        std::shared_ptr<CesiumAsync::IAssetRequest> tenant_a_request =
            cache_tenant_a
                ->get(async_system, origin_a + "/cache-tenant", tenant_a_zh)
                .wait();
        std::shared_ptr<CesiumAsync::IAssetRequest> tenant_b_request =
            cache_tenant_b
                ->get(async_system, origin_a + "/cache-tenant", tenant_b_zh)
                .wait();
        if (!response_is(
                tenant_a_request,
                200,
                "NONE",
                "tenant=tenant-a language=zh-CN count=1") ||
            !response_is(
                tenant_b_request,
                200,
                "NONE",
                "tenant=tenant-b language=zh-CN count=1")) {
            fail("two credential partitions shared authenticated raw bytes");
            return;
        }

        auto coalesce_future_one = cache_tenant_a->get(
            async_system,
            origin_a + "/cache-coalesce",
            tenant_a_zh);
        auto coalesce_future_two = cache_tenant_a->get(
            async_system,
            origin_a + "/cache-coalesce",
            tenant_a_zh);
        std::shared_ptr<CesiumAsync::IAssetRequest> coalesced_one =
            coalesce_future_one.wait();
        std::shared_ptr<CesiumAsync::IAssetRequest> coalesced_two =
            coalesce_future_two.wait();
        std::shared_ptr<CesiumAsync::IAssetRequest> coalesced_hit =
            cache_tenant_a
                ->get(async_system, origin_a + "/cache-coalesce", tenant_a_zh)
                .wait();
        if (!response_is(
                coalesced_one,
                200,
                "NONE",
                "tenant=tenant-a language=zh-CN count=1") ||
            coalesced_one != coalesced_two || coalesced_one != coalesced_hit) {
            fail("same-partition request did not coalesce and hit one raw identity");
            return;
        }

        std::shared_ptr<CesiumAsync::IAssetRequest> vary_zh =
            cache_tenant_a
                ->get(async_system, origin_a + "/cache-vary", tenant_a_zh)
                .wait();
        std::shared_ptr<CesiumAsync::IAssetRequest> vary_en =
            cache_tenant_a
                ->get(async_system, origin_a + "/cache-vary", tenant_a_en)
                .wait();
        std::shared_ptr<CesiumAsync::IAssetRequest> vary_zh_hit =
            cache_tenant_a
                ->get(async_system, origin_a + "/cache-vary", tenant_a_zh)
                .wait();
        if (!response_is(
                vary_zh,
                200,
                "NONE",
                "tenant=tenant-a language=zh-CN count=1") ||
            !response_is(
                vary_en,
                200,
                "NONE",
                "tenant=tenant-a language=en-US count=1") ||
            vary_zh != vary_zh_hit || vary_zh == vary_en) {
            fail("Vary identity reused the wrong representation");
            return;
        }

        const GodotHttpAssetAccessorSnapshot cached =
            godot_http_asset_accessor_snapshot();
        if (cached.requests - before_cache.requests != 8 ||
            cached.successful_requests - before_cache.successful_requests != 5 ||
            cached.raw_cache_hits - before_cache.raw_cache_hits != 2 ||
            cached.raw_cache_misses - before_cache.raw_cache_misses != 5 ||
            cached.coalesced_requests - before_cache.coalesced_requests != 1 ||
            cached.raw_cache_stores - before_cache.raw_cache_stores != 5 ||
            cached.raw_cache_evictions - before_cache.raw_cache_evictions != 0 ||
            cached.raw_cache_entries != 5 || cached.raw_cache_bytes == 0 ||
            cached.raw_cache_tenant_partitions != 2 ||
            cached.inflight_raw_bytes < cached.raw_cache_bytes) {
            fail("partitioned raw-cache telemetry drifted");
            return;
        }

        godot_http_asset_cache_clear_for_tests();
        tenant_a_request.reset();
        tenant_b_request.reset();
        coalesced_one.reset();
        coalesced_two.reset();
        coalesced_hit.reset();
        vary_zh.reset();
        vary_en.reset();
        vary_zh_hit.reset();
        cache_tenant_a.reset();
        cache_tenant_b.reset();
        const GodotHttpAssetAccessorSnapshot cache_released =
            godot_http_asset_accessor_snapshot();
        if (cache_released.raw_cache_entries != 0 ||
            cache_released.raw_cache_bytes != 0 ||
            cache_released.inflight_raw_bytes != 0) {
            fail("raw-cache clear did not release process bytes");
            return;
        }
#endif

        godot::UtilityFunctions::print(
            "[gdspatial-http-accessor] PASS https=production-only "
            "tls=self-signed-rejected downgrade=blocked timeout=bounded "
            "ipv6_loopback=blocked loopback=explicit retries=4 redirects=7 "
            "redirect_origin=blocked "
            "cross_origin_secrets=stripped "
            "limits=bounded router=http-policy-delegated cache=partitioned coalesced=1 vary=isolated "
            "shared_budget=1 query=redacted inflight=0 "
            "abort=unsupported");
        get_tree()->quit(0);
    }

protected:
    static void _bind_methods() {}

private:
    void fail(std::string_view message) {
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-http-accessor] FAIL ") +
            godot::String::utf8(message.data()));
        get_tree()->quit(1);
    }
};

void initialize_http_accessor_smoke(godot::ModuleInitializationLevel level) {
    if (level == godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        godot::ClassDB::register_class<GodotHttpAccessorSmoke>();
    }
}

void uninitialize_http_accessor_smoke(godot::ModuleInitializationLevel) {}

} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT gdspatial_http_accessor_smoke_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(gdspatial::test::initialize_http_accessor_smoke);
    init_object.register_terminator(gdspatial::test::uninitialize_http_accessor_smoke);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
