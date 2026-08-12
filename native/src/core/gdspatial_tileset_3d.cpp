#include <gdspatial/core/gdspatial_tileset_3d.h>

#include <gdspatial/core/cesium_selected_set_adapter.h>
#include <gdspatial/core/gdspatial_georeference_3d.h>
#include <gdspatial/core/godot_spatial_process_runtime.h>
#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/core/spatial_process_services.h>
#include <gdspatial/core/spatial_feature_prepare_registry.h>
#include <gdspatial/core/spatial_tileset_instance.h>
#if GDSPATIAL_WITH_GAUSSIAN
#include <gdspatial/gaussian/gaussian_occlusion_proxy_pool.h>
#include <gdspatial/gaussian/gaussian_occlusion_render_registry.h>
#include <gdspatial/gaussian/gaussian_occlusion_runtime_bridge.h>
#endif

#include <Cesium3DTilesSelection/ViewState.h>
#include <CesiumGeospatial/Ellipsoid.h>

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
#include <godot_cpp/classes/os.hpp>
#endif
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/char_string.hpp>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::api {
namespace {

std::atomic<std::uint64_t> next_composite_owner_id{
    0xf000000000000001ULL};

[[nodiscard]] std::string to_std_string(
    const godot::String& value) {
    const godot::CharString utf8 = value.utf8();
    return std::string(
        utf8.get_data(),
        static_cast<std::size_t>(
            std::max<std::int64_t>(utf8.length(), 0)));
}

[[nodiscard]] bool starts_with(
    std::string_view value,
    std::string_view prefix) noexcept {
    return value.size() >= prefix.size() &&
        value.substr(0, prefix.size()) == prefix;
}

[[nodiscard]] std::string local_declared_root(
    std::string_view source) {
    const std::size_t slash = source.find_last_of('/');
    if (slash == std::string_view::npos || slash <= 5) {
        return std::string(source);
    }
    return std::string(source.substr(0, slash));
}

[[nodiscard]] std::string https_origin(
    std::string_view source) {
    constexpr std::string_view prefix = "https://";
    if (!starts_with(source, prefix)) {
        return {};
    }
    const std::size_t authority_end =
        source.find_first_of("/?#", prefix.size());
    const std::string_view authority =
        authority_end == std::string_view::npos
        ? source.substr(prefix.size())
        : source.substr(
              prefix.size(),
              authority_end - prefix.size());
    if (authority.empty() ||
        authority.find('@') != std::string_view::npos ||
        authority.find('\\') != std::string_view::npos) {
        return {};
    }
    return std::string(prefix) + std::string(authority);
}

[[nodiscard]] std::string security_partition(
    std::string_view source) {
    if (starts_with(source, "res://")) {
        return "project-res-v1:" + local_declared_root(source);
    }
    const std::string origin = https_origin(source);
    return origin.empty()
        ? std::string{}
        : "public-anonymous-https-v1:" + origin;
}

[[nodiscard]] bool finite_vector(
    const SpatialCartesian3d& value) noexcept {
    return std::isfinite(value.x) &&
        std::isfinite(value.y) &&
        std::isfinite(value.z);
}

[[nodiscard]] glm::dvec3 to_glm(
    const SpatialCartesian3d& value) {
    return {value.x, value.y, value.z};
}

[[nodiscard]] std::vector<Cesium3DTilesSelection::ViewState>
make_cesium_views(
    SpatialGeoreference& internal,
    const godot::Transform3D& georeference_global_transform,
    const std::vector<GDSpatialPublicViewSample>& samples) {
    std::vector<Cesium3DTilesSelection::ViewState> result;
    const godot::Transform3D world_to_georeference =
        georeference_global_transform.affine_inverse();
    result.reserve(samples.size());
    constexpr double pi = 3.14159265358979323846;

    for (const GDSpatialPublicViewSample& sample : samples) {
        const godot::Vector3 world_position =
            sample.camera_global_transform.origin;
        const godot::Vector3 world_direction =
            -sample.camera_global_transform.basis.get_column(2);
        const godot::Vector3 world_up =
            sample.camera_global_transform.basis.get_column(1);
        const godot::Vector3 local_position =
            world_to_georeference.xform(world_position);
        const godot::Vector3 local_target =
            world_to_georeference.xform(
                world_position + world_direction);
        const godot::Vector3 local_up_point =
            world_to_georeference.xform(world_position + world_up);
        const SpatialCartesian3d position =
            internal.rebased_local_to_ecef({
                static_cast<double>(local_position.x),
                static_cast<double>(local_position.y),
                static_cast<double>(local_position.z),
            });
        const SpatialCartesian3d target =
            internal.rebased_local_to_ecef({
                static_cast<double>(local_target.x),
                static_cast<double>(local_target.y),
                static_cast<double>(local_target.z),
            });
        const SpatialCartesian3d up_point =
            internal.rebased_local_to_ecef({
                static_cast<double>(local_up_point.x),
                static_cast<double>(local_up_point.y),
                static_cast<double>(local_up_point.z),
            });
        if (!finite_vector(position) || !finite_vector(target) ||
            !finite_vector(up_point)) {
            continue;
        }
        const glm::dvec3 ecef_position = to_glm(position);
        const glm::dvec3 direction =
            glm::normalize(to_glm(target) - ecef_position);
        const glm::dvec3 up =
            glm::normalize(to_glm(up_point) - ecef_position);
        const glm::dvec2 viewport(
            static_cast<double>(sample.viewport_width),
            static_cast<double>(sample.viewport_height));
        if (!std::isfinite(direction.x) ||
            !std::isfinite(direction.y) ||
            !std::isfinite(direction.z) ||
            !std::isfinite(up.x) || !std::isfinite(up.y) ||
            !std::isfinite(up.z)) {
            continue;
        }

        if (sample.projection ==
            static_cast<std::int64_t>(
                godot::Camera3D::PROJECTION_ORTHOGONAL)) {
            const double half_height =
                std::max(0.0001, sample.orthographic_size * 0.5);
            const double half_width =
                half_height *
                std::max(0.0001, sample.aspect_ratio);
            result.emplace_back(
                ecef_position,
                direction,
                up,
                viewport,
                -half_width,
                half_width,
                -half_height,
                half_height,
                CesiumGeospatial::Ellipsoid::WGS84);
            continue;
        }
        if (sample.projection !=
            static_cast<std::int64_t>(
                godot::Camera3D::PROJECTION_PERSPECTIVE)) {
            continue;
        }
        const double vertical_fov = std::clamp(
            sample.field_of_view_degrees * pi / 180.0,
            0.001,
            pi - 0.001);
        const double horizontal_fov =
            2.0 * std::atan(
                      std::tan(vertical_fov * 0.5) *
                      std::max(0.0001, sample.aspect_ratio));
        result.emplace_back(
            ecef_position,
            direction,
            up,
            viewport,
            horizontal_fov,
            vertical_fov,
            CesiumGeospatial::Ellipsoid::WGS84);
    }
    return result;
}

[[nodiscard]] bool stats_equal(
    const godot::Dictionary& left,
    const godot::Dictionary& right) {
    static constexpr const char* keys[] = {
        "generation",
        "state",
        "paused",
        "root_metadata_ready",
        "root_render_ready",
        "first_content_ready",
        "first_content_failure_active",
        "first_content_failure_code",
        "registered_views",
        "selected_tiles",
        "resident_tiles",
        "loading_tiles",
        "failed_tiles",
        "work_safe_to_release",
        "work_generation_invalidated",
        "work_suppressed_completions",
        "reserved_content_tickets",
        "bound_content_tickets",
        "terminal_content_tickets",
        "feature_safe_to_release",
        "live_renderer_resources",
        "pending_render_retirements",
        "cesium_tileset_live",
        "composite_prepare_owner_live",
        "destruction_pending",
        "cpu_bytes",
        "gpu_bytes",
        "geometry_bytes",
        "index_bytes",
        "material_metadata_bytes",
        "decoded_texture_bytes",
        "staging_bytes",
        "transition_bytes",
        "temporary_peak_bytes",
        "shared_gpu_bytes",
        "pending_retirement_bytes",
        "mesh_cache_builds",
        "mesh_cache_hits",
        "mesh_cache_live_entries",
        "render_ready_publications",
        "budget_denials",
        "manager_selected_set_failures",
        "request_budget_denials",
        "decode_budget_denials",
        "predecode_profile_rejections",
        "predecode_budget_claims",
        "pending_predecode_budget_leases",
        "configured_device_gpu_bytes",
        "configured_device_staging_bytes",
        "configured_world_decoded_bytes",
        "configured_world_transition_bytes",
        "configured_view_workspace_bytes",
        "configured_cesium_cached_bytes",
        "configured_simultaneous_tile_loads",
        "last_worker_prepare_us",
        "max_worker_prepare_us",
        "last_main_prepare_us",
        "max_main_prepare_us",
        "last_upload_completion_us",
        "max_upload_completion_us",
        "last_cleanup_us",
        "max_cleanup_us",
    };
    if (left.is_empty() || right.is_empty()) {
        return false;
    }
    for (const char* key : keys) {
        if (left.get(key, godot::Variant()) !=
            right.get(key, godot::Variant())) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] godot::String to_godot_string(
    std::string_view value) {
    return godot::String::utf8(
        value.data(),
        static_cast<std::int64_t>(value.size()));
}

[[nodiscard]] godot::Array string_array(
    const std::vector<std::string>& values) {
    godot::Array result;
    result.resize(static_cast<std::int64_t>(values.size()));
    for (std::size_t index = 0; index < values.size(); ++index) {
        result[static_cast<std::int64_t>(index)] =
            to_godot_string(values[index]);
    }
    return result;
}

[[nodiscard]] godot::Dictionary content_evidence_dictionary(
    const SpatialFeatureContentEvidence& evidence) {
    godot::Dictionary result;
    result["ticket_id"] =
        static_cast<std::int64_t>(evidence.ticket_id);
    result["tileset_owner_id"] =
        static_cast<std::int64_t>(
            evidence.owner.tileset_owner_id);
    result["adapter_owner_token"] =
        static_cast<std::int64_t>(
            evidence.owner.adapter_owner_id);
    result["content_id"] =
        static_cast<std::int64_t>(
            evidence.owner.content_id);
    result["tileset_generation"] =
        static_cast<std::int64_t>(
            evidence.owner.tileset_generation);
    result["content_generation"] =
        static_cast<std::int64_t>(
            evidence.owner.content_generation);
    result["source_uri"] =
        to_godot_string(evidence.source_uri);
    result["converter_content_identity"] =
        to_godot_string(
            evidence.converter_content_identity);
    result["content_identity"] =
        to_godot_string(evidence.content_identity);
    result["request_cause"] =
        to_godot_string(evidence.request_cause);
    result["source_profile"] =
        to_godot_string(evidence.source_profile);
    result["normalizer_profile"] =
        to_godot_string(evidence.normalizer_profile);
    result["bridge_profile"] =
        to_godot_string(evidence.bridge_profile);
    result["failure_stage"] =
        to_godot_string(evidence.failure_stage);
    result["source_io_count"] =
        static_cast<std::int64_t>(
            evidence.source_io_count);
    result["converter_decode_count"] =
        static_cast<std::int64_t>(
            evidence.converter_decode_count);
    result["load_prepare_count"] =
        static_cast<std::int64_t>(
            evidence.load_prepare_count);
    result["main_prepare_count"] =
        static_cast<std::int64_t>(
            evidence.main_prepare_count);
    result["upload_count"] =
        static_cast<std::int64_t>(
            evidence.upload_count);
    result["selection_generation"] =
        static_cast<std::int64_t>(
            evidence.selection_generation);
    result["selected"] = evidence.selected;
    result["prefetched"] = evidence.prefetched;
    result["decoded"] = evidence.decoded;
    result["ready"] = evidence.ready;
    result["resident"] = evidence.resident;
    result["retiring"] = evidence.retiring;
    result["cancelled"] = evidence.cancelled;
    result["failed"] = evidence.failed;
    result["budget_denied"] = evidence.budget_denied;
    result["stale_completion_suppressed"] =
        evidence.stale_completion_suppressed;
    return result;
}

[[nodiscard]] godot::Array content_evidence_array(
    const std::vector<SpatialFeatureContentEvidence>& values) {
    godot::Array result;
    result.resize(static_cast<std::int64_t>(values.size()));
    for (std::size_t index = 0; index < values.size(); ++index) {
        result[static_cast<std::int64_t>(index)] =
            content_evidence_dictionary(values[index]);
    }
    return result;
}

} // namespace

GDSpatialTileset3D::GDSpatialTileset3D() {
    set_process(false);
    last_error_.clear(0);
}

GDSpatialTileset3D::~GDSpatialTileset3D() {
    drain_internal(false);
}

void GDSpatialTileset3D::_process(double delta) {
    (void)delta;
    pump_streaming();
}

void GDSpatialTileset3D::_exit_tree() {
    drain_internal(false);
}

bool GDSpatialTileset3D::configuration_mutable(
    const char* code,
    const char* message) {
    if (streaming_state_ == UNLOADED ||
        streaming_state_ == FAILED) {
        return true;
    }
    report_error(
        GDSpatialErrorCategory::invalid_input,
        code,
        message,
        false);
    return false;
}

void GDSpatialTileset3D::set_source_uri(
    const godot::String& value) {
    if (configuration_mutable(
            "TILESET_CONFIGURATION_FROZEN",
            "Unload the tileset before changing its source URI.")) {
        source_uri_ = value;
    }
}

godot::String GDSpatialTileset3D::get_source_uri() const {
    return source_uri_;
}

void GDSpatialTileset3D::set_georeference_path(
    const godot::NodePath& value) {
    if (configuration_mutable(
            "TILESET_CONFIGURATION_FROZEN",
            "Unload the tileset before changing its georeference path.")) {
        georeference_path_ = value;
    }
}

godot::NodePath GDSpatialTileset3D::get_georeference_path() const {
    return georeference_path_;
}

#if GDSPATIAL_WITH_GAUSSIAN
void GDSpatialTileset3D::set_gaussian_streaming_profile(
    const godot::Ref<GDSpatialGaussianStreamingProfile>& value) {
    // The approved amendment is stricter than the older source/georeference
    // setters: a failed load still owns its resolved generation until unload.
    if (streaming_state_ != UNLOADED) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GAUSSIAN_PROFILE_CONFIGURATION_FROZEN",
            "Unload the tileset before changing its Gaussian streaming "
            "profile.",
            false);
        return;
    }
    gaussian_streaming_profile_ = value;
    resolved_gaussian_profile_ = {};
    resolved_gaussian_profile_valid_ = false;
    resolved_gaussian_occlusion_profile_ = {};
    resolved_gaussian_occlusion_profile_valid_ = false;
}

