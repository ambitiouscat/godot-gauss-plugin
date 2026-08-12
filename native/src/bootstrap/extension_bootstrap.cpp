#include "features/feature_factories.h"
#include "bootstrap/edition_skeleton_probe.h"

#include <gdspatial/core/bootstrap_lifecycle.h>
#include <gdspatial/core/build_composition.h>
#include <gdspatial/core/cesium_process_owner.h>
#include <gdspatial/core/cesium_selected_set_adapter.h>
#include <gdspatial/core/core_tileset_profile_admission.h>
#include <gdspatial/core/godot_buffer_completion_ingress.h>
#include <gdspatial/core/godot_http_asset_accessor.h>
#include <gdspatial/core/godot_res_asset_accessor.h>
#include <gdspatial/core/godot_spatial_process_runtime.h>
#include <gdspatial/core/gdspatial_anchor_3d.h>
#include <gdspatial/core/gdspatial_georeference_3d.h>
#include <gdspatial/core/gdspatial_tileset_3d.h>
#include <gdspatial/core/gdspatial_view_3d.h>
#include <gdspatial/core/spatial_core_contract.h>
#include <gdspatial/core/spatial_decompression_guard.h>
#include <gdspatial/core/spatial_feature_prepare_registry.h>
#include <gdspatial/core/spatial_tileset_work_ledger.h>
#include <gdspatial/gaussian/gdspatial_gaussian_occlusion_profile.h>
#include <gdspatial/gaussian/gdspatial_gaussian_streaming_profile.h>
#include <gdspatial/gaussian/godot_gaussian_page_source_resource.h>
#include <gdspatial/gaussian/godot_gaussian_renderer_runtime.h>
#include <gdspatial/gaussian/legacy_ldg_godot_bridge.h>

#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cstdint>
#include <string_view>

#if GDSPATIAL_CONTRACT_ONLY
#error "GDSPATIAL_CONTRACT_ONLY validates configuration only and must never produce a native binary"
#endif
#ifndef GDSPATIAL_ARTIFACT_REVISION
#error "GDSPATIAL_ARTIFACT_REVISION must come from the checked rollback contract"
#endif

