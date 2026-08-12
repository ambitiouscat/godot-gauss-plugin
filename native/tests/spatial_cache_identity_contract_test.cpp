#include <gdspatial/core/spatial_cache_identity.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-cache-identity] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-cache-identity] PASS (" << checks_
                  << " checks; exact layered identity; no second decoded LRU)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

} // namespace

int main() {
    using namespace gdspatial;
    CheckContext check;
    const SpatialCacheIdentityContract& contract =
        spatial_cache_identity_contract();
    check.expect(
        contract.id == "gdspatial.spatial_core.cache_identity.internal.v1",
        "contract identity");
    check.expect(
        contract.key_encoding == "exact_length_prefixed_components",
        "exact key encoding");
    check.expect(contract.max_component_bytes == 32768, "component limit");
    check.expect(contract.max_key_bytes == 262144, "key limit");
    check.expect(contract.max_viewport_dimension == 16384, "viewport limit");
    check.expect(contract.max_subview_count == 32, "subview limit");
    check.expect(contract.cesium_owns_tile_cpu_lifecycle, "Cesium CPU owner");
    check.expect(!contract.core_owns_retained_decoded_tile_lru, "no second decoded LRU");
    check.expect(contract.feature_adapter_owns_gpu_allocation, "feature GPU owner");
    check.expect(!contract.gpu_identity_contains_world_id, "GPU identity excludes world");
    check.expect(!contract.workspace_shareable_across_views, "workspace is per view");
    check.expect(
        contract.standalone_gaussian_last_lease_eviction_unchanged,
        "standalone last-lease behavior unchanged");

    const SpatialDecodedIdentityInput decoded_input{
        "raw:tenant-a:etag-v1",
        "legacy-ldg-ply-profile-v1",
        "gdspatial.gaussian.adapter.internal.v1",
        "adapter-owned",
        "ply-decoder-v1",
        "cesium-reader-options-v1",
        "gaussian-decode-options-v1",
        "dg3-coordinate-policy-v1",
    };
    const SpatialCacheIdentityBuildResult decoded =
        make_spatial_decoded_identity(decoded_input);
    check.expect(decoded.accepted() && !decoded.key.empty(), "decoded identity accepted");
    check.expect(
        decoded.key == make_spatial_decoded_identity(decoded_input).key,
        "decoded identity deterministic");

    SpatialDecodedIdentityInput decoded_mutation = decoded_input;
    decoded_mutation.content_profile_id = "locked-khr-spz-profile-v1";
    check.expect(
        decoded.key != make_spatial_decoded_identity(decoded_mutation).key,
        "profile mutation misses decoded identity");
    decoded_mutation = decoded_input;
    decoded_mutation.decoder_version = "ply-decoder-v2";
    check.expect(
        decoded.key != make_spatial_decoded_identity(decoded_mutation).key,
        "decoder mutation misses decoded identity");
    decoded_mutation = decoded_input;
    decoded_mutation.decode_options_id = "gaussian-decode-options-v2";
    check.expect(
        decoded.key != make_spatial_decoded_identity(decoded_mutation).key,
        "decode option mutation misses decoded identity");
    decoded_mutation = decoded_input;
    decoded_mutation.coordinate_policy_id = "dg3-coordinate-policy-v2";
    check.expect(
        decoded.key != make_spatial_decoded_identity(decoded_mutation).key,
        "coordinate mutation misses decoded identity");

    const SpatialGpuAccountingIdentityInput gpu_input{
        decoded.key,
        101,
        "gaussian-page-arena-v1",
        "gaussian-attribute-layout-v1",
        "gaussian-shader-contract-v1",
    };
    const SpatialCacheIdentityBuildResult gpu =
        make_spatial_gpu_accounting_identity(gpu_input);
    check.expect(gpu.accepted(), "GPU accounting identity accepted");
    SpatialGpuAccountingIdentityInput gpu_mutation = gpu_input;
    gpu_mutation.rendering_device_owner_id = 102;
    check.expect(
        gpu.key != make_spatial_gpu_accounting_identity(gpu_mutation).key,
        "physical device mutation misses GPU identity");
    gpu_mutation = gpu_input;
    gpu_mutation.attribute_layout_id = "gaussian-attribute-layout-v2";
    check.expect(
        gpu.key != make_spatial_gpu_accounting_identity(gpu_mutation).key,
        "layout mutation misses GPU identity");
    gpu_mutation = gpu_input;
    gpu_mutation.shader_contract_id = "gaussian-shader-contract-v2";
    check.expect(
        gpu.key != make_spatial_gpu_accounting_identity(gpu_mutation).key,
        "shader mutation misses GPU identity");

    const SpatialViewWorkspaceIdentityInput view_input{
        301,
        101,
        1920,
        1080,
        1,
        "gaussian-workspace-layout-v2",
        "gaussian-pipeline-contract-v1",
        7,
        9001,
    };
    const SpatialCacheIdentityBuildResult view =
        make_spatial_view_workspace_identity(view_input);
    check.expect(view.accepted(), "view workspace identity accepted");
    SpatialViewWorkspaceIdentityInput view_mutation = view_input;
    view_mutation.view_owner_id = 302;
    check.expect(
        view.key != make_spatial_view_workspace_identity(view_mutation).key,
        "view owner mutation misses workspace identity");
    view_mutation = view_input;
    view_mutation.viewport_width = 2560;
    check.expect(
        view.key != make_spatial_view_workspace_identity(view_mutation).key,
        "resolution mutation misses workspace identity");
    view_mutation = view_input;
    view_mutation.frame_generation = 9002;
    check.expect(
        view.key != make_spatial_view_workspace_identity(view_mutation).key,
        "frame mutation misses workspace identity");
    view_mutation = view_input;
    view_mutation.workspace_layout_id = "gaussian-workspace-layout-v3";
    check.expect(
        view.key != make_spatial_view_workspace_identity(view_mutation).key,
        "workspace layout mutation misses identity");

    SpatialDecodedIdentityInput invalid_decoded = decoded_input;
    invalid_decoded.raw_identity_key = "";
    check.expect(
        make_spatial_decoded_identity(invalid_decoded).result ==
            SpatialCacheIdentityResult::empty_component,
        "empty decoded component rejected");
    invalid_decoded = decoded_input;
    invalid_decoded.decoder_version = "decoder\r\ninjected";
    check.expect(
        make_spatial_decoded_identity(invalid_decoded).result ==
            SpatialCacheIdentityResult::invalid_component,
        "control characters rejected");
    const std::string oversized(contract.max_component_bytes + 1U, 'x');
    invalid_decoded = decoded_input;
    invalid_decoded.reader_options_id = oversized;
    check.expect(
        make_spatial_decoded_identity(invalid_decoded).result ==
            SpatialCacheIdentityResult::component_too_large,
        "oversized component rejected");

    gpu_mutation = gpu_input;
    gpu_mutation.rendering_device_owner_id = 0;
    check.expect(
        make_spatial_gpu_accounting_identity(gpu_mutation).result ==
            SpatialCacheIdentityResult::invalid_numeric,
        "zero device identity rejected");
    view_mutation = view_input;
    view_mutation.viewport_width = contract.max_viewport_dimension + 1U;
    check.expect(
        make_spatial_view_workspace_identity(view_mutation).result ==
            SpatialCacheIdentityResult::invalid_numeric,
        "oversized viewport rejected");
    view_mutation = view_input;
    view_mutation.subview_count = contract.max_subview_count + 1U;
    check.expect(
        make_spatial_view_workspace_identity(view_mutation).result ==
            SpatialCacheIdentityResult::invalid_numeric,
        "oversized subview count rejected");
    check.expect(
        spatial_cache_identity_result_name(SpatialCacheIdentityResult::accepted) ==
            "accepted",
        "stable result name");

    return check.finish();
}