godot::Ref<GDSpatialGaussianStreamingProfile>
GDSpatialTileset3D::get_gaussian_streaming_profile() const {
    return gaussian_streaming_profile_;
}

void GDSpatialTileset3D::set_gaussian_occlusion_profile(
    const godot::Ref<GDSpatialGaussianOcclusionProfile>& value) {
    if (streaming_state_ != UNLOADED) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GAUSSIAN_OCCLUSION_PROFILE_CONFIGURATION_FROZEN",
            "Unload the tileset before changing its Gaussian occlusion "
            "profile.",
            false);
        return;
    }
    gaussian_occlusion_profile_ = value;
    resolved_gaussian_occlusion_profile_ = {};
    resolved_gaussian_occlusion_profile_valid_ = false;
}

godot::Ref<GDSpatialGaussianOcclusionProfile>
GDSpatialTileset3D::get_gaussian_occlusion_profile() const {
    return gaussian_occlusion_profile_;
}
#endif

std::int64_t
GDSpatialTileset3D::get_streaming_state() const noexcept {
    return streaming_state_;
}

std::int64_t GDSpatialTileset3D::get_generation() const noexcept {
    return static_cast<std::int64_t>(generation_);
}

bool GDSpatialTileset3D::is_root_ready() const noexcept {
    return root_ready_;
}

bool GDSpatialTileset3D::is_first_content_ready() const noexcept {
    return first_content_ready_;
}

bool GDSpatialTileset3D::is_streaming_paused() const noexcept {
    return streaming_paused_;
}

GDSpatialGeoreference3D*
GDSpatialTileset3D::resolve_georeference() const {
    if (!is_inside_tree() || georeference_path_.is_empty()) {
        return nullptr;
    }
    godot::Node* node = get_node_or_null(georeference_path_);
    auto* georeference =
        godot::Object::cast_to<GDSpatialGeoreference3D>(node);
    return georeference != nullptr &&
            georeference->get_tree() == get_tree()
        ? georeference
        : nullptr;
}

GDSpatialGeoreference3D*
GDSpatialTileset3D::active_georeference() const {
    if (active_georeference_node_id_ == 0) {
        return nullptr;
    }
    return godot::Object::cast_to<GDSpatialGeoreference3D>(
        godot::ObjectDB::get_instance(
            active_georeference_node_id_));
}

bool GDSpatialTileset3D::prepare_internal_tileset(
    GDSpatialGeoreference3D& georeference) {
    const std::string source = to_std_string(source_uri_);
    if (source.empty() || source.size() > 8192) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "SOURCE_URI_INVALID",
            "The source URI is empty or exceeds the supported length.",
            false);
        return false;
    }

    SpatialAccessorRouteConfig route;
    if (starts_with(source, "res://")) {
        route.enable_project_res = true;
        route.declared_project_root_uri =
            local_declared_root(source);
    } else if (starts_with(source, "https://")) {
        const std::string origin = https_origin(source);
        if (origin.empty()) {
            report_error(
                GDSpatialErrorCategory::security_policy,
                "HTTPS_ORIGIN_INVALID",
                "The HTTPS source origin is invalid.",
                false);
            return false;
        }
        route.enable_remote_https = true;
        route.remote_options.allowed_origins = {origin};
        route.remote_options.credential_partition =
            "gdspatial-public-anonymous-v1";
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
        if (starts_with(origin, "https://127.0.0.1:")) {
            godot::OS* os = godot::OS::get_singleton();
            const godot::String ca =
                os == nullptr
                ? godot::String()
                : os->get_environment(
                      "GDSPATIAL_MESH_RUNTIME_CA_BUNDLE");
            if (!ca.is_empty()) {
                route.remote_options
                    .allow_loopback_https_for_tests = true;
                route.remote_options.test_ca_bundle_path =
                    to_std_string(ca);
                route.remote_options.test_connect_timeout_ms = 5000;
                route.remote_options.test_idle_timeout_ms = 5000;
                route.remote_options.test_total_timeout_ms = 15000;
            }
        }
#endif
    } else {
        report_error(
            GDSpatialErrorCategory::security_policy,
            "SOURCE_SCHEME_UNSUPPORTED",
            "Only res and HTTPS source schemes are supported.",
            false);
        return false;
    }

    const godot::Ref<godot::World3D> world = get_world_3d();
    godot::StringName lease_failure;
    if (!gdspatial_acquire_scene_lease(
            world,
#if GDSPATIAL_WITH_GAUSSIAN
            resolved_gaussian_profile_.core_budget,
#endif
            scene_lease_,
            lease_failure)) {
        report_error(
            GDSpatialErrorCategory::device_failure,
            "SCENE_LEASE_FAILED",
            "The rendering device and world lease could not be acquired.",
            true);
        return false;
    }
    if (scene_lease_.world_owner_id !=
        georeference.configured_world_owner_id()) {
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GEOREFERENCE_WORLD_MISMATCH",
            "The tileset and georeference must share the same World3D.",
            false);
        return false;
    }

    SpatialProcessServices* services =
        godot_spatial_process_services();
    std::shared_ptr<CesiumAsync::IAssetAccessor> accessor =
        services == nullptr
        ? nullptr
        : services->make_asset_accessor(route);
    if (!accessor) {
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        report_error(
            starts_with(source, "https://")
                ? GDSpatialErrorCategory::network_failure
                : GDSpatialErrorCategory::invalid_input,
            "ASSET_ACCESSOR_CREATION_FAILED",
            "The approved source accessor could not be created.",
            true);
        return false;
    }

    composite_owner_id_ =
        next_composite_owner_id.fetch_add(
            1,
            std::memory_order_relaxed);
    if (composite_owner_id_ == 0) {
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        report_error(
            GDSpatialErrorCategory::resource_limit,
            "OWNER_ID_EXHAUSTED",
            "The internal owner identity space is exhausted.",
            false);
        return false;
    }

    std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter =
        make_registered_spatial_feature_prepare_adapter();
#if GDSPATIAL_WITH_GAUSSIAN
    std::shared_ptr<gaussian::GaussianOcclusionProxyPool>
        occlusion_proxy_pool;
    std::shared_ptr<gaussian::GaussianOcclusionRuntimeBridge>
        occlusion_runtime_bridge;
    if (resolved_gaussian_occlusion_profile_.policy.enabled) {
        try {
            const gaussian::GaussianOcclusionPolicyConfig& policy =
                resolved_gaussian_occlusion_profile_.policy;
            if (generation_ <
                std::numeric_limits<std::uint32_t>::max()) {
                const std::uint32_t load_generation =
                    static_cast<std::uint32_t>(generation_ + 1);
                occlusion_proxy_pool =
                    std::make_shared<
                        gaussian::GaussianOcclusionProxyPool>(
                        policy.maximum_live_proxies,
                        policy.maximum_queries_per_frame,
                        policy.maximum_result_age_presented_frames);
                // The exact approved host identity is validated before this
                // point. Token 1 is load-local and cannot be reused inside
                // this bridge; unload destroys the bridge and every pending
                // result before another load may create a new token domain.
                constexpr std::uint32_t policy_identity_token = 1;
                occlusion_runtime_bridge =
                    std::make_shared<
                        gaussian::GaussianOcclusionRuntimeBridge>(
                        occlusion_proxy_pool,
                        load_generation,
                        policy_identity_token,
                        policy.maximum_pending_result_batches,
                        policy.maximum_main_thread_results_per_frame);
                if (!occlusion_runtime_bridge->snapshot().configured) {
                    occlusion_runtime_bridge.reset();
                    occlusion_proxy_pool->shutdown();
                    occlusion_proxy_pool.reset();
                }
            }
        } catch (...) {
            godot::StringName ignored;
            (void)gdspatial_release_scene_lease(
                scene_lease_,
                ignored);
            composite_owner_id_ = 0;
            report_error(
                GDSpatialErrorCategory::resource_limit,
                "GAUSSIAN_OCCLUSION_POOL_ALLOCATION_FAILED",
                "The bounded Gaussian occlusion proxy pool could not be "
                "allocated.",
                true);
            return false;
        }
    }