namespace gdspatial::bootstrap {

[[nodiscard]] std::uint32_t compiled_feature_mask() noexcept;
[[nodiscard]] bool composition_is_consistent() noexcept;

namespace {

constexpr std::string_view cesium_registry_owner_id = "gdspatial.cesium.registry.v1";

[[nodiscard]] bool register_compiled_features() noexcept {
#if GDSPATIAL_WITH_GAUSSIAN
    const FeatureDescriptor gaussian = gaussian_feature_descriptor();
    if (gaussian.kind != FeatureKind::gaussian || gaussian.runtime_boundary.empty()) {
        return false;
    }
    if (!initialize_gaussian_content_registry()) {
        return false;
    }
#if !GDSPATIAL_WITH_MESH_3D_TILES
    const SpatialFeaturePrepareRegistryResult
        gaussian_registration =
            register_spatial_feature_prepare_factory(
                gaussian.runtime_boundary,
                &make_gaussian_feature_adapter);
    if (gaussian_registration !=
            SpatialFeaturePrepareRegistryResult::registered &&
        gaussian_registration !=
            SpatialFeaturePrepareRegistryResult::
                already_registered) {
        return false;
    }
#endif
#endif

#if GDSPATIAL_WITH_MESH_3D_TILES
    const FeatureDescriptor mesh = mesh_3d_tiles_feature_descriptor();
    if (mesh.kind != FeatureKind::mesh_3d_tiles || mesh.runtime_boundary.empty()) {
        return false;
    }
    // Cesium's content converter registry is process-global and starts empty.
    // Register the parsers once with the statically composed Mesh Edition.
    // Product support remains constrained by mesh-profile-v1 validation in
    // the adapter; parser recognition does not admit deferred containers.
    initialize_mesh_3d_tiles_content_registry();
    const SpatialFeaturePrepareRegistryResult mesh_registration =
        register_spatial_feature_prepare_factory(
            mesh.runtime_boundary,
            &make_mesh_3d_tiles_feature_adapter);
    if (mesh_registration != SpatialFeaturePrepareRegistryResult::registered &&
        mesh_registration !=
            SpatialFeaturePrepareRegistryResult::already_registered) {
        return false;
    }
#endif

    return true;
}

[[nodiscard]] bool initialize_process_skeleton() {
    BootstrapLifecycle& lifecycle = process_lifecycle();
    const InitializationResult begin_result = lifecycle.begin_initialization();
    if (begin_result == InitializationResult::already_initialized) {
        return true;
    }
    if (begin_result != InitializationResult::initialized || !lifecycle.register_core() ||
        !lifecycle.register_process_services()) {
        return false;
    }

    const GodotSpatialProcessRuntimeResult process_runtime_result =
        initialize_godot_spatial_process_runtime();
    if (process_runtime_result != GodotSpatialProcessRuntimeResult::initialized &&
        process_runtime_result !=
            GodotSpatialProcessRuntimeResult::already_initialized) {
        return false;
    }

    const ProcessOwnerResult owner_result =
        cesium_process_owner().ensure_owner(cesium_registry_owner_id);
    if (owner_result != ProcessOwnerResult::registered &&
        owner_result != ProcessOwnerResult::already_registered) {
        return false;
    }

    const SpatialCoreContract& core_contract = spatial_core_contract();
    if (core_contract.capability_id !=
            "gdspatial.spatial_streaming_core.internal.v1" ||
        core_contract.process_service_id !=
            "gdspatial.core.process_services.internal.v1" ||
        core_contract.registration_instances != 1 ||
        !core_contract.public_classdb_abi_frozen ||
        !core_contract.http_implementation_allowed ||
        core_contract.tileset_profile_id != "core-tileset-profile-v1" ||
        core_contract.tileset_asset_version != "1.1") {
        return false;
    }

    const CoreTilesetProfileAdmissionContract& profile_admission =
        core_tileset_profile_admission_contract();
    if (profile_admission.id !=
            "gdspatial.core.tileset_profile_admission.internal.v1" ||
        profile_admission.profile_id != "core-tileset-profile-v1" ||
        profile_admission.parser != "Cesium3DTilesReader::TilesetReader" ||
        profile_admission.max_tileset_json_bytes != 16ULL * 1024ULL * 1024ULL ||
        profile_admission.max_uri_bytes != 8192 ||
        profile_admission.max_json_depth != 64 ||
        profile_admission.max_json_nodes != 1'000'000 ||
        profile_admission.max_explicit_tiles != 1'000'000 ||
        profile_admission.max_external_depth != 8 ||
        profile_admission.max_external_count != 256 ||
        profile_admission.performs_resource_access) {
        return false;
    }

    const GodotResAssetAccessorContract& res_accessor =
        godot_res_asset_accessor_contract();
    if (res_accessor.id !=
            "gdspatial.core.godot_res_asset_accessor.internal.v1" ||
        res_accessor.threat_model_id != "spatial-core-accessor-threat-model-v1" ||
        res_accessor.scheme != "res" ||
        res_accessor.read_api != "godot::FileAccess virtual filesystem" ||
        res_accessor.max_uri_bytes != 8192 ||
        res_accessor.max_single_content_bytes != 536870912 ||
        res_accessor.max_process_inflight_raw_bytes != 1073741824 ||
        res_accessor.os_path_fallback_allowed) {
        return false;
    }

    const GodotHttpAssetAccessorContract& http_accessor =
        godot_http_asset_accessor_contract();
    if (http_accessor.id !=
            "gdspatial.core.godot_http_asset_accessor.internal.v1" ||
        http_accessor.threat_model_id != "spatial-core-accessor-threat-model-v1" ||
        http_accessor.backend !=
            "libcurl via approved Cesium Native dependency graph" ||
        http_accessor.max_uri_bytes != 8192 ||
        http_accessor.max_response_header_bytes != 65536 ||
        http_accessor.max_single_content_bytes != 536870912 ||
        http_accessor.max_process_inflight_raw_bytes != 1073741824 ||
        http_accessor.connect_timeout_ms != 10000 ||
        http_accessor.idle_timeout_ms != 30000 ||
        http_accessor.total_timeout_ms != 120000 ||
        http_accessor.max_retries != 2 || http_accessor.max_redirects != 5 ||
        !http_accessor.production_https_only ||
        !http_accessor.production_origin_allowlist_required ||
        !http_accessor.tls_peer_verification_required ||
        http_accessor.https_to_http_downgrade_allowed ||
        !http_accessor.logical_cancel_must_block_publication ||
        !http_accessor.decode_cancel_owned_by_feature ||
        http_accessor.transport_abort_supported) {
        return false;
    }

    const SpatialDecompressionContract& decompression =
        spatial_decompression_contract();
    if (decompression.id != "gdspatial.core.decompression_guard.internal.v1" ||
        decompression.max_compressed_bytes != 536870912 ||
        decompression.max_decompressed_bytes != 2147483648ULL ||
        decompression.max_compression_ratio != 200 ||
        !decompression.streaming_output_admission_required ||
        decompression.partial_output_publish_allowed) {
        return false;
    }

    const SpatialCesiumSelectionAdapterIdentity& selection_adapter =
        cesium_selected_set_adapter_identity();
    if (selection_adapter.id != "gdspatial.cesium.selected_set_adapter.internal.v1" ||
        !selection_adapter.consumes_exact_view_update_result ||
        selection_adapter.traverses_children) {
        return false;
    }

    const GodotCompletionIngressIdentity& completion_ingress =
        godot_buffer_completion_ingress_identity();
    if (completion_ingress.id !=
            "gdspatial.godot.buffer_completion_ingress.internal.v1" ||
        completion_ingress.primitive !=
            "RenderingDevice.buffer_get_data_async/frame_fence" ||
        completion_ingress.arbitrary_frame_delay_is_completion) {
        return false;
    }

    const SpatialTilesetWorkLedgerIdentity& work_ledger =
        spatial_tileset_work_ledger_identity();
    if (work_ledger.id !=
            "gdspatial.spatial_core.tileset_work_ledger.internal.v1" ||
        work_ledger.owns_threads || work_ledger.owns_payload_state) {
        return false;
    }

    const GodotSpatialProcessRuntimeIdentity& process_runtime =
        godot_spatial_process_runtime_identity();
    const GodotSpatialProcessRuntimeSnapshot runtime_snapshot =
        godot_spatial_process_runtime_snapshot();
    if (process_runtime.id !=
            "gdspatial.core.godot_spatial_process_runtime.internal.v1" ||
        !process_runtime.one_per_edition_process ||
        !process_runtime.initialized_at_scene_level ||
        !process_runtime.released_at_process_exit ||
        process_runtime.exposes_public_classdb_api ||
        process_runtime.worker_backend !=
            "godot::WorkerThreadPool::add_native_task" ||
        process_runtime.owns_threads || process_runtime.touches_scene_tree ||
        process_runtime.touches_rendering_device ||
        !runtime_snapshot.initialized || !runtime_snapshot.worker_valid ||
        !runtime_snapshot.process.valid) {
        return false;
    }

    if (!register_compiled_features() || !lifecycle.register_feature_adapters()) {
        return false;
    }

    godot::ClassDB::register_internal_class<GodotBufferCompletionIngress>();
#if GDSPATIAL_WITH_GAUSSIAN
    godot::ClassDB::register_internal_class<
        gaussian::GodotGaussianPageSourceResource>();
    godot::ClassDB::register_internal_class<
        gaussian::GodotGaussianRendererRuntime>();
    godot::ClassDB::register_internal_class<
        gaussian::LegacyLdgGaussianResource>();
    godot::ClassDB::register_internal_class<
        gaussian::LegacyLdgGaussianReference3D>();
    godot::ClassDB::register_class<
        api::GDSpatialGaussianStreamingProfile>();
    godot::ClassDB::register_class<
        api::GDSpatialGaussianOcclusionProfile>();
    if (!gaussian::initialize_godot_gaussian_renderer_runtime()) {
        return false;
    }
#endif
    // These two provisional shell types are intentionally script-visible so
    // DG-2B can drive the exact Edition binary through a real Compositor/RD
    // round trip. They are validation-only names, not frozen Spatial* API.
    godot::ClassDB::register_class<EditionSkeletonProbe>();
    godot::ClassDB::register_class<EditionSkeletonCompositorProbe>();
    godot::ClassDB::register_class<EditionSkeletonSceneBindingProbe>();
    godot::ClassDB::register_class<api::GDSpatialGeoreference3D>();
    godot::ClassDB::register_class<api::GDSpatialAnchor3D>();
    godot::ClassDB::register_class<api::GDSpatialView3D>();
    godot::ClassDB::register_class<api::GDSpatialTileset3D>();
    return lifecycle.register_shell_types() && lifecycle.finish_initialization();
}

void initialize_gdspatial_module(godot::ModuleInitializationLevel level) {
    if (level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }

    if (!initialize_process_skeleton() || !composition_is_consistent()) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_BOOTSTRAP_FAILED: registration order or Edition composition is invalid");
        return;
    }

