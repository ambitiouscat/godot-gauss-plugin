#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CesiumAsync {
class IAssetAccessor;
}

namespace gdspatial {

struct GodotHttpAssetAccessorContract final {
    std::string_view id;
    std::string_view threat_model_id;
    std::string_view backend;
    std::uint64_t max_uri_bytes;
    std::uint64_t max_response_header_bytes;
    std::uint64_t max_single_content_bytes;
    std::uint64_t max_process_inflight_raw_bytes;
    std::uint32_t connect_timeout_ms;
    std::uint32_t idle_timeout_ms;
    std::uint32_t total_timeout_ms;
    std::uint32_t max_retries;
    std::uint32_t max_redirects;
    bool production_https_only;
    bool production_origin_allowlist_required;
    bool tls_peer_verification_required;
    bool https_to_http_downgrade_allowed;
    bool logical_cancel_must_block_publication;
    bool decode_cancel_owned_by_feature;
    bool transport_abort_supported;
    std::uint64_t max_in_memory_raw_cache_bytes;
    std::uint32_t max_in_memory_raw_cache_entries;
    std::uint32_t max_in_memory_freshness_seconds;
    std::string_view cache_identity_fields;
    bool in_memory_request_coalescing;
    bool credential_partitioned_raw_cache;
    bool persistent_cache_supported;
};

struct GodotHttpAssetAccessorOptions final {
    std::vector<std::string> allowed_origins;
    std::string credential_partition;
    bool allow_loopback_http_for_tests = false;
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
    bool allow_loopback_https_for_tests = false;
    std::string test_ca_bundle_path;
    std::uint32_t test_connect_timeout_ms = 0;
    std::uint32_t test_idle_timeout_ms = 0;
    std::uint32_t test_total_timeout_ms = 0;
#endif
};

struct GodotHttpAssetAccessorSnapshot final {
    std::uint64_t requests = 0;
    std::uint64_t successful_requests = 0;
    std::uint64_t rejected_requests = 0;
    std::uint64_t retries = 0;
    std::uint64_t redirects = 0;
    std::uint64_t cross_origin_sensitive_headers_stripped = 0;
    std::uint64_t bytes_served = 0;
    std::uint64_t inflight_raw_bytes = 0;
    std::uint64_t peak_inflight_raw_bytes = 0;
    std::uint64_t tls_failures = 0;
    std::uint64_t timeout_failures = 0;
    std::uint64_t raw_cache_hits = 0;
    std::uint64_t raw_cache_misses = 0;
    std::uint64_t coalesced_requests = 0;
    std::uint64_t raw_cache_stores = 0;
    std::uint64_t raw_cache_evictions = 0;
    std::uint64_t raw_cache_entries = 0;
    std::uint64_t raw_cache_bytes = 0;
    std::uint64_t raw_cache_tenant_partitions = 0;
    bool transport_abort_supported = false;
};

[[nodiscard]] const GodotHttpAssetAccessorContract&
godot_http_asset_accessor_contract() noexcept;

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetAccessor>
make_godot_http_asset_accessor(GodotHttpAssetAccessorOptions options);

[[nodiscard]] GodotHttpAssetAccessorSnapshot
godot_http_asset_accessor_snapshot() noexcept;

#ifdef GDSPATIAL_HTTP_TEST_HOOKS
void godot_http_asset_cache_clear_for_tests() noexcept;
#endif

} // namespace gdspatial