#endif
    tileset_ = services->make_tileset_instance(
        scene_lease_.world_owner_id,
        get_instance_id(),
        composite_owner_id_,
        std::move(accessor),
        std::move(feature_adapter),
        SpatialFeatureSceneBinding{
            scene_lease_.rendering_device_owner_id,
            world->get_scenario().get_id(),
            georeference.internal_georeference(),
            security_partition(source),
            get_instance_id(),
#if GDSPATIAL_WITH_GAUSSIAN
            resolved_gaussian_profile_.runtime_profile,
#else
            {},
#endif
#if GDSPATIAL_WITH_GAUSSIAN
            SpatialTileOcclusionBinding{
                occlusion_proxy_pool,
                occlusion_proxy_pool != nullptr,
                false,
                occlusion_proxy_pool
                    ? SpatialGaussianOcclusionRuntimeProfile{
                          .enabled = true,
                          .profile_identity = std::string(
                              gaussian::gaussian_occlusion_profile_identity),
                          .approved_candidate_sha256 = std::string(
                              gaussian::
                                  gaussian_occlusion_approved_candidate_sha256),
                          .policy_identity_token = 1,
                          .macro_cell_size_pixels =
                              resolved_gaussian_occlusion_profile_.policy
                                  .macro_cell_size_pixels,
                          .opaque_threshold =
                              resolved_gaussian_occlusion_profile_.policy
                                  .opaque_threshold,
                          .depth_bias_view_units =
                              resolved_gaussian_occlusion_profile_.policy
                                  .depth_bias_view_units,
                          .depth_epsilon_view_units =
                              resolved_gaussian_occlusion_profile_.policy
                                  .depth_epsilon_view_units,
                          .maximum_result_age_presented_frames =
                              resolved_gaussian_occlusion_profile_.policy
                                  .maximum_result_age_presented_frames,
                          .maximum_live_proxies =
                              resolved_gaussian_occlusion_profile_.policy
                                  .maximum_live_proxies,
                          .maximum_queries_per_frame =
                              resolved_gaussian_occlusion_profile_.policy
                                  .maximum_queries_per_frame,
                          .maximum_pending_result_batches =
                              resolved_gaussian_occlusion_profile_.policy
                                  .maximum_pending_result_batches,
                          .maximum_main_thread_results_per_frame =
                              resolved_gaussian_occlusion_profile_.policy
                                  .maximum_main_thread_results_per_frame,
                          .maximum_internal_render_dimension =
                              resolved_gaussian_occlusion_profile_.policy
                                  .maximum_internal_render_dimension,
                          .gpu_transient_bytes_max =
                              resolved_gaussian_occlusion_profile_.policy
                                  .gpu_transient_bytes_max,
                          .callback_staging_bytes_max =
                              resolved_gaussian_occlusion_profile_.policy
                                  .callback_staging_bytes_max,
                          .combined_transient_bytes_max =
                              resolved_gaussian_occlusion_profile_.policy
                                  .combined_transient_bytes_max,
                      }
                    : SpatialGaussianOcclusionRuntimeProfile{},
            },
#else
            {},
#endif
        });
    if (!tileset_) {
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        composite_owner_id_ = 0;
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "TILESET_OWNER_CREATION_FAILED",
            "The internal tileset owner could not be created.",
            true);
        return false;
    }
    const SpatialTilesetInstanceResult load =
        tileset_->request_load(source);
    if (load != SpatialTilesetInstanceResult::accepted) {
        tileset_.reset();
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        composite_owner_id_ = 0;
        report_error(
            load == SpatialTilesetInstanceResult::invalid_source
                ? GDSpatialErrorCategory::security_policy
                : GDSpatialErrorCategory::internal_failure,
            "TILESET_LOAD_REJECTED",
            "The explicit tileset load request was rejected.",
            load != SpatialTilesetInstanceResult::invalid_source);
        return false;
    }
#if GDSPATIAL_WITH_GAUSSIAN
    if (occlusion_runtime_bridge) {
        const std::uint32_t load_generation =
            static_cast<std::uint32_t>(generation_ + 1);
        const gaussian::GaussianOcclusionRenderRegistryResult registered =
            gaussian::register_gaussian_occlusion_render_owner(
                get_instance_id(),
                load_generation,
                1,
                occlusion_runtime_bridge,
                resolved_gaussian_occlusion_profile_.policy,
                georeference.internal_georeference()->snapshot());
        if (registered !=
                gaussian::GaussianOcclusionRenderRegistryResult::accepted &&
            registered !=
                gaussian::GaussianOcclusionRenderRegistryResult::unchanged) {
            (void)tileset_->begin_unload();
            tileset_.reset();
            occlusion_runtime_bridge->begin_shutdown();
            occlusion_runtime_bridge->confirm_render_thread_drain();
            (void)occlusion_runtime_bridge->finish_shutdown();
            occlusion_runtime_bridge.reset();
            occlusion_proxy_pool->shutdown();
            occlusion_proxy_pool.reset();
            godot::StringName ignored;
            (void)gdspatial_release_scene_lease(
                scene_lease_,
                ignored);
            composite_owner_id_ = 0;
            report_error(
                GDSpatialErrorCategory::internal_failure,
                "GAUSSIAN_OCCLUSION_RENDER_REGISTRATION_FAILED",
                "The bounded Gaussian occlusion render owner could not be "
                "registered.",
                true);
            return false;
        }
        gaussian_occlusion_render_owner_generation_ = load_generation;
    }
    gaussian_occlusion_proxy_pool_ = std::move(occlusion_proxy_pool);
    gaussian_occlusion_runtime_bridge_ =
        std::move(occlusion_runtime_bridge);
    if (gaussian_occlusion_proxy_pool_) {
        resolved_gaussian_occlusion_profile_.snapshot["enabled"] = true;
        resolved_gaussian_occlusion_profile_.snapshot[
            "runtime_attached"] = true;
        resolved_gaussian_occlusion_profile_.snapshot[
            "cesium_enable_occlusion_culling"] = true;
        resolved_gaussian_occlusion_profile_.snapshot[
            "cesium_delay_refinement_for_occlusion"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "fallback_or_failure_reason"] = godot::Variant();
    } else if (resolved_gaussian_occlusion_profile_.policy.enabled) {
        resolved_gaussian_occlusion_profile_.snapshot["enabled"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "runtime_attached"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "cesium_enable_occlusion_culling"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "fallback_or_failure_reason"] =
                "COUNTER_OVERFLOW_OR_BRIDGE_CONFIGURATION_FAILED";
    }
#endif

    active_georeference_node_id_ =
        georeference.get_instance_id();
    georeference.note_tileset_registered(get_instance_id());
    return true;
}

bool GDSpatialTileset3D::request_load() {
    if (streaming_state_ != UNLOADED &&
        streaming_state_ != FAILED) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "INVALID_STATE",
            "A load request is accepted only while unloaded or failed.",
            false);
        return false;
    }
    if (generation_ ==
        std::numeric_limits<std::uint64_t>::max()) {
        report_error(
            GDSpatialErrorCategory::resource_limit,
            "GENERATION_EXHAUSTED",
            "The tileset generation space is exhausted.",
            false);
        return false;
    }
    GDSpatialGeoreference3D* georeference =
        resolve_georeference();
    if (georeference == nullptr ||
        !georeference->is_configured()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GEOREFERENCE_NOT_CONFIGURED",
            "A configured georeference in the same SceneTree is required.",
            true);
        return false;
    }
    if (streaming_state_ == FAILED) {
        drain_internal(false, true);
    }
#if GDSPATIAL_WITH_GAUSSIAN
    resolved_gaussian_occlusion_profile_ = {};
    resolved_gaussian_occlusion_profile_valid_ = false;
    bool profile_resolved = true;
    godot::StringName profile_failure_code;
    godot::String profile_failure_message;
    if (gaussian_streaming_profile_.is_valid()) {
        godot::RenderingServer* rendering_server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* rendering_device =
            rendering_server == nullptr
            ? nullptr
            : rendering_server->get_rendering_device();
        profile_resolved =
            rendering_device != nullptr &&
            gaussian_streaming_profile_->resolve(
                *rendering_device,
                resolved_gaussian_profile_,
                profile_failure_code,
                profile_failure_message);
    } else {
        // Compatibility is intentionally opt-in: an absent profile keeps the
        // immutable pre-amendment Core and DG-5B reference-high path. This
        // preserves existing scenes and the locked trace instead of silently
        // replacing their budget contract with a device-derived profile.
        resolved_gaussian_profile_ = {};
        resolved_gaussian_profile_.core_budget = {
            2ULL * 1024ULL * 1024ULL * 1024ULL,
            512ULL * 1024ULL * 1024ULL,
            1024ULL * 1024ULL * 1024ULL,
            512ULL * 1024ULL * 1024ULL,
            512ULL * 1024ULL * 1024ULL,
            1024ULL * 1024ULL * 1024ULL,
            32,
        };
        resolved_gaussian_profile_.snapshot["schema"] =
            "gdspatial-gaussian-streaming-profile-snapshot-v1";
        resolved_gaussian_profile_.snapshot["profile_identity"] =
            "gdspatial.gaussian.multitile_budget.reference_high.v1";
        resolved_gaussian_profile_.snapshot["resource_mode"] =
            "LEGACY_REFERENCE_HIGH";
        resolved_gaussian_profile_.snapshot["resolved"] = true;
        resolved_gaussian_profile_.snapshot[
            "fallback_or_failure_reason"] =
                "explicit_gaussian_streaming_profile_not_assigned";
    }
    resolved_gaussian_profile_valid_ = profile_resolved;
    if (!profile_resolved) {
        const godot::CharString stable_code =
            profile_failure_code.is_empty()
            ? godot::String(
                  "GAUSSIAN_PROFILE_RESOLUTION_FAILED").utf8()
            : godot::String(profile_failure_code).utf8();
        const godot::CharString stable_message =
            profile_failure_message.is_empty()
            ? godot::String(
                  "The Gaussian streaming profile could not be "
                  "resolved.").utf8()
            : profile_failure_message.utf8();
        report_error(
            profile_failure_code ==
                    godot::StringName("DEVICE_MEMORY_UNAVAILABLE")
                ? GDSpatialErrorCategory::device_failure
                : GDSpatialErrorCategory::budget_failure,
            stable_code.get_data(),
            stable_message.get_data(),
            false);
        return false;
    }

    bool occlusion_profile_resolved = true;
    godot::StringName occlusion_failure_code;
    godot::String occlusion_failure_message;
    if (gaussian_occlusion_profile_.is_valid()) {
        occlusion_profile_resolved =
            gaussian_occlusion_profile_->resolve(
                resolved_gaussian_profile_.runtime_profile.profile_identity,
                resolved_gaussian_profile_.implementation_candidate_sha256,
                resolved_gaussian_occlusion_profile_,
                occlusion_failure_code,
                occlusion_failure_message);
    } else {
        resolved_gaussian_occlusion_profile_ = {};
        resolved_gaussian_occlusion_profile_.snapshot["schema"] =
            "gdspatial-gaussian-occlusion-profile-snapshot-v1";
        resolved_gaussian_occlusion_profile_.snapshot["profile_identity"] =
            "gdspatial.gaussian.occlusion_profile.disabled";
        resolved_gaussian_occlusion_profile_.snapshot[
            "approved_candidate_sha256"] =
                "787c3d221bebe04af4cd1ccc8a4f7b76cf2e87c68bcbc9ab7804862761563059";
        resolved_gaussian_occlusion_profile_.snapshot["resolved"] = true;
        resolved_gaussian_occlusion_profile_.snapshot["enabled"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "cesium_enable_occlusion_culling"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "cesium_delay_refinement_for_occlusion"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "fallback_or_failure_reason"] =
                "explicit_gaussian_occlusion_profile_not_assigned";
    }
    resolved_gaussian_occlusion_profile_valid_ =
        occlusion_profile_resolved;
    if (!occlusion_profile_resolved) {
        const godot::CharString stable_code =
            occlusion_failure_code.is_empty()
            ? godot::String(
                  "GAUSSIAN_OCCLUSION_PROFILE_RESOLUTION_FAILED").utf8()
            : godot::String(occlusion_failure_code).utf8();
        const godot::CharString stable_message =
            occlusion_failure_message.is_empty()
            ? godot::String(
                  "The Gaussian occlusion profile could not be "
                  "resolved.").utf8()
            : occlusion_failure_message.utf8();
        report_error(
            GDSpatialErrorCategory::invalid_input,
            stable_code.get_data(),
            stable_message.get_data(),
            false);
        return false;
    }
    if (gaussian_occlusion_profile_.is_valid() &&
        !gaussian_occlusion_profile_->begin_runtime_use()) {
        report_error(
            GDSpatialErrorCategory::resource_limit,
            "GAUSSIAN_OCCLUSION_PROFILE_RUNTIME_USER_EXHAUSTED",
            "The Gaussian occlusion profile runtime-use counter is "
            "exhausted.",
            false);
        return false;
    }
    gaussian_occlusion_profile_runtime_use_active_ =
        gaussian_occlusion_profile_.is_valid();