    const godot::String artifact_revision =
        godot::String::utf8(GDSPATIAL_ARTIFACT_REVISION);
    godot::UtilityFunctions::print(
        "[gdspatial] initialized restart-only Edition skeleton: ",
        godot::String::utf8(build_composition().edition.data()),
        " artifact=",
        artifact_revision);
    godot::UtilityFunctions::print(
        "[gdspatial] process owners bootstrap=1 core=",
        static_cast<std::int64_t>(spatial_core_contract().registration_instances),
        " cesium=",
        cesium_process_owner().snapshot().registered ? 1 : 0,
        " artifact=",
        artifact_revision);
}

void uninitialize_gdspatial_module(godot::ModuleInitializationLevel level) {
    if (level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
#if GDSPATIAL_WITH_GAUSSIAN
    if (!gaussian::shutdown_godot_gaussian_renderer_runtime()) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_GAUSSIAN_RUNTIME_LIVE: completion proofs or renderer owners remain");
        return;
    }
#endif

    BootstrapLifecycle& lifecycle = process_lifecycle();
    const StopDisposition disposition = lifecycle.request_stop(StopReason::process_exit);
    if (disposition != StopDisposition::drain_started &&
        disposition != StopDisposition::already_stopping) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_SHUTDOWN_STATE_INVALID: process exit did not enter drain");
        return;
    }
    while (lifecycle.advance_shutdown_barrier()) {
    }
    if (lifecycle.snapshot().shutdown_barrier != ShutdownBarrier::process_services_release) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_SHUTDOWN_OWNERS_LIVE: worker/main/render/RID owners remain");
        return;
    }
    if (shutdown_godot_spatial_process_runtime() !=
        GodotSpatialProcessRuntimeResult::shutdown_complete) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_PROCESS_SERVICES_RELEASE_FAILED: live runtime owners remain");
        return;
    }
