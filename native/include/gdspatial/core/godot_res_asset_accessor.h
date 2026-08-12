#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

namespace CesiumAsync {
class IAssetAccessor;
}

namespace gdspatial {

struct GodotResAssetAccessorContract final {
    std::string_view id;
    std::string_view threat_model_id;
    std::string_view scheme;
    std::string_view read_api;
    std::uint64_t max_uri_bytes;
    std::uint64_t max_single_content_bytes;
    std::uint64_t max_range_bytes;
    std::uint64_t max_process_inflight_raw_bytes;
    bool os_path_fallback_allowed;
};

struct GodotResAssetAccessorSnapshot final {
    std::uint64_t requests = 0;
    std::uint64_t successful_requests = 0;
    std::uint64_t rejected_requests = 0;
    std::uint64_t bytes_served = 0;
    std::uint64_t inflight_raw_bytes = 0;
    std::uint64_t peak_inflight_raw_bytes = 0;
    std::uint64_t stripped_request_headers = 0;
    std::uint64_t range_requests = 0;
    std::uint64_t successful_range_requests = 0;
    std::uint64_t rejected_range_requests = 0;
    std::uint64_t range_bytes_served = 0;
};

[[nodiscard]] const GodotResAssetAccessorContract&
godot_res_asset_accessor_contract() noexcept;

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetAccessor>
make_godot_res_asset_accessor(std::string_view declared_root_uri);

[[nodiscard]] GodotResAssetAccessorSnapshot
godot_res_asset_accessor_snapshot() noexcept;

} // namespace gdspatial