#endif
    if (!prepare_internal_tileset(*georeference)) {
#if GDSPATIAL_WITH_GAUSSIAN
        if (gaussian_occlusion_profile_runtime_use_active_) {
            gaussian_occlusion_profile_->end_runtime_use();
            gaussian_occlusion_profile_runtime_use_active_ = false;
        }
#endif
        return false;
    }

    ++generation_;
    root_ready_ = false;
    first_content_ready_ = false;
    first_content_failure_active_ = false;
    first_content_failure_code_ = godot::StringName();
    reported_replacement_budget_denials_ = 0;
    streaming_paused_ = false;
    quiescent_view_ids_.clear();
    last_emitted_stats_.clear();
    if (!first_content_failure_active_) {
        last_error_.clear(generation_);
    }
    set_state(LOADING_ROOT);
    set_process(true);
    return true;
}

bool GDSpatialTileset3D::pause_streaming() {
    if (streaming_state_ != STREAMING || !tileset_) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "INVALID_STATE",
            "Streaming can be paused only in the streaming state.",
            false);
        return false;
    }
    const SpatialTilesetInstanceResult result =
        tileset_->pause_streaming();
    if (result != SpatialTilesetInstanceResult::accepted &&
        result != SpatialTilesetInstanceResult::already_in_state) {
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "PAUSE_REJECTED",
            "The internal tileset rejected the pause request.",
            true);
        return false;
    }
    if (!streaming_paused_) {
        streaming_paused_ = true;
        emit_signal(
            "streaming_paused_changed",
            true,
            get_generation());
    }
    if (!first_content_failure_active_) {
        last_error_.clear(generation_);
    }
    return true;
}

bool GDSpatialTileset3D::resume_streaming() {
    if (streaming_state_ != STREAMING || !tileset_) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "INVALID_STATE",
            "Streaming can be resumed only in the streaming state.",
            false);
        return false;
    }
    const SpatialTilesetInstanceResult result =
        tileset_->resume_streaming();
    if (result != SpatialTilesetInstanceResult::accepted &&
        result != SpatialTilesetInstanceResult::already_in_state) {
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "RESUME_REJECTED",
            "The internal tileset rejected the resume request.",
            true);
        return false;
    }
    if (streaming_paused_) {
        streaming_paused_ = false;
        emit_signal(
            "streaming_paused_changed",
            false,
            get_generation());
    }
    if (!first_content_failure_active_) {
        last_error_.clear(generation_);
    }
    return true;
}

bool GDSpatialTileset3D::unload() {
    if (streaming_state_ == UNLOADED) {
        return true;
    }
    if (streaming_state_ == STOPPING) {
        return true;
    }
    if (!tileset_) {
        if (streaming_state_ == FAILED &&
            generation_ !=
                std::numeric_limits<std::uint64_t>::max()) {
            ++generation_;
            root_ready_ = false;
            first_content_ready_ = false;
            first_content_failure_active_ = false;
            first_content_failure_code_ = godot::StringName();
            streaming_paused_ = false;
            quiescent_view_ids_.clear();
            set_state(STOPPING);
            drain_internal(true);
            last_error_.clear(generation_);
            return true;
        }
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "TILESET_OWNER_MISSING",
            "The live tileset owner is unavailable.",
            true);
        return false;
    }
    if (generation_ ==
        std::numeric_limits<std::uint64_t>::max()) {
        report_error(
            GDSpatialErrorCategory::resource_limit,
            "GENERATION_EXHAUSTED",
            "The tileset generation space is exhausted.",
            false);
        return false;
    }
    const SpatialTilesetInstanceResult result =
        tileset_->begin_unload();
    if (result != SpatialTilesetInstanceResult::unload_started &&
        result != SpatialTilesetInstanceResult::pending &&
        result != SpatialTilesetInstanceResult::already_in_state) {
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "UNLOAD_REJECTED",
            "The internal tileset rejected the unload request.",
            true);
        return false;
    }
    ++generation_;
    root_ready_ = false;
    first_content_ready_ = false;
    first_content_failure_active_ = false;
    first_content_failure_code_ = godot::StringName();
    streaming_paused_ = false;
    quiescent_view_ids_.clear();
    set_state(STOPPING);
    set_process(true);
    return true;
}

void GDSpatialTileset3D::pump_streaming() {
    if (!tileset_) {
        return;
    }
    GDSpatialGeoreference3D* georeference =
        active_georeference();
    if (georeference == nullptr ||
        !georeference->is_configured()) {
        set_state(FAILED);
        report_error(
            GDSpatialErrorCategory::cancelled,
            "GEOREFERENCE_RELEASED",
            "The tileset georeference was released.",
            true);
        set_process(false);
        return;
    }

    const SpatialTilesetInstanceResult pump =
        tileset_->pump_main_thread();
    sync_lifecycle_events();
    if (!tileset_) {
        return;
    }
    if (pump == SpatialTilesetInstanceResult::cesium_failure ||
        tileset_->snapshot().lifecycle.state ==
            SpatialTilesetState::failed) {
        set_state(FAILED);
        const SpatialTilesetInstanceSnapshot snapshot =
            tileset_->snapshot();
        report_error(
            snapshot.missing_feature_failures != 0
                ? GDSpatialErrorCategory::missing_feature
                : GDSpatialErrorCategory::network_failure,
            snapshot.missing_feature_failures != 0
                ? "FEATURE_ADAPTER_MISSING"
                : "TILESET_STREAMING_FAILED",
            snapshot.missing_feature_failures != 0
                ? "The selected content has no compiled feature adapter."
                : "The tileset root or dependent resource failed to load.",
            true);
        set_process(false);
        emit_stats_if_changed();
        return;
    }
    if (streaming_state_ == STOPPING &&
        pump == SpatialTilesetInstanceResult::unloaded) {
        drain_internal(true);
        return;
    }

    const auto latch_legacy_first_content_failure =
        [this](const SpatialTilesetInstanceSnapshot& snapshot) {
            const SpatialFeaturePrepareSnapshot& feature =
                snapshot.feature_prepare;
            const bool budget_failure =
                feature.budget_denials != 0;
            const bool prepared_content_failure =
                std::ranges::any_of(
                    feature.content_evidence,
                    [](const SpatialFeatureContentEvidence&
                           evidence) {
                        return evidence.failed ||
                            evidence.cancelled ||
                            evidence.budget_denied;
                    });
            const bool observed_content_failure =
                budget_failure ||
                feature.manager_selected_set_failures != 0 ||
                snapshot.load_failures != 0 ||
                prepared_content_failure;
            const bool legacy_first_content_attempted =
                root_ready_ &&
                !first_content_ready_ &&
                feature.source_profile ==
                    "legacy-ldg-manifest-v1" &&
                (snapshot.selection
                         .last_selection_generation != 0 ||
                 observed_content_failure);
            if (first_content_failure_active_ ||
                !legacy_first_content_attempted ||
                snapshot.readiness.displayable_content != 0 ||
                !observed_content_failure) {
                return;
            }
            first_content_failure_active_ = true;
            first_content_failure_code_ =
                budget_failure
                ? godot::StringName("BUDGET_EXCEEDED")
                : godot::StringName("FIRST_CONTENT_FAILED");
            report_error(
                budget_failure
                    ? GDSpatialErrorCategory::budget_failure
                    : GDSpatialErrorCategory::unsupported_content,
                budget_failure
                    ? "BUDGET_EXCEEDED"
                    : "FIRST_CONTENT_FAILED",
                budget_failure
                    ? "The first selected content exceeds an approved resource budget."
                    : "The first selected content failed before any renderable ancestor was available.",
                true);
        };
    const auto report_legacy_replacement_budget_failure =
        [this](const SpatialTilesetInstanceSnapshot& snapshot) {
            const SpatialFeaturePrepareSnapshot& feature =
                snapshot.feature_prepare;
            if (!first_content_ready_ ||
                first_content_failure_active_ ||
                feature.source_profile !=
                    "legacy-ldg-manifest-v1" ||
                feature.budget_denials <=
                    reported_replacement_budget_denials_) {
                return;
            }
            reported_replacement_budget_denials_ =
                feature.budget_denials;
            report_error(
                GDSpatialErrorCategory::budget_failure,
                "BUDGET_EXCEEDED",
                "The selected replacement exceeds the explicit Gaussian "
                "streaming profile; the nearest usable ancestor remains "
                "active.",
                true);
        };
    const SpatialTilesetInstanceSnapshot after_pump =
        tileset_->snapshot();
    latch_legacy_first_content_failure(after_pump);
    report_legacy_replacement_budget_failure(after_pump);

    if (streaming_state_ == STREAMING &&
        !streaming_paused_) {
        if (first_content_failure_active_) {
            // Do not advance Cesium selection after the no-ancestor failure
            // latch. Continue only the existing readiness/feature refresh so
            // already-issued content tickets traverse the same terminal
            // cleanup path and cannot remain live until unload.
            (void)tileset_->commit_readiness_at_frame_boundary();
        } else {
            const std::vector<GDSpatialPublicViewSample> samples =
                gdspatial_view_samples(
                    scene_lease_.world_owner_id);
            const std::vector<Cesium3DTilesSelection::ViewState>
                views = make_cesium_views(
                    *georeference->internal_georeference(),
                    georeference->get_global_transform(),
                    samples);
#if GDSPATIAL_WITH_GAUSSIAN
            if (gaussian_occlusion_runtime_bridge_) {
                const std::uint32_t render_owner_generation =
                    gaussian_occlusion_render_owner_generation_;
                const auto georeference_snapshot =
                    georeference->internal_georeference()->snapshot();
                const auto georeference_update =
                    render_owner_generation != 0
                    ? gaussian::update_gaussian_occlusion_render_georeference(
                          get_instance_id(),
                          render_owner_generation,
                          georeference_snapshot)
                    : gaussian::GaussianOcclusionRenderRegistryResult::
                          not_found;
                const bool has_exact_single_view =
                    samples.size() == 1 && views.size() == 1;
                std::optional<
                    gaussian::GaussianOcclusionPresentedEvidence> source;
                if (has_exact_single_view &&
                    (georeference_update ==
                            gaussian::GaussianOcclusionRenderRegistryResult::
                                accepted ||
                        georeference_update ==
                            gaussian::GaussianOcclusionRenderRegistryResult::
                                unchanged)) {
                    source =
                        gaussian::gaussian_occlusion_presented_evidence(
                            get_instance_id(),
                            render_owner_generation,
                            samples.front().view_matrix,
                            samples.front().projection_matrix);
                }
                // Zero or multiple successfully constructed views, missing
                // render publication, or a changed georeference invalidates
                // old evidence before Cesium traversal.
                (void)gaussian_occlusion_runtime_bridge_->begin_main_frame(
                    source,
                    static_cast<std::uint32_t>(views.size()),
                    std::max<std::uint64_t>(
                        1,
                        godot::Engine::get_singleton()
                            ->get_frames_drawn()));
            }
#endif
            if (!views.empty()) {
                const SpatialCesiumAdapterResult update =
                    tileset_->update_views_realtime(views);
#if GDSPATIAL_WITH_GAUSSIAN
                if (gaussian_occlusion_runtime_bridge_) {
                    (void)gaussian_occlusion_runtime_bridge_->
                        collect_query_candidates();
                }
#endif
                if (update !=
                    SpatialCesiumAdapterResult::invalid_view_update) {
                    (void)tileset_->
                        commit_readiness_at_frame_boundary();
                }
                const SpatialTilesetInstanceSnapshot snapshot =
                    tileset_->snapshot();
                // Content preparation and physical upload failures can arise
                // inside update_views_realtime(), after the pre-update pump
                // snapshot above. Latch a no-ancestor first failure in the
                // same frame so terminal resource cleanup cannot erase the
                // only observation before the next pump.
                latch_legacy_first_content_failure(snapshot);
                report_legacy_replacement_budget_failure(snapshot);
                if (snapshot.last_view_frame != 0 &&
                    snapshot.last_view_selected_content == 0 &&
                    snapshot.work.active_work == 0) {
                    for (const auto& sample : samples) {
                        if (quiescent_view_ids_.insert(
                                sample.view_owner_id)
                                .second) {
                            emit_signal(
                                "view_quiescent",
                                sample.view_path,
                                get_generation());
                        }
                    }
                }
            }
        }
        sync_lifecycle_events();
    }
    emit_stats_if_changed();
}

