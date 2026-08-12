#pragma once

#include <gdspatial/core/feature_descriptor.h>

#include <memory>

namespace gdspatial {

class ISpatialFeaturePrepareAdapter;

[[nodiscard]] FeatureDescriptor gaussian_feature_descriptor() noexcept;
[[nodiscard]] FeatureDescriptor mesh_3d_tiles_feature_descriptor() noexcept;
[[nodiscard]] bool initialize_gaussian_content_registry() noexcept;
[[nodiscard]] std::shared_ptr<ISpatialFeaturePrepareAdapter>
make_gaussian_feature_adapter() noexcept;
void initialize_mesh_3d_tiles_content_registry();
[[nodiscard]] std::shared_ptr<ISpatialFeaturePrepareAdapter>
make_mesh_3d_tiles_feature_adapter() noexcept;

} // namespace gdspatial