#if GDSPATIAL_WITH_MESH_3D_TILES
    const SpatialFeaturePrepareRegistryResult mesh_unregistration =
        unregister_spatial_feature_prepare_factory(
            mesh_3d_tiles_feature_descriptor().runtime_boundary);
    if (mesh_unregistration != SpatialFeaturePrepareRegistryResult::removed) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_MESH_REGISTRY_LIVE: Mesh adapters remain during Edition shutdown");
        return;
    }
#endif
#if GDSPATIAL_WITH_GAUSSIAN && !GDSPATIAL_WITH_MESH_3D_TILES
    const SpatialFeaturePrepareRegistryResult
        gaussian_unregistration =
            unregister_spatial_feature_prepare_factory(
                gaussian_feature_descriptor().runtime_boundary);
    if (gaussian_unregistration !=
        SpatialFeaturePrepareRegistryResult::removed) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_GAUSSIAN_REGISTRY_LIVE: Gaussian adapters remain during Edition shutdown");
        return;
    }
#endif
    if (!cesium_process_owner().release_at_process_exit()) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_CESIUM_OWNER_RELEASE_FAILED: process owner was already released");
        return;
    }
    if (!lifecycle.finalize_process_exit()) {
        godot::UtilityFunctions::printerr(
            "GDSPATIAL_CORE_FINALIZE_FAILED: Core did not terminate after process services");
    }
}

} // namespace

[[nodiscard]] std::uint32_t compiled_feature_mask() noexcept {
    std::uint32_t mask = 0;

#if GDSPATIAL_WITH_GAUSSIAN
    if (gaussian_feature_descriptor().kind == FeatureKind::gaussian) {
        mask |= 1U;
    }
#endif

#if GDSPATIAL_WITH_MESH_3D_TILES
    if (mesh_3d_tiles_feature_descriptor().kind == FeatureKind::mesh_3d_tiles) {
        mask |= 2U;
    }
#endif

    return mask;
}

[[nodiscard]] bool composition_is_consistent() noexcept {
    const BuildComposition& composition = build_composition();
    const std::uint32_t mask = compiled_feature_mask();
    return composition.gaussian == ((mask & 1U) != 0U) &&
           composition.mesh_3d_tiles == ((mask & 2U) != 0U);
}

} // namespace gdspatial::bootstrap

extern "C" {

GDExtensionBool GDE_EXPORT gdspatial_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(gdspatial::bootstrap::initialize_gdspatial_module);
    init_object.register_terminator(gdspatial::bootstrap::uninitialize_gdspatial_module);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