void GDSpatialTileset3D::sync_lifecycle_events() {
    if (!tileset_) {
        return;
    }
    const std::vector<SpatialTilesetEvent> events =
        tileset_->consume_events();
    for (const SpatialTilesetEvent& event : events) {
        switch (event.kind) {
        case SpatialTilesetEventKind::root_ready:
            if (!root_ready_) {
                root_ready_ = true;
                set_state(STREAMING);
                emit_signal("root_ready", get_generation());
            }
            break;
        case SpatialTilesetEventKind::first_content_ready:
            if (!first_content_failure_active_ &&
                !first_content_ready_) {
                first_content_ready_ = true;
                emit_signal(
                    "first_content_ready",
                    get_generation());
            }
            break;
        case SpatialTilesetEventKind::view_quiescent:
            break;
        case SpatialTilesetEventKind::streaming_stats_changed:
            emit_stats_if_changed();
            break;
        case SpatialTilesetEventKind::failure:
            set_state(FAILED);
            report_error(
                GDSpatialErrorCategory::internal_failure,
                "TILESET_LIFECYCLE_FAILED",
                "The tileset lifecycle entered a failed state.",
                true);
            break;
        case SpatialTilesetEventKind::unloaded:
            drain_internal(true);
            return;
        }
    }
}

godot::Dictionary GDSpatialTileset3D::get_streaming_stats() const {
    godot::Dictionary result;
    result["generation"] = get_generation();
    result["state"] = streaming_state_;
    result["paused"] = streaming_paused_;
    result["root_metadata_ready"] = root_ready_;
    result["root_render_ready"] = false;
    result["first_content_ready"] = first_content_ready_;
    result["first_content_failure_active"] =
        first_content_failure_active_;
    result["first_content_failure_code"] =
        first_content_failure_code_;
    result["registered_views"] =
        static_cast<std::int64_t>(
            scene_lease_.acquired
            ? gdspatial_view_samples(
                  scene_lease_.world_owner_id)
                  .size()
            : 0);
    result["selected_tiles"] = 0;
    result["resident_tiles"] = 0;
    result["loading_tiles"] = 0;
    result["work_active_worker"] = 0;
    result["work_active_main"] = 0;
    result["work_active_render"] = 0;
    result["work_active_device"] = 0;
    result["failed_tiles"] = 0;
    result["work_safe_to_release"] = true;
    result["work_generation_invalidated"] = false;
    result["work_suppressed_completions"] = 0;
    result["reserved_content_tickets"] = 0;
    result["bound_content_tickets"] = 0;
    result["terminal_content_tickets"] = 0;
    result["cesium_worker_tile_load_queue"] = 0;
    result["cesium_main_tile_load_queue"] = 0;
    result["cesium_maximum_depth_visited"] = 0;
    result["cesium_selection_load_progress_complete"] = false;
    result["cesium_last_view_update_result"] =
        static_cast<std::int64_t>(
            SpatialCesiumAdapterResult::invalid_view_update);
    result["cesium_tree_tile_count"] = 0;
    result["cesium_tree_leaf_count"] = 0;
    result["cesium_tree_maximum_depth"] = 0;
    result["cesium_root_child_count"] = 0;
    result["cesium_loaded_tile_count"] = 0;
    result["cesium_total_data_bytes"] = 0;
    result["cesium_view_position_x"] = 0.0;
    result["cesium_view_position_y"] = 0.0;
    result["cesium_view_position_z"] = 0.0;
    result["cesium_view_direction_x"] = 0.0;
    result["cesium_view_direction_y"] = 0.0;
    result["cesium_view_direction_z"] = 0.0;
    result["cesium_viewport_width"] = 0.0;
    result["cesium_viewport_height"] = 0.0;
    result["cesium_selected_minimum_sse"] = 0.0;
    result["cesium_selected_maximum_sse"] = 0.0;
    result["cesium_tiles_visited"] = 0;
    result["feature_safe_to_release"] = true;
    result["live_renderer_resources"] = 0;
    result["pending_render_retirements"] = 0;
    result["cesium_tileset_live"] = false;
    result["composite_prepare_owner_live"] = false;
    result["destruction_pending"] = false;
    result["cpu_bytes"] = 0;
    result["gpu_bytes"] = 0;
    result["geometry_bytes"] = 0;
    result["index_bytes"] = 0;
    result["material_metadata_bytes"] = 0;
    result["decoded_texture_bytes"] = 0;
    result["staging_bytes"] = 0;
    result["transition_bytes"] = 0;
    result["staging_high_water_lease_count"] = 0;
    result["staging_high_water_lease_segment_count"] = 0;
    result["transition_selected_set_lease_count"] = 0;
    result["transition_selected_set_generation"] = 0;
    result["temporary_peak_bytes"] = 0;
    result["shared_gpu_bytes"] = 0;
    result["pending_retirement_bytes"] = 0;
    result["mesh_cache_builds"] = 0;
    result["mesh_cache_hits"] = 0;
    result["mesh_cache_live_entries"] = 0;
    result["render_ready_publications"] = 0;
    result["budget_denials"] = 0;
    result["manager_selected_set_failures"] = 0;
    result["request_budget_denials"] = 0;
    result["decode_budget_denials"] = 0;
    result["predecode_profile_rejections"] = 0;
    result["predecode_budget_claims"] = 0;
    result["pending_predecode_budget_leases"] = 0;
    result["request_concurrency_current"] = 0;
    result["request_concurrency_peak"] = 0;
    result["hierarchical_range_requests_started"] = 0;
    result["hierarchical_range_requests_completed"] = 0;
    result["hierarchical_range_requests_failed"] = 0;
    result["hierarchical_range_stale_completions"] = 0;
    result["hierarchical_range_concurrency_current"] = 0;
    result["hierarchical_range_concurrency_peak"] = 0;
    result["hierarchical_range_bytes_current"] = 0;
    result["hierarchical_range_bytes_peak"] = 0;
    result["hierarchical_active_chunks"] = 0;
    result["hierarchical_active_splats"] = 0;
    result["hierarchical_refinement_plans"] = 0;
    result["hierarchical_swap_submissions"] = 0;
    result["hierarchical_swap_commits"] = 0;
    result["hierarchical_swap_rollbacks"] = 0;
    result["hierarchical_pair_denials"] = 0;
    result["hierarchical_refinement_budget_denials"] = 0;
    result["hierarchical_pair_estimate_multiplier"] = 0.0;
    result["core_physical_gpu_peak_bytes"] = 0;
    result["core_staging_peak_bytes"] = 0;
    result["core_decoded_cpu_peak_bytes"] = 0;
    result["core_transition_peak_bytes"] = 0;
    result["configured_device_gpu_bytes"] = 0;
    result["configured_device_staging_bytes"] = 0;
    result["configured_world_decoded_bytes"] = 0;
    result["configured_world_transition_bytes"] = 0;
    result["configured_view_workspace_bytes"] = 0;
    result["configured_cesium_cached_bytes"] = 0;
    result["configured_simultaneous_tile_loads"] = 0;
    result["last_worker_prepare_us"] = 0;
    result["max_worker_prepare_us"] = 0;
    result["total_worker_prepare_us"] = 0;
    result["last_main_prepare_us"] = 0;
    result["max_main_prepare_us"] = 0;
    result["total_main_prepare_us"] = 0;
    result["last_upload_completion_us"] = 0;
    result["max_upload_completion_us"] = 0;
    result["total_upload_completion_us"] = 0;
    result["last_cleanup_us"] = 0;
    result["max_cleanup_us"] = 0;
    result["total_cleanup_us"] = 0;
    result["feature_contract_id"] = "";
    result["source_profile_id"] = "";
    result["normalizer_profile_id"] = "";
    result["bridge_profile_id"] = "";
    result["source_security_partition_id"] = "";
    result["source_raw_cache_mode"] = "";
    result["feature_tileset_generation"] = 0;
    result["selection_generation"] = 0;
    result["root_request_count"] = 0;
    result["root_normalization_failure_count"] = 0;
    result["content_request_count"] = 0;
    result["content_io_started_count"] = 0;
    result["successful_content_io_count"] = 0;
    result["rejected_before_io_count"] = 0;
    result["duplicate_content_request_count"] = 0;
    result["converter_invocation_count"] = 0;
    result["converter_success_count"] = 0;
    result["approved_content"] = godot::Array();
    result["selected_g"] = godot::Array();
    result["prefetch_g"] = godot::Array();
    result["eligible_g"] = godot::Array();
    result["requested_g"] = godot::Array();
    result["decoded_g"] = godot::Array();
    result["ready_g"] = godot::Array();
    result["resident_g"] = godot::Array();
    result["retiring_g"] = godot::Array();
    result["content_events"] = godot::Array();
#if GDSPATIAL_WITH_GAUSSIAN
    result["gaussian_streaming_profile_resolved"] =
        resolved_gaussian_profile_valid_;
    result["gaussian_streaming_profile"] =
        resolved_gaussian_profile_valid_
        ? resolved_gaussian_profile_.snapshot.duplicate(true)
        : gaussian_streaming_profile_.is_valid()
            ? gaussian_streaming_profile_->get_resolved_snapshot()
            : resolved_gaussian_profile_.snapshot.duplicate(true);
    result["gaussian_occlusion_profile_assigned"] =
        gaussian_occlusion_profile_.is_valid();
    result["gaussian_occlusion_profile_resolved"] =
        resolved_gaussian_occlusion_profile_valid_;
    result["gaussian_occlusion_profile"] =
        resolved_gaussian_occlusion_profile_valid_
        ? resolved_gaussian_occlusion_profile_.snapshot.duplicate(true)
        : gaussian_occlusion_profile_.is_valid()
            ? gaussian_occlusion_profile_->get_resolved_snapshot()
            : resolved_gaussian_occlusion_profile_.snapshot.duplicate(true);

    // Keep occlusion runtime telemetry in one stable nested dictionary.  The
    // zero/false defaults are intentional: profile resolution can succeed
    // before the pool/bridge is attached, and callers should not have to
    // branch on object lifetime just to consume the schema.
    godot::Dictionary gaussian_occlusion;
    godot::Dictionary proxy_pool;
    proxy_pool["capacity"] = 0;
    proxy_pool["maximum_queries_per_frame"] = 0;
    proxy_pool["maximum_result_age_presented_frames"] = 0;
    proxy_pool["live_proxies"] = 0;
    proxy_pool["assigned_proxies"] = 0;
    proxy_pool["free_proxies"] = 0;
    proxy_pool["queued_queries"] = 0;
    proxy_pool["created_proxies"] = 0;
    proxy_pool["destroyed_proxies"] = 0;
    proxy_pool["proxy_reuse_count"] = 0;
    proxy_pool["proxy_reuse_overflow_count"] = 0;
    proxy_pool["pool_exhaustion_count"] = 0;
    proxy_pool["queries_capacity_denied"] = 0;
    proxy_pool["completed_batches"] = 0;
    proxy_pool["completed_results"] = 0;
    proxy_pool["rejected_batches"] = 0;
    proxy_pool["rejected_stale_results"] = 0;
    proxy_pool["occluded_decisions"] = 0;
    proxy_pool["not_occluded_decisions"] = 0;
    proxy_pool["unsupported_bound_decisions"] = 0;
    proxy_pool["invalid_bound_decisions"] = 0;
    proxy_pool["multi_view_fail_open_count"] = 0;
    proxy_pool["invalidation_count"] = 0;
    proxy_pool["last_completed_batch_serial"] = 0;
    proxy_pool["evidence_available"] = false;
    proxy_pool["shutting_down"] = false;
    if (gaussian_occlusion_proxy_pool_) {
        const gaussian::GaussianOcclusionProxyPoolSnapshot snapshot =
            gaussian_occlusion_proxy_pool_->snapshot();
        proxy_pool["capacity"] = static_cast<std::int64_t>(snapshot.capacity);
        proxy_pool["maximum_queries_per_frame"] =
            static_cast<std::int64_t>(snapshot.maximum_queries_per_frame);
        proxy_pool["maximum_result_age_presented_frames"] =
            static_cast<std::int64_t>(
                snapshot.maximum_result_age_presented_frames);
        proxy_pool["live_proxies"] =
            static_cast<std::int64_t>(snapshot.live_proxies);
        proxy_pool["assigned_proxies"] =
            static_cast<std::int64_t>(snapshot.assigned_proxies);
        proxy_pool["free_proxies"] =
            static_cast<std::int64_t>(snapshot.free_proxies);
        proxy_pool["queued_queries"] =
            static_cast<std::int64_t>(snapshot.queued_queries);
        proxy_pool["created_proxies"] =
            static_cast<std::int64_t>(snapshot.created_proxies);
        proxy_pool["destroyed_proxies"] =
            static_cast<std::int64_t>(snapshot.destroyed_proxies);
        proxy_pool["proxy_reuse_count"] =
            static_cast<std::int64_t>(snapshot.proxy_reuse_count);
        proxy_pool["proxy_reuse_overflow_count"] =
            static_cast<std::int64_t>(snapshot.proxy_reuse_overflow_count);
        proxy_pool["pool_exhaustion_count"] =
            static_cast<std::int64_t>(snapshot.pool_exhaustion_count);
        proxy_pool["queries_capacity_denied"] =
            static_cast<std::int64_t>(snapshot.queries_capacity_denied);
        proxy_pool["completed_batches"] =
            static_cast<std::int64_t>(snapshot.completed_batches);
        proxy_pool["completed_results"] =
            static_cast<std::int64_t>(snapshot.completed_results);
        proxy_pool["rejected_batches"] =
            static_cast<std::int64_t>(snapshot.rejected_batches);
        proxy_pool["rejected_stale_results"] =
            static_cast<std::int64_t>(snapshot.rejected_stale_results);
        proxy_pool["occluded_decisions"] =
            static_cast<std::int64_t>(snapshot.occluded_decisions);
        proxy_pool["not_occluded_decisions"] =
            static_cast<std::int64_t>(snapshot.not_occluded_decisions);
        proxy_pool["unsupported_bound_decisions"] =
            static_cast<std::int64_t>(snapshot.unsupported_bound_decisions);
        proxy_pool["invalid_bound_decisions"] =
            static_cast<std::int64_t>(snapshot.invalid_bound_decisions);
        proxy_pool["multi_view_fail_open_count"] =
            static_cast<std::int64_t>(snapshot.multi_view_fail_open_count);
        proxy_pool["invalidation_count"] =
            static_cast<std::int64_t>(snapshot.invalidation_count);
        proxy_pool["last_completed_batch_serial"] =
            static_cast<std::int64_t>(snapshot.last_completed_batch_serial);
        proxy_pool["evidence_available"] = snapshot.expected_evidence_available;
        proxy_pool["shutting_down"] = snapshot.shutting_down;
    }

    godot::Dictionary runtime_bridge;
    runtime_bridge["maximum_pending_result_batches"] = 0;
    runtime_bridge["maximum_main_thread_results_per_frame"] = 0;
    runtime_bridge["queued_query_batches"] = 0;
    runtime_bridge["in_flight_batches"] = 0;
    runtime_bridge["staged_completion_batches"] = 0;
    runtime_bridge["occupied_batch_slots"] = 0;
    runtime_bridge["last_issued_batch_serial"] = 0;
    runtime_bridge["query_candidates"] = 0;
    runtime_bridge["query_batches_queued"] = 0;
    runtime_bridge["query_batches_acquired"] = 0;
    runtime_bridge["completed_batches_staged"] = 0;
    runtime_bridge["completed_batches_ingested"] = 0;
    runtime_bridge["completed_results_ingested"] = 0;
    runtime_bridge["pending_capacity_denied"] = 0;
    runtime_bridge["main_thread_capacity_deferred"] = 0;
    runtime_bridge["rejected_batches"] = 0;
    runtime_bridge["stale_batches"] = 0;
    runtime_bridge["suppressed_batches"] = 0;
    runtime_bridge["invalidation_count"] = 0;
    runtime_bridge["device_unavailable_count"] = 0;
    runtime_bridge["shutdown_count"] = 0;
    runtime_bridge["configured"] = false;
    runtime_bridge["accepting_queries"] = false;
    runtime_bridge["evidence_available"] = false;
    runtime_bridge["device_available"] = false;
    runtime_bridge["shutdown_started"] = false;
    runtime_bridge["render_thread_drain_confirmed"] = false;
    runtime_bridge["pool_shutdown"] = false;
    runtime_bridge["safe_to_destroy"] = false;
    if (gaussian_occlusion_runtime_bridge_) {
        const gaussian::GaussianOcclusionRuntimeBridgeSnapshot snapshot =
            gaussian_occlusion_runtime_bridge_->snapshot();
        runtime_bridge["maximum_pending_result_batches"] =
            static_cast<std::int64_t>(snapshot.maximum_pending_result_batches);
        runtime_bridge["maximum_main_thread_results_per_frame"] =
            static_cast<std::int64_t>(
                snapshot.maximum_main_thread_results_per_frame);
        runtime_bridge["queued_query_batches"] =
            static_cast<std::int64_t>(snapshot.queued_query_batches);
        runtime_bridge["in_flight_batches"] =
            static_cast<std::int64_t>(snapshot.in_flight_batches);
        runtime_bridge["staged_completion_batches"] =
            static_cast<std::int64_t>(snapshot.staged_completion_batches);
        runtime_bridge["occupied_batch_slots"] =
            static_cast<std::int64_t>(snapshot.occupied_batch_slots);
        runtime_bridge["last_issued_batch_serial"] =
            static_cast<std::int64_t>(snapshot.last_issued_batch_serial);
        runtime_bridge["query_candidates"] =
            static_cast<std::int64_t>(snapshot.query_candidates);
        runtime_bridge["query_batches_queued"] =
            static_cast<std::int64_t>(snapshot.query_batches_queued);
        runtime_bridge["query_batches_acquired"] =
            static_cast<std::int64_t>(snapshot.query_batches_acquired);
        runtime_bridge["completed_batches_staged"] =
            static_cast<std::int64_t>(snapshot.completed_batches_staged);
        runtime_bridge["completed_batches_ingested"] =
            static_cast<std::int64_t>(snapshot.completed_batches_ingested);
        runtime_bridge["completed_results_ingested"] =
            static_cast<std::int64_t>(snapshot.completed_results_ingested);
        runtime_bridge["pending_capacity_denied"] =
            static_cast<std::int64_t>(snapshot.pending_capacity_denied);
        runtime_bridge["main_thread_capacity_deferred"] =
            static_cast<std::int64_t>(snapshot.main_thread_capacity_deferred);
        runtime_bridge["rejected_batches"] =
            static_cast<std::int64_t>(snapshot.rejected_batches);
        runtime_bridge["stale_batches"] =
            static_cast<std::int64_t>(snapshot.stale_batches);
        runtime_bridge["suppressed_batches"] =
            static_cast<std::int64_t>(snapshot.suppressed_batches);
        runtime_bridge["invalidation_count"] =
            static_cast<std::int64_t>(snapshot.invalidation_count);
        runtime_bridge["device_unavailable_count"] =
            static_cast<std::int64_t>(snapshot.device_unavailable_count);
        runtime_bridge["shutdown_count"] =
            static_cast<std::int64_t>(snapshot.shutdown_count);
        runtime_bridge["configured"] = snapshot.configured;
        runtime_bridge["accepting_queries"] = snapshot.accepting_queries;
        runtime_bridge["evidence_available"] =
            snapshot.expected_evidence_available;
        runtime_bridge["device_available"] = snapshot.device_available;
        runtime_bridge["shutdown_started"] = snapshot.shutdown_started;
        runtime_bridge["render_thread_drain_confirmed"] =
            snapshot.render_thread_drain_confirmed;
        runtime_bridge["pool_shutdown"] = snapshot.pool_shutdown;
        runtime_bridge["safe_to_destroy"] = snapshot.safe_to_destroy;
    }
    gaussian_occlusion["proxy_pool"] = proxy_pool;
    gaussian_occlusion["runtime_bridge"] = runtime_bridge;
    result["gaussian_occlusion"] = gaussian_occlusion;
#endif
    const std::string source = to_std_string(source_uri_);
    if (starts_with(source, "res://")) {
        result["source_security_partition_id"] =
            to_godot_string(security_partition(source));
        // The project-res accessor reads through Godot FileAccess and owns no
        // raw cache. A cold acceptance run is therefore proven by a fresh
        // process, not by injecting a test label into a nonexistent cache key.
        result["source_raw_cache_mode"] =
            "none_project_res_process_local";
    } else if (starts_with(source, "https://")) {
        result["source_security_partition_id"] =
            to_godot_string(security_partition(source));
        result["source_raw_cache_mode"] =
            "credential_partitioned_in_memory_http";
    }
    if (!tileset_) {
        return result;
    }
    const SpatialTilesetInstanceSnapshot snapshot =
        tileset_->snapshot();
    result["selected_tiles"] =
        static_cast<std::int64_t>(
            snapshot.last_view_selected_content);
    result["resident_tiles"] =
        static_cast<std::int64_t>(
            snapshot.readiness.displayable_content);
    result["root_render_ready"] =
        snapshot.readiness.displayable_content != 0;
    result["loading_tiles"] =
        static_cast<std::int64_t>(
            snapshot.work.active_work);
    result["work_active_worker"] =
        static_cast<std::int64_t>(
            snapshot.work.active_by_lane[
                static_cast<std::size_t>(WorkLane::worker)]);
    result["work_active_main"] =
        static_cast<std::int64_t>(
            snapshot.work.active_by_lane[
                static_cast<std::size_t>(WorkLane::main)]);
    result["work_active_render"] =
        static_cast<std::int64_t>(
            snapshot.work.active_by_lane[
                static_cast<std::size_t>(WorkLane::render)]);
    result["work_active_device"] =
        static_cast<std::int64_t>(
            snapshot.work.active_by_lane[
                static_cast<std::size_t>(
                    WorkLane::rendering_device_resource)]);
    result["failed_tiles"] =
        static_cast<std::int64_t>(
            snapshot.missing_feature_failures +
            snapshot.load_failures);
    result["work_safe_to_release"] =
        snapshot.work.safe_to_release;
    result["work_generation_invalidated"] =
        snapshot.work.generation_invalidated;
    result["work_suppressed_completions"] =
        static_cast<std::int64_t>(
            snapshot.work.suppressed_completions);
    result["reserved_content_tickets"] =
        static_cast<std::int64_t>(
            snapshot.selection.reserved_content_tickets);
    result["bound_content_tickets"] =
        static_cast<std::int64_t>(
            snapshot.selection.bound_content_tickets);
    result["terminal_content_tickets"] =
        static_cast<std::int64_t>(
            snapshot.selection.terminal_content_tickets);
    result["cesium_worker_tile_load_queue"] =
        static_cast<std::int64_t>(
            snapshot.selection.worker_tile_load_queue);
    result["cesium_main_tile_load_queue"] =
        static_cast<std::int64_t>(
            snapshot.selection.main_tile_load_queue);
    result["cesium_maximum_depth_visited"] =
        static_cast<std::int64_t>(
            snapshot.selection.maximum_depth_visited);
    result["cesium_selection_load_progress_complete"] =
        snapshot.selection.selection_load_progress_complete;
    result["cesium_last_view_update_result"] =
        static_cast<std::int64_t>(
            snapshot.last_view_update_result);
    result["cesium_tree_tile_count"] =
        static_cast<std::int64_t>(
            snapshot.cesium_tree_tile_count);
    result["cesium_tree_leaf_count"] =
        static_cast<std::int64_t>(
            snapshot.cesium_tree_leaf_count);
    result["cesium_tree_maximum_depth"] =
        static_cast<std::int64_t>(
            snapshot.cesium_tree_maximum_depth);
    result["cesium_root_child_count"] =
        static_cast<std::int64_t>(
            snapshot.cesium_root_child_count);
    result["cesium_loaded_tile_count"] =
        static_cast<std::int64_t>(
            snapshot.cesium_loaded_tile_count);
    result["cesium_total_data_bytes"] =
        static_cast<std::int64_t>(
            snapshot.cesium_total_data_bytes);
    result["cesium_view_position_x"] =
        snapshot.cesium_view_position_x;
    result["cesium_view_position_y"] =
        snapshot.cesium_view_position_y;
    result["cesium_view_position_z"] =
        snapshot.cesium_view_position_z;
    result["cesium_view_direction_x"] =
        snapshot.cesium_view_direction_x;
    result["cesium_view_direction_y"] =
        snapshot.cesium_view_direction_y;
    result["cesium_view_direction_z"] =
        snapshot.cesium_view_direction_z;
    result["cesium_viewport_width"] =
        snapshot.cesium_viewport_width;
    result["cesium_viewport_height"] =
        snapshot.cesium_viewport_height;
    result["cesium_selected_minimum_sse"] =
        snapshot.cesium_selected_minimum_sse;
    result["cesium_selected_maximum_sse"] =
        snapshot.cesium_selected_maximum_sse;
    result["cesium_tiles_visited"] =
        static_cast<std::int64_t>(
            snapshot.cesium_tiles_visited);
    if (snapshot.gaussian_quality_governor_enabled) {
        result["quality_state"] = snapshot.gaussian_quality_interactive
            ? "INTERACTIVE"
            : "SETTLED";
        result["camera_generation"] =
            static_cast<std::int64_t>(
                snapshot.gaussian_camera_generation);
        result["effective_maximum_screen_space_error"] =
            snapshot.gaussian_effective_maximum_screen_space_error;
        result["effective_render_scale"] =
            snapshot.gaussian_effective_render_scale;
        result["settle_elapsed_seconds"] =
            snapshot.gaussian_settle_elapsed_seconds;
        result["enhancement_enabled"] =
            snapshot.gaussian_enhancement_enabled;
    }
    result["cesium_tileset_live"] =
        snapshot.cesium_tileset_live;
    result["composite_prepare_owner_live"] =
        snapshot.composite_prepare_owner_live;
    result["destruction_pending"] =
        snapshot.destruction_pending;
    const SpatialFeaturePrepareSnapshot& feature =
        snapshot.feature_prepare;
    result["feature_safe_to_release"] =
        feature.safe_to_release;
    result["selected_set_content_failure_latched"] =
        feature.selected_set_content_failure_latched;
    result["live_renderer_resources"] =
        static_cast<std::int64_t>(
            feature.live_renderer_resources);
    result["pending_render_retirements"] =
        static_cast<std::int64_t>(
            feature.pending_render_retirements);
    result["cpu_bytes"] =
        static_cast<std::int64_t>(feature.cpu_bytes);
    result["gpu_bytes"] =
        static_cast<std::int64_t>(feature.gpu_bytes);
    result["geometry_bytes"] =
        static_cast<std::int64_t>(feature.geometry_bytes);
    result["index_bytes"] =
        static_cast<std::int64_t>(feature.index_bytes);
    result["material_metadata_bytes"] =
        static_cast<std::int64_t>(
            feature.material_metadata_bytes);
    result["decoded_texture_bytes"] =
        static_cast<std::int64_t>(
            feature.decoded_texture_bytes);
    result["staging_bytes"] =
        static_cast<std::int64_t>(feature.staging_bytes);
    result["transition_bytes"] =
        static_cast<std::int64_t>(feature.transition_bytes);
    result["staging_high_water_lease_count"] =
        static_cast<std::int64_t>(
            feature.staging_high_water_lease_count);
    result["staging_high_water_lease_segment_count"] =
        static_cast<std::int64_t>(
            feature.staging_high_water_lease_segment_count);
    result["transition_selected_set_lease_count"] =
        static_cast<std::int64_t>(
            feature.transition_selected_set_lease_count);
    result["transition_selected_set_generation"] =
        static_cast<std::int64_t>(
            feature.transition_selected_set_generation);
    result["temporary_peak_bytes"] =
        static_cast<std::int64_t>(
            feature.temporary_peak_bytes);
    result["shared_gpu_bytes"] =
        static_cast<std::int64_t>(feature.shared_gpu_bytes);
    result["pending_retirement_bytes"] =
        static_cast<std::int64_t>(
            feature.pending_retirement_bytes);
    result["mesh_cache_builds"] =
        static_cast<std::int64_t>(feature.cache_builds);
    result["mesh_cache_hits"] =
        static_cast<std::int64_t>(feature.cache_hits);
    result["mesh_cache_live_entries"] =
        static_cast<std::int64_t>(
            feature.cache_live_entries);
    result["render_ready_publications"] =
        static_cast<std::int64_t>(
            feature.ready_publications);
    result["budget_denials"] =
        static_cast<std::int64_t>(feature.budget_denials);
    result["manager_selected_set_failures"] =
        static_cast<std::int64_t>(
            feature.manager_selected_set_failures);
    result["request_budget_denials"] =
        static_cast<std::int64_t>(
            feature.request_budget_denials);
    result["decode_budget_denials"] =
        static_cast<std::int64_t>(
            feature.decode_budget_denials);
    result["predecode_profile_rejections"] =
        static_cast<std::int64_t>(
            feature.predecode_profile_rejections);
    result["predecode_budget_claims"] =
        static_cast<std::int64_t>(
            feature.predecode_budget_claims);
    result["pending_predecode_budget_leases"] =
        static_cast<std::int64_t>(
            feature.pending_predecode_budget_leases);
    result["request_concurrency_current"] =
        static_cast<std::int64_t>(
            feature.request_concurrency_current);
    result["request_concurrency_peak"] =
        static_cast<std::int64_t>(
            feature.request_concurrency_peak);
    result["hierarchical_range_requests_started"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_requests_started);
    result["hierarchical_range_requests_completed"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_requests_completed);
    result["hierarchical_range_requests_failed"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_requests_failed);
    result["hierarchical_range_stale_completions"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_stale_completions);
    result["hierarchical_range_concurrency_current"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_concurrency_current);
    result["hierarchical_range_concurrency_peak"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_concurrency_peak);
    result["hierarchical_range_bytes_current"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_bytes_current);
    result["hierarchical_range_bytes_peak"] =
        static_cast<std::int64_t>(
            feature.hierarchical_range_bytes_peak);
    result["hierarchical_active_chunks"] =
        static_cast<std::int64_t>(feature.hierarchical_active_chunks);
    result["hierarchical_active_splats"] =
        static_cast<std::int64_t>(feature.hierarchical_active_splats);
    result["hierarchical_refinement_plans"] =
        static_cast<std::int64_t>(feature.hierarchical_refinement_plans);
    result["hierarchical_swap_submissions"] =
        static_cast<std::int64_t>(feature.hierarchical_swap_submissions);
    result["hierarchical_swap_commits"] =
        static_cast<std::int64_t>(feature.hierarchical_swap_commits);
    result["hierarchical_swap_rollbacks"] =
        static_cast<std::int64_t>(feature.hierarchical_swap_rollbacks);
    result["hierarchical_pair_denials"] =
        static_cast<std::int64_t>(feature.hierarchical_pair_denials);
    result["hierarchical_refinement_budget_denials"] =
        static_cast<std::int64_t>(
            feature.hierarchical_refinement_budget_denials);
    result["hierarchical_pair_estimate_multiplier"] =
        feature.hierarchical_pair_estimate_multiplier;
    result["core_physical_gpu_peak_bytes"] =
        static_cast<std::int64_t>(
            feature.core_physical_gpu_peak_bytes);
    result["core_staging_peak_bytes"] =
        static_cast<std::int64_t>(
            feature.core_staging_peak_bytes);
    result["core_decoded_cpu_peak_bytes"] =
        static_cast<std::int64_t>(
            feature.core_decoded_cpu_peak_bytes);
    result["core_transition_peak_bytes"] =
        static_cast<std::int64_t>(
            feature.core_transition_peak_bytes);
    result["configured_device_gpu_bytes"] =
        static_cast<std::int64_t>(
            feature.configured_device_gpu_bytes);
    result["configured_device_staging_bytes"] =
        static_cast<std::int64_t>(
            feature.configured_device_staging_bytes);
    result["configured_world_decoded_bytes"] =
        static_cast<std::int64_t>(
            feature.configured_world_decoded_bytes);
    result["configured_world_transition_bytes"] =
        static_cast<std::int64_t>(
            feature.configured_world_transition_bytes);
    result["configured_view_workspace_bytes"] =
        static_cast<std::int64_t>(
            feature.configured_view_workspace_bytes);
    result["configured_cesium_cached_bytes"] =
        static_cast<std::int64_t>(
            feature.configured_cesium_cached_bytes);
    result["configured_simultaneous_tile_loads"] =
        static_cast<std::int64_t>(
            feature.configured_simultaneous_tile_loads);
    result["last_worker_prepare_us"] =
        static_cast<std::int64_t>(
            feature.last_worker_prepare_us);
    result["max_worker_prepare_us"] =
        static_cast<std::int64_t>(
            feature.max_worker_prepare_us);
    result["total_worker_prepare_us"] =
        static_cast<std::int64_t>(
            feature.total_worker_prepare_us);
    result["last_main_prepare_us"] =
        static_cast<std::int64_t>(
            feature.last_main_prepare_us);
    result["max_main_prepare_us"] =
        static_cast<std::int64_t>(
            feature.max_main_prepare_us);
    result["total_main_prepare_us"] =
        static_cast<std::int64_t>(
            feature.total_main_prepare_us);
    result["last_upload_completion_us"] =
        static_cast<std::int64_t>(
            feature.last_upload_completion_us);
    result["max_upload_completion_us"] =
        static_cast<std::int64_t>(
            feature.max_upload_completion_us);
    result["total_upload_completion_us"] =
        static_cast<std::int64_t>(
            feature.total_upload_completion_us);
    result["last_cleanup_us"] =
        static_cast<std::int64_t>(
            feature.last_cleanup_us);
    result["max_cleanup_us"] =
        static_cast<std::int64_t>(
            feature.max_cleanup_us);
    result["total_cleanup_us"] =
        static_cast<std::int64_t>(
            feature.total_cleanup_us);
    result["feature_contract_id"] =
        to_godot_string(feature.feature_contract_id);
    result["source_profile_id"] =
        to_godot_string(feature.source_profile);
    result["normalizer_profile_id"] =
        to_godot_string(feature.normalizer_profile);
    result["bridge_profile_id"] =
        to_godot_string(feature.bridge_profile);
    result["feature_tileset_generation"] =
        static_cast<std::int64_t>(
            feature.tileset_generation);
    result["selection_generation"] =
        static_cast<std::int64_t>(
            feature.selection_generation);
    result["root_request_count"] =
        static_cast<std::int64_t>(feature.root_requests);
    result["root_normalization_failure_count"] =
        static_cast<std::int64_t>(
            feature.root_normalization_failures);
    result["content_request_count"] =
        static_cast<std::int64_t>(
            feature.content_requests);
    result["content_io_started_count"] =
        static_cast<std::int64_t>(
            feature.content_io_started);
    result["successful_content_io_count"] =
        static_cast<std::int64_t>(
            feature.successful_content_io);
    result["rejected_before_io_count"] =
        static_cast<std::int64_t>(
            feature.rejected_before_io);
    result["duplicate_content_request_count"] =
        static_cast<std::int64_t>(
            feature.duplicate_content_requests);
    result["converter_invocation_count"] =
        static_cast<std::int64_t>(
            feature.converter_invocations);
    result["converter_success_count"] =
        static_cast<std::int64_t>(
            feature.converter_successes);
    result["approved_content"] =
        string_array(feature.approved_content);
    result["selected_g"] =
        string_array(feature.selected_content);
    result["prefetch_g"] =
        string_array(feature.prefetch_content);
    result["eligible_g"] =
        string_array(feature.eligible_content);
    result["requested_g"] =
        string_array(feature.requested_content);
    result["decoded_g"] =
        string_array(feature.decoded_content);
    result["ready_g"] =
        string_array(feature.ready_content);
    result["resident_g"] =
        string_array(feature.resident_content);
    result["retiring_g"] =
        string_array(feature.retiring_content);
    result["content_events"] =
        content_evidence_array(feature.content_evidence);
    return result;
}

