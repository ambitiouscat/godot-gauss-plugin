#include <gdspatial/core/spatial_core_contract.h>

#ifndef GDSPATIAL_CORE_CAPABILITY_ID
#error "GDSPATIAL_CORE_CAPABILITY_ID must come from the checked Core capability manifest"
#endif

#ifndef GDSPATIAL_CORE_PROCESS_SERVICE_ID
#error "GDSPATIAL_CORE_PROCESS_SERVICE_ID must come from the checked Core capability manifest"
#endif

#ifndef GDSPATIAL_CORE_REGISTRATION_INSTANCES
#error "GDSPATIAL_CORE_REGISTRATION_INSTANCES must come from the checked Core capability manifest"
#endif

#ifndef GDSPATIAL_CORE_PUBLIC_CLASSDB_ABI_FROZEN
#error "GDSPATIAL_CORE_PUBLIC_CLASSDB_ABI_FROZEN must come from the checked Core capability manifest"
#endif

#ifndef GDSPATIAL_CORE_HTTP_IMPLEMENTATION_ALLOWED
#error "GDSPATIAL_CORE_HTTP_IMPLEMENTATION_ALLOWED must come from the checked Core capability manifest"
#endif

#ifndef GDSPATIAL_TILESET_PROFILE_ID
#error "GDSPATIAL_TILESET_PROFILE_ID must come from the checked Core tileset profile"
#endif

#ifndef GDSPATIAL_TILESET_PROFILE_ASSET_VERSION
#error "GDSPATIAL_TILESET_PROFILE_ASSET_VERSION must come from the checked Core tileset profile"
#endif

namespace gdspatial {

const SpatialCoreContract& spatial_core_contract() noexcept {
    static constexpr SpatialCoreContract contract{
        GDSPATIAL_CORE_CAPABILITY_ID,
        GDSPATIAL_CORE_PROCESS_SERVICE_ID,
        GDSPATIAL_CORE_REGISTRATION_INSTANCES,
        GDSPATIAL_CORE_PUBLIC_CLASSDB_ABI_FROZEN != 0,
        GDSPATIAL_CORE_HTTP_IMPLEMENTATION_ALLOWED != 0,
        GDSPATIAL_TILESET_PROFILE_ID,
        GDSPATIAL_TILESET_PROFILE_ASSET_VERSION,
    };
    return contract;
}

} // namespace gdspatial
