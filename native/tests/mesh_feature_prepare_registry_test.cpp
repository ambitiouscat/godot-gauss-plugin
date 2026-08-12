#include "features/feature_factories.h"

#include <gdspatial/core/spatial_feature_prepare_adapter.h>
#include <gdspatial/core/spatial_feature_prepare_registry.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>

namespace {

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "mesh feature registry test failed: " << message << '\n';
    std::exit(EXIT_FAILURE);
}

void require(bool condition, std::string_view message) {
    if (!condition) {
        fail(message);
    }
}

} // namespace

int main() {
    using namespace gdspatial;

    const SpatialFeaturePrepareRegistryIdentity& identity =
        spatial_feature_prepare_registry_identity();
    require(
        identity.id == "gdspatial.core.feature_prepare_registry.internal.v1",
        "registry identity changed");
    require(identity.process_scoped, "registry must be process-scoped");
    require(
        !identity.core_registers_default_feature,
        "renderer-neutral Core must not self-register Mesh");
    require(
        identity.one_default_feature_factory,
        "registry must expose one default model-content factory");
    require(
        identity.unregister_requires_zero_live_adapters,
        "unregister must reject live adapters");

    const FeatureDescriptor descriptor = mesh_3d_tiles_feature_descriptor();
    require(
        descriptor.runtime_boundary ==
            "gdspatial.mesh_3d_tiles.feature_adapter.v1",
        "Mesh runtime boundary changed");

    require(
        register_spatial_feature_prepare_factory(
            descriptor.runtime_boundary,
            &make_mesh_3d_tiles_feature_adapter) ==
            SpatialFeaturePrepareRegistryResult::registered,
        "first registration failed");
    require(
        register_spatial_feature_prepare_factory(
            descriptor.runtime_boundary,
            &make_mesh_3d_tiles_feature_adapter) ==
            SpatialFeaturePrepareRegistryResult::already_registered,
        "idempotent registration failed");

    std::shared_ptr<ISpatialFeaturePrepareAdapter> first =
        make_registered_spatial_feature_prepare_adapter();
    std::shared_ptr<ISpatialFeaturePrepareAdapter> second =
        make_registered_spatial_feature_prepare_adapter();
    require(first && second, "factory did not create adapters");
    require(
        first->adapter_owner_id() != 0 &&
            second->adapter_owner_id() != 0 &&
            first->adapter_owner_id() != second->adapter_owner_id(),
        "per-tileset adapter owners are not unique");

    SpatialFeaturePrepareRegistrySnapshot snapshot =
        spatial_feature_prepare_registry_snapshot();
    require(snapshot.registered, "registry lost its factory");
    require(
        snapshot.feature_id == descriptor.runtime_boundary,
        "registered feature identity changed");
    require(
        snapshot.adapters_created == 2 && snapshot.live_adapters == 2,
        "adapter accounting mismatch");
    require(
        unregister_spatial_feature_prepare_factory(
            descriptor.runtime_boundary) ==
            SpatialFeaturePrepareRegistryResult::live_adapters,
        "registry unloaded code while adapters were live");

    first.reset();
    second.reset();
    snapshot = spatial_feature_prepare_registry_snapshot();
    require(snapshot.live_adapters == 0, "expired adapters were not pruned");
    require(
        unregister_spatial_feature_prepare_factory(
            descriptor.runtime_boundary) ==
            SpatialFeaturePrepareRegistryResult::removed,
        "drained registry did not unregister");
    require(
        !make_registered_spatial_feature_prepare_adapter(),
        "unregistered Core unexpectedly created a Mesh adapter");

    std::cout << "mesh feature registry test passed\n";
    return EXIT_SUCCESS;
}