void GDSpatialTileset3D::emit_stats_if_changed() {
    const godot::Dictionary current =
        get_streaming_stats();
    if (stats_equal(last_emitted_stats_, current)) {
        return;
    }
    last_emitted_stats_ = current.duplicate();
    emit_signal("streaming_stats_changed", current);
}

godot::Dictionary GDSpatialTileset3D::get_last_error() const {
    return last_error_.dictionary();
}

void GDSpatialTileset3D::set_state(
    const std::int64_t state) {
    if (streaming_state_ == state) {
        return;
    }
    const std::int64_t previous = streaming_state_;
    streaming_state_ = state;
    emit_signal(
        "streaming_state_changed",
        previous,
        streaming_state_,
        get_generation());
}

void GDSpatialTileset3D::report_error(
    const GDSpatialErrorCategory category,
    const char* code,
    const char* message,
    const bool retryable) {
    last_error_.set(
        category,
        code,
        message,
        retryable,
        generation_);
    emit_signal(
        "streaming_failed",
        last_error_.dictionary());
}

void GDSpatialTileset3D::drain_internal(
    const bool emit_unloaded_signal,
    const bool preserve_public_state) {
    set_process(false);
#if GDSPATIAL_WITH_GAUSSIAN
    const std::uint32_t gaussian_occlusion_render_owner_generation =
        gaussian_occlusion_render_owner_generation_;
    const bool gaussian_occlusion_render_drain_deferred =
        gaussian_occlusion_runtime_bridge_ != nullptr &&
        gaussian_occlusion_render_owner_generation != 0;
    if (gaussian_occlusion_render_drain_deferred) {
        // Close callback publication before Cesium starts releasing proxy
        // mappings. The registry retains the shared bridge/pool until the
        // actual render barrier and every asynchronous callback terminate.
        gaussian::begin_gaussian_occlusion_render_owner_shutdown(
            get_instance_id(),
            gaussian_occlusion_render_owner_generation);
        gaussian::request_gaussian_occlusion_render_owner_drain(
            get_instance_id(),
            gaussian_occlusion_render_owner_generation);
    } else if (gaussian_occlusion_runtime_bridge_) {
        // Registration should always establish a non-zero owner generation.
        // If that invariant was not reached, no registry entry owns these
        // resources, so retain the original synchronous shutdown behavior.
        gaussian_occlusion_runtime_bridge_->begin_shutdown();
        gaussian_occlusion_runtime_bridge_->confirm_render_thread_drain();
        (void)gaussian_occlusion_runtime_bridge_->finish_shutdown();
    }
    gaussian_occlusion_render_owner_generation_ = 0;
#endif
    if (tileset_) {
        const SpatialTilesetState internal_state =
            tileset_->snapshot().lifecycle.state;
        if (internal_state != SpatialTilesetState::unloaded &&
            internal_state != SpatialTilesetState::stopping) {
            (void)tileset_->begin_unload();
        }
        tileset_.reset();
    }
#if GDSPATIAL_WITH_GAUSSIAN
    if (gaussian_occlusion_runtime_bridge_) {
        gaussian_occlusion_runtime_bridge_.reset();
    }
    if (gaussian_occlusion_proxy_pool_) {
        if (!gaussian_occlusion_render_drain_deferred) {
            gaussian_occlusion_proxy_pool_->shutdown();
        }
        gaussian_occlusion_proxy_pool_.reset();
    }
    if (resolved_gaussian_occlusion_profile_valid_ &&
        resolved_gaussian_occlusion_profile_.policy.enabled) {
        resolved_gaussian_occlusion_profile_.snapshot["enabled"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "runtime_attached"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "cesium_enable_occlusion_culling"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "cesium_delay_refinement_for_occlusion"] = false;
        resolved_gaussian_occlusion_profile_.snapshot[
            "fallback_or_failure_reason"] = "tileset_unloaded";
    }
#endif
    if (GDSpatialGeoreference3D* georeference =
            active_georeference()) {
        georeference->note_tileset_unregistered(
            get_instance_id());
    }
    active_georeference_node_id_ = 0;
    composite_owner_id_ = 0;
    if (scene_lease_.acquired) {
        godot::StringName failure;
        if (!gdspatial_release_scene_lease(
                scene_lease_,
                failure)) {
            report_error(
                GDSpatialErrorCategory::internal_failure,
                "SCENE_LEASE_RELEASE_FAILED",
                "The rendering device and world lease could not be released.",
                true);
        }
    }
    root_ready_ = false;
    first_content_ready_ = false;
    first_content_failure_active_ = false;
    first_content_failure_code_ = godot::StringName();
    reported_replacement_budget_denials_ = 0;
    streaming_paused_ = false;
    quiescent_view_ids_.clear();
    last_emitted_stats_.clear();
#if GDSPATIAL_WITH_GAUSSIAN
    if (gaussian_occlusion_profile_runtime_use_active_) {
        gaussian_occlusion_profile_->end_runtime_use();
        gaussian_occlusion_profile_runtime_use_active_ = false;
    }
#endif
    if (!preserve_public_state) {
        set_state(UNLOADED);
        if (emit_unloaded_signal) {
            emit_signal("unloaded", get_generation());
        }
    }
}

