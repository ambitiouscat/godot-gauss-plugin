#pragma once

#include <cstdint>
#include <string_view>

namespace gdspatial {

struct SpatialCoreContract final {
    std::string_view capability_id;
    std::string_view process_service_id;
    std::uint32_t registration_instances;
    bool public_classdb_abi_frozen;
    bool http_implementation_allowed;
    std::string_view tileset_profile_id;
    std::string_view tileset_asset_version;
};

[[nodiscard]] const SpatialCoreContract& spatial_core_contract() noexcept;

} // namespace gdspatial
