#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace gdspatial {

enum class SpatialCacheIdentityResult : std::uint8_t {
    accepted,
    empty_component,
    invalid_component,
    component_too_large,
    key_too_large,
    invalid_numeric,
};

struct SpatialCacheIdentityBuildResult final {
    SpatialCacheIdentityResult result = SpatialCacheIdentityResult::empty_component;
    std::string key;

    [[nodiscard]] bool accepted() const noexcept {
        return result == SpatialCacheIdentityResult::accepted;
    }
};

struct SpatialCacheIdentityContract final {
    std::string_view id;
    std::string_view key_encoding;
    std::uint64_t max_component_bytes;
    std::uint64_t max_key_bytes;
    std::uint32_t max_viewport_dimension;
    std::uint32_t max_subview_count;
    std::string_view decoded_identity_fields;
    std::string_view gpu_accounting_identity_fields;
    std::string_view view_workspace_identity_fields;
    bool cesium_owns_tile_cpu_lifecycle;
    bool core_owns_retained_decoded_tile_lru;
    bool feature_adapter_owns_gpu_allocation;
    bool gpu_identity_contains_world_id;
    bool workspace_shareable_across_views;
    bool standalone_gaussian_last_lease_eviction_unchanged;
};

struct SpatialDecodedIdentityInput final {
    std::string_view raw_identity_key;
    std::string_view content_profile_id;
    std::string_view feature_adapter_contract_id;
    std::string_view decoder_owner_id;
    std::string_view decoder_version;
    std::string_view reader_options_id;
    std::string_view decode_options_id;
    std::string_view coordinate_policy_id;
};

struct SpatialGpuAccountingIdentityInput final {
    std::string_view decoded_identity_key;
    std::uint64_t rendering_device_owner_id = 0;
    std::string_view feature_arena_contract_id;
    std::string_view attribute_layout_id;
    std::string_view shader_contract_id;
};

struct SpatialViewWorkspaceIdentityInput final {
    std::uint64_t view_owner_id = 0;
    std::uint64_t rendering_device_owner_id = 0;
    std::uint32_t viewport_width = 0;
    std::uint32_t viewport_height = 0;
    std::uint32_t subview_count = 0;
    std::string_view workspace_layout_id;
    std::string_view pipeline_contract_id;
    std::uint64_t view_generation = 0;
    std::uint64_t frame_generation = 0;
};

[[nodiscard]] const SpatialCacheIdentityContract&
spatial_cache_identity_contract() noexcept;

[[nodiscard]] SpatialCacheIdentityBuildResult
make_spatial_decoded_identity(const SpatialDecodedIdentityInput& input);

[[nodiscard]] SpatialCacheIdentityBuildResult
make_spatial_gpu_accounting_identity(
    const SpatialGpuAccountingIdentityInput& input);

[[nodiscard]] SpatialCacheIdentityBuildResult
make_spatial_view_workspace_identity(
    const SpatialViewWorkspaceIdentityInput& input);

[[nodiscard]] std::string_view spatial_cache_identity_result_name(
    SpatialCacheIdentityResult result) noexcept;

} // namespace gdspatial