void GDSpatialTileset3D::force_shutdown_from_georeference() {
    if (streaming_state_ != UNLOADED &&
        generation_ !=
            std::numeric_limits<std::uint64_t>::max()) {
        ++generation_;
    }
    drain_internal(false);
}

void GDSpatialTileset3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_source_uri", "value"),
        &GDSpatialTileset3D::set_source_uri);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_source_uri"),
        &GDSpatialTileset3D::get_source_uri);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_georeference_path", "value"),
        &GDSpatialTileset3D::set_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_georeference_path"),
        &GDSpatialTileset3D::get_georeference_path);
#if GDSPATIAL_WITH_GAUSSIAN
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "set_gaussian_streaming_profile",
            "value"),
        &GDSpatialTileset3D::set_gaussian_streaming_profile);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_gaussian_streaming_profile"),
        &GDSpatialTileset3D::get_gaussian_streaming_profile);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "set_gaussian_occlusion_profile",
            "value"),
        &GDSpatialTileset3D::set_gaussian_occlusion_profile);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_gaussian_occlusion_profile"),
        &GDSpatialTileset3D::get_gaussian_occlusion_profile);
#endif
    godot::ClassDB::bind_method(
        godot::D_METHOD("request_load"),
        &GDSpatialTileset3D::request_load);
    godot::ClassDB::bind_method(
        godot::D_METHOD("pause_streaming"),
        &GDSpatialTileset3D::pause_streaming);
    godot::ClassDB::bind_method(
        godot::D_METHOD("resume_streaming"),
        &GDSpatialTileset3D::resume_streaming);
    godot::ClassDB::bind_method(
        godot::D_METHOD("unload"),
        &GDSpatialTileset3D::unload);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_streaming_state"),
        &GDSpatialTileset3D::get_streaming_state);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_generation"),
        &GDSpatialTileset3D::get_generation);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_root_ready"),
        &GDSpatialTileset3D::is_root_ready);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_first_content_ready"),
        &GDSpatialTileset3D::is_first_content_ready);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_streaming_paused"),
        &GDSpatialTileset3D::is_streaming_paused);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_streaming_stats"),
        &GDSpatialTileset3D::get_streaming_stats);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_last_error"),
        &GDSpatialTileset3D::get_last_error);

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::STRING,
            "source_uri"),
        "set_source_uri",
        "get_source_uri");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::NODE_PATH,
            "georeference_path",
            godot::PROPERTY_HINT_NODE_PATH_VALID_TYPES,
            "GDSpatialGeoreference3D"),
        "set_georeference_path",
        "get_georeference_path");
