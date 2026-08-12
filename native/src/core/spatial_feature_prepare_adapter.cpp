#include <gdspatial/core/spatial_feature_prepare_adapter.h>

namespace gdspatial {

bool SpatialTileOcclusionBinding::valid() const noexcept {
    if (!proxy_pool) {
        return !enable_occlusion_culling &&
            !delay_refinement_for_occlusion &&
            !runtime_profile.enabled;
    }
    return enable_occlusion_culling &&
        !delay_refinement_for_occlusion && runtime_profile.enabled &&
        !runtime_profile.profile_identity.empty() &&
        !runtime_profile.approved_candidate_sha256.empty() &&
        runtime_profile.policy_identity_token != 0 &&
        runtime_profile.macro_cell_size_pixels != 0 &&
        runtime_profile.maximum_pending_result_batches != 0 &&
        runtime_profile.maximum_internal_render_dimension != 0;
}

bool SpatialFeatureSceneBinding::valid() const noexcept {
    return rendering_device_owner_id != 0 && scenario_id > 0 &&
           georeference != nullptr && !security_partition_id.empty() &&
           tile_occlusion.valid();
}

bool SpatialFeaturePrepareContext::valid() const noexcept {
    return tileset_owner_id != 0 && world_owner_id != 0 &&
           composite_owner_id != 0 && feature_adapter_owner_id != 0 &&
           tileset_generation != 0 && work_ledger != nullptr &&
           readiness != nullptr && selected_set_adapter != nullptr &&
           budget_coordinator != nullptr;
}

const SpatialFeaturePrepareAdapterIdentity&
spatial_feature_prepare_adapter_identity() noexcept {
    static constexpr SpatialFeaturePrepareAdapterIdentity identity{
        "gdspatial.core.feature_prepare_adapter.internal.v1",
        false,
        true,
        false,
        true,
        true,
        true,
    };
    return identity;
}

} // namespace gdspatial
