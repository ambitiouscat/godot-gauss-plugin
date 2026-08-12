#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

namespace gdspatial {

class ISpatialFeaturePrepareAdapter;

using SpatialFeaturePrepareAdapterFactory =
    std::shared_ptr<ISpatialFeaturePrepareAdapter> (*)() noexcept;

enum class SpatialFeaturePrepareRegistryResult : std::uint8_t {
    registered,
    already_registered,
    removed,
    not_registered,
    invalid_configuration,
    identity_conflict,
    live_adapters,
};

struct SpatialFeaturePrepareRegistrySnapshot final {
    bool registered = false;
    std::string_view feature_id;
    std::uint64_t adapters_created = 0;
    std::uint64_t live_adapters = 0;
};

struct SpatialFeaturePrepareRegistryIdentity final {
    std::string_view id;
    bool process_scoped;
    bool core_registers_default_feature;
    bool one_default_feature_factory;
    bool unregister_requires_zero_live_adapters;
};

// The statically composed Edition registers exactly one model-content factory
// during bootstrap. Renderer-neutral Core owns this slot but never selects or
// links a concrete feature by itself.
[[nodiscard]] SpatialFeaturePrepareRegistryResult
register_spatial_feature_prepare_factory(
    std::string_view feature_id,
    SpatialFeaturePrepareAdapterFactory factory) noexcept;

[[nodiscard]] SpatialFeaturePrepareRegistryResult
unregister_spatial_feature_prepare_factory(
    std::string_view feature_id) noexcept;

[[nodiscard]] std::shared_ptr<ISpatialFeaturePrepareAdapter>
make_registered_spatial_feature_prepare_adapter() noexcept;

[[nodiscard]] SpatialFeaturePrepareRegistrySnapshot
spatial_feature_prepare_registry_snapshot() noexcept;

[[nodiscard]] const SpatialFeaturePrepareRegistryIdentity&
spatial_feature_prepare_registry_identity() noexcept;

[[nodiscard]] std::string_view spatial_feature_prepare_registry_result_name(
    SpatialFeaturePrepareRegistryResult result) noexcept;

} // namespace gdspatial