#if GDSPATIAL_WITH_GAUSSIAN
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::OBJECT,
            "gaussian_streaming_profile",
            godot::PROPERTY_HINT_RESOURCE_TYPE,
            "GDSpatialGaussianStreamingProfile"),
        "set_gaussian_streaming_profile",
        "get_gaussian_streaming_profile");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::OBJECT,
            "gaussian_occlusion_profile",
            godot::PROPERTY_HINT_RESOURCE_TYPE,
            "GDSpatialGaussianOcclusionProfile"),
        "set_gaussian_occlusion_profile",
        "get_gaussian_occlusion_profile");
#endif
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "streaming_state",
            godot::PROPERTY_HINT_ENUM,
            "UNLOADED,LOADING_ROOT,STREAMING,STOPPING,FAILED",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "get_streaming_state");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "get_generation");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "root_ready",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "is_root_ready");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "first_content_ready",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "is_first_content_ready");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "streaming_paused",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "is_streaming_paused");

    ADD_SIGNAL(godot::MethodInfo(
        "streaming_state_changed",
        godot::PropertyInfo(
            godot::Variant::INT,
            "previous_state"),
        godot::PropertyInfo(
            godot::Variant::INT,
            "current_state"),
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "streaming_paused_changed",
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "paused"),
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "root_ready",
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "first_content_ready",
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "view_quiescent",
        godot::PropertyInfo(
            godot::Variant::NODE_PATH,
            "view_path"),
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "streaming_stats_changed",
        godot::PropertyInfo(
            godot::Variant::DICTIONARY,
            "stats")));
    ADD_SIGNAL(godot::MethodInfo(
        "streaming_failed",
        godot::PropertyInfo(
            godot::Variant::DICTIONARY,
            "error")));
    ADD_SIGNAL(godot::MethodInfo(
        "unloaded",
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));

    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        "StreamingState",
        "UNLOADED",
        UNLOADED);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        "StreamingState",
        "LOADING_ROOT",
        LOADING_ROOT);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        "StreamingState",
        "STREAMING",
        STREAMING);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        "StreamingState",
        "STOPPING",
        STOPPING);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        "StreamingState",
        "FAILED",
        FAILED);
    gdspatial_bind_error_category_constants(
        get_class_static());
}

} // namespace gdspatial::api
