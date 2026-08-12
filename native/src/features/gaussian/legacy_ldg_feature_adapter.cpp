#include "features/feature_factories.h"

#include "features/gaussian/hierarchical_range_limiter.h"
#include "features/gaussian/legacy_ldg_page_ready_frontier.h"
#include "features/gaussian/legacy_ldg_publication_groups.h"

#include <gdspatial/core/spatial_feature_prepare_adapter.h>
#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/gaussian/gaussian_occlusion_policy.h>
#include <gdspatial/gaussian/hierarchical_gaussian_chunk_contract.h>
#include <gdspatial/gaussian/hierarchical_gaussian_cut_scheduler.h>
#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>
#include <gdspatial/gaussian/legacy_ldg_feature_route.h>
#include <gdspatial/gaussian/legacy_ldg_gaussian_payload.h>
#include <gdspatial/gaussian/legacy_ldg_godot_bridge.h>
#include <gdspatial/gaussian/legacy_ldg_ply_converter.h>
#include <gdspatial/gaussian/legacy_ldg_content_identity.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <Cesium3DTilesSelection/TilesetOptions.h>
#include <Cesium3DTilesSelection/ViewUpdateResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/SharedFuture.h>
#include <CesiumGltf/Model.h>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <picosha2.h>

#include <glm/ext/matrix_transform.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gdspatial {
namespace {

constexpr std::string_view manager_script =
    "res://addons/gdgs/runtime/render/gaussian_render_manager.gd";
constexpr std::string_view manager_name =
    "_GdgsGaussianRenderManager";
constexpr std::string_view manager_group =
    "_gdspatial_gaussian_render_manager";
constexpr std::uint8_t hierarchical_maximum_range_attempts = 3;
constexpr std::uint32_t hierarchical_candidate_upload_timeout_refreshes = 300;

#ifdef GDSPATIAL_RES_TEST_HOOKS
[[nodiscard]] std::optional<std::string> test_environment_value(
    const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return std::nullopt;
    }
#ifdef _WIN32
    char* raw_value = nullptr;
    std::size_t raw_size = 0;
    if (_dupenv_s(&raw_value, &raw_size, name) != 0 ||
        raw_value == nullptr) {
        std::free(raw_value);
        return std::nullopt;
    }
    std::string value(raw_value);
    std::free(raw_value);
#else
    const char* const raw_value = std::getenv(name);
    if (raw_value == nullptr) {
        return std::nullopt;
    }
    std::string value(raw_value);
#endif
    return value;
}
#endif

using GaussianBudgetLease =
    gaussian::LegacyLdgBudgetLease;
using HierarchicalRangeLimiter =
    gaussian::HierarchicalRangeLimiter;

// One v2 PARENT_COVERED_GROUPS per-group transition_delta reservation.
// The lease holds the retiring cover ancestor's overlap through the same
// device-wide budget aggregate the v1 whole-set lease uses; it releases
// after the renderer confirms the group's committed transition (or at
// shutdown). `cover_tag` deduplicates repeat reservations for the same
// branch while an earlier lease is still awaiting its terminal record.
struct GroupTransitionLease final {
    GaussianBudgetLease lease;
    SpatialGeneration selection_generation = 0;
    SpatialContentOwnerTag cover_tag;
};

// v2 PARENT_COVERED_GROUPS per-group diagnostic state reported through the
// feature snapshot (design decision 5). Identity is the cover ancestor's
// Core tag; a committed group stays listed until its cover ancestor
// retires so admission, commit, failure and retirement remain observable.
// Retained cover ancestors are never relabeled as Cesium-selected content.
struct GroupPublicationDiagnostic final {
    SpatialContentOwnerTag cover_tag;
    std::vector<SpatialContentOwnerTag> member_tags;
    std::vector<SpatialContentOwnerTag> ready_member_tags;
    SpatialGeneration selection_generation = 0;
    SpatialGeneration commit_generation = 0;
    bool admitted = false;
    bool failed = false;
    bool retired = false;
};

// One-line machine-readable summary of a coverage group for the feature
// snapshot's publication_groups list (task 4.3).
[[nodiscard]] inline std::string group_diagnostic_summary(
    const GroupPublicationDiagnostic& entry) {
    auto tag_text = [](const SpatialContentOwnerTag& tag) {
        return std::to_string(tag.tileset_owner_id) + ":" +
            std::to_string(tag.adapter_owner_id) + ":" +
            std::to_string(tag.content_id);
    };
    std::string text =
        "cover=" + tag_text(entry.cover_tag) +
        " members=" +
        std::to_string(entry.member_tags.size()) +
        " ready=" +
        std::to_string(entry.ready_member_tags.size()) +
        " admitted=" + (entry.admitted ? "1" : "0") +
        " commit_g=" +
        std::to_string(entry.commit_generation) +
        " failed=" + (entry.failed ? "1" : "0") +
        " retired=" + (entry.retired ? "1" : "0");
    return text;
}

struct GaussianResource final {
    SpatialContentOwnerTag tag;
    SpatialTilesetWorkTicket work_ticket;
    gaussian::LegacyLdgGaussianPayload payload;
    std::shared_ptr<const gaussian::GaussianPageDescriptor>
        page_descriptor;
    std::shared_ptr<const gaussian::GaussianPageDescriptor>
        enhancement_page_descriptor;
    godot::Ref<gaussian::LegacyLdgGaussianResource>
        godot_resource;
    std::vector<GaussianBudgetLease> budget_leases;
    std::shared_ptr<SpatialFeatureContentEvidence> evidence;
    glm::dmat4 tile_transform{1.0};
    std::string source_uri;
    std::string converter_content_identity;
    std::string content_identity;
    std::string resident_identity_prefix;
    std::string resident_base_identity;
    std::optional<gaussian::HierarchicalGaussianContent>
        hierarchical_content;
    std::string hierarchical_payload_uri;
    std::shared_ptr<CesiumAsync::AsyncSystem>
        hierarchical_async_system;
    std::vector<std::array<
        std::optional<CesiumAsync::SharedFuture<void>>, 5>>
        hierarchical_range_futures;
    std::vector<std::array<
        std::shared_ptr<CesiumAsync::IAssetRequest>, 5>>
        hierarchical_range_requests;
    std::vector<std::array<std::uint8_t, 5>>
        hierarchical_range_states;
    std::vector<std::array<std::uint8_t, 5>>
        hierarchical_range_retry_counts;
    std::vector<std::uint32_t> hierarchical_active_lods;
    std::vector<std::uint32_t> hierarchical_target_lods;
    std::vector<std::uint32_t> hierarchical_starvation_ages;
    std::vector<std::uint32_t> hierarchical_build_lods;
    std::optional<CesiumAsync::SharedFuture<void>>
        hierarchical_build_future;
    gaussian::LegacyLdgGaussianPayload
        hierarchical_built_candidate_payload;
    std::shared_ptr<const gaussian::GaussianPageDescriptor>
        hierarchical_built_candidate_descriptor;
    std::string hierarchical_built_candidate_identity;
    gaussian::LegacyLdgGaussianPayload hierarchical_previous_payload;
    std::shared_ptr<const gaussian::GaussianPageDescriptor>
        hierarchical_previous_page_descriptor;
    godot::Ref<gaussian::LegacyLdgGaussianResource>
        hierarchical_previous_godot_resource;
    godot::Transform3D hierarchical_previous_transform;
    std::string hierarchical_previous_resident_identity;
    std::string hierarchical_candidate_resident_identity;
    mutable std::mutex hierarchical_mutex;
    std::chrono::steady_clock::time_point worker_started;
    std::chrono::steady_clock::time_point upload_submitted_at;
    std::chrono::steady_clock::time_point retirement_started_at;
    std::uint64_t node_id = 0;
    std::uint64_t manager_id = 0;
    std::uint64_t last_georeference_generation = 0;
    std::uint64_t last_origin_rebase_generation = 0;
    SpatialGeneration selection_attempt_generation = 0;
    SpatialGeneration renderer_selection_generation = 0;
    std::uint64_t worker_prepare_us = 0;
    std::uint64_t main_prepare_us = 0;
    // Core issues this serial immediately before the main-thread claim.
    // A worker-only payload retained by Cesium's CPU cache deliberately has
    // no Core ticket or work-ledger entry.
    std::uint64_t ticket_claim_serial = 0;
    Cesium3DTilesSelection::Tile* owning_tile = nullptr;
    bool main_prepared = false;
    bool ticket_claimed = false;
    bool ticket_released = false;
    bool manager_registered = false;
    bool gpu_ready = false;
    bool work_completed = false;
    bool selected = false;
    bool cesium_main_callback_observed = false;
    bool retirement_started = false;
    bool deferred_renderer_release = false;
    bool hierarchical_v4 = false;
    bool hierarchical_coarse_pending = false;
    bool hierarchical_coarse_ready = false;
    bool hierarchical_coarse_failed = false;
    std::uint32_t hierarchical_coarse_completed = 0;
    std::uint64_t hierarchical_target_camera_generation = 0;
    std::vector<std::pair<std::string, std::uint64_t>>
        hierarchical_candidate_view_baselines;
    std::uint64_t hierarchical_last_denied_camera_generation = 0;
    std::uint64_t hierarchical_last_denied_pair_capacity = 0;
    std::vector<std::uint32_t> hierarchical_last_denied_lods;
    std::uint32_t hierarchical_candidate_expected_view_count = 0;
    std::uint32_t hierarchical_candidate_wait_refreshes = 0;
    std::size_t hierarchical_candidate_budget_lease_baseline =
        std::numeric_limits<std::size_t>::max();
    bool hierarchical_refinement_pending = false;
    bool hierarchical_build_pending = false;
    bool hierarchical_build_ready = false;
    bool hierarchical_build_failed = false;
    bool hierarchical_swap_submitted = false;
    bool hierarchical_candidate_upload_ready = false;
    bool hierarchical_terminal_range_failure = false;
    std::atomic_bool hierarchical_cancelled{false};
};

struct GaussianHandle final {
    std::shared_ptr<GaussianResource> resource;
};

[[nodiscard]] float compact_float_le(
    const std::byte* source) noexcept;
void write_compact_float_le(
    std::byte* destination,
    float value) noexcept;
[[nodiscard]] std::string sha256_bytes(
    std::span<const std::byte> bytes);

struct HierarchicalPageBuildResult final {
    gaussian::LegacyLdgGaussianPayload payload;
    std::shared_ptr<const gaussian::GaussianPageDescriptor> descriptor;
    std::string resident_identity;
};

[[nodiscard]] std::optional<HierarchicalPageBuildResult>
build_hierarchical_active_page(
    const GaussianResource& resource,
    std::span<const std::uint32_t> active_lods) {
    if (!resource.hierarchical_content ||
        resource.hierarchical_range_requests.size() !=
            resource.hierarchical_content->chunks.size() ||
        active_lods.size() !=
            resource.hierarchical_content->chunks.size()) {
        return std::nullopt;
    }
    const auto& chunks = resource.hierarchical_content->chunks;
    std::uint64_t point_count = 0;
    std::uint64_t total_bytes = 0;
    std::array<double, 3> position_sum{};
    for (std::size_t index = 0; index < chunks.size(); ++index) {
        const std::uint32_t active_lod =
            active_lods[index];
        if (active_lod >= chunks[index].lods.size()) {
            return std::nullopt;
        }
        std::uint64_t chunk_bytes = 0;
        std::uint64_t chunk_points = 0;
        for (std::uint32_t level = 0; level <= active_lod; ++level) {
            const auto& request =
                resource.hierarchical_range_requests[index][level];
            const auto& lod = chunks[index].lods[level];
            if (!request || !request->response() ||
                request->response()->statusCode() != 206 ||
                request->response()->data().size() != lod.length ||
                lod.length %
                        gaussian::hierarchical_chunk_payload_record_bytes !=
                    0 ||
                lod.length /
                        gaussian::hierarchical_chunk_payload_record_bytes !=
                    lod.delta_count ||
                chunk_bytes >
                    std::numeric_limits<std::uint64_t>::max() - lod.length ||
                chunk_points >
                    std::numeric_limits<std::uint64_t>::max() -
                        lod.delta_count) {
                return std::nullopt;
            }
            chunk_bytes += lod.length;
            chunk_points += lod.delta_count;
            const std::span<const std::byte> data =
                request->response()->data();
            for (std::size_t offset = 0;
                 offset < data.size();
                 offset += gaussian::
                     hierarchical_chunk_payload_record_bytes) {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const float local = compact_float_le(
                        data.data() + offset + axis * sizeof(float));
                    if (!std::isfinite(local)) {
                        return std::nullopt;
                    }
                    position_sum[axis] +=
                        static_cast<double>(local) +
                        chunks[index].source_center[axis];
                }
            }
        }
        if (chunk_points !=
                chunks[index].lods[active_lod].cumulative_count ||
            chunk_bytes !=
                static_cast<std::uint64_t>(chunk_points) *
                    gaussian::hierarchical_chunk_payload_record_bytes ||
            total_bytes >
                std::numeric_limits<std::uint64_t>::max() - chunk_bytes ||
            point_count >
                std::numeric_limits<std::uint64_t>::max() - chunk_points) {
            return std::nullopt;
        }
        total_bytes += chunk_bytes;
        point_count += chunk_points;
    }
    if (point_count == 0 ||
        total_bytes != point_count *
                gaussian::hierarchical_chunk_payload_record_bytes ||
        total_bytes > gaussian::legacy_ldg_maximum_page_bytes) {
        return std::nullopt;
    }

    std::array<double, 3> source_center{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        source_center[axis] =
            position_sum[axis] / static_cast<double>(point_count);
        if (!std::isfinite(source_center[axis])) {
            return std::nullopt;
        }
    }
    std::vector<std::byte> compact_bytes;
    try {
        compact_bytes.reserve(static_cast<std::size_t>(total_bytes));
        for (std::size_t index = 0; index < chunks.size(); ++index) {
            for (std::uint32_t level = 0;
                 level <= active_lods[index];
                 ++level) {
                const std::span<const std::byte> data =
                    resource.hierarchical_range_requests[index][level]
                        ->response()->data();
                compact_bytes.insert(
                    compact_bytes.end(), data.begin(), data.end());
            }
        }
    } catch (...) {
        return std::nullopt;
    }

    std::size_t record_base = 0;
    for (std::size_t index = 0; index < chunks.size(); ++index) {
        const auto& chunk = chunks[index];
        const std::uint64_t records = chunk.lods[
            active_lods[index]].cumulative_count;
        for (std::uint64_t record = 0; record < records; ++record) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                std::byte* value = compact_bytes.data() +
                    record_base + axis * sizeof(float);
                const double rebased =
                    static_cast<double>(compact_float_le(value)) +
                    chunk.source_center[axis] - source_center[axis];
                if (!std::isfinite(rebased) ||
                    std::abs(rebased) >
                        std::numeric_limits<float>::max()) {
                    return std::nullopt;
                }
                write_compact_float_le(
                    value,
                    static_cast<float>(rebased));
            }
            record_base += gaussian::
                hierarchical_chunk_payload_record_bytes;
        }
    }
    if (record_base != compact_bytes.size()) {
        return std::nullopt;
    }

    std::array<double, 3> aabb_min{
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
    };
    std::array<double, 3> aabb_max{
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
    };
    for (const auto& chunk : chunks) {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            aabb_min[axis] = std::min(
                aabb_min[axis],
                chunk.world_aabb_min[axis] - source_center[axis]);
            aabb_max[axis] = std::max(
                aabb_max[axis],
                chunk.world_aabb_max[axis] - source_center[axis]);
        }
    }
    const std::string content_hash = sha256_bytes(compact_bytes);
    const std::string page_identity =
        resource.content_identity + "-" + content_hash;
    try {
        auto page_payload =
            std::make_shared<gaussian::GaussianPagePayload>(
                page_identity,
                std::move(compact_bytes));
        gaussian::GaussianPageDescriptorInput input;
        input.schema_version =
            gaussian::gaussian_page_descriptor_schema_version;
        input.content_identity = page_identity;
        input.content_hash = content_hash;
        input.layout_version =
            gaussian::gaussian_page_layout_compact_base_v1;
        input.shader_version =
            gaussian::gaussian_page_shader_compact_v1;
        input.sh_degree = 0;
        input.point_count = point_count;
        input.aabb_min = aabb_min;
        input.aabb_max = aabb_max;
        input.coordinate_space =
            gaussian::GaussianPageCoordinateSpace::model_local_meters;
        input.payload = std::move(page_payload);
        gaussian::GaussianPageDescriptorBuildResult built =
            gaussian::make_gaussian_page_descriptor(input);
        if (!built.accepted()) {
            return std::nullopt;
        }
        HierarchicalPageBuildResult result;
        result.payload.point_count = point_count;
        result.payload.canonical_sha256 = content_hash;
        result.payload.source_center = source_center;
        result.payload.aabb_min = aabb_min;
        result.payload.aabb_max = aabb_max;
        result.payload.sh_degree = 0;
        result.payload.layout =
            gaussian::LegacyLdgGaussianPayloadLayout::compact_v3;
        result.descriptor = std::move(built.descriptor);
        result.resident_identity = page_identity;
        return result;
    } catch (...) {
        return std::nullopt;
    }
}

enum class LoadTermination final : std::uint8_t {
    failed,
    cancelled,
    budget_denied,
};

void release_reserved_ticket(
    const SpatialFeaturePrepareContext& context,
    const SpatialContentOwnerTag& tag,
    std::uint64_t claim_serial) noexcept {
    if (context.selected_set_adapter == nullptr ||
        !tag.valid() || claim_serial == 0) {
        return;
    }
    try {
        (void)context.selected_set_adapter->
            release_reserved_content(tag, claim_serial);
    } catch (...) {
        // The adapter owns the terminal ticket state. This callback must not
        // let an exception escape Cesium's cancellation/free boundary.
    }
}

void release_unclaimed_ticket(
    const SpatialFeaturePrepareContext& context,
    GaussianResource& resource) noexcept {
    if (resource.ticket_claimed || resource.ticket_released) {
        return;
    }
    // Mark before delegating so every pre-claim failure/cancellation path
    // makes at most one Core release attempt for this resource.
    resource.ticket_released = true;
    release_reserved_ticket(
        context,
        resource.tag,
        resource.ticket_claim_serial);
}

class PredecodeBudgetGuard final {
public:
    PredecodeBudgetGuard(
        std::shared_ptr<
            gaussian::LegacyLdgNormalizingAssetAccessor> accessor,
        std::string_view converter_content_identity) noexcept
        : accessor_(std::move(accessor)),
          converter_content_identity_(
              converter_content_identity) {}

    ~PredecodeBudgetGuard() {
        if (active_ && accessor_) {
            accessor_->release_predecode_budget(
                converter_content_identity_);
        }
    }

    void disarm() noexcept {
        active_ = false;
    }

private:
    std::shared_ptr<
        gaussian::LegacyLdgNormalizingAssetAccessor> accessor_;
    std::string_view converter_content_identity_;
    bool active_ = true;
};

[[nodiscard]] std::uint64_t elapsed_us(
    std::chrono::steady_clock::time_point started) noexcept {
    if (started.time_since_epoch().count() == 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(
        std::max<std::int64_t>(
            0,
            std::chrono::duration_cast<
                std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started)
                .count()));
}

void record_timing(
    std::uint64_t value,
    std::uint64_t& last,
    std::uint64_t& maximum,
    std::uint64_t& total) noexcept {
    last = value;
    maximum = std::max(maximum, value);
    total = value >
            std::numeric_limits<std::uint64_t>::max() - total
        ? std::numeric_limits<std::uint64_t>::max()
        : total + value;
}

void add_saturated(
    std::uint64_t& destination,
    std::uint64_t value) noexcept {
    destination =
        value >
            std::numeric_limits<std::uint64_t>::max() -
                destination
        ? std::numeric_limits<std::uint64_t>::max()
        : destination + value;
}

[[nodiscard]] float compact_float_le(
    const std::byte* source) noexcept {
    const std::uint32_t bits =
        static_cast<std::uint32_t>(
            std::to_integer<std::uint8_t>(source[0])) |
        (static_cast<std::uint32_t>(
             std::to_integer<std::uint8_t>(source[1])) << 8U) |
        (static_cast<std::uint32_t>(
             std::to_integer<std::uint8_t>(source[2])) << 16U) |
        (static_cast<std::uint32_t>(
             std::to_integer<std::uint8_t>(source[3])) << 24U);
    return std::bit_cast<float>(bits);
}

void write_compact_float_le(
    std::byte* destination,
    float value) noexcept {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    destination[0] = static_cast<std::byte>(bits & 0xffU);
    destination[1] =
        static_cast<std::byte>((bits >> 8U) & 0xffU);
    destination[2] =
        static_cast<std::byte>((bits >> 16U) & 0xffU);
    destination[3] =
        static_cast<std::byte>((bits >> 24U) & 0xffU);
}

[[nodiscard]] std::string sha256_bytes(
    std::span<const std::byte> bytes) {
    const char* first =
        reinterpret_cast<const char*>(bytes.data());
    return picosha2::hash256_hex_string(
        first,
        first + bytes.size());
}

[[nodiscard]] std::string redacted_uri(
    std::string_view uri) {
    return std::string(uri.substr(0, uri.find_first_of("?#")));
}

[[nodiscard]] godot::String godot_string(
    std::string_view value) {
    return godot::String::utf8(
        value.data(),
        static_cast<std::int64_t>(value.size()));
}

[[nodiscard]] SpatialMatrix4d matrix_values(
    const glm::dmat4& matrix) noexcept {
    SpatialMatrix4d output{};
    for (glm::length_t column = 0; column < 4; ++column) {
        for (glm::length_t row = 0; row < 4; ++row) {
            output[
                static_cast<std::size_t>(
                    column * 4 + row)] =
                matrix[column][row];
        }
    }
    return output;
}

[[nodiscard]] bool finite_transform(
    const SpatialMatrix4d& matrix) noexcept {
    return std::ranges::all_of(
        matrix,
        [](double value) {
            return std::isfinite(value) &&
                std::abs(value) <=
                static_cast<double>(
                    std::numeric_limits<float>::max());
        });
}

[[nodiscard]] std::optional<godot::Transform3D>
compose_transform(
    const GaussianResource& resource,
    const gaussian::LegacyLdgGaussianPayload& payload,
    SpatialGeoreference& georeference,
    SpatialGeoreferenceSnapshot& snapshot) {
    const glm::dmat4 centered =
        glm::translate(
            resource.tile_transform,
            glm::dvec3{
                payload.source_center[0],
                payload.source_center[1],
                payload.source_center[2],
            });
    const SpatialResolvedContentTransform resolved{
        matrix_values(centered),
        resource.tag.content_generation,
        1,
        1,
        0,
        0,
    };
    const SpatialComposedWorldTransform composed =
        georeference.compose_resolved_content(resolved);
    if (composed.result != SpatialGeoreferenceResult::accepted ||
        !finite_transform(composed.content_to_world) ||
        composed.trace.tile_transform_applications != 1 ||
        composed.trace.content_transform_applications != 1 ||
        composed.trace.rtc_transform_applications != 0 ||
        composed.trace.georeference_applications != 1 ||
        composed.trace.georeference_to_world_applications != 1 ||
        !composed.trace.feature_geospatial_transform_complete) {
        return std::nullopt;
    }
    snapshot = georeference.snapshot();
    const auto value =
        [&composed](std::size_t column, std::size_t row) {
            return composed.content_to_world[
                column * 4 + row];
        };
    return godot::Transform3D{
        godot::Basis{
            godot::Vector3{
                static_cast<godot::real_t>(value(0, 0)),
                static_cast<godot::real_t>(value(0, 1)),
                static_cast<godot::real_t>(value(0, 2))},
            godot::Vector3{
                static_cast<godot::real_t>(value(1, 0)),
                static_cast<godot::real_t>(value(1, 1)),
                static_cast<godot::real_t>(value(1, 2))},
            godot::Vector3{
                static_cast<godot::real_t>(value(2, 0)),
                static_cast<godot::real_t>(value(2, 1)),
                static_cast<godot::real_t>(value(2, 2))}},
        godot::Vector3{
            static_cast<godot::real_t>(value(3, 0)),
            static_cast<godot::real_t>(value(3, 1)),
            static_cast<godot::real_t>(value(3, 2))},
    };
}

[[nodiscard]] std::optional<godot::Transform3D>
compose_transform(
    const GaussianResource& resource,
    SpatialGeoreference& georeference,
    SpatialGeoreferenceSnapshot& snapshot) {
    return compose_transform(
        resource,
        resource.payload,
        georeference,
        snapshot);
}

[[nodiscard]] godot::Node* object_node(
    std::uint64_t id) noexcept {
    return id == 0
        ? nullptr
        : godot::Object::cast_to<godot::Node>(
              godot::ObjectDB::get_instance(id));
}

[[nodiscard]] gaussian::LegacyLdgGaussianReference3D*
reference_node(std::uint64_t id) noexcept {
    return id == 0
        ? nullptr
        : godot::Object::cast_to<
              gaussian::LegacyLdgGaussianReference3D>(
              godot::ObjectDB::get_instance(id));
}

[[nodiscard]] godot::Node* ensure_manager(
    godot::Node& tileset_node) {
    godot::SceneTree* tree = tileset_node.get_tree();
    if (tree == nullptr || tree->get_root() == nullptr) {
        return nullptr;
    }
    if (godot::Node* grouped =
            tree->get_first_node_in_group(
                godot::StringName(
                    godot_string(manager_group)));
        grouped != nullptr) {
        return grouped;
    }
    godot::Node* root = tree->get_root();
    if (root == nullptr) {
        return nullptr;
    }
    if (godot::Node* named =
            root->get_node_or_null(
                godot::NodePath(
                    godot_string(manager_name)));
        named != nullptr) {
        return named;
    }
    godot::ResourceLoader* loader =
        godot::ResourceLoader::get_singleton();
    if (loader == nullptr) {
        return nullptr;
    }
    const godot::Ref<godot::Resource> loaded =
        loader->load(
            godot_string(manager_script),
            "Script");
    const godot::Ref<godot::Script> script = loaded;
    if (script.is_null() || !script->can_instantiate()) {
        return nullptr;
    }
    const godot::Variant created = script->call("new");
    godot::Object* object = created;
    godot::Node* manager =
        godot::Object::cast_to<godot::Node>(object);
    if (manager == nullptr) {
        if (object != nullptr) {
            object->call("free");
        }
        return nullptr;
    }
    manager->set_name(godot_string(manager_name));
    root->add_child(manager);
    return manager->is_inside_tree() ? manager : nullptr;
}

[[nodiscard]] bool set_paged_mode(
    godot::Node& manager) {
    if (!manager.has_method("set_renderer_mode") ||
        !manager.has_method("register_splat_node") ||
        !manager.has_method("unregister_splat_node") ||
        !manager.has_method("mark_transform_dirty") ||
        !manager.has_method("mark_selection_dirty") ||
        !manager.has_method("record_cesium_frontier_snapshot") ||
        !manager.has_method("advance_cesium_frontier_generation") ||
        !manager.has_method("get_residency_snapshot")) {
        return false;
    }
    const godot::Variant result =
        manager.call(
            "set_renderer_mode",
            godot::String("paged"));
    return result.get_type() == godot::Variant::INT &&
        static_cast<std::int64_t>(result) ==
            static_cast<std::int64_t>(godot::OK);
}

[[nodiscard]] godot::Dictionary renderer_profile_dictionary(
    const SpatialGaussianRuntimeProfile& profile) {
    godot::Array page_classes;
    for (std::uint32_t index = 0;
         index < profile.page_size_class_count;
         ++index) {
        page_classes.push_back(
            static_cast<std::int64_t>(
                profile.page_size_classes_bytes[index]));
    }
    godot::Dictionary result;
    result["profile_identity"] =
        godot_string(profile.profile_identity);
    result["total_device_budget_bytes"] =
        static_cast<std::int64_t>(
            profile.total_device_budget_bytes);
    result["resident_bytes"] =
        static_cast<std::int64_t>(profile.resident_bytes);
    result["staging_bytes"] =
        static_cast<std::int64_t>(profile.staging_bytes);
    result["upload_bytes_per_frame"] =
        static_cast<std::int64_t>(
            profile.upload_bytes_per_frame);
    result["overlap_pairs_per_view"] =
        static_cast<std::int64_t>(
            profile.overlap_pairs_per_view);
    result["sort_workspace_bytes_per_view"] =
        static_cast<std::int64_t>(
            profile.sort_workspace_bytes_per_view);
    result["incremental_transition_workspace_bytes_per_view"] =
        static_cast<std::int64_t>(
            profile
                .incremental_transition_workspace_bytes_per_view);
    result["transition_reserve_limit_bytes"] =
        static_cast<std::int64_t>(
            profile.transition_reserve_limit_bytes);
    result["quarantined_bytes"] =
        static_cast<std::int64_t>(
            profile.quarantined_bytes);
    result["maximum_page_bytes"] =
        static_cast<std::int64_t>(
            profile.maximum_page_bytes);
    result["maximum_active_views"] =
        static_cast<std::int64_t>(
            profile.maximum_active_views);
    result["maximum_pending_uploads"] =
        static_cast<std::int64_t>(
            profile.maximum_pending_uploads);
    result["allocation_alignment_bytes"] =
        static_cast<std::int64_t>(
            profile.allocation_alignment_bytes);
    result["page_size_classes_bytes"] = page_classes;
    result["external_fragmentation_ratio_limit_scaled"] =
        static_cast<std::int64_t>(
            profile
                .external_fragmentation_ratio_limit_scaled);
    godot::Dictionary v2_policy;
    v2_policy["hole_tolerant_initial_publication"] =
        profile.profile_identity ==
            "gdspatial.gaussian.streaming_profile.v2" &&
        !profile.forbid_holes &&
        profile.publication_policy ==
            SpatialGaussianRuntimeProfile::
                publication_policy_parent_covered_groups;
    result["v2_policy"] = v2_policy;
    if (profile.profile_identity ==
            "gdspatial.gaussian.streaming_profile.v3" ||
        profile.profile_identity ==
            "gdspatial.gaussian.streaming_profile.v4") {
        godot::Dictionary v3_policy;
        v3_policy["publication_policy"] = "PAGE_READY_FRONTIER";
        v3_policy["interactive_maximum_screen_space_error"] =
            profile.interactive_maximum_screen_space_error;
        v3_policy["settled_maximum_screen_space_error"] =
            profile.maximum_screen_space_error;
        v3_policy["quality_settle_delay_seconds"] =
            profile.quality_settle_delay_seconds;
        v3_policy["interactive_render_scale"] =
            profile.interactive_render_scale;
        v3_policy["settled_render_scale"] =
            profile.internal_render_scale;
        v3_policy["page_upload_slice_bytes"] =
            static_cast<std::int64_t>(profile.page_upload_slice_bytes);
        v3_policy["loading_descendant_limit"] =
            static_cast<std::int64_t>(profile.loading_descendant_limit);
        v3_policy["enable_interactive_enhancement"] =
            profile.enable_interactive_enhancement;
        v3_policy["base_layout_identity"] =
            "gdspatial.gaussian.base.f32x16.v1";
        v3_policy["enhancement_layout_identity"] =
            "gdspatial.gaussian.enhancement.sh_rest_f32.v1";
        v3_policy["compositor_identity"] =
            "gdspatial.gaussian.compositor.page_tile_kway.v1";
        v3_policy["compositor_tile_size"] = 16;
        v3_policy["compositor_maximum_pages_per_tile"] = 32;
        v3_policy["compositor_maximum_pairs_per_tile"] = 8192;
        v3_policy["compositor_maximum_pairs_per_view"] = 8'388'608;
        result["v3_policy"] = v3_policy;
    }
    if (profile.profile_identity ==
        "gdspatial.gaussian.streaming_profile.v4") {
        godot::Dictionary v4_policy;
        v4_policy["publication_policy"] =
            "HIERARCHICAL_CHUNK_FRONTIER";
        v4_policy["hierarchical_interactive_error_pixels"] =
            profile.hierarchical_interactive_error_pixels;
        v4_policy["hierarchical_settled_error_pixels"] =
            profile.hierarchical_settled_error_pixels;
        v4_policy["hierarchical_interactive_maximum_lod_index"] =
            static_cast<std::int64_t>(
                profile.hierarchical_interactive_maximum_lod_index);
        v4_policy["hierarchical_maximum_active_splats_per_view"] =
            static_cast<std::int64_t>(
                profile.hierarchical_maximum_active_splats_per_view);
        v4_policy["hierarchical_maximum_count_chunks_per_frame"] =
            static_cast<std::int64_t>(
                profile.hierarchical_maximum_count_chunks_per_frame);
        v4_policy["hierarchical_maximum_upgrade_chunks_per_frame"] =
            static_cast<std::int64_t>(
                profile.hierarchical_maximum_upgrade_chunks_per_frame);
        v4_policy["hierarchical_maximum_presented_camera_age_frames"] =
            static_cast<std::int64_t>(
                profile.hierarchical_maximum_presented_camera_age_frames);
        v4_policy["hierarchical_transition_policy"] =
            "ATOMIC_PREFIX_SWAP";
        v4_policy["base_layout_identity"] =
            "gdspatial.gaussian.base.f32x16.v1";
        v4_policy["sidecar_schema"] =
            "gdspatial.gaussian.hierarchical_tileset_sidecar.v1";
        result["v4_policy"] = v4_policy;
    }
    return result;
}

[[nodiscard]] bool configure_manager_profile(
    godot::Node& manager,
    const SpatialGaussianRuntimeProfile& profile,
    const SpatialTileOcclusionBinding& occlusion,
    const std::uint64_t tileset_node_id,
    const SpatialGeneration tileset_generation) {
    if (!profile.enabled) {
        return true;
    }
    if (!manager.has_method(
            "configure_gaussian_streaming_profile")) {
        return false;
    }
    const godot::Variant configured = manager.call(
        "configure_gaussian_streaming_profile",
        renderer_profile_dictionary(profile));
    if (configured.get_type() != godot::Variant::INT ||
        static_cast<std::int64_t>(configured) !=
            static_cast<std::int64_t>(godot::OK)) {
        return false;
    }
    if (!occlusion.runtime_profile.enabled) {
        return true;
    }
    const SpatialGaussianOcclusionRuntimeProfile& runtime =
        occlusion.runtime_profile;
    if (!occlusion.enable_occlusion_culling ||
        occlusion.delay_refinement_for_occlusion ||
        tileset_node_id == 0 || tileset_generation == 0 ||
        runtime.profile_identity !=
            gaussian::gaussian_occlusion_profile_identity ||
        runtime.approved_candidate_sha256 !=
            gaussian::gaussian_occlusion_approved_candidate_sha256 ||
        runtime.policy_identity_token == 0 ||
        runtime.macro_cell_size_pixels !=
            gaussian::gaussian_occlusion_macro_cell_size ||
        runtime.maximum_live_proxies >
            gaussian::gaussian_occlusion_maximum_live_proxies ||
        runtime.maximum_queries_per_frame >
            gaussian::gaussian_occlusion_maximum_queries ||
        runtime.maximum_pending_result_batches == 0 ||
        runtime.maximum_pending_result_batches >
            gaussian::gaussian_occlusion_maximum_pending_result_batches ||
        runtime.maximum_main_thread_results_per_frame >
            gaussian::gaussian_occlusion_maximum_main_thread_results ||
        runtime.maximum_internal_render_dimension >
            gaussian::gaussian_occlusion_maximum_internal_dimension ||
        runtime.gpu_transient_bytes_max !=
            gaussian::gaussian_occlusion_gpu_transient_bytes_max ||
        runtime.callback_staging_bytes_max !=
            gaussian::gaussian_occlusion_callback_staging_bytes_max ||
        runtime.combined_transient_bytes_max !=
            gaussian::gaussian_occlusion_combined_transient_bytes_max ||
        !std::isfinite(runtime.opaque_threshold) ||
        !std::isfinite(runtime.depth_bias_view_units) ||
        !std::isfinite(runtime.depth_epsilon_view_units)) {
        return false;
    }
    if (!manager.has_method("configure_gaussian_occlusion_profile")) {
        return false;
    }
    godot::Dictionary occlusion_profile;
    occlusion_profile["enabled"] = true;
    occlusion_profile["profile_identity"] =
        godot_string(runtime.profile_identity);
    occlusion_profile["approved_candidate_sha256"] =
        godot_string(runtime.approved_candidate_sha256);
    occlusion_profile["tileset_node_id"] =
        static_cast<std::int64_t>(tileset_node_id);
    occlusion_profile["tileset_generation"] =
        static_cast<std::int64_t>(tileset_generation);
    occlusion_profile["policy_identity_token"] =
        static_cast<std::int64_t>(runtime.policy_identity_token);
    occlusion_profile["macro_cell_size_pixels"] =
        static_cast<std::int64_t>(runtime.macro_cell_size_pixels);
    occlusion_profile["opaque_threshold"] = runtime.opaque_threshold;
    occlusion_profile["depth_bias_view_units"] =
        runtime.depth_bias_view_units;
    occlusion_profile["depth_epsilon_view_units"] =
        runtime.depth_epsilon_view_units;
    occlusion_profile["maximum_result_age_presented_frames"] =
        static_cast<std::int64_t>(
            runtime.maximum_result_age_presented_frames);
    occlusion_profile["maximum_live_proxies"] =
        static_cast<std::int64_t>(runtime.maximum_live_proxies);
    occlusion_profile["maximum_queries_per_frame"] =
        static_cast<std::int64_t>(runtime.maximum_queries_per_frame);
    occlusion_profile["maximum_pending_result_batches"] =
        static_cast<std::int64_t>(
            runtime.maximum_pending_result_batches);
    occlusion_profile["maximum_main_thread_results_per_frame"] =
        static_cast<std::int64_t>(
            runtime.maximum_main_thread_results_per_frame);
    occlusion_profile["maximum_internal_render_dimension"] =
        static_cast<std::int64_t>(
            runtime.maximum_internal_render_dimension);
    occlusion_profile["gpu_transient_bytes_max"] =
        static_cast<std::int64_t>(runtime.gpu_transient_bytes_max);
    occlusion_profile["callback_staging_bytes_max"] =
        static_cast<std::int64_t>(runtime.callback_staging_bytes_max);
    occlusion_profile["combined_transient_bytes_max"] =
        static_cast<std::int64_t>(runtime.combined_transient_bytes_max);
    const godot::Variant occlusion_configured = manager.call(
        "configure_gaussian_occlusion_profile",
        occlusion_profile);
    return occlusion_configured.get_type() == godot::Variant::INT &&
        static_cast<std::int64_t>(occlusion_configured) ==
            static_cast<std::int64_t>(godot::OK);
}

[[nodiscard]] bool contains_tag(
    const std::vector<SpatialContentOwnerTag>& values,
    const SpatialContentOwnerTag& tag) {
    return std::ranges::find(values, tag) != values.end();
}

void sort_unique(std::vector<std::string>& values) {
    std::ranges::sort(values);
    values.erase(
        std::unique(values.begin(), values.end()),
        values.end());
}

[[nodiscard]] bool contains_uri(
    const std::vector<std::string>& values,
    std::string_view uri) {
    return std::ranges::binary_search(
        values,
        std::string(uri));
}

[[nodiscard]] std::string utf8_string(
    const godot::String& value) {
    const godot::CharString utf8 = value.utf8();
    return std::string(
        utf8.get_data(),
        static_cast<std::size_t>(utf8.length()));
}

struct HierarchicalQualityView final {
    std::string view_identity;
    godot::Transform3D camera_transform;
    godot::Projection camera_projection;
    godot::Vector2i physical_size;
    std::uint64_t camera_generation = 0;
    bool settled = false;
};

struct HierarchicalCommittedViewObservation final {
    std::string view_identity;
    std::vector<std::string> content_identities;
    std::uint64_t submission_serial = 0;
    std::uint64_t pair_rejection_serial = 0;
};

struct HierarchicalRendererObservation final {
    std::vector<HierarchicalQualityView> quality_views;
    std::vector<HierarchicalCommittedViewObservation> committed_views;
    std::uint64_t maximum_submission_serial = 0;
    std::uint64_t maximum_pair_rejection_serial = 0;
    std::uint64_t maximum_requested_pairs = 0;
    std::uint64_t maximum_accepted_requested_pairs = 0;
    std::uint64_t maximum_logical_points = 0;
    std::uint64_t minimum_pair_capacity = 8'388'608;
    bool has_pair_capacity = false;
    bool pair_capacity_rejected = false;

    [[nodiscard]] std::uint32_t committed_view_count(
        std::string_view identity) const noexcept {
        std::uint32_t result = 0;
        for (const auto& view : committed_views) {
            if (std::ranges::find(view.content_identities, identity) !=
                view.content_identities.end()) {
                ++result;
            }
        }
        return result;
    }

    [[nodiscard]] std::vector<std::pair<std::string, std::uint64_t>>
    committed_view_baselines(std::string_view identity) const {
        std::vector<std::pair<std::string, std::uint64_t>> result;
        result.reserve(committed_views.size());
        for (const auto& view : committed_views) {
            if (!view.view_identity.empty() &&
                std::ranges::find(view.content_identities, identity) !=
                    view.content_identities.end()) {
                result.emplace_back(
                    view.view_identity,
                    view.submission_serial);
            }
        }
        return result;
    }

    [[nodiscard]] bool candidate_committed_in_expected_views(
        std::string_view identity,
        std::span<const std::pair<std::string, std::uint64_t>> baselines)
        const noexcept {
        std::uint32_t remaining_views = 0;
        for (const auto& [view_identity, baseline] : baselines) {
            const auto found = std::ranges::find(
                committed_views,
                view_identity,
                &HierarchicalCommittedViewObservation::view_identity);
            if (found == committed_views.end()) {
                continue;
            }
            ++remaining_views;
            if (found->submission_serial <= baseline ||
                std::ranges::find(found->content_identities, identity) ==
                    found->content_identities.end()) {
                return false;
            }
        }
        return remaining_views != 0;
    }

    [[nodiscard]] bool pair_rejected_after(
        std::span<const std::pair<std::string, std::uint64_t>> baselines)
        const noexcept {
        for (const auto& [view_identity, baseline] : baselines) {
            const auto found = std::ranges::find(
                committed_views,
                view_identity,
                &HierarchicalCommittedViewObservation::view_identity);
            if (found != committed_views.end() &&
                found->pair_rejection_serial > baseline) {
                return true;
            }
        }
        return false;
    }
};

[[nodiscard]] std::optional<HierarchicalRendererObservation>
hierarchical_renderer_observation(godot::Node& manager) {
    const godot::Variant snapshot_value =
        manager.call("get_residency_snapshot");
    if (snapshot_value.get_type() != godot::Variant::DICTIONARY) {
        return std::nullopt;
    }
    const godot::Dictionary snapshot = snapshot_value;
    HierarchicalRendererObservation result;
    try {
        const godot::Variant quality_value =
            snapshot.get("quality_views", godot::Array());
        if (quality_value.get_type() == godot::Variant::ARRAY) {
            const godot::Array quality_rows = quality_value;
            result.quality_views.reserve(
                static_cast<std::size_t>(quality_rows.size()));
            for (std::int64_t index = 0;
                 index < quality_rows.size();
                 ++index) {
                const godot::Variant row_value = quality_rows[index];
                if (row_value.get_type() !=
                    godot::Variant::DICTIONARY) {
                    continue;
                }
                const godot::Dictionary row = row_value;
                const godot::Variant transform_value =
                    row.get("camera_transform", godot::Variant());
                const godot::Variant projection_value =
                    row.get("camera_projection", godot::Variant());
                const godot::Variant size_value =
                    row.get("physical_size", godot::Variant());
                const std::int64_t generation = static_cast<std::int64_t>(
                    row.get("camera_generation", 0));
                if (!static_cast<bool>(row.get("initialized", false)) ||
                    transform_value.get_type() !=
                        godot::Variant::TRANSFORM3D ||
                    projection_value.get_type() !=
                        godot::Variant::PROJECTION ||
                    size_value.get_type() != godot::Variant::VECTOR2I ||
                    generation <= 0) {
                    continue;
                }
                const godot::Vector2i physical_size = size_value;
                if (physical_size.x <= 0 || physical_size.y <= 0) {
                    continue;
                }
                result.quality_views.push_back({
                    utf8_string(static_cast<godot::String>(
                        row.get("view_identity", godot::String()))),
                    static_cast<godot::Transform3D>(transform_value),
                    static_cast<godot::Projection>(projection_value),
                    physical_size,
                    static_cast<std::uint64_t>(generation),
                    static_cast<bool>(row.get("settled", false)),
                });
            }
        }

        const godot::Variant committed_value =
            snapshot.get("committed_views", godot::Array());
        if (committed_value.get_type() == godot::Variant::ARRAY) {
            const godot::Array committed_rows = committed_value;
            result.committed_views.reserve(
                static_cast<std::size_t>(committed_rows.size()));
            for (std::int64_t index = 0;
                 index < committed_rows.size();
                 ++index) {
                const godot::Variant row_value = committed_rows[index];
                if (row_value.get_type() !=
                    godot::Variant::DICTIONARY) {
                    continue;
                }
                const godot::Dictionary row = row_value;
                HierarchicalCommittedViewObservation committed_view;
                const godot::Variant view_identity_value =
                    row.get("view_identity", godot::Variant());
                if (view_identity_value.get_type() ==
                    godot::Variant::STRING) {
                    committed_view.view_identity = utf8_string(
                        static_cast<godot::String>(view_identity_value));
                }
                result.maximum_logical_points = std::max(
                    result.maximum_logical_points,
                    static_cast<std::uint64_t>(std::max<std::int64_t>(
                        0,
                        static_cast<std::int64_t>(
                            row.get("logical_point_count", 0)))));
                std::vector<std::string> identities;
                const godot::Variant identities_value =
                    row.get("content_identities", godot::Array());
                if (identities_value.get_type() ==
                    godot::Variant::ARRAY) {
                    const godot::Array values = identities_value;
                    identities.reserve(
                        static_cast<std::size_t>(values.size()));
                    for (std::int64_t identity_index = 0;
                         identity_index < values.size();
                         ++identity_index) {
                        if (values[identity_index].get_type() ==
                            godot::Variant::STRING) {
                            identities.push_back(utf8_string(
                                static_cast<godot::String>(
                                    values[identity_index])));
                        }
                    }
                }
                committed_view.content_identities = std::move(identities);

                const godot::Variant completion_value =
                    row.get(
                        "last_group_completion_result",
                        godot::Dictionary());
                if (completion_value.get_type() !=
                    godot::Variant::DICTIONARY) {
                    result.committed_views.push_back(
                        std::move(committed_view));
                    continue;
                }
                const godot::Dictionary completion = completion_value;
                const std::uint64_t serial =
                    static_cast<std::uint64_t>(std::max<std::int64_t>(
                        0,
                        static_cast<std::int64_t>(
                            completion.get("submission_serial", 0))));
                result.maximum_submission_serial = std::max(
                    result.maximum_submission_serial,
                    serial);
                committed_view.submission_serial = serial;
                result.maximum_requested_pairs = std::max(
                    result.maximum_requested_pairs,
                    static_cast<std::uint64_t>(std::max<std::int64_t>(
                        0,
                        static_cast<std::int64_t>(
                            completion.get("requested_pairs", 0)))));
                if (static_cast<bool>(
                        completion.get("accepted", false))) {
                    result.maximum_accepted_requested_pairs = std::max(
                        result.maximum_accepted_requested_pairs,
                        static_cast<std::uint64_t>(std::max<std::int64_t>(
                            0,
                            static_cast<std::int64_t>(completion.get(
                                "requested_pairs",
                                0)))));
                }
                const std::int64_t pair_capacity =
                    static_cast<std::int64_t>(
                        completion.get("pair_capacity", 0));
                if (pair_capacity > 0) {
                    result.minimum_pair_capacity =
                        result.has_pair_capacity
                        ? std::min(
                              result.minimum_pair_capacity,
                              static_cast<std::uint64_t>(pair_capacity))
                        : static_cast<std::uint64_t>(pair_capacity);
                    result.has_pair_capacity = true;
                }
                const godot::String error_id = completion.get(
                    "error_id",
                    godot::String());
                result.pair_capacity_rejected =
                    result.pair_capacity_rejected ||
                    (!static_cast<bool>(
                         completion.get("accepted", true)) &&
                     error_id == "GDGS_PAIR_CAPACITY_EXCEEDED");
                if (!static_cast<bool>(
                        completion.get("accepted", true)) &&
                    error_id == "GDGS_PAIR_CAPACITY_EXCEEDED") {
                    result.maximum_pair_rejection_serial = std::max(
                        result.maximum_pair_rejection_serial,
                        serial);
                    committed_view.pair_rejection_serial = serial;
                }
                result.committed_views.push_back(
                    std::move(committed_view));
            }
        }
    } catch (...) {
        return std::nullopt;
    }
    if (result.quality_views.empty()) {
        return std::nullopt;
    }
    return result;
}

struct HierarchicalChunkViewMetrics final {
    std::array<double, 5> projected_error_pixels{};
    double viewport_contribution = 0.0;
    double conservative_distance =
        std::numeric_limits<double>::infinity();
    bool visible = false;
};

[[nodiscard]] HierarchicalChunkViewMetrics
hierarchical_chunk_view_metrics(
    const GaussianResource& resource,
    const gaussian::HierarchicalGaussianChunk& chunk,
    const godot::Transform3D& node_transform,
    std::span<const HierarchicalQualityView> views) noexcept {
    HierarchicalChunkViewMetrics result;
    const godot::Vector3 local_center{
        static_cast<godot::real_t>(
            (chunk.world_aabb_min[0] + chunk.world_aabb_max[0]) * 0.5 -
            resource.payload.source_center[0]),
        static_cast<godot::real_t>(
            (chunk.world_aabb_min[1] + chunk.world_aabb_max[1]) * 0.5 -
            resource.payload.source_center[1]),
        static_cast<godot::real_t>(
            (chunk.world_aabb_min[2] + chunk.world_aabb_max[2]) * 0.5 -
            resource.payload.source_center[2]),
    };
    const godot::Vector3 half_extent{
        static_cast<godot::real_t>(
            (chunk.world_aabb_max[0] - chunk.world_aabb_min[0]) * 0.5),
        static_cast<godot::real_t>(
            (chunk.world_aabb_max[1] - chunk.world_aabb_min[1]) * 0.5),
        static_cast<godot::real_t>(
            (chunk.world_aabb_max[2] - chunk.world_aabb_min[2]) * 0.5),
    };
    const godot::Vector3 world_center =
        node_transform.xform(local_center);
    const godot::Vector3 extent = half_extent.abs();
    const godot::Vector3 basis_x =
        node_transform.basis.get_column(0).abs();
    const godot::Vector3 basis_y =
        node_transform.basis.get_column(1).abs();
    const godot::Vector3 basis_z =
        node_transform.basis.get_column(2).abs();
    // Transform an AABB extent with the absolute basis. Applying the signed
    // basis first and taking abs afterwards can cancel rotated axes and
    // underestimate the sphere, incorrectly classifying visible chunks as
    // off-screen.
    const godot::Vector3 world_extent{
        basis_x.x * extent.x + basis_y.x * extent.y +
            basis_z.x * extent.z,
        basis_x.y * extent.x + basis_y.y * extent.y +
            basis_z.y * extent.z,
        basis_x.z * extent.x + basis_y.z * extent.y +
            basis_z.z * extent.z,
    };
    const double world_radius = std::max(
        1.0e-6,
        static_cast<double>(world_extent.length()));
    const double world_scale = std::max({
        static_cast<double>(node_transform.basis.get_column(0).length()),
        static_cast<double>(node_transform.basis.get_column(1).length()),
        static_cast<double>(node_transform.basis.get_column(2).length()),
        1.0e-6,
    });

    for (const HierarchicalQualityView& view : views) {
        const godot::Vector3 camera_local =
            view.camera_transform.affine_inverse().xform(world_center);
        const double center_depth = -static_cast<double>(camera_local.z);
        const double near_clip = std::max(
            1.0e-4,
            static_cast<double>(view.camera_projection.get_z_near()));
        if (!std::isfinite(center_depth) ||
            center_depth + world_radius <= near_clip) {
            continue;
        }
        const double nearest_depth = std::max(
            near_clip,
            center_depth - world_radius);
        const double x_scale = std::abs(static_cast<double>(
            view.camera_projection[0][0]));
        const double y_scale = std::abs(static_cast<double>(
            view.camera_projection[1][1]));
        if (!(x_scale > 0.0) || !(y_scale > 0.0) ||
            !std::isfinite(x_scale) || !std::isfinite(y_scale)) {
            continue;
        }
        const double ndc_x =
            static_cast<double>(camera_local.x) * x_scale /
            std::max(center_depth, near_clip);
        const double ndc_y =
            static_cast<double>(camera_local.y) * y_scale /
            std::max(center_depth, near_clip);
        const double ndc_radius_x = world_radius * x_scale / nearest_depth;
        const double ndc_radius_y = world_radius * y_scale / nearest_depth;
        if (std::abs(ndc_x) > 1.0 + ndc_radius_x ||
            std::abs(ndc_y) > 1.0 + ndc_radius_y) {
            continue;
        }
        result.visible = true;
        result.conservative_distance = std::min(
            result.conservative_distance,
            nearest_depth);
        const double focal_pixels =
            0.5 * static_cast<double>(view.physical_size.y) * y_scale;
        for (std::size_t level = 0; level < 5; ++level) {
            result.projected_error_pixels[level] = std::max(
                result.projected_error_pixels[level],
                chunk.lods[level].object_error * world_scale *
                    focal_pixels / nearest_depth);
        }
        const double projected_width = std::min(
            static_cast<double>(view.physical_size.x),
            2.0 * ndc_radius_x * 0.5 *
                static_cast<double>(view.physical_size.x));
        const double projected_height = std::min(
            static_cast<double>(view.physical_size.y),
            2.0 * ndc_radius_y * 0.5 *
                static_cast<double>(view.physical_size.y));
        const double viewport_pixels =
            static_cast<double>(view.physical_size.x) *
            static_cast<double>(view.physical_size.y);
        result.viewport_contribution = std::max(
            result.viewport_contribution,
            std::clamp(
                projected_width * projected_height /
                    std::max(1.0, viewport_pixels),
                0.0,
                1.0));
    }
    if (!result.visible) {
        result.conservative_distance =
            std::numeric_limits<double>::max();
    }
    return result;
}

[[nodiscard]] std::vector<std::string> set_union_uris(
    const std::vector<std::string>& left,
    const std::vector<std::string>& right) {
    std::vector<std::string> result;
    result.reserve(left.size() + right.size());
    std::ranges::set_union(
        left,
        right,
        std::back_inserter(result));
    return result;
}

[[nodiscard]] bool page_ready(
    godot::Node& manager,
    std::string_view content_identity) {
    const godot::Variant value =
        manager.call("get_residency_snapshot");
    if (value.get_type() != godot::Variant::DICTIONARY) {
        return false;
    }
    const godot::Dictionary snapshot = value;
    const godot::Variant table_value =
        snapshot.get("page_table", godot::Array());
    if (table_value.get_type() != godot::Variant::ARRAY) {
        return false;
    }
    const godot::Array table = table_value;
    const godot::String expected = godot_string(content_identity);
    for (std::int64_t index = 0; index < table.size(); ++index) {
        const godot::Variant row_value = table[index];
        if (row_value.get_type() !=
            godot::Variant::DICTIONARY) {
            continue;
        }
        const godot::Dictionary row = row_value;
        const godot::String identity =
            row.get("content_identity", godot::String());
        const godot::String state =
            row.get("state", godot::String());
        if (identity == expected && state == "ready") {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool manager_content_release_safe(
    godot::Node& manager,
    std::string_view identity_prefix,
    SpatialGeneration resource_selection_generation) {
    const godot::Variant value =
        manager.call("get_residency_snapshot");
    if (value.get_type() != godot::Variant::DICTIONARY) {
        return false;
    }
    const godot::Dictionary snapshot = value;
    const godot::Variant transition_value =
        snapshot.get("transition", godot::Dictionary());
    if (
        transition_value.get_type() ==
            godot::Variant::DICTIONARY &&
        static_cast<bool>(
            static_cast<godot::Dictionary>(transition_value)
                .get("active", false))
    ) {
        return false;
    }
    const godot::Variant views_value =
        snapshot.get("committed_views", godot::Array());
    if (views_value.get_type() != godot::Variant::ARRAY) {
        return false;
    }
    const godot::String prefix = godot_string(identity_prefix);
    const godot::Array views = views_value;
    SpatialGeneration maximum_committed_generation = 0;
    for (std::int64_t view_index = 0;
         view_index < views.size();
         ++view_index) {
        const godot::Variant view_value = views[view_index];
        if (view_value.get_type() !=
            godot::Variant::DICTIONARY) {
            continue;
        }
        const godot::Dictionary view = view_value;
        maximum_committed_generation = std::max(
            maximum_committed_generation,
            static_cast<SpatialGeneration>(
                std::max<std::int64_t>(
                    0,
                    view.get("selection_generation", 0))));
        const godot::Variant identities_value =
            view.get("content_identities", godot::Array());
        if (identities_value.get_type() !=
            godot::Variant::ARRAY) {
            continue;
        }
        const godot::Array identities = identities_value;
        for (std::int64_t identity_index = 0;
             identity_index < identities.size();
             ++identity_index) {
            const godot::Variant identity_value =
                identities[identity_index];
            if (identity_value.get_type() !=
                godot::Variant::STRING) {
                continue;
            }
            const godot::String identity = identity_value;
            if (identity.begins_with(prefix)) {
                return false;
            }
        }
    }
    return views.is_empty() ||
        maximum_committed_generation >
            resource_selection_generation;
}

struct ManagerSelectionFailure final {
    bool active = false;
    bool budget_denied = false;
    std::string error_id;
};

struct ManagerTransitionObservation final {
    bool active_for_generation = false;
    bool terminal_for_generation = false;
};

[[nodiscard]] ManagerTransitionObservation
manager_transition_observation(
    godot::Node& manager,
    SpatialGeneration selection_generation) {
    ManagerTransitionObservation result;
    const godot::Variant value =
        manager.call("get_residency_snapshot");
    if (value.get_type() != godot::Variant::DICTIONARY) {
        return result;
    }
    const godot::Dictionary snapshot = value;
    const godot::Variant transition_value =
        snapshot.get("transition", godot::Dictionary());
    if (transition_value.get_type() !=
        godot::Variant::DICTIONARY) {
        return result;
    }
    const godot::Dictionary transition = transition_value;
    const bool active =
        static_cast<bool>(transition.get("active", false));
    const godot::Variant current_value =
        transition.get("current", godot::Dictionary());
    if (active &&
        current_value.get_type() ==
            godot::Variant::DICTIONARY) {
        const godot::Dictionary current = current_value;
        result.active_for_generation =
            static_cast<SpatialGeneration>(
                std::max<std::int64_t>(
                    0,
                    current.get("selection_generation", 0))) ==
            selection_generation;
    }
    const godot::Variant last_value =
        transition.get("last", godot::Dictionary());
    if (!active &&
        last_value.get_type() ==
            godot::Variant::DICTIONARY) {
        const godot::Dictionary last = last_value;
        const SpatialGeneration last_generation =
            static_cast<SpatialGeneration>(
                std::max<std::int64_t>(
                    0,
                    last.get("selection_generation", 0)));
        const godot::String stage =
            last.get("stage", godot::String());
        result.terminal_for_generation =
            last_generation == selection_generation &&
            (stage == "settled" || stage == "cancelled");
    }
    return result;
}

// Selection generation of the renderer's most recent terminal (settled or
// cancelled) view transition, or 0 when none is recorded. View transitions
// are sequential per view, so a terminal record at generation g confirms
// every publication committed at generation g or earlier, including group
// batches superseded by a later atomic publication.
[[nodiscard]] SpatialGeneration
manager_last_terminal_transition_generation(
    godot::Node& manager) {
    const godot::Variant value =
        manager.call("get_residency_snapshot");
    if (value.get_type() != godot::Variant::DICTIONARY) {
        return 0;
    }
    const godot::Dictionary snapshot = value;
    const godot::Variant transition_value =
        snapshot.get("transition", godot::Dictionary());
    if (transition_value.get_type() !=
        godot::Variant::DICTIONARY) {
        return 0;
    }
    const godot::Dictionary transition = transition_value;
    const godot::Variant last_value =
        transition.get("last", godot::Dictionary());
    if (last_value.get_type() != godot::Variant::DICTIONARY) {
        return 0;
    }
    const godot::Dictionary last = last_value;
    const godot::String stage =
        last.get("stage", godot::String());
    if (stage != "settled" && stage != "cancelled") {
        return 0;
    }
    return static_cast<SpatialGeneration>(
        std::max<std::int64_t>(
            0,
            last.get("selection_generation", 0)));
}

[[nodiscard]] bool variant_contains_budget_failure(
    const godot::Variant& value,
    std::uint32_t depth = 0) {
    if (depth > 8) {
        return false;
    }
    switch (value.get_type()) {
        case godot::Variant::STRING:
        case godot::Variant::STRING_NAME: {
            const godot::String text =
                godot::String(value).to_upper();
            return text.contains("BUDGET");
        }
        case godot::Variant::ARRAY: {
            const godot::Array values = value;
            for (std::int64_t index = 0;
                 index < values.size();
                 ++index) {
                if (variant_contains_budget_failure(
                        values[index],
                        depth + 1)) {
                    return true;
                }
            }
            return false;
        }
        case godot::Variant::DICTIONARY: {
            const godot::Dictionary values = value;
            const godot::Array keys = values.keys();
            for (std::int64_t index = 0;
                 index < keys.size();
                 ++index) {
                const godot::Variant key = keys[index];
                if (variant_contains_budget_failure(
                        key,
                        depth + 1) ||
                    variant_contains_budget_failure(
                        values[key],
                        depth + 1)) {
                    return true;
                }
            }
            return false;
        }
        default:
            return false;
    }
}

[[nodiscard]] ManagerSelectionFailure
manager_selection_failure(
    godot::Node& manager,
    SpatialGeneration selection_generation) {
    ManagerSelectionFailure result;
    if (selection_generation == 0) {
        return result;
    }
    const godot::Variant value =
        manager.call("get_residency_snapshot");
    if (value.get_type() != godot::Variant::DICTIONARY) {
        return result;
    }
    const godot::Dictionary snapshot = value;
    const godot::Variant transition_value =
        snapshot.get("transition", godot::Dictionary());
    if (transition_value.get_type() !=
        godot::Variant::DICTIONARY) {
        return result;
    }
    const godot::Dictionary transition = transition_value;
    const godot::Variant failed_value =
        transition.get(
            "failed_selections",
            godot::Dictionary());
    if (failed_value.get_type() !=
        godot::Variant::DICTIONARY) {
        return result;
    }
    const godot::Dictionary failed = failed_value;
    const godot::Array keys = failed.keys();
    for (std::int64_t index = 0;
         index < keys.size();
         ++index) {
        const godot::Variant entry_value =
            failed[keys[index]];
        if (entry_value.get_type() !=
            godot::Variant::DICTIONARY) {
            continue;
        }
        const godot::Dictionary entry = entry_value;
        const std::int64_t entry_generation =
            entry.get("selection_generation", 0);
        if (entry_generation !=
            static_cast<std::int64_t>(
                selection_generation)) {
            continue;
        }
        const godot::Variant error_value =
            entry.get("error", godot::Dictionary());
        if (error_value.get_type() ==
            godot::Variant::DICTIONARY) {
            const godot::Dictionary error = error_value;
            const godot::String error_id =
                error.get(
                    "error_id",
                    godot::String(
                        "GDGS_TRANSITION_MEMBER_FAILED"));
            result.error_id =
                error_id.utf8().get_data();
        } else {
            result.error_id =
                "GDGS_TRANSITION_MEMBER_FAILED";
        }
        result.active = true;
        result.budget_denied =
            variant_contains_budget_failure(entry);
        return result;
    }
    return result;
}

class LegacyLdgFeatureAdapter final
    : public ISpatialFeaturePrepareAdapter {
public:
    explicit LegacyLdgFeatureAdapter(
        SpatialAdapterOwnerId owner_id)
        : owner_id_(owner_id),
          hierarchical_range_limiter_(
              std::make_shared<HierarchicalRangeLimiter>()) {}

    SpatialAdapterOwnerId
    adapter_owner_id() const noexcept override {
        return owner_id_;
    }

    bool bind_context(
        const SpatialFeaturePrepareContext& context) override {
        std::scoped_lock lock(mutex_);
        if (context_bound_ || !context.valid() ||
            !context.scene_binding.valid() ||
            context.scene_binding.tileset_node_id == 0 ||
            context.feature_adapter_owner_id != owner_id_) {
            return false;
        }
        context_ = context;
        context_bound_ = true;
        accepting_work_ = true;
        shutting_down_ = false;
        return true;
    }

    bool configure_tileset_source(
        std::string_view source_uri,
        std::shared_ptr<CesiumAsync::IAssetAccessor>&
            asset_accessor,
        std::any& renderer_options) override {
        std::scoped_lock lock(mutex_);
        if (!context_bound_ || !accepting_work_ ||
            !asset_accessor || source_uri.empty()) {
            return false;
        }
        const SpatialGaussianRuntimeProfile& profile =
            context_.scene_binding.gaussian_profile;
        const bool hierarchical_v4 = profile.enabled &&
            profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v4" &&
            profile.publication_policy ==
                SpatialGaussianRuntimeProfile::
                    publication_policy_hierarchical_chunk_frontier;
        try {
            conversion_baseline_.clear();
            for (const auto& record :
                 gaussian::legacy_ldg_ply_conversion_journal()) {
                conversion_baseline_.emplace(
                    record.converter_content_identity,
                    std::pair{
                        record.invocations,
                        record.successes});
            }
            accessor_ = std::make_shared<
                gaussian::LegacyLdgNormalizingAssetAccessor>(
                asset_accessor,
                std::string(source_uri),
                gaussian::LegacyLdgMode::compatibility,
                gaussian::LegacyLdgCoordinatePolicy::wgs84,
                nullptr,
                context_.budget_coordinator,
                context_.world_owner_id,
                context_.scene_binding.security_partition_id,
                hierarchical_v4);
            if (!accessor_->valid()) {
                accessor_.reset();
                return false;
            }
#ifdef GDSPATIAL_RES_TEST_HOOKS
            const std::optional<std::string>
                occupied_loads_text = test_environment_value(
                    "GDSPATIAL_TEST_OCCUPY_LOAD_ADMISSIONS");
            if (occupied_loads_text.has_value() &&
                !occupied_loads_text->empty()) {
                std::uint32_t occupied_loads = 0;
                const std::string_view text{
                    *occupied_loads_text};
                const auto parsed = std::from_chars(
                    text.data(),
                    text.data() + text.size(),
                    occupied_loads);
                if (parsed.ec != std::errc{} ||
                    parsed.ptr != text.data() + text.size() ||
                    occupied_loads == 0) {
                    accessor_.reset();
                    return false;
                }
                if (!accessor_->occupy_load_admissions_for_test(
                        occupied_loads)) {
                    accessor_.reset();
                    return false;
                }
            }
#endif
            asset_accessor = accessor_;
            renderer_options =
                gaussian::LegacyLdgRendererRoute{
                owner_id_,
                context_.tileset_generation,
                std::string(
                    gaussian::legacy_ldg_source_profile),
                std::string(
                    gaussian::legacy_ldg_normalizer_profile),
                std::string(
                    gaussian::legacy_ldg_bridge_profile),
                profile.enabled
                    ? profile.profile_identity
                    : std::string(
                          "gdspatial.gaussian.streaming_profile.v1"),
            };
            source_uri_ = std::string(source_uri);
        } catch (...) {
            accessor_.reset();
            return false;
        }
        return true;
    }

    bool configure_tileset_options(
        Cesium3DTilesSelection::TilesetOptions&
            options) override {
        SpatialBudgetConfig budget;
        SpatialGaussianRuntimeProfile profile;
        {
            std::scoped_lock lock(mutex_);
            if (!context_bound_ ||
                context_.budget_coordinator == nullptr) {
                return false;
            }
            budget =
                context_.budget_coordinator->config();
            profile = context_.scene_binding.gaussian_profile;
        }
        const bool v2_profile =
            profile.enabled &&
            profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v2";
        const bool v3_profile =
            profile.enabled &&
            profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v3";
        const bool v4_profile =
            profile.enabled &&
            profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v4";
        const bool extended_profile = v2_profile || v3_profile || v4_profile;
        const bool paged_profile = v3_profile || v4_profile;
        if (budget.maximum_simultaneous_tile_loads == 0 ||
            budget.cesium_maximum_cached_bytes == 0) {
            return false;
        }
        if (profile.enabled &&
            (!std::isfinite(profile.maximum_screen_space_error) ||
             profile.maximum_screen_space_error <= 0.0 ||
             (profile.profile_identity !=
                  "gdspatial.gaussian.streaming_profile.v1" &&
              profile.profile_identity !=
                  "gdspatial.gaussian.streaming_profile.v2" &&
              profile.profile_identity !=
                  "gdspatial.gaussian.streaming_profile.v3" &&
              profile.profile_identity !=
                  "gdspatial.gaussian.streaming_profile.v4") ||
             profile.publication_policy <
                 SpatialGaussianRuntimeProfile::
                     publication_policy_atomic_selected_set ||
             profile.publication_policy >
                 SpatialGaussianRuntimeProfile::
                     publication_policy_hierarchical_chunk_frontier ||
             (profile.publication_policy ==
                  SpatialGaussianRuntimeProfile::
                      publication_policy_page_ready_frontier &&
              !v3_profile) ||
             (profile.publication_policy ==
                  SpatialGaussianRuntimeProfile::
                      publication_policy_hierarchical_chunk_frontier &&
              !v4_profile) ||
             (!profile.forbid_holes &&
               !((v2_profile &&
                  profile.publication_policy ==
                      SpatialGaussianRuntimeProfile::
                          publication_policy_parent_covered_groups) ||
                 (v3_profile &&
                  profile.publication_policy ==
                      SpatialGaussianRuntimeProfile::
                          publication_policy_page_ready_frontier) ||
                 (v4_profile &&
                  profile.publication_policy ==
                      SpatialGaussianRuntimeProfile::
                          publication_policy_hierarchical_chunk_frontier))) ||
             (paged_profile &&
              (profile.forbid_holes ||
               (v3_profile && profile.publication_policy !=
                    SpatialGaussianRuntimeProfile::
                        publication_policy_page_ready_frontier) ||
               (v4_profile && profile.publication_policy !=
                    SpatialGaussianRuntimeProfile::
                        publication_policy_hierarchical_chunk_frontier) ||
               !std::isfinite(
                   profile.interactive_maximum_screen_space_error) ||
               profile.interactive_maximum_screen_space_error <= 0.0 ||
               !std::isfinite(profile.quality_settle_delay_seconds) ||
               profile.quality_settle_delay_seconds < 0.0 ||
               profile.quality_settle_delay_seconds > 2.0 ||
               !std::isfinite(profile.interactive_render_scale) ||
               profile.interactive_render_scale < 0.25 ||
               profile.interactive_render_scale > 1.0 ||
               profile.page_upload_slice_bytes == 0 ||
               profile.page_upload_slice_bytes % 256 != 0 ||
               profile.page_upload_slice_bytes >
                   profile.upload_bytes_per_frame ||
               profile.loading_descendant_limit < 1 ||
               profile.loading_descendant_limit > 4096)) ||
             !std::isfinite(profile.culled_screen_space_error) ||
             profile.culled_screen_space_error <= 0.0 ||
             !std::isfinite(
                 profile.tile_cache_unload_time_limit_seconds) ||
             profile.tile_cache_unload_time_limit_seconds < 0.0 ||
             !std::isfinite(profile.internal_render_scale) ||
             profile.internal_render_scale < 0.25 ||
             profile.internal_render_scale > 1.0)) {
            return false;
        }
        options.maximumScreenSpaceError = profile.enabled
            ? profile.maximum_screen_space_error
            : 16.0;
        options.maximumSimultaneousTileLoads = profile.enabled
            ? budget.maximum_simultaneous_tile_loads
            : std::min<std::uint32_t>(
                  8,
                  budget.maximum_simultaneous_tile_loads);
        options.preloadAncestors =
            profile.enabled && profile.preload_ancestors;
        options.preloadSiblings =
            profile.enabled && profile.preload_siblings;
        options.loadingDescendantLimit = paged_profile
            ? profile.loading_descendant_limit
            : 1000;
        options.forbidHoles =
            profile.enabled ? profile.forbid_holes : true;
        // v1 keeps the blanket disable. Approved v2/v3/v4 profiles may opt into
        // Cesium frustum culling; selection authority remains with Cesium.
        options.enableFrustumCulling =
            extended_profile && profile.enable_frustum_culling;
        options.enableOcclusionCulling = false;
        options.delayRefinementForOcclusion = false;
        options.enableFogCulling = false;
        options.enforceCulledScreenSpaceError =
            extended_profile && profile.enforce_culled_screen_space_error;
        options.culledScreenSpaceError = extended_profile
            ? profile.culled_screen_space_error
            : 64.0;
        options.maximumCachedBytes = static_cast<std::int64_t>(
            profile.enabled
            ? budget.cesium_maximum_cached_bytes
            : std::min<std::uint64_t>(
                  256ULL * 1024ULL * 1024ULL,
                  budget.cesium_maximum_cached_bytes));
        options.renderTilesUnderCamera = false;
        options.enableLodTransitionPeriod = false;
        options.lodTransitionLength = 0.0F;
        options.kickDescendantsWhileFadingIn = false;
        options.showCreditsOnScreen = false;
        options.mainThreadLoadingTimeLimit = 0.0;
        // v1 never recycles decoded tiles by time. v2/v3 retention bounds the
        // off-screen lifetime through the approved profile value instead of
        // an immediate release, so fast camera rotation cannot thrash
        // load/unload cycles.
        options.tileCacheUnloadTimeLimit = extended_profile
            ? profile.tile_cache_unload_time_limit_seconds
            : 0.0;
        options.fogDensityTable = {
            {-1000.0, 0.0},
            {10'000'000.0, 0.0},
        };
        options.excluders.clear();
        options.requestHeaders.clear();
        options.ellipsoid =
            CesiumGeospatial::Ellipsoid::WGS84;
        options.contentOptions.enableWaterMask = false;
        options.contentOptions.generateMissingNormalsSmooth =
            false;
        options.contentOptions.applyTextureTransform = false;
        return true;
    }

    void begin_shutdown(
        SpatialGeneration tileset_generation) noexcept override {
        SpatialFeaturePrepareContext context;
        bool release_transition = false;
        bool release_staging = false;
        {
            std::scoped_lock lock(mutex_);
            if (context_bound_ &&
                context_.tileset_generation ==
                    tileset_generation) {
                accepting_work_ = false;
                shutting_down_ = true;
                context = context_;
                release_transition =
                    transition_budget_lease_.has_value();
                release_staging =
                    !staging_budget_leases_.empty();
            }
        }
        if (release_staging) {
            release_staging_budget(context);
        }
        if (release_transition) {
            release_transition_budget(context);
        }
    }

    bool release_context() noexcept override {
        std::scoped_lock lock(mutex_);
        if (!safe_to_release_locked()) {
            return false;
        }
        accessor_.reset();
        source_uri_.clear();
        evidence_.clear();
        conversion_baseline_.clear();
        failed_selection_generation_ = 0;
        failed_selected_content_.clear();
        frontier_snapshot_serial_ = 0;
        frontier_snapshot_payload_.reset();
        frontier_snapshot_manager_id_ = 0;
        frontier_snapshot_selection_generation_ = 0;
        frontier_snapshot_selection_load_complete_ = false;
        frontier_snapshot_current_selection_failed_ = false;
        frontier_snapshot_selected_tags_.clear();
        frontier_snapshot_resource_stamps_.clear();
        transition_budget_lease_.reset();
        transition_budget_generation_ = 0;
        transition_budget_published_ = false;
        staging_budget_leases_.clear();
        context_ = {};
        context_bound_ = false;
        accepting_work_ = false;
        shutting_down_ = false;
        return true;
    }

    CesiumAsync::Future<
        Cesium3DTilesSelection::
            TileLoadResultAndRenderResources>
    prepareInLoadThread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&&
            tile_load_result,
        const glm::dmat4& transform,
        const std::any& renderer_options) override {
        const auto started =
            std::chrono::steady_clock::now();
        SpatialFeaturePrepareContext context;
        std::shared_ptr<
            gaussian::LegacyLdgNormalizingAssetAccessor>
            accessor;
        {
            std::scoped_lock lock(mutex_);
            ++load_thread_calls_;
            if (!context_bound_ || !accepting_work_) {
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            context = context_;
            accessor = accessor_;
        }
        const auto* route =
            std::any_cast<gaussian::LegacyLdgRendererRoute>(
                &renderer_options);
        CesiumGltf::Model* model =
            std::get_if<CesiumGltf::Model>(
                &tile_load_result.contentKind);
        const std::optional<std::string_view>
            converter_identity =
                model == nullptr
                ? std::nullopt
                : gaussian::
                    legacy_ldg_model_content_identity(
                        *model);
        PredecodeBudgetGuard predecode_budget(
            accessor,
            converter_identity.value_or(
                std::string_view{}));
        if (route == nullptr || model == nullptr ||
            !converter_identity ||
            route->adapter_owner_id != owner_id_ ||
            route->tileset_generation !=
                context.tileset_generation ||
            route->source_profile !=
                gaussian::legacy_ldg_source_profile ||
            route->normalizer_profile !=
                gaussian::legacy_ldg_normalizer_profile ||
            route->bridge_profile !=
                gaussian::legacy_ldg_bridge_profile ||
            route->streaming_profile !=
                (context.scene_binding.gaussian_profile.enabled
                     ? context.scene_binding.gaussian_profile.profile_identity
                     : "gdspatial.gaussian.streaming_profile.v1") ||
            !tile_load_result.pCompletedRequest) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        const SpatialGaussianRuntimeProfile& gaussian_profile =
            context.scene_binding.gaussian_profile;
        const bool hierarchical_v4 = gaussian_profile.enabled &&
            gaussian_profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v4" &&
            gaussian_profile.publication_policy ==
                SpatialGaussianRuntimeProfile::
                    publication_policy_hierarchical_chunk_frontier;
        if (hierarchical_v4) {
            predecode_budget.disarm();
            return prepare_hierarchical_in_load_thread(
                async_system,
                std::move(tile_load_result),
                transform,
                context,
                accessor,
                *converter_identity,
                started);
        }
        const bool compact_v3 = gaussian_profile.enabled &&
            gaussian_profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v3" &&
            gaussian_profile.publication_policy ==
                SpatialGaussianRuntimeProfile::
                    publication_policy_page_ready_frontier;
        gaussian::LegacyLdgGaussianPayloadResult built =
            gaussian::build_legacy_ldg_gaussian_payload(
                *model,
                compact_v3
                    ? gaussian::LegacyLdgGaussianPayloadLayout::compact_v3
                    : gaussian::LegacyLdgGaussianPayloadLayout::canonical_v1);
        if (!built.accepted()) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        std::string partitioned_content_identity;
        try {
            partitioned_content_identity =
                gaussian::
                    make_legacy_ldg_partitioned_content_identity(
                        context.scene_binding.security_partition_id,
                        *converter_identity);
        } catch (...) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        if (partitioned_content_identity.empty()) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        std::shared_ptr<const gaussian::GaussianPageDescriptor>
            page_descriptor;
        std::shared_ptr<const gaussian::GaussianPageDescriptor>
            enhancement_page_descriptor;
        try {
            std::string renderer_content_identity =
                partitioned_content_identity;
            renderer_content_identity.push_back('-');
            renderer_content_identity.append(
                built.payload.canonical_sha256);
            auto page_payload = std::make_shared<
                gaussian::GaussianPagePayload>(
                 renderer_content_identity,
                compact_v3
                    ? std::move(built.payload.compact_base_bytes)
                    : std::move(built.payload.canonical_bytes));
            gaussian::GaussianPageDescriptorInput descriptor_input;
            descriptor_input.schema_version =
                gaussian::gaussian_page_descriptor_schema_version;
            descriptor_input.content_identity =
                renderer_content_identity;
            descriptor_input.content_hash =
                built.payload.canonical_sha256;
            descriptor_input.layout_version = compact_v3
                ? gaussian::gaussian_page_layout_compact_base_v1
                : gaussian::gaussian_page_layout_legacy_v1;
            descriptor_input.shader_version = compact_v3
                ? gaussian::gaussian_page_shader_compact_v1
                : gaussian::gaussian_page_shader_legacy_v1;
            descriptor_input.sh_degree = built.payload.sh_degree;
            descriptor_input.point_count =
                built.payload.point_count;
            descriptor_input.aabb_min = built.payload.aabb_min;
            descriptor_input.aabb_max = built.payload.aabb_max;
            descriptor_input.coordinate_space =
                gaussian::GaussianPageCoordinateSpace::
                    model_local_meters;
            descriptor_input.payload = std::move(page_payload);
            gaussian::GaussianPageDescriptorBuildResult
                descriptor_result =
                    gaussian::make_gaussian_page_descriptor(
                        descriptor_input);
            if (!descriptor_result.accepted()) {
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            page_descriptor =
                std::move(descriptor_result.descriptor);
            if (compact_v3 && built.payload.sh_degree != 0) {
                std::string enhancement_identity =
                    renderer_content_identity;
                enhancement_identity.append("-e");
                enhancement_identity.append(
                    std::to_string(built.payload.sh_degree));
                auto enhancement_payload = std::make_shared<
                    gaussian::GaussianPagePayload>(
                    enhancement_identity,
                    std::move(
                        built.payload.compact_enhancement_bytes));
                gaussian::GaussianPageDescriptorInput
                    enhancement_input = descriptor_input;
                enhancement_input.content_identity =
                    enhancement_identity;
                enhancement_input.layout_version =
                    gaussian::
                        gaussian_page_layout_compact_enhancement_v1;
                enhancement_input.shader_version =
                    gaussian::gaussian_page_shader_compact_v1;
                enhancement_input.payload =
                    std::move(enhancement_payload);
                gaussian::GaussianPageDescriptorBuildResult
                    enhancement_result =
                        gaussian::make_gaussian_page_descriptor(
                            enhancement_input);
                if (!enhancement_result.accepted()) {
                    return resolved_failure(
                        async_system,
                        std::move(tile_load_result));
                }
                enhancement_page_descriptor =
                    std::move(enhancement_result.descriptor);
            }
        } catch (...) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        std::shared_ptr<GaussianResource> resource;
        try {
            resource = std::make_shared<GaussianResource>();
            resource->payload = std::move(built.payload);
            resource->page_descriptor =
                std::move(page_descriptor);
            resource->enhancement_page_descriptor =
                std::move(enhancement_page_descriptor);
            resource->tile_transform = transform;
            resource->source_uri = redacted_uri(
                tile_load_result.pCompletedRequest->url());
            resource->converter_content_identity =
                std::string(*converter_identity);
            resource->content_identity =
                std::move(partitioned_content_identity);
            resource->resident_identity_prefix =
                resource->content_identity + "-";
            resource->resident_base_identity =
                resource->page_descriptor->identity().content_identity;
            resource->worker_started = started;
            resource->evidence =
                std::make_shared<SpatialFeatureContentEvidence>();
            resource->evidence->source_uri =
                resource->source_uri;
            resource->evidence->converter_content_identity =
                resource->converter_content_identity;
            resource->evidence->content_identity =
                resource->content_identity;
            resource->evidence->request_cause =
                "cesium_content_ticket";
            resource->evidence->source_profile =
                std::string(gaussian::legacy_ldg_source_profile);
            resource->evidence->normalizer_profile =
                std::string(
                    gaussian::legacy_ldg_normalizer_profile);
            resource->evidence->bridge_profile =
                std::string(gaussian::legacy_ldg_bridge_profile);
            resource->evidence->source_io_count = 1;
            resource->evidence->converter_decode_count = 1;
            resource->evidence->load_prepare_count = 1;
            resource->evidence->decoded = true;
        } catch (...) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        if (!accessor ||
            !accessor->claim_predecode_budget(
                resource->converter_content_identity,
                resource->content_identity,
                resource->budget_leases)) {
            {
                std::scoped_lock lock(mutex_);
                ++budget_denials_;
            }
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        predecode_budget.disarm();
        bool stale_before_admission = false;
        bool evidence_recorded = false;
        {
            try {
                std::scoped_lock lock(mutex_);
                stale_before_admission =
                    !context_bound_ || !accepting_work_ ||
                    context_.tileset_generation !=
                        context.tileset_generation;
                if (!stale_before_admission) {
                    evidence_.push_back(resource->evidence);
                    evidence_recorded = true;
                }
            } catch (...) {
                // Observability allocation must fail closed. In particular,
                // do not let a failed evidence append strand Core's reserved
                // content ticket while Cesium unwinds this worker callback.
            }
        }
        if (stale_before_admission) {
            terminate_load_resource(
                context,
                *resource,
                LoadTermination::cancelled,
                "stale_before_admission",
                true);
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        if (!evidence_recorded) {
            terminate_load_resource(
                context,
                *resource,
                LoadTermination::failed,
                "record_load_evidence");
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        std::unique_ptr<GaussianHandle> handle;
        try {
            handle = std::make_unique<GaussianHandle>(
                GaussianHandle{resource});
        } catch (...) {
            terminate_load_resource(
                context,
                *resource,
                LoadTermination::failed,
                "allocate_load_handle");
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        bool stale_after_admission = false;
        bool resource_tracked = false;
        {
            try {
                std::scoped_lock lock(mutex_);
                stale_after_admission =
                    !context_bound_ || !accepting_work_ ||
                    context_.tileset_generation !=
                        context.tileset_generation;
                if (!stale_after_admission) {
                    resources_.push_back(resource);
                    resource->worker_prepare_us =
                        elapsed_us(started);
                    record_timing(
                        resource->worker_prepare_us,
                        last_worker_prepare_us_,
                        max_worker_prepare_us_,
                        total_worker_prepare_us_);
                    resource_tracked = true;
                }
            } catch (...) {
                // `handle` stays uniquely owned until Cesium has accepted
                // the result. Roll back all post-admission state below.
            }
        }
        if (!resource_tracked) {
            terminate_load_resource(
                context,
                *resource,
                stale_after_admission
                    ? LoadTermination::cancelled
                    : LoadTermination::failed,
                stale_after_admission
                    ? "stale_after_admission"
                    : "track_load_resource",
                stale_after_admission);
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        // The converter-owned glTF model is only an in-flight interchange
        // format for this Legacy profile. The Gaussian payload above is the
        // sole decoded feature representation after prepare, so release the
        // source attribute buffers before Cesium places the render content in
        // its bounded tile cache. Keeping both representations would count
        // hundreds of MiB of already-consumed PLY attributes against
        // maximumCachedBytes and can prevent a valid selected set from ever
        // becoming eligible. The Model alternative itself remains present so
        // Cesium continues to own render-content and ticket lifecycle.
        for (CesiumGltf::Buffer& buffer : model->buffers) {
            std::vector<std::byte>{}.swap(buffer.cesium.data);
        }
        model->buffers.clear();
        model->bufferViews.clear();
        model->accessors.clear();
        model->meshes.clear();
        model->images.clear();
        try {
            Cesium3DTilesSelection::
                TileLoadResultAndRenderResources result{
                    .result = std::move(tile_load_result),
                    .pRenderResources = handle.get(),
                };
            auto future = async_system.createResolvedFuture(
                std::move(result));
            handle.release();
            return future;
        } catch (...) {
            remove_resource(resource);
            terminate_load_resource(
                context,
                *resource,
                LoadTermination::failed,
                "publish_load_result");
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
    }

    void* prepareInMainThread(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result) override {
        std::unique_ptr<GaussianHandle> load(
            static_cast<GaussianHandle*>(
                load_thread_result));
        if (!load || !load->resource) {
            return nullptr;
        }
        const std::shared_ptr<GaussianResource> resource =
            load->resource;
        SpatialFeaturePrepareContext context;
        bool invalid_context = false;
        {
            std::scoped_lock lock(mutex_);
            ++main_thread_calls_;
            context = context_;
            if (!context_bound_ || !accepting_work_ ||
                (resource->tag.valid() &&
                 resource->tag.tileset_generation !=
                     context_.tileset_generation)) {
                invalid_context = true;
            }
        }
        if (invalid_context) {
            return fail_main_resource(
                resource,
                context,
                &tile,
                "invalid_context");
        }
        // Cesium has completed its one main-thread ownership handoff, but it
        // may be a late completion for a Tile that the current camera no
        // longer needs. Keep the decoded payload inside Cesium's render
        // resource handle without creating a Core ticket, Godot node, upload,
        // or second cache. synchronize_selected_set() performs the exact
        // activation only if a later authoritative ViewUpdateResult selects
        // this Tile.
        resource->owning_tile = &tile;
        resource->cesium_main_callback_observed = true;
        {
            std::scoped_lock lock(mutex_);
            resource->evidence->main_prepare_count = 1;
        }
        try {
            return new GaussianHandle{resource};
        } catch (...) {
            return fail_main_resource(
                resource,
                context,
                &tile,
                "allocate_main_handle");
        }
    }

    bool synchronize_selected_set(
        const Cesium3DTilesSelection::ViewUpdateResult&
            view_update) noexcept override {
        try {
            SpatialFeaturePrepareContext context;
            std::vector<std::shared_ptr<GaussianResource>>
                resources;
            {
                std::scoped_lock lock(mutex_);
                if (!context_bound_ || !accepting_work_) {
                    return false;
                }
                context = context_;
                resources = resources_;
            }
            std::set<const Cesium3DTilesSelection::Tile*>
                selected_tiles;
            for (const auto& tile :
                 view_update.tilesToRenderThisFrame) {
                if (tile) {
                    selected_tiles.insert(tile.get());
                }
            }
            for (const auto& resource : resources) {
                if (!resource || !resource->hierarchical_v4 ||
                    resource->retirement_started ||
                    resource->main_prepared ||
                    !resource->ticket_claimed ||
                    resource->owning_tile == nullptr ||
                    selected_tiles.contains(resource->owning_tile)) {
                    continue;
                }
                (void)fail_main_resource(
                    resource,
                    context,
                    resource->owning_tile,
                    "hierarchical_selection_cancelled",
                    LoadTermination::cancelled);
            }
            bool valid = true;
            bool budget_denied = false;
            for (const auto& resource : resources) {
                if (!resource ||
                    resource->retirement_started ||
                    resource->main_prepared ||
                    !resource->cesium_main_callback_observed ||
                    resource->owning_tile == nullptr ||
                    !selected_tiles.contains(
                        resource->owning_tile)) {
                    continue;
                }
                if (!prepare_selected_resource(
                        resource,
                        context,
                        *resource->owning_tile)) {
                    valid = false;
                    budget_denied =
                        resource->evidence &&
                        resource->evidence->budget_denied;
                    break;
                }
            }
            if (!valid) {
                // The exact Cesium render set is still available here. Roll
                // back every uncommitted member of this atomic attempt now;
                // on the next update Cesium may expose only the retained
                // ancestor, at which point reconstructing this failed set
                // from current selection would be impossible.
                std::vector<SpatialContentOwnerTag> failed_content;
                for (const auto& resource : resources) {
                    if (!resource ||
                        resource->retirement_started ||
                        resource->selected ||
                        resource->owning_tile == nullptr ||
                        !selected_tiles.contains(
                            resource->owning_tile)) {
                        continue;
                    }
                    failed_content.push_back(resource->tag);
                }
                {
                    std::scoped_lock lock(mutex_);
                    failed_selected_content_ = failed_content;
                }
                for (const auto& resource : resources) {
                    if (!resource ||
                        resource->retirement_started ||
                        resource->selected ||
                        resource->owning_tile == nullptr ||
                        !selected_tiles.contains(
                            resource->owning_tile)) {
                        continue;
                    }
                    (void)fail_main_resource(
                        resource,
                        context,
                        resource->owning_tile,
                        budget_denied
                            ? "atomic_selected_set_budget_rollback"
                            : "atomic_selected_set_failure_rollback",
                        budget_denied
                            ? LoadTermination::budget_denied
                            : LoadTermination::failed);
                }
            }
            return valid;
        } catch (...) {
            return false;
        }
    }

    void free(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result,
        void* main_thread_result) noexcept override {
        std::unique_ptr<GaussianHandle> load(
            static_cast<GaussianHandle*>(
                load_thread_result));
        std::unique_ptr<GaussianHandle> main;
        if (main_thread_result != load_thread_result) {
            main.reset(
                static_cast<GaussianHandle*>(
                    main_thread_result));
        }
        const std::shared_ptr<GaussianResource> resource =
            main && main->resource
            ? main->resource
            : load ? load->resource : nullptr;
        if (!resource) {
            return;
        }
        resource->hierarchical_cancelled.store(
            true,
            std::memory_order_release);
        SpatialFeaturePrepareContext context;
        bool retirement_started = false;
        bool defer_renderer_release = false;
        defer_renderer_release =
            resource->gpu_ready &&
            resource->manager_registered;
        {
            std::scoped_lock lock(mutex_);
            ++free_calls_;
            // Do not copy the scene binding's string into this noexcept
            // Cesium callback. Terminal cleanup only needs these authorities
            // and an allocation failure here would otherwise skip it.
            context.tileset_owner_id = context_.tileset_owner_id;
            context.world_owner_id = context_.world_owner_id;
            context.composite_owner_id = context_.composite_owner_id;
            context.feature_adapter_owner_id =
                context_.feature_adapter_owner_id;
            context.tileset_generation = context_.tileset_generation;
            context.work_ledger = context_.work_ledger;
            context.readiness = context_.readiness;
            context.selected_set_adapter =
                context_.selected_set_adapter;
            context.budget_coordinator =
                context_.budget_coordinator;
            if (context_bound_ &&
                !resource->retirement_started) {
                resource->retirement_started = true;
                resource->deferred_renderer_release =
                    defer_renderer_release;
                resource->retirement_started_at =
                    std::chrono::steady_clock::now();
                if (resource->evidence) {
                    resource->evidence->retiring = true;
                    resource->evidence->cancelled =
                        !resource->gpu_ready;
                    try {
                        resource->evidence->request_cause =
                            "cesium_retirement";
                    } catch (...) {
                        // `free` is a noexcept Cesium boundary. Keep the
                        // terminal resource cleanup reliable even when
                        // optional evidence allocation fails.
                    }
                }
                retirement_started = true;
            }
        }
        if (!retirement_started) {
            // A repeated or late free must still release an unclaimed
            // reservation. In particular, do not return before this cleanup
            // merely because the context has begun shutdown.
            release_unclaimed_ticket(context, *resource);
            return;
        }
        bool swap_submitted = false;
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            swap_submitted = resource->hierarchical_swap_submitted;
        }
        if (swap_submitted) {
            (void)rollback_hierarchical_swap(
                resource,
                context,
                0,
                0,
                false);
        }
        if (resource->ticket_claimed &&
            context.selected_set_adapter != nullptr) {
            (void)context.selected_set_adapter->
                retire_content(
                    tile,
                    resource->tag,
                    resource->ticket_claim_serial);
        } else {
            release_unclaimed_ticket(context, *resource);
        }
        if (context.readiness != nullptr) {
            (void)context.readiness->cancel_content(
                resource->tag);
        }
        cancel_and_complete_work(context, *resource);
        if (resource->deferred_renderer_release) {
            // Cesium's Tile/ticket lifetime ends here, but DG-5B keeps a
            // generation-safe renderer reference while this page is still
            // part of a committed view. A later refresh releases it after a
            // successful replacement, or shutdown releases it unconditionally.
            resource->owning_tile = nullptr;
            return;
        }
        destroy_godot_reference(*resource);
        release_budget_immediately(context, *resource);
        remove_resource(resource);
        release_staging_budget_if_idle(context);
    }

    bool refresh_scene_binding() noexcept override {
        try {
            return refresh_scene_binding_impl();
        } catch (...) {
            return false;
        }
    }

    void fail_current_selected_set(
        SpatialGeneration selection_generation) noexcept override {
        SpatialReadinessOverlay* readiness = nullptr;
        {
            std::scoped_lock lock(mutex_);
            failed_selection_generation_ = selection_generation;
            readiness = context_.readiness;
        }
        std::vector<SpatialContentOwnerTag> failed_content;
        try {
            if (readiness != nullptr) {
                failed_content = readiness->selected_content();
            }
        } catch (...) {
            failed_content.clear();
        }
        {
            std::scoped_lock lock(mutex_);
            if (failed_selection_generation_ ==
                selection_generation) {
                failed_selected_content_ =
                    std::move(failed_content);
            }
        }
    }

    SpatialFeaturePrepareSnapshot
    snapshot() const noexcept override {
        SpatialFeaturePrepareSnapshot result;
        result.feature_adapter_owner_id = owner_id_;
        try {
            SpatialFeaturePrepareContext context;
            std::shared_ptr<
                gaussian::LegacyLdgNormalizingAssetAccessor>
                accessor;
            std::shared_ptr<HierarchicalRangeLimiter>
                hierarchical_range_limiter;
            std::vector<std::shared_ptr<GaussianResource>>
                resources;
            std::vector<
                std::shared_ptr<SpatialFeatureContentEvidence>>
                evidence;
            std::optional<GaussianBudgetLease>
                transition_budget_lease;
            std::vector<GaussianBudgetLease>
                staging_budget_leases;
            SpatialGeneration transition_budget_generation = 0;
            SpatialGeneration failed_selection_generation = 0;
            std::map<
                std::string,
                std::pair<std::uint64_t, std::uint64_t>>
                conversion_baseline;
            {
                std::scoped_lock lock(mutex_);
                result.context_bound = context_bound_;
                result.accepting_work = accepting_work_;
                result.safe_to_release =
                    safe_to_release_locked();
                failed_selection_generation =
                    failed_selection_generation_;
                result.load_thread_calls =
                    load_thread_calls_;
                result.main_thread_calls =
                    main_thread_calls_;
                result.free_calls = free_calls_;
                result.live_renderer_resources =
                    resources_.size();
                result.ready_publications =
                    ready_publications_;
                result.budget_denials = budget_denials_;
                result.hierarchical_refinement_plans =
                    hierarchical_refinement_plans_;
                result.hierarchical_swap_submissions =
                    hierarchical_swap_submissions_;
                result.hierarchical_swap_commits =
                    hierarchical_swap_commits_;
                result.hierarchical_swap_rollbacks =
                    hierarchical_swap_rollbacks_;
                result.hierarchical_pair_denials =
                    hierarchical_pair_denials_;
                result.hierarchical_refinement_budget_denials =
                    hierarchical_refinement_budget_denials_;
                result.hierarchical_pair_estimate_multiplier =
                    hierarchical_pair_estimate_multiplier_;
                result.group_publication_commits =
                    group_publication_commits_;
                result.group_publication_failures =
                    group_publication_failures_;
                result.group_transition_lease_count =
                    group_transition_leases_.size();
                result.group_active_cover_count = 0;
                for (const GroupPublicationDiagnostic&
                     diagnostic : group_diagnostics_) {
                    if (diagnostic.admitted &&
                        !diagnostic.retired) {
                        ++result.group_active_cover_count;
                    }
                    result.publication_groups.push_back(
                        group_diagnostic_summary(
                            diagnostic));
                }
                result.manager_selected_set_failures =
                    manager_selected_set_failures_;
                result.last_worker_prepare_us =
                    last_worker_prepare_us_;
                result.max_worker_prepare_us =
                    max_worker_prepare_us_;
                result.total_worker_prepare_us =
                    total_worker_prepare_us_;
                result.last_main_prepare_us =
                    last_main_prepare_us_;
                result.max_main_prepare_us =
                    max_main_prepare_us_;
                result.total_main_prepare_us =
                    total_main_prepare_us_;
                result.last_upload_completion_us =
                    last_upload_completion_us_;
                result.max_upload_completion_us =
                    max_upload_completion_us_;
                result.total_upload_completion_us =
                    total_upload_completion_us_;
                result.last_cleanup_us = last_cleanup_us_;
                result.max_cleanup_us = max_cleanup_us_;
                result.total_cleanup_us = total_cleanup_us_;
                context = context_;
                accessor = accessor_;
                hierarchical_range_limiter =
                    hierarchical_range_limiter_;
                resources = resources_;
                evidence = evidence_;
                conversion_baseline =
                    conversion_baseline_;
                transition_budget_lease =
                    transition_budget_lease_;
                transition_budget_generation =
                    transition_budget_generation_;
                staging_budget_leases =
                    staging_budget_leases_;
            }

            result.feature_contract_id =
                std::string(
                    gaussian::
                        legacy_ldg_feature_adapter_id);
            result.source_profile =
                std::string(gaussian::legacy_ldg_source_profile);
            result.normalizer_profile =
                std::string(
                    gaussian::legacy_ldg_normalizer_profile);
            result.bridge_profile =
                std::string(gaussian::legacy_ldg_bridge_profile);
            result.tileset_generation =
                context.tileset_generation;
            if (context.budget_coordinator != nullptr) {
                const SpatialBudgetConfig& budget =
                    context.budget_coordinator->config();
                const SpatialBudgetSnapshot device_budget =
                    context.budget_coordinator->snapshot();
                result.configured_device_gpu_bytes =
                    budget.device_gpu_bytes;
                result.configured_device_staging_bytes =
                    budget.device_staging_bytes;
                result.configured_world_decoded_bytes =
                    budget.world_decoded_bytes;
                result.configured_world_transition_bytes =
                    budget.world_transition_bytes;
                result.configured_view_workspace_bytes =
                    budget.view_workspace_bytes;
                result.configured_cesium_cached_bytes =
                    context.scene_binding.gaussian_profile.enabled
                    ? budget.cesium_maximum_cached_bytes
                    : std::min<std::uint64_t>(
                          256ULL * 1024ULL * 1024ULL,
                          budget.cesium_maximum_cached_bytes);
                result.configured_simultaneous_tile_loads =
                    context.scene_binding.gaussian_profile.enabled
                    ? budget.maximum_simultaneous_tile_loads
                    : std::min<std::uint32_t>(
                          8,
                          budget.maximum_simultaneous_tile_loads);
                result.core_physical_gpu_peak_bytes =
                    device_budget.physical_gpu.peak;
                result.core_staging_peak_bytes =
                    device_budget.staging.peak;
                if (const auto world_budget =
                        context.budget_coordinator->world_snapshot(
                            context.world_owner_id)) {
                    result.core_decoded_cpu_peak_bytes =
                        world_budget->decoded.peak;
                    result.core_transition_peak_bytes =
                        world_budget->transition.peak;
                }
            }

            std::vector<SpatialContentOwnerTag> selected;
            std::vector<SpatialContentOwnerTag> displayable;
            std::vector<SpatialContentOwnerTag> fading;
            if (context.valid()) {
                selected =
                    context.readiness->selected_content();
                displayable =
                    context.readiness->displayable_content();
                fading =
                    context.selected_set_adapter->
                        fading_content(
                            context.tileset_generation);
                result.selection_generation =
                    context.selected_set_adapter->snapshot()
                        .last_selection_generation;
                result.selected_set_content_failure_latched =
                    failed_selection_generation != 0 &&
                    failed_selection_generation ==
                        result.selection_generation;
            }

            for (const auto& resource : resources) {
                if (!resource) {
                    continue;
                }
                for (const GaussianBudgetLease& lease :
                     resource->budget_leases) {
                    if (resource->retirement_started ||
                        lease.retirement_started) {
                        add_saturated(
                            result.pending_retirement_bytes,
                            lease.bytes);
                        continue;
                    }
                    switch (lease.category) {
                        case SpatialBudgetCategory::decoded_cpu:
                            add_saturated(
                                result.cpu_bytes,
                                lease.bytes);
                            break;
                        case SpatialBudgetCategory::physical_gpu:
                            add_saturated(
                                result.gpu_bytes,
                                lease.bytes);
                            break;
                        case SpatialBudgetCategory::staging_upload:
                            add_saturated(
                                result.staging_bytes,
                                lease.bytes);
                            break;
                        case SpatialBudgetCategory::transition:
                            add_saturated(
                                result.transition_bytes,
                                lease.bytes);
                            break;
                        case SpatialBudgetCategory::view_workspace:
                            break;
                    }
                }

                const bool is_selected =
                    contains_tag(selected, resource->tag);
                const bool is_displayable =
                    contains_tag(
                        displayable,
                        resource->tag);
                const bool is_fading =
                    contains_tag(fading, resource->tag);
                if (is_selected) {
                    result.selected_content.push_back(
                        resource->source_uri);
                }
                if (resource->retirement_started ||
                    is_fading ||
                    (is_displayable && !is_selected)) {
                    result.retiring_content.push_back(
                        resource->source_uri);
                }

                if (resource->hierarchical_v4 &&
                    resource->hierarchical_content) {
                    std::scoped_lock hierarchical_lock(
                        resource->hierarchical_mutex);
                    result.hierarchical_active_chunks +=
                        resource->hierarchical_active_lods.size();
                    if (resource->hierarchical_active_lods.size() ==
                        resource->hierarchical_content->chunks.size()) {
                        for (std::size_t chunk_index = 0;
                             chunk_index < resource->
                                 hierarchical_active_lods.size();
                             ++chunk_index) {
                            const std::uint32_t level = resource->
                                hierarchical_active_lods[chunk_index];
                            if (level < 5) {
                                add_saturated(
                                    result.hierarchical_active_splats,
                                    resource->hierarchical_content->
                                        chunks[chunk_index]
                                        .lods[level]
                                        .cumulative_count);
                            }
                        }
                    }
                }
            }
            sort_unique(result.selected_content);
            sort_unique(result.retiring_content);

            if (hierarchical_range_limiter) {
                result.hierarchical_range_requests_started =
                    hierarchical_range_limiter->started();
                result.hierarchical_range_requests_completed =
                    hierarchical_range_limiter->completed();
                result.hierarchical_range_requests_failed =
                    hierarchical_range_limiter->failed();
                result.hierarchical_range_stale_completions =
                    hierarchical_range_limiter->stale_completions();
                result.hierarchical_range_concurrency_current =
                    hierarchical_range_limiter->in_flight();
                result.hierarchical_range_concurrency_peak =
                    hierarchical_range_limiter->peak();
                result.hierarchical_range_bytes_current =
                    hierarchical_range_limiter->in_flight_bytes();
                result.hierarchical_range_bytes_peak =
                    hierarchical_range_limiter->peak_bytes();
            }

            gaussian::LegacyLdgAssetAccessorSnapshot
                accessor_snapshot;
            if (accessor) {
                accessor_snapshot = accessor->snapshot();
                result.root_requests =
                    accessor_snapshot.root_requests;
                result.root_normalization_failures =
                    accessor_snapshot
                        .root_normalization_failures;
                result.content_requests =
                    accessor_snapshot.content_requests;
                result.content_io_started =
                    accessor_snapshot.content_io_started;
                result.successful_content_io =
                    accessor_snapshot
                        .successful_ply_body_reads;
                result.rejected_before_io =
                    accessor_snapshot.rejected_before_io;
                result.duplicate_content_requests =
                    accessor_snapshot
                        .duplicate_content_requests;
                result.request_budget_denials =
                    accessor_snapshot
                        .request_budget_denials;
                result.decode_budget_denials =
                    accessor_snapshot
                        .decode_budget_denials;
                result.predecode_profile_rejections =
                    accessor_snapshot
                        .predecode_profile_rejections;
                result.predecode_budget_claims =
                    accessor_snapshot
                        .predecode_budget_claims;
                result.pending_predecode_budget_leases =
                    accessor_snapshot
                        .pending_predecode_budget_leases;
                result.request_concurrency_current =
                    accessor_snapshot
                        .in_flight_content_uris.size();
                result.request_concurrency_peak =
                    accessor_snapshot
                        .peak_in_flight_content_requests;
                add_saturated(
                    result.cpu_bytes,
                    accessor_snapshot
                        .pending_predecode_decoded_bytes);
                add_saturated(
                    result.transition_bytes,
                    accessor_snapshot
                        .pending_predecode_transition_bytes);
                add_saturated(
                    result.staging_bytes,
                    accessor_snapshot
                        .pending_predecode_staging_bytes);
                add_saturated(
                    result.gpu_bytes,
                    accessor_snapshot
                        .pending_predecode_gpu_bytes);
                result.budget_denials +=
                    result.request_budget_denials +
                    result.decode_budget_denials;
                result.approved_content =
                    accessor_snapshot
                        .approved_content_uris;
                sort_unique(result.approved_content);
            }
            if (transition_budget_lease.has_value()) {
                result.transition_selected_set_lease_count = 1;
                result.transition_selected_set_generation =
                    transition_budget_generation;
                if (transition_budget_lease->
                        retirement_started) {
                    add_saturated(
                        result.pending_retirement_bytes,
                        transition_budget_lease->bytes);
                } else {
                    add_saturated(
                        result.transition_bytes,
                        transition_budget_lease->bytes);
                }
            }
            if (!staging_budget_leases.empty()) {
                // Incremental coordinator tickets form one logical
                // high-water staging pool. They are not per-resource
                // lifetime charges and are all retired together once no
                // matching upload remains pending.
                result.staging_high_water_lease_count = 1;
                result.staging_high_water_lease_segment_count =
                    staging_budget_leases.size();
            }
            for (const GaussianBudgetLease& lease :
                 staging_budget_leases) {
                if (lease.retirement_started) {
                    add_saturated(
                        result.pending_retirement_bytes,
                        lease.bytes);
                } else {
                    add_saturated(
                        result.staging_bytes,
                        lease.bytes);
                }
            }
            result.temporary_peak_bytes = result.cpu_bytes;
            add_saturated(
                result.temporary_peak_bytes,
                result.gpu_bytes);
            add_saturated(
                result.temporary_peak_bytes,
                result.staging_bytes);
            add_saturated(
                result.temporary_peak_bytes,
                result.transition_bytes);

            for (const auto& source :
                 accessor_snapshot.in_flight_content_uris) {
                if (!contains_uri(
                        result.selected_content,
                        source) &&
                    (result.approved_content.empty() ||
                     contains_uri(
                         result.approved_content,
                         source))) {
                    // A request made by Cesium's own load queue is the
                    // authoritative content-preparation candidate while it
                    // has not yet entered tilesToRenderThisFrame. A decoded
                    // resource merely retained in Cesium's CPU cache is not
                    // prefetch and must not re-enter eligible_g.
                    result.prefetch_content.push_back(source);
                }
            }
            sort_unique(result.prefetch_content);
            result.eligible_content = set_union_uris(
                result.selected_content,
                result.prefetch_content);

            std::map<
                std::string,
                gaussian::LegacyLdgPlyConversionRecord>
                conversions;
            for (const auto& record :
                 gaussian::legacy_ldg_ply_conversion_journal()) {
                const auto baseline =
                    conversion_baseline.find(
                        record.converter_content_identity);
                gaussian::LegacyLdgPlyConversionRecord
                    delta = record;
                if (baseline != conversion_baseline.end()) {
                    delta.invocations =
                        delta.invocations >=
                                baseline->second.first
                        ? delta.invocations -
                              baseline->second.first
                        : 0;
                    delta.successes =
                        delta.successes >=
                                baseline->second.second
                        ? delta.successes -
                              baseline->second.second
                        : 0;
                }
                if (!result.approved_content.empty() &&
                    !contains_uri(
                        result.approved_content,
                        delta.source_uri)) {
                    continue;
                }
                if (delta.invocations != 0 ||
                    delta.successes != 0) {
                    result.converter_invocations +=
                        delta.invocations;
                    result.converter_successes +=
                        delta.successes;
                    conversions.emplace(
                        delta.converter_content_identity,
                        std::move(delta));
                }
            }

            for (const auto& source :
                 accessor_snapshot.in_flight_content_uris) {
                if (contains_uri(
                        result.eligible_content,
                        source)) {
                    result.requested_content.push_back(
                        source);
                }
            }
            sort_unique(result.requested_content);

            for (const auto& resource : resources) {
                if (!resource || !resource->evidence) {
                    continue;
                }
                const bool eligible =
                    contains_uri(
                        result.eligible_content,
                        resource->source_uri);
                if (eligible &&
                    resource->evidence->decoded &&
                    !resource->evidence->failed &&
                    !resource->evidence->cancelled) {
                    result.decoded_content.push_back(
                        resource->source_uri);
                }
                if (eligible && resource->gpu_ready &&
                    !resource->retirement_started) {
                    result.ready_content.push_back(
                        resource->source_uri);
                    result.resident_content.push_back(
                        resource->source_uri);
                }
            }
            sort_unique(result.decoded_content);
            sort_unique(result.ready_content);
            sort_unique(result.resident_content);

            result.content_evidence.reserve(
                evidence.size());
            for (const auto& source_evidence : evidence) {
                if (!source_evidence) {
                    continue;
                }
                SpatialFeatureContentEvidence entry =
                    *source_evidence;
                entry.selected = contains_uri(
                    result.selected_content,
                    entry.source_uri);
                entry.prefetched = contains_uri(
                    result.prefetch_content,
                    entry.source_uri);
                entry.ready = contains_uri(
                    result.ready_content,
                    entry.source_uri);
                entry.resident = contains_uri(
                    result.resident_content,
                    entry.source_uri);
                entry.retiring = contains_uri(
                    result.retiring_content,
                    entry.source_uri);
                entry.selection_generation =
                    result.selection_generation;
                entry.source_io_count = contains_uri(
                    accessor_snapshot
                        .successful_content_uris,
                    entry.source_uri)
                    ? 1
                    : 0;
                const auto conversion =
                    conversions.find(
                        entry.converter_content_identity);
                entry.converter_decode_count =
                    conversion == conversions.end()
                    ? 0
                    : conversion->second.invocations;
                if (entry.selected) {
                    entry.request_cause = "selected";
                } else if (entry.prefetched) {
                    entry.request_cause = "prefetch";
                } else if (entry.retiring) {
                    entry.request_cause = "retiring";
                }
                result.content_evidence.push_back(
                    std::move(entry));
            }
            std::ranges::sort(
                result.content_evidence,
                [](const auto& left, const auto& right) {
                    return left.source_uri <
                        right.source_uri;
                });
        } catch (...) {
            result.safe_to_release = false;
        }
        return result;
    }

private:
    struct FrontierSnapshotPayload final {
        SpatialGeneration tileset_generation = 0;
        bool selection_complete = false;
        bool render_frontier_complete = false;
        std::set<std::string> selected_uris;
        std::set<std::string> render_frontier_uris;
        std::map<std::string, std::string>
            content_uri_by_identity;
        std::map<std::string, std::string>
            priority_by_content_identity;

        bool operator==(
            const FrontierSnapshotPayload&) const = default;
    };

    struct FrontierResourceStamp final {
        bool present = false;
        SpatialContentOwnerTag tag{};
        bool retirement_started = false;
        bool main_prepared = false;
        bool selected = false;
        bool covered_replacement = false;
        std::string source_uri;
        std::string resident_base_identity;
        std::string enhancement_identity;
        std::string hierarchical_candidate_identity;
    };

    [[nodiscard]] CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    prepare_hierarchical_in_load_thread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
        const glm::dmat4& transform,
        const SpatialFeaturePrepareContext& context,
        const std::shared_ptr<
            gaussian::LegacyLdgNormalizingAssetAccessor>& accessor,
        std::string_view converter_identity,
        std::chrono::steady_clock::time_point started) {
        if (!accessor || !tile_load_result.pCompletedRequest ||
            converter_identity.empty()) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        const std::string source_uri = redacted_uri(
            tile_load_result.pCompletedRequest->url());
        const std::optional<gaussian::HierarchicalGaussianContent>
            hierarchical_content =
                accessor->hierarchical_content(source_uri);
        const std::optional<std::string> payload_uri =
            accessor->hierarchical_payload_uri(source_uri);
        if (!hierarchical_content || !payload_uri ||
            hierarchical_content->chunks.empty()) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        std::string partitioned_content_identity;
        try {
            partitioned_content_identity =
                gaussian::make_legacy_ldg_partitioned_content_identity(
                    context.scene_binding.security_partition_id,
                    converter_identity);
        } catch (...) {
            partitioned_content_identity.clear();
        }
        if (partitioned_content_identity.empty()) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        std::shared_ptr<GaussianResource> resource;
        try {
            resource = std::make_shared<GaussianResource>();
            resource->hierarchical_v4 = true;
            resource->hierarchical_content = hierarchical_content;
            resource->hierarchical_payload_uri = *payload_uri;
            resource->hierarchical_async_system =
                std::make_shared<CesiumAsync::AsyncSystem>(
                    async_system);
            resource->tile_transform = transform;
            resource->source_uri = source_uri;
            resource->converter_content_identity =
                std::string(converter_identity);
            resource->content_identity =
                std::move(partitioned_content_identity);
            resource->resident_identity_prefix =
                resource->content_identity + "-";
            resource->resident_base_identity =
                resource->content_identity + "-" +
                hierarchical_content->payload_artifact_id +
                "-lod0";
            resource->worker_started = started;
            resource->evidence =
                std::make_shared<SpatialFeatureContentEvidence>();
            resource->evidence->source_uri = resource->source_uri;
            resource->evidence->converter_content_identity =
                resource->converter_content_identity;
            resource->evidence->content_identity =
                resource->content_identity;
            resource->evidence->request_cause =
                "cesium_hierarchical_ticket";
            resource->evidence->source_profile =
                std::string(gaussian::legacy_ldg_source_profile);
            resource->evidence->normalizer_profile =
                std::string(gaussian::legacy_ldg_normalizer_profile);
            resource->evidence->bridge_profile =
                std::string(gaussian::legacy_ldg_bridge_profile);
            resource->evidence->source_io_count = 0;
            resource->evidence->converter_decode_count = 0;
            resource->evidence->load_prepare_count = 1;
            resource->evidence->decoded = false;
        } catch (...) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        bool tracked = false;
        try {
            std::scoped_lock lock(mutex_);
            if (context_bound_ && accepting_work_ &&
                context_.tileset_generation ==
                    context.tileset_generation) {
                evidence_.push_back(resource->evidence);
                resources_.push_back(resource);
                resource->worker_prepare_us = elapsed_us(started);
                record_timing(
                    resource->worker_prepare_us,
                    last_worker_prepare_us_,
                    max_worker_prepare_us_,
                    total_worker_prepare_us_);
                tracked = true;
            }
        } catch (...) {
            tracked = false;
        }
        if (!tracked) {
            remove_resource(resource);
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        std::unique_ptr<GaussianHandle> handle;
        try {
            handle = std::make_unique<GaussianHandle>(
                GaussianHandle{resource});
            Cesium3DTilesSelection::TileLoadResultAndRenderResources result{
                .result = std::move(tile_load_result),
                .pRenderResources = handle.get(),
            };
            auto future = async_system.createResolvedFuture(
                std::move(result));
            handle.release();
            return future;
        } catch (...) {
            remove_resource(resource);
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
    }

    [[nodiscard]] static bool mark_hierarchical_coarse_range_failure_locked(
        GaussianResource& resource,
        std::size_t chunk_index) noexcept {
        if (chunk_index >= resource.hierarchical_range_states.size() ||
            chunk_index >= resource.hierarchical_range_retry_counts.size()) {
            resource.hierarchical_coarse_failed = true;
            resource.hierarchical_coarse_pending = false;
            return true;
        }
        auto& attempts =
            resource.hierarchical_range_retry_counts[chunk_index][0];
        if (attempts < std::numeric_limits<std::uint8_t>::max()) {
            ++attempts;
        }
        const bool terminal =
            attempts >= hierarchical_maximum_range_attempts;
        resource.hierarchical_range_states[chunk_index][0] =
            terminal ? 3 : 0;
        resource.hierarchical_coarse_failed = terminal;
        resource.hierarchical_coarse_pending = !terminal;
        return terminal;
    }

    [[nodiscard]] bool advance_hierarchical_coarse_load(
        const std::shared_ptr<GaussianResource>& resource) noexcept {
        if (!resource || !resource->hierarchical_v4 ||
            !resource->hierarchical_content ||
            !resource->hierarchical_async_system ||
            resource->hierarchical_payload_uri.empty()) {
            return false;
        }
        std::shared_ptr<
            gaussian::LegacyLdgNormalizingAssetAccessor> accessor;
        std::shared_ptr<HierarchicalRangeLimiter> limiter;
        {
            std::scoped_lock lock(mutex_);
            accessor = accessor_;
            limiter = hierarchical_range_limiter_;
        }
        if (!accessor || !accessor->hierarchical_sidecar_ready() ||
            !limiter) {
            return false;
        }
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (resource->hierarchical_coarse_ready) {
                return true;
            }
            if (resource->hierarchical_coarse_failed ||
                resource->hierarchical_cancelled.load(
                    std::memory_order_acquire)) {
                return false;
            }
            const std::size_t chunk_count =
                resource->hierarchical_content->chunks.size();
            if (chunk_count == 0) {
                resource->hierarchical_coarse_failed = true;
                return false;
            }
            if (resource->hierarchical_range_states.empty()) {
                resource->hierarchical_range_states.resize(chunk_count);
                resource->hierarchical_range_retry_counts.resize(chunk_count);
                resource->hierarchical_range_requests.resize(chunk_count);
                resource->hierarchical_range_futures.resize(chunk_count);
                resource->hierarchical_active_lods.assign(chunk_count, 0);
                resource->hierarchical_target_lods.assign(chunk_count, 0);
                resource->hierarchical_starvation_ages.assign(chunk_count, 0);
            } else if (
                    resource->hierarchical_range_states.size() !=
                        chunk_count ||
                    resource->hierarchical_range_retry_counts.size() !=
                        chunk_count ||
                resource->hierarchical_range_requests.size() !=
                    chunk_count ||
                    resource->hierarchical_range_futures.size() !=
                        chunk_count ||
                    resource->hierarchical_active_lods.size() !=
                        chunk_count ||
                    resource->hierarchical_target_lods.size() !=
                        chunk_count ||
                    resource->hierarchical_starvation_ages.size() !=
                        chunk_count) {
                resource->hierarchical_coarse_failed = true;
                return false;
            }
            resource->hierarchical_coarse_pending = true;
        }

        bool launched = false;
        while (limiter->try_acquire()) {
            std::size_t chunk_index =
                std::numeric_limits<std::size_t>::max();
            gaussian::HierarchicalGaussianLodRange coarse;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                if (resource->hierarchical_coarse_failed ||
                    resource->hierarchical_cancelled.load(
                        std::memory_order_acquire)) {
                    limiter->release(false, true);
                    return false;
                }
                for (std::size_t index = 0;
                     index < resource->hierarchical_range_states.size();
                     ++index) {
                    if (resource->hierarchical_range_states[index][0] == 0) {
                        chunk_index = index;
                        break;
                    }
                }
                if (chunk_index ==
                    std::numeric_limits<std::size_t>::max()) {
                    limiter->release_unused();
                    break;
                }
                coarse = resource->hierarchical_content->
                    chunks[chunk_index].lods[0];
                if (coarse.length == 0) {
                    resource->hierarchical_coarse_failed = true;
                    resource->hierarchical_coarse_pending = false;
                    limiter->release(false, false);
                    return false;
                }
                resource->hierarchical_range_states[chunk_index][0] = 1;
            }
            if (!limiter->try_reserve_bytes(coarse.length)) {
                {
                    std::scoped_lock lock(resource->hierarchical_mutex);
                    if (chunk_index <
                            resource->hierarchical_range_states.size() &&
                        resource->hierarchical_range_states[chunk_index][0] ==
                            1) {
                        resource->hierarchical_range_states[chunk_index][0] =
                            0;
                    }
                }
                limiter->release_unused();
                break;
            }
            launched = true;
            try {
                auto completion = accessor->get_range(
                    *resource->hierarchical_async_system,
                    resource->hierarchical_payload_uri,
                    coarse.offset,
                    coarse.length)
                    .thenImmediately(
                        [weak_resource =
                             std::weak_ptr<GaussianResource>(resource),
                         limiter,
                         chunk_index,
                         range_bytes = coarse.length](
                            std::shared_ptr<
                                CesiumAsync::IAssetRequest>&& response) {
                            const std::shared_ptr<GaussianResource>
                                locked = weak_resource.lock();
                            if (!locked) {
                                limiter->release(
                                    false,
                                    true,
                                    range_bytes);
                                return;
                            }
                            bool accepted = false;
                            bool stale = false;
                            {
                                std::scoped_lock lock(
                                    locked->hierarchical_mutex);
                                stale = locked->hierarchical_cancelled.load(
                                    std::memory_order_acquire);
                                if (!stale && response &&
                                    response->response() &&
                                    response->response()->statusCode() ==
                                        206 &&
                                    chunk_index < locked->
                                        hierarchical_range_requests.size() &&
                                    locked->hierarchical_range_states[
                                        chunk_index][0] == 1) {
                                    locked->hierarchical_range_requests[
                                        chunk_index][0] = std::move(response);
                                    locked->hierarchical_range_states[
                                        chunk_index][0] = 2;
                                    ++locked->hierarchical_coarse_completed;
                                    accepted = true;
                                    if (locked->
                                            hierarchical_coarse_completed ==
                                        locked->hierarchical_range_requests
                                            .size()) {
                                        auto built =
                                            build_hierarchical_active_page(
                                                *locked,
                                                locked->
                                                    hierarchical_active_lods);
                                        locked->hierarchical_coarse_ready =
                                            built.has_value();
                                        if (built) {
                                            locked->payload =
                                                std::move(built->payload);
                                            locked->page_descriptor =
                                                std::move(built->descriptor);
                                            locked->resident_base_identity =
                                                std::move(
                                                    built->resident_identity);
                                        }
                                        locked->hierarchical_coarse_pending =
                                            false;
                                        locked->hierarchical_coarse_failed =
                                            !locked->
                                                hierarchical_coarse_ready;
                                        accepted = locked->
                                            hierarchical_coarse_ready;
                                    }
                                } else if (!stale) {
                                    (void)
                                        mark_hierarchical_coarse_range_failure_locked(
                                            *locked,
                                            chunk_index);
                                }
                            }
                            limiter->release(
                                accepted,
                                stale,
                                range_bytes);
                        })
                    .catchImmediately(
                        [weak_resource =
                             std::weak_ptr<GaussianResource>(resource),
                         limiter,
                         chunk_index,
                         range_bytes = coarse.length](std::exception&&) {
                            const std::shared_ptr<GaussianResource>
                                locked = weak_resource.lock();
                            bool stale = true;
                            if (locked) {
                                std::scoped_lock lock(
                                    locked->hierarchical_mutex);
                                stale = locked->hierarchical_cancelled.load(
                                    std::memory_order_acquire);
                                if (!stale) {
                                    (void)
                                        mark_hierarchical_coarse_range_failure_locked(
                                            *locked,
                                            chunk_index);
                                }
                            }
                            limiter->release(
                                false,
                                stale,
                                range_bytes);
                        });
                {
                    std::scoped_lock lock(resource->hierarchical_mutex);
                    resource->hierarchical_range_futures[chunk_index][0]
                        .emplace(std::move(completion).share());
                }
            } catch (...) {
                std::scoped_lock lock(resource->hierarchical_mutex);
                const bool terminal =
                    mark_hierarchical_coarse_range_failure_locked(
                        *resource,
                        chunk_index);
                limiter->release(false, false, coarse.length);
                return !terminal;
            }
        }
        std::scoped_lock lock(resource->hierarchical_mutex);
        return launched || resource->hierarchical_coarse_pending ||
            resource->hierarchical_coarse_ready;
    }

    static void mark_hierarchical_range_failure_locked(
        GaussianResource& resource,
        std::size_t chunk_index,
        std::uint32_t level_index) noexcept {
        if (chunk_index >= resource.hierarchical_range_states.size() ||
            chunk_index >= resource.hierarchical_range_retry_counts.size() ||
            level_index >= 5) {
            resource.hierarchical_terminal_range_failure = true;
            return;
        }
        if (chunk_index >= resource.hierarchical_target_lods.size() ||
            !resource.hierarchical_refinement_pending ||
            resource.hierarchical_target_lods[chunk_index] < level_index) {
            // The immutable response belonged to an upgrade that has since
            // been coalesced away. A stale failure must not poison the
            // newest target or consume its retry allowance.
            resource.hierarchical_range_states[chunk_index][level_index] = 0;
            return;
        }
        auto& attempts =
            resource.hierarchical_range_retry_counts[chunk_index][level_index];
        if (attempts < std::numeric_limits<std::uint8_t>::max()) {
            ++attempts;
        }
        if (attempts >= hierarchical_maximum_range_attempts) {
            resource.hierarchical_range_states[chunk_index][level_index] = 3;
            resource.hierarchical_terminal_range_failure = true;
        } else {
            // The immutable range remains absent and may be retried by the
            // same ticket. Do not reset the active target: an older camera
            // callback must not cancel a newer coalesced refinement plan.
            resource.hierarchical_range_states[chunk_index][level_index] = 0;
        }
    }

    [[nodiscard]] std::uint32_t
    advance_hierarchical_refinement_ranges(
        const std::shared_ptr<GaussianResource>& resource,
        std::uint32_t maximum_launches) noexcept {
        if (!resource || maximum_launches == 0 ||
            !resource->hierarchical_v4 ||
            !resource->hierarchical_content ||
            !resource->hierarchical_async_system ||
            resource->hierarchical_payload_uri.empty()) {
            return 0;
        }
        std::shared_ptr<
            gaussian::LegacyLdgNormalizingAssetAccessor> accessor;
        std::shared_ptr<HierarchicalRangeLimiter> limiter;
        {
            std::scoped_lock lock(mutex_);
            accessor = accessor_;
            limiter = hierarchical_range_limiter_;
        }
        if (!accessor || !limiter ||
            !accessor->hierarchical_sidecar_ready()) {
            return 0;
        }

        std::uint32_t launched = 0;
        while (launched < maximum_launches && limiter->try_acquire()) {
            std::size_t chunk_index = 0;
            std::uint32_t level_index = 0;
            gaussian::HierarchicalGaussianLodRange range;
            bool found = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                if (resource->hierarchical_cancelled.load(
                        std::memory_order_acquire) ||
                    !resource->hierarchical_refinement_pending ||
                    resource->hierarchical_swap_submitted ||
                    resource->hierarchical_target_lods.size() !=
                        resource->hierarchical_content->chunks.size() ||
                    resource->hierarchical_range_states.size() !=
                        resource->hierarchical_content->chunks.size()) {
                    limiter->release_unused();
                    break;
                }
                for (std::size_t index = 0;
                     index < resource->hierarchical_target_lods.size() &&
                     !found;
                     ++index) {
                    const std::uint32_t target =
                        resource->hierarchical_target_lods[index];
                    if (target >= 5) {
                        resource->hierarchical_refinement_pending = false;
                        resource->hierarchical_target_lods =
                            resource->hierarchical_active_lods;
                        break;
                    }
                    for (std::uint32_t level = 1;
                         level <= target;
                         ++level) {
                        if (resource->hierarchical_range_states[index][level] ==
                            0) {
                            chunk_index = index;
                            level_index = level;
                            range = resource->hierarchical_content->
                                chunks[index].lods[level];
                            resource->hierarchical_range_states[index][level] =
                                1;
                            found = true;
                            break;
                        }
                    }
                }
            }
            if (!found) {
                limiter->release_unused();
                break;
            }
            if (!limiter->try_reserve_bytes(range.length)) {
                {
                    std::scoped_lock lock(resource->hierarchical_mutex);
                    if (chunk_index <
                            resource->hierarchical_range_states.size() &&
                        level_index < 5 &&
                        resource->hierarchical_range_states
                            [chunk_index][level_index] == 1) {
                        resource->hierarchical_range_states
                            [chunk_index][level_index] = 0;
                    }
                }
                limiter->release_unused();
                break;
            }

            try {
                auto completion = accessor->get_range(
                    *resource->hierarchical_async_system,
                    resource->hierarchical_payload_uri,
                    range.offset,
                    range.length)
                    .thenImmediately(
                        [weak_resource =
                             std::weak_ptr<GaussianResource>(resource),
                         limiter,
                         chunk_index,
                         level_index,
                         range_bytes = range.length](
                            std::shared_ptr<
                                CesiumAsync::IAssetRequest>&& response) {
                            const std::shared_ptr<GaussianResource> locked =
                                weak_resource.lock();
                            if (!locked) {
                                limiter->release(
                                    false,
                                    true,
                                    range_bytes);
                                return;
                            }
                            bool accepted = false;
                            bool stale = false;
                            {
                                std::scoped_lock lock(
                                    locked->hierarchical_mutex);
                                stale = locked->hierarchical_cancelled.load(
                                    std::memory_order_acquire);
                                if (!stale && response &&
                                    response->response() &&
                                    response->response()->statusCode() == 206 &&
                                    chunk_index < locked->
                                        hierarchical_range_requests.size() &&
                                    level_index < 5 &&
                                    locked->hierarchical_range_states
                                        [chunk_index][level_index] == 1) {
                                    locked->hierarchical_range_requests
                                        [chunk_index][level_index] =
                                            std::move(response);
                                    locked->hierarchical_range_states
                                        [chunk_index][level_index] = 2;
                                    accepted = true;
                                } else if (!stale &&
                                           chunk_index < locked->
                                               hierarchical_range_states
                                                   .size() &&
                                           level_index < 5) {
                                    mark_hierarchical_range_failure_locked(
                                        *locked,
                                        chunk_index,
                                        level_index);
                                }
                            }
                            limiter->release(
                                accepted,
                                stale,
                                range_bytes);
                        })
                    .catchImmediately(
                        [weak_resource =
                             std::weak_ptr<GaussianResource>(resource),
                         limiter,
                         chunk_index,
                         level_index,
                         range_bytes = range.length](std::exception&&) {
                            const std::shared_ptr<GaussianResource> locked =
                                weak_resource.lock();
                            bool stale = true;
                            if (locked) {
                                std::scoped_lock lock(
                                    locked->hierarchical_mutex);
                                stale = locked->hierarchical_cancelled.load(
                                    std::memory_order_acquire);
                                if (!stale && chunk_index < locked->
                                        hierarchical_range_states.size() &&
                                    level_index < 5) {
                                    mark_hierarchical_range_failure_locked(
                                        *locked,
                                        chunk_index,
                                        level_index);
                                }
                            }
                            limiter->release(
                                false,
                                stale,
                                range_bytes);
                        });
                {
                    std::scoped_lock lock(resource->hierarchical_mutex);
                    resource->hierarchical_range_futures
                        [chunk_index][level_index]
                            .emplace(std::move(completion).share());
                }
                ++launched;
            } catch (...) {
                std::scoped_lock lock(resource->hierarchical_mutex);
                mark_hierarchical_range_failure_locked(
                    *resource,
                    chunk_index,
                    level_index);
                limiter->release(false, false, range.length);
                break;
            }
        }
        return launched;
    }

    [[nodiscard]] bool launch_hierarchical_candidate_build(
        const std::shared_ptr<GaussianResource>& resource) noexcept {
        if (!resource || !resource->hierarchical_async_system) {
            return false;
        }
        std::vector<std::uint32_t> target_lods;
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (resource->hierarchical_cancelled.load(
                    std::memory_order_acquire) ||
                !resource->hierarchical_refinement_pending ||
                resource->hierarchical_build_pending ||
                resource->hierarchical_build_ready ||
                resource->hierarchical_swap_submitted ||
                resource->hierarchical_target_lods ==
                    resource->hierarchical_active_lods ||
                resource->hierarchical_target_lods.size() !=
                    resource->hierarchical_range_states.size()) {
                return false;
            }
            for (std::size_t index = 0;
                 index < resource->hierarchical_target_lods.size();
                 ++index) {
                const std::uint32_t target =
                    resource->hierarchical_target_lods[index];
                if (target >= 5) {
                    return false;
                }
                for (std::uint32_t level = 0; level <= target; ++level) {
                    if (resource->hierarchical_range_states[index][level] !=
                        2) {
                        return false;
                    }
                }
            }
            target_lods = resource->hierarchical_target_lods;
            resource->hierarchical_build_lods = target_lods;
            resource->hierarchical_build_pending = true;
            resource->hierarchical_build_failed = false;
        }
        try {
            auto completion = resource->hierarchical_async_system
                ->runInWorkerThread(
                    [weak_resource =
                         std::weak_ptr<GaussianResource>(resource),
                     target_lods]()
                        -> std::optional<HierarchicalPageBuildResult> {
                        const std::shared_ptr<GaussianResource> locked =
                            weak_resource.lock();
                        if (!locked ||
                            locked->hierarchical_cancelled.load(
                                std::memory_order_acquire)) {
                            return std::nullopt;
                        }
                        return build_hierarchical_active_page(
                            *locked,
                            target_lods);
                    })
                .thenImmediately(
                    [weak_resource =
                         std::weak_ptr<GaussianResource>(resource),
                     target_lods](
                        std::optional<HierarchicalPageBuildResult>&& built) {
                        const std::shared_ptr<GaussianResource> locked =
                            weak_resource.lock();
                        if (!locked) {
                            return;
                        }
                        std::scoped_lock lock(locked->hierarchical_mutex);
                        locked->hierarchical_build_pending = false;
                        if (locked->hierarchical_cancelled.load(
                                std::memory_order_acquire) ||
                            !locked->hierarchical_refinement_pending ||
                            locked->hierarchical_target_lods != target_lods ||
                            !built) {
                            locked->hierarchical_build_failed =
                                !locked->hierarchical_cancelled.load(
                                    std::memory_order_acquire) &&
                                locked->hierarchical_target_lods == target_lods;
                            if (locked->hierarchical_build_failed) {
                                locked->hierarchical_refinement_pending = false;
                                locked->hierarchical_target_lods =
                                    locked->hierarchical_active_lods;
                            }
                            return;
                        }
                        locked->hierarchical_built_candidate_payload =
                            std::move(built->payload);
                        locked->hierarchical_built_candidate_descriptor =
                            std::move(built->descriptor);
                        locked->hierarchical_built_candidate_identity =
                            std::move(built->resident_identity);
                        locked->hierarchical_build_ready = true;
                        locked->hierarchical_build_failed = false;
                    })
                .catchImmediately(
                    [weak_resource =
                         std::weak_ptr<GaussianResource>(resource),
                     target_lods](std::exception&&) {
                        const std::shared_ptr<GaussianResource> locked =
                            weak_resource.lock();
                        if (!locked) {
                            return;
                        }
                        std::scoped_lock lock(locked->hierarchical_mutex);
                        locked->hierarchical_build_pending = false;
                        if (!locked->hierarchical_cancelled.load(
                                std::memory_order_acquire) &&
                            locked->hierarchical_target_lods == target_lods) {
                            locked->hierarchical_build_failed = true;
                            locked->hierarchical_refinement_pending = false;
                            locked->hierarchical_target_lods =
                                locked->hierarchical_active_lods;
                        }
                    });
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                resource->hierarchical_build_future.emplace(
                    std::move(completion).share());
            }
            return true;
        } catch (...) {
            std::scoped_lock lock(resource->hierarchical_mutex);
            resource->hierarchical_build_pending = false;
            resource->hierarchical_build_failed = true;
            resource->hierarchical_refinement_pending = false;
            resource->hierarchical_target_lods =
                resource->hierarchical_active_lods;
            return false;
        }
    }

    [[nodiscard]] static std::uint64_t
    hierarchical_loaded_range_bytes_locked(
        const GaussianResource& resource) noexcept {
        if (!resource.hierarchical_content ||
            resource.hierarchical_range_states.size() !=
                resource.hierarchical_content->chunks.size()) {
            return 0;
        }
        std::uint64_t result = 0;
        for (std::size_t index = 0;
             index < resource.hierarchical_range_states.size();
             ++index) {
            for (std::size_t level = 0; level < 5; ++level) {
                if (resource.hierarchical_range_states[index][level] == 2) {
                    add_saturated(
                        result,
                        resource.hierarchical_content->chunks[index]
                            .lods[level]
                            .length);
                }
            }
        }
        return result;
    }

    static void clear_hierarchical_built_candidate_locked(
        GaussianResource& resource) noexcept {
        resource.hierarchical_build_ready = false;
        resource.hierarchical_build_failed = false;
        resource.hierarchical_build_lods.clear();
        resource.hierarchical_built_candidate_payload = {};
        resource.hierarchical_built_candidate_descriptor.reset();
        resource.hierarchical_built_candidate_identity.clear();
    }

    [[nodiscard]] bool complete_hierarchical_swap(
        const std::shared_ptr<GaussianResource>& resource) noexcept {
        if (!resource) {
            return false;
        }
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (!resource->hierarchical_swap_submitted ||
                resource->hierarchical_target_lods.size() !=
                    resource->hierarchical_active_lods.size()) {
                return false;
            }
            const std::vector<std::uint32_t> previous_lods =
                resource->hierarchical_active_lods;
            resource->hierarchical_active_lods =
                resource->hierarchical_target_lods;
            for (std::size_t index = 0;
                 index < resource->hierarchical_active_lods.size() &&
                 index < resource->hierarchical_starvation_ages.size();
                 ++index) {
                if (resource->hierarchical_active_lods[index] !=
                    previous_lods[index]) {
                    resource->hierarchical_starvation_ages[index] = 0;
                }
            }
            resource->hierarchical_refinement_pending = false;
            resource->hierarchical_swap_submitted = false;
            resource->resident_base_identity =
                resource->hierarchical_candidate_resident_identity;
            resource->hierarchical_previous_payload = {};
            resource->hierarchical_previous_page_descriptor.reset();
            resource->hierarchical_previous_godot_resource.unref();
            resource->hierarchical_previous_resident_identity.clear();
            resource->hierarchical_candidate_resident_identity.clear();
            resource->hierarchical_candidate_expected_view_count = 0;
            resource->hierarchical_candidate_wait_refreshes = 0;
            resource->hierarchical_candidate_upload_ready = false;
            resource->hierarchical_candidate_budget_lease_baseline =
                std::numeric_limits<std::size_t>::max();
            resource->hierarchical_candidate_view_baselines.clear();
            clear_hierarchical_built_candidate_locked(*resource);
        }
        {
            std::scoped_lock lock(mutex_);
            ++hierarchical_swap_commits_;
        }
        return true;
    }

    [[nodiscard]] bool rollback_hierarchical_swap(
        const std::shared_ptr<GaussianResource>& resource,
        const SpatialFeaturePrepareContext& context,
        std::uint64_t denied_camera_generation,
        std::uint64_t denied_pair_capacity,
        bool pair_denial = true) noexcept {
        (void)context;
        if (!resource) {
            return false;
        }
        auto* node = reference_node(resource->node_id);
        godot::Node* manager = object_node(resource->manager_id);
        gaussian::LegacyLdgGaussianPayload previous_payload;
        std::shared_ptr<const gaussian::GaussianPageDescriptor>
            previous_descriptor;
        godot::Ref<gaussian::LegacyLdgGaussianResource> previous_resource;
        godot::Transform3D previous_transform;
        std::string previous_identity;
        std::vector<std::uint32_t> denied_lods;
        std::size_t candidate_budget_lease_baseline =
            std::numeric_limits<std::size_t>::max();
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (!resource->hierarchical_swap_submitted) {
                return false;
            }
            if (resource->hierarchical_previous_godot_resource.is_null() ||
                !resource->hierarchical_previous_page_descriptor ||
                resource->hierarchical_previous_resident_identity.empty()) {
                // Broken transition ownership must never block every later
                // v4 resource. Adopt the candidate state as terminal for this
                // swap and let the caller surface the invariant failure.
                resource->hierarchical_active_lods =
                    resource->hierarchical_target_lods;
                resource->resident_base_identity =
                    resource->hierarchical_candidate_resident_identity;
                resource->hierarchical_refinement_pending = false;
                resource->hierarchical_swap_submitted = false;
                resource->hierarchical_candidate_resident_identity.clear();
                resource->hierarchical_candidate_expected_view_count = 0;
                resource->hierarchical_candidate_wait_refreshes = 0;
                resource->hierarchical_candidate_upload_ready = false;
                resource->hierarchical_candidate_budget_lease_baseline =
                    std::numeric_limits<std::size_t>::max();
                resource->hierarchical_candidate_view_baselines.clear();
                resource->hierarchical_previous_payload = {};
                resource->hierarchical_previous_page_descriptor.reset();
                resource->hierarchical_previous_godot_resource.unref();
                resource->hierarchical_previous_resident_identity.clear();
                clear_hierarchical_built_candidate_locked(*resource);
                return false;
            }
            previous_payload = resource->hierarchical_previous_payload;
            previous_descriptor =
                resource->hierarchical_previous_page_descriptor;
            previous_resource =
                resource->hierarchical_previous_godot_resource;
            previous_transform = resource->hierarchical_previous_transform;
            previous_identity =
                resource->hierarchical_previous_resident_identity;
            denied_lods = resource->hierarchical_target_lods;
            candidate_budget_lease_baseline =
                resource->hierarchical_candidate_budget_lease_baseline;
        }
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            resource->payload = std::move(previous_payload);
            resource->page_descriptor = std::move(previous_descriptor);
            resource->godot_resource = previous_resource;
            resource->resident_base_identity =
                std::move(previous_identity);
            resource->hierarchical_target_lods =
                resource->hierarchical_active_lods;
            resource->hierarchical_refinement_pending = false;
            resource->hierarchical_swap_submitted = false;
            if (pair_denial) {
                resource->hierarchical_last_denied_camera_generation =
                    denied_camera_generation;
                resource->hierarchical_last_denied_pair_capacity =
                    denied_pair_capacity;
                resource->hierarchical_last_denied_lods =
                    std::move(denied_lods);
            }
            resource->hierarchical_previous_payload = {};
            resource->hierarchical_previous_page_descriptor.reset();
            resource->hierarchical_previous_godot_resource.unref();
            resource->hierarchical_previous_resident_identity.clear();
            resource->hierarchical_candidate_resident_identity.clear();
            resource->hierarchical_candidate_expected_view_count = 0;
            resource->hierarchical_candidate_wait_refreshes = 0;
            resource->hierarchical_candidate_upload_ready = false;
            resource->hierarchical_candidate_budget_lease_baseline =
                std::numeric_limits<std::size_t>::max();
            resource->hierarchical_candidate_view_baselines.clear();
            clear_hierarchical_built_candidate_locked(*resource);
        }
        if (candidate_budget_lease_baseline !=
            std::numeric_limits<std::size_t>::max()) {
            release_resource_budget_leases_from(
                context,
                *resource,
                candidate_budget_lease_baseline);
        }
        const bool renderer_restored = node != nullptr && manager != nullptr;
        if (renderer_restored) {
            node->configure(
                previous_resource,
                godot_string(resource->content_identity),
                static_cast<std::int64_t>(
                    resource->tag.content_generation));
            node->set_global_transform(previous_transform);
            manager->call("mark_resource_dirty", node);
            manager->call("mark_transform_dirty", node);
        }
        {
            std::scoped_lock lock(mutex_);
            if (pair_denial) {
                hierarchical_pair_estimate_multiplier_ = std::min(
                    64.0,
                    hierarchical_pair_estimate_multiplier_ * 1.5);
                ++hierarchical_pair_denials_;
            }
            ++hierarchical_swap_rollbacks_;
        }
        return renderer_restored;
    }

    [[nodiscard]] bool submit_hierarchical_candidate(
        const std::shared_ptr<GaussianResource>& resource,
        const SpatialFeaturePrepareContext& context,
        const HierarchicalRendererObservation& observation) noexcept {
        if (!resource || context.scene_binding.georeference == nullptr) {
            return false;
        }
        auto* node = reference_node(resource->node_id);
        godot::Node* manager = object_node(resource->manager_id);
        if (node == nullptr || manager == nullptr) {
            return false;
        }

        gaussian::LegacyLdgGaussianPayload candidate_payload;
        std::shared_ptr<const gaussian::GaussianPageDescriptor>
            candidate_descriptor;
        std::string candidate_identity;
        std::vector<std::uint32_t> target_lods;
        std::uint64_t loaded_range_bytes = 0;
        std::uint64_t old_page_bytes = 0;
        auto abandon_candidate = [&resource](
                                      const std::string& expected_identity,
                                      const std::vector<std::uint32_t>&
                                          expected_lods,
                                      bool build_failed) noexcept {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (resource->hierarchical_built_candidate_identity !=
                expected_identity) {
                return;
            }
            clear_hierarchical_built_candidate_locked(*resource);
            resource->hierarchical_candidate_wait_refreshes = 0;
            if (resource->hierarchical_target_lods == expected_lods) {
                resource->hierarchical_target_lods =
                    resource->hierarchical_active_lods;
                resource->hierarchical_refinement_pending = false;
                resource->hierarchical_build_failed = build_failed;
            }
        };
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (!resource->hierarchical_refinement_pending ||
                !resource->hierarchical_build_ready ||
                resource->hierarchical_swap_submitted ||
                !resource->hierarchical_built_candidate_descriptor ||
                resource->hierarchical_built_candidate_identity.empty()) {
                return false;
            }
            candidate_payload =
                resource->hierarchical_built_candidate_payload;
            candidate_descriptor =
                resource->hierarchical_built_candidate_descriptor;
            candidate_identity =
                resource->hierarchical_built_candidate_identity;
            target_lods = resource->hierarchical_target_lods;
            loaded_range_bytes =
                hierarchical_loaded_range_bytes_locked(*resource);
            old_page_bytes = resource->page_descriptor
                ? resource->page_descriptor->unaligned_bytes()
                : 0;
        }
        const auto candidate_view_baselines =
            observation.committed_view_baselines(
                resource->resident_base_identity);
        if (!candidate_descriptor) {
            abandon_candidate(candidate_identity, target_lods, true);
            return false;
        }
        if (candidate_view_baselines.empty()) {
            bool timed_out = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                auto& wait_refreshes =
                    resource->hierarchical_candidate_wait_refreshes;
                if (wait_refreshes <
                    std::numeric_limits<std::uint32_t>::max()) {
                    ++wait_refreshes;
                }
                timed_out = wait_refreshes >=
                    hierarchical_candidate_upload_timeout_refreshes;
            }
            if (timed_out) {
                abandon_candidate(candidate_identity, target_lods, false);
            }
            return false;
        }

        godot::Ref<gaussian::LegacyLdgGaussianResource> candidate_resource;
        candidate_resource.instantiate();
        if (candidate_resource.is_null() ||
            !candidate_resource->initialize(
                candidate_descriptor,
                resource->content_identity)) {
            abandon_candidate(candidate_identity, target_lods, true);
            return false;
        }
        SpatialGeoreferenceSnapshot georeference_snapshot;
        const std::optional<godot::Transform3D> transform =
            compose_transform(
                *resource,
                candidate_payload,
                *context.scene_binding.georeference,
                georeference_snapshot);
        if (!transform) {
            abandon_candidate(candidate_identity, target_lods, true);
            return false;
        }
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (resource->hierarchical_cancelled.load(
                    std::memory_order_acquire) ||
                resource->hierarchical_target_lods != target_lods ||
                resource->hierarchical_built_candidate_identity !=
                    candidate_identity) {
                clear_hierarchical_built_candidate_locked(*resource);
                return false;
            }
        }

        const std::uint64_t candidate_page_bytes =
            candidate_descriptor->unaligned_bytes();
        std::uint64_t decoded_high_water = loaded_range_bytes;
        add_saturated(decoded_high_water, old_page_bytes);
        add_saturated(decoded_high_water, candidate_page_bytes);
        std::uint64_t physical_high_water = old_page_bytes;
        add_saturated(physical_high_water, candidate_page_bytes);
        const std::size_t budget_lease_baseline =
            resource->budget_leases.size();
        if (decoded_high_water == 0 || physical_high_water == 0 ||
            !reserve_resource_budget(
                context,
                *resource,
                SpatialBudgetCategory::decoded_cpu,
                decoded_high_water) ||
            !reserve_resource_budget(
                context,
                *resource,
                SpatialBudgetCategory::physical_gpu,
                physical_high_water,
                resource->content_identity) ||
            !reserve_staging_budget(context, candidate_page_bytes)) {
            release_resource_budget_leases_from(
                context,
                *resource,
                budget_lease_baseline);
            abandon_candidate(candidate_identity, target_lods, false);
            std::scoped_lock lock(mutex_);
            ++budget_denials_;
            ++hierarchical_refinement_budget_denials_;
            return false;
        }

        bool invalid_after_budget = false;
        {
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (resource->hierarchical_cancelled.load(
                    std::memory_order_acquire) ||
                resource->hierarchical_target_lods != target_lods ||
                resource->hierarchical_built_candidate_identity !=
                    candidate_identity) {
                invalid_after_budget = true;
            } else {
                resource->hierarchical_previous_payload = resource->payload;
                resource->hierarchical_previous_page_descriptor =
                    resource->page_descriptor;
                resource->hierarchical_previous_godot_resource =
                    resource->godot_resource;
                resource->hierarchical_previous_transform =
                    node->get_global_transform();
                resource->hierarchical_previous_resident_identity =
                    resource->resident_base_identity;
                resource->payload = std::move(candidate_payload);
                resource->page_descriptor = std::move(candidate_descriptor);
                resource->godot_resource = candidate_resource;
                resource->hierarchical_candidate_resident_identity =
                    candidate_identity;
                resource->hierarchical_candidate_view_baselines =
                    candidate_view_baselines;
                resource->hierarchical_candidate_expected_view_count =
                    static_cast<std::uint32_t>(
                        candidate_view_baselines.size());
                resource->hierarchical_candidate_wait_refreshes = 0;
                resource->hierarchical_candidate_upload_ready = false;
                resource->hierarchical_candidate_budget_lease_baseline =
                    budget_lease_baseline;
                resource->hierarchical_swap_submitted = true;
                clear_hierarchical_built_candidate_locked(*resource);
            }
        }
        if (invalid_after_budget) {
            release_resource_budget_leases_from(
                context,
                *resource,
                budget_lease_baseline);
            abandon_candidate(candidate_identity, target_lods, false);
            return false;
        }
        node->configure(
            candidate_resource,
            godot_string(resource->content_identity),
            static_cast<std::int64_t>(
                resource->tag.content_generation));
        node->set_global_transform(*transform);
        manager->call("mark_resource_dirty", node);
        manager->call("mark_transform_dirty", node);
        resource->last_georeference_generation =
            georeference_snapshot.georeference_generation;
        resource->last_origin_rebase_generation =
            georeference_snapshot.origin_rebase_generation;
        {
            std::scoped_lock lock(mutex_);
            ++hierarchical_swap_submissions_;
        }
        return true;
    }

    void age_hierarchical_swaps_without_renderer(
        const SpatialFeaturePrepareContext& context,
        const std::vector<std::shared_ptr<GaussianResource>>& resources)
        noexcept {
        for (const auto& resource : resources) {
            if (!resource) {
                continue;
            }
            bool timed_out = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                if (!resource->hierarchical_swap_submitted) {
                    continue;
                }
                auto& wait_refreshes =
                    resource->hierarchical_candidate_wait_refreshes;
                if (wait_refreshes <
                    std::numeric_limits<std::uint32_t>::max()) {
                    ++wait_refreshes;
                }
                timed_out = wait_refreshes >=
                    hierarchical_candidate_upload_timeout_refreshes;
            }
            if (timed_out) {
                (void)rollback_hierarchical_swap(
                    resource,
                    context,
                    0,
                    0,
                    false);
            }
        }
    }

    [[nodiscard]] bool advance_hierarchical_refinement(
        const SpatialFeaturePrepareContext& context,
        const std::vector<std::shared_ptr<GaussianResource>>& resources)
        noexcept {
        const SpatialGaussianRuntimeProfile& profile =
            context.scene_binding.gaussian_profile;
        if (!profile.enabled ||
            profile.profile_identity !=
                "gdspatial.gaussian.streaming_profile.v4" ||
            profile.publication_policy !=
                SpatialGaussianRuntimeProfile::
                    publication_policy_hierarchical_chunk_frontier) {
            return true;
        }
        for (const auto& resource : resources) {
            if (!resource || !resource->hierarchical_v4) {
                continue;
            }
            bool terminal_range_failure = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                terminal_range_failure =
                    resource->hierarchical_terminal_range_failure;
            }
            if (terminal_range_failure) {
                (void)fail_main_resource(
                    resource,
                    context,
                    resource->owning_tile,
                    "hierarchical_refinement_range_retry_exhausted");
                return false;
            }
        }
        godot::Node* manager = nullptr;
        for (const auto& resource : resources) {
            if (resource && resource->hierarchical_v4 &&
                resource->main_prepared && resource->gpu_ready &&
                resource->selected && !resource->retirement_started) {
                manager = object_node(resource->manager_id);
                if (manager != nullptr) {
                    break;
                }
            }
        }
        if (manager == nullptr) {
            age_hierarchical_swaps_without_renderer(context, resources);
            return true;
        }
        const std::optional<HierarchicalRendererObservation> observed =
            hierarchical_renderer_observation(*manager);
        if (!observed) {
            age_hierarchical_swaps_without_renderer(context, resources);
            return true;
        }
        const HierarchicalRendererObservation& observation = *observed;
        std::uint64_t camera_generation = 0;
        bool settled = true;
        for (const HierarchicalQualityView& view :
             observation.quality_views) {
            camera_generation = std::max(
                camera_generation,
                view.camera_generation);
            settled = settled && view.settled;
        }
        if (camera_generation == 0) {
            return true;
        }
        // A moving camera must not wait for an obsolete settled upgrade.
        // Already-fetched immutable ranges remain reusable, but publication
        // is coalesced to the newest camera.  Coarsening is retained because
        // it reduces work and cannot violate the mandatory coarse cover.
        for (const auto& resource : resources) {
            if (!resource || !resource->hierarchical_v4) {
                continue;
            }
            std::scoped_lock lock(resource->hierarchical_mutex);
            if (resource->hierarchical_swap_submitted ||
                !resource->hierarchical_refinement_pending ||
                resource->hierarchical_target_camera_generation == 0 ||
                resource->hierarchical_target_camera_generation ==
                    camera_generation ||
                resource->hierarchical_target_lods.size() !=
                    resource->hierarchical_active_lods.size()) {
                continue;
            }
            bool has_upgrade = false;
            for (std::size_t index = 0;
                 index < resource->hierarchical_target_lods.size();
                 ++index) {
                has_upgrade = has_upgrade ||
                    resource->hierarchical_target_lods[index] >
                        resource->hierarchical_active_lods[index];
                resource->hierarchical_target_lods[index] = std::min(
                    resource->hierarchical_target_lods[index],
                    resource->hierarchical_active_lods[index]);
            }
            resource->hierarchical_target_camera_generation =
                camera_generation;
            if (!has_upgrade) {
                continue;
            }
            if (resource->hierarchical_build_ready) {
                clear_hierarchical_built_candidate_locked(*resource);
            }
            if (resource->hierarchical_target_lods ==
                resource->hierarchical_active_lods) {
                resource->hierarchical_refinement_pending = false;
            }
        }
        if (observation.maximum_logical_points != 0 &&
            observation.maximum_requested_pairs != 0) {
            const double observed_ratio =
                static_cast<double>(
                    observation.maximum_requested_pairs) /
                static_cast<double>(
                    observation.maximum_logical_points);
            std::scoped_lock lock(mutex_);
            hierarchical_pair_estimate_multiplier_ = std::clamp(
                std::max(
                    hierarchical_pair_estimate_multiplier_,
                    observed_ratio * 1.25),
                1.0,
                64.0);
        }

        for (const auto& resource : resources) {
            if (!resource || !resource->hierarchical_swap_submitted) {
                continue;
            }
            std::string candidate_identity;
            std::vector<std::pair<std::string, std::uint64_t>>
                candidate_view_baselines;
            bool retiring_or_cancelled = false;
            bool obsolete_upgrade = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                candidate_identity =
                    resource->hierarchical_candidate_resident_identity;
                candidate_view_baselines =
                    resource->hierarchical_candidate_view_baselines;
                retiring_or_cancelled = resource->retirement_started ||
                    resource->hierarchical_cancelled.load(
                        std::memory_order_acquire);
                if (resource->hierarchical_target_camera_generation != 0 &&
                    resource->hierarchical_target_camera_generation !=
                        camera_generation &&
                    resource->hierarchical_target_lods.size() ==
                        resource->hierarchical_active_lods.size()) {
                    for (std::size_t index = 0;
                         index < resource->hierarchical_target_lods.size();
                         ++index) {
                        obsolete_upgrade = obsolete_upgrade ||
                            resource->hierarchical_target_lods[index] >
                                resource->hierarchical_active_lods[index];
                    }
                }
            }
            const std::uint64_t pair_capacity =
                observation.has_pair_capacity
                ? observation.minimum_pair_capacity
                : 8'388'608;
            if (retiring_or_cancelled) {
                (void)rollback_hierarchical_swap(
                    resource,
                    context,
                    camera_generation,
                    pair_capacity,
                    false);
                continue;
            }
            if (obsolete_upgrade) {
                if (!rollback_hierarchical_swap(
                        resource,
                        context,
                        camera_generation,
                        pair_capacity,
                        false)) {
                    return false;
                }
                continue;
            }
            const bool upload_ready = !candidate_identity.empty() &&
                page_ready(*manager, candidate_identity);
            bool upload_timed_out = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                resource->hierarchical_candidate_upload_ready = upload_ready;
                auto& wait_refreshes =
                    resource->hierarchical_candidate_wait_refreshes;
                if (wait_refreshes <
                    std::numeric_limits<std::uint32_t>::max()) {
                    ++wait_refreshes;
                }
                upload_timed_out = wait_refreshes >=
                    hierarchical_candidate_upload_timeout_refreshes;
            }
            if (!upload_ready) {
                if (upload_timed_out &&
                    !rollback_hierarchical_swap(
                        resource,
                        context,
                        camera_generation,
                        pair_capacity,
                        false)) {
                    return false;
                }
                return true;
            }
            if (!candidate_identity.empty() &&
                !candidate_view_baselines.empty() &&
                observation.candidate_committed_in_expected_views(
                    candidate_identity,
                    candidate_view_baselines)) {
                if (complete_hierarchical_swap(resource)) {
                    return true;
                }
                return rollback_hierarchical_swap(
                    resource,
                    context,
                    camera_generation,
                    pair_capacity,
                    false);
            }
            if (observation.pair_rejected_after(
                    candidate_view_baselines)) {
                if (!rollback_hierarchical_swap(
                        resource,
                        context,
                        camera_generation,
                        pair_capacity)) {
                    return false;
                }
                return true;
            }
            if (upload_timed_out &&
                !rollback_hierarchical_swap(
                    resource,
                    context,
                    camera_generation,
                    pair_capacity,
                    false)) {
                return false;
            }
            return true;
        }

        for (const auto& resource : resources) {
            if (!resource || !resource->hierarchical_v4 ||
                !resource->main_prepared || !resource->gpu_ready ||
                !resource->selected || resource->retirement_started) {
                continue;
            }
            bool build_ready = false;
            bool build_pending = false;
            bool refinement_pending = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                build_ready = resource->hierarchical_build_ready;
                build_pending = resource->hierarchical_build_pending;
                refinement_pending =
                    resource->hierarchical_refinement_pending;
            }
            if (build_ready) {
                if (submit_hierarchical_candidate(
                        resource,
                        context,
                        observation)) {
                    return true;
                }
                continue;
            }
            if (build_pending && refinement_pending) {
                return true;
            }
        }

        std::uint32_t range_launch_budget =
            profile.hierarchical_maximum_count_chunks_per_frame;
        bool existing_refinement = false;
        for (const auto& resource : resources) {
            if (!resource || !resource->hierarchical_v4 ||
                !resource->main_prepared || !resource->gpu_ready ||
                !resource->selected || resource->retirement_started) {
                continue;
            }
            bool pending = false;
            {
                std::scoped_lock lock(resource->hierarchical_mutex);
                pending = resource->hierarchical_refinement_pending;
            }
            if (!pending) {
                continue;
            }
            existing_refinement = true;
            const std::uint32_t launched =
                advance_hierarchical_refinement_ranges(
                    resource,
                    range_launch_budget);
            range_launch_budget = launched >= range_launch_budget
                ? 0
                : range_launch_budget - launched;
            (void)launch_hierarchical_candidate_build(resource);
        }
        if (existing_refinement) {
            return true;
        }

        struct ChunkBinding final {
            std::shared_ptr<GaussianResource> resource;
            std::size_t chunk_index = 0;
        };
        std::vector<gaussian::HierarchicalGaussianCutChunk> chunks;
        std::vector<ChunkBinding> bindings;
        std::uint64_t current_splats = 0;
        std::uint64_t current_pairs = 0;
        double pair_multiplier = 2.0;
        {
            std::scoped_lock lock(mutex_);
            pair_multiplier = hierarchical_pair_estimate_multiplier_;
        }
        try {
            for (const auto& resource : resources) {
                if (!resource || !resource->hierarchical_v4 ||
                    !resource->hierarchical_content ||
                    !resource->main_prepared || !resource->gpu_ready ||
                    !resource->selected || resource->retirement_started) {
                    continue;
                }
                auto* node = reference_node(resource->node_id);
                if (node == nullptr) {
                    continue;
                }
                const godot::Transform3D node_transform =
                    node->get_global_transform();
                std::scoped_lock lock(resource->hierarchical_mutex);
                if (resource->hierarchical_active_lods.size() !=
                        resource->hierarchical_content->chunks.size() ||
                    resource->hierarchical_starvation_ages.size() !=
                        resource->hierarchical_content->chunks.size()) {
                    continue;
                }
                for (std::size_t index = 0;
                     index < resource->hierarchical_content->chunks.size();
                     ++index) {
                    const auto& source_chunk =
                        resource->hierarchical_content->chunks[index];
                    const HierarchicalChunkViewMetrics metrics =
                        hierarchical_chunk_view_metrics(
                            *resource,
                            source_chunk,
                            node_transform,
                            observation.quality_views);
                    gaussian::HierarchicalGaussianCutChunk chunk;
                    chunk.content_identity = resource->content_identity;
                    chunk.chunk_id = source_chunk.id;
                    chunk.current_lod =
                        resource->hierarchical_active_lods[index];
                    chunk.projected_error_pixels =
                        metrics.projected_error_pixels;
                    chunk.viewport_contribution =
                        metrics.viewport_contribution;
                    chunk.conservative_distance =
                        metrics.conservative_distance;
                    chunk.starvation_age =
                        resource->hierarchical_starvation_ages[index];
                    chunk.visible = metrics.visible;
                    for (std::size_t level = 0; level < 5; ++level) {
                        chunk.cumulative_splats[level] =
                            source_chunk.lods[level].cumulative_count;
                        chunk.estimated_pairs[level] =
                            static_cast<std::uint64_t>(std::ceil(
                                static_cast<double>(
                                    chunk.cumulative_splats[level]) *
                                pair_multiplier));
                    }
                    add_saturated(
                        current_splats,
                        chunk.cumulative_splats[chunk.current_lod]);
                    add_saturated(
                        current_pairs,
                        chunk.estimated_pairs[chunk.current_lod]);
                    chunks.push_back(std::move(chunk));
                    bindings.push_back({resource, index});
                }
            }
        } catch (...) {
            return false;
        }
        if (chunks.empty()) {
            return true;
        }
        current_splats = std::max(
            current_splats,
            observation.maximum_logical_points);
        current_pairs = std::max(
            current_pairs,
            observation.maximum_accepted_requested_pairs);
        gaussian::HierarchicalGaussianCutBudget budget;
        budget.current_active_splats = current_splats;
        budget.current_estimated_pairs = current_pairs;
        budget.maximum_active_splats =
            profile.hierarchical_maximum_active_splats_per_view;
        budget.pair_capacity = observation.has_pair_capacity
            ? observation.minimum_pair_capacity
            : 8'388'608;
        budget.maximum_lod_index = settled
            ? 4
            : profile.hierarchical_interactive_maximum_lod_index;
        budget.maximum_upgrade_chunks =
            profile.hierarchical_maximum_upgrade_chunks_per_frame;
        budget.maximum_coarsen_chunks =
            profile.hierarchical_maximum_count_chunks_per_frame;
        budget.target_error_pixels = settled
            ? profile.hierarchical_settled_error_pixels
            : profile.hierarchical_interactive_error_pixels;
        const gaussian::HierarchicalGaussianCutPlan plan =
            gaussian::plan_hierarchical_gaussian_cut(chunks, budget);
        if (!plan.accepted ||
            plan.selected_lods.size() != bindings.size()) {
            return true;
        }

        std::map<GaussianResource*, std::vector<std::uint32_t>> targets;
        for (std::size_t index = 0; index < bindings.size(); ++index) {
            const auto& binding = bindings[index];
            if (!targets.contains(binding.resource.get())) {
                std::scoped_lock lock(
                    binding.resource->hierarchical_mutex);
                targets.emplace(
                    binding.resource.get(),
                    binding.resource->hierarchical_active_lods);
            }
            const std::uint32_t target = plan.selected_lods[index];
            targets[binding.resource.get()][binding.chunk_index] = target;
            const std::uint32_t current_lod =
                chunks[index].current_lod;
            std::scoped_lock starvation_lock(
                binding.resource->hierarchical_mutex);
            if (target <= current_lod &&
                chunks[index].visible &&
                current_lod < budget.maximum_lod_index &&
                chunks[index].projected_error_pixels[current_lod] >
                    budget.target_error_pixels *
                        budget.refine_enter_ratio
            ) {
                auto& age = binding.resource->
                    hierarchical_starvation_ages[binding.chunk_index];
                age = std::min(
                    std::numeric_limits<std::uint32_t>::max(),
                    age + static_cast<std::uint32_t>(
                        age != std::numeric_limits<std::uint32_t>::max()));
            }
        }
        bool scheduled = false;
        for (const auto& resource : resources) {
            if (!resource || !targets.contains(resource.get())) {
                continue;
            }
            std::scoped_lock lock(resource->hierarchical_mutex);
            const auto& target = targets[resource.get()];
            if (target == resource->hierarchical_active_lods) {
                continue;
            }
            if (resource->hierarchical_last_denied_camera_generation ==
                    camera_generation &&
                resource->hierarchical_last_denied_pair_capacity ==
                    budget.pair_capacity &&
                resource->hierarchical_last_denied_lods == target) {
                continue;
            }
            resource->hierarchical_target_lods = target;
            resource->hierarchical_target_camera_generation =
                camera_generation;
            resource->hierarchical_refinement_pending = true;
            resource->hierarchical_build_failed = false;
            scheduled = true;
        }
        if (scheduled) {
            {
                std::scoped_lock lock(mutex_);
                ++hierarchical_refinement_plans_;
            }
            range_launch_budget =
                profile.hierarchical_maximum_count_chunks_per_frame;
            for (const auto& resource : resources) {
                if (!resource || !targets.contains(resource.get())) {
                    continue;
                }
                const std::uint32_t launched =
                    advance_hierarchical_refinement_ranges(
                        resource,
                        range_launch_budget);
                range_launch_budget = launched >= range_launch_budget
                    ? 0
                    : range_launch_budget - launched;
                (void)launch_hierarchical_candidate_build(resource);
            }
        }
        return true;
    }

    [[nodiscard]] static bool covered_replacement_for(
        std::size_t resource_index,
        bool desired,
        const gaussian::LegacyLdgPageReadyFrontierPlan&
            frontier_plan) {
        if (!desired) {
            return false;
        }
        return std::ranges::any_of(
            frontier_plan.groups,
            [resource_index](const auto& group) {
                return !group.outgoing.empty() &&
                    std::ranges::find(
                        group.incoming,
                        resource_index) != group.incoming.end();
            });
    }

    [[nodiscard]] bool frontier_evidence_matches_locked(
        const SpatialCesiumAdapterSnapshot& selection_snapshot,
        bool current_selection_failed,
        const std::vector<SpatialContentOwnerTag>& selected,
        const std::vector<std::shared_ptr<GaussianResource>>&
            resources,
        const gaussian::LegacyLdgPageReadyFrontierPlan&
            frontier_plan,
        std::uint64_t manager_id) const {
        if (!frontier_snapshot_payload_.has_value() ||
            frontier_snapshot_manager_id_ != manager_id ||
            frontier_snapshot_payload_->tileset_generation !=
                selection_snapshot.tileset_generation ||
            frontier_snapshot_selection_load_complete_ !=
                selection_snapshot.selection_load_progress_complete ||
            frontier_snapshot_current_selection_failed_ !=
                current_selection_failed ||
            frontier_snapshot_selected_tags_ != selected ||
            frontier_snapshot_resource_stamps_.size() !=
                resources.size()) {
            return false;
        }
        for (std::size_t index = 0;
             index < resources.size(); ++index) {
            const auto& resource = resources[index];
            const FrontierResourceStamp& stamp =
                frontier_snapshot_resource_stamps_[index];
            if (!resource) {
                if (stamp.present) {
                    return false;
                }
                continue;
            }
            const bool desired =
                contains_tag(selected, resource->tag);
            const std::string_view enhancement_identity =
                resource->enhancement_page_descriptor
                ? resource->enhancement_page_descriptor->
                      identity().content_identity
                : std::string_view{};
            const std::string_view hierarchical_candidate_identity =
                resource->hierarchical_swap_submitted
                ? std::string_view(
                      resource->hierarchical_candidate_resident_identity)
                : std::string_view{};
            if (!stamp.present || stamp.tag != resource->tag ||
                stamp.retirement_started !=
                    resource->retirement_started ||
                stamp.main_prepared != resource->main_prepared ||
                stamp.selected != resource->selected ||
                stamp.covered_replacement !=
                    covered_replacement_for(
                        index,
                        desired,
                        frontier_plan) ||
                stamp.source_uri != resource->source_uri ||
                stamp.resident_base_identity !=
                    resource->resident_base_identity ||
                stamp.enhancement_identity !=
                    enhancement_identity ||
                stamp.hierarchical_candidate_identity !=
                    hierarchical_candidate_identity) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] CesiumAsync::Future<
        Cesium3DTilesSelection::
            TileLoadResultAndRenderResources>
    resolved_failure(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& result) {
        result.state =
            Cesium3DTilesSelection::
                TileLoadResultState::Failed;
        return async_system.createResolvedFuture(
            Cesium3DTilesSelection::
                TileLoadResultAndRenderResources{
                    .result = std::move(result),
                    .pRenderResources = nullptr,
                });
    }

    [[nodiscard]] static bool has_budget_category(
        const GaussianResource& resource,
        SpatialBudgetCategory category) noexcept {
        return std::ranges::any_of(
            resource.budget_leases,
            [category](const GaussianBudgetLease& lease) {
                return lease.category == category;
            });
    }

    [[nodiscard]] static std::uint64_t budget_category_bytes(
        const GaussianResource& resource,
        SpatialBudgetCategory category) noexcept {
        std::uint64_t result = 0;
        for (const GaussianBudgetLease& lease : resource.budget_leases) {
            if (lease.category == category) {
                add_saturated(result, lease.bytes);
            }
        }
        return result;
    }

    static void release_resource_budget_leases_from(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource,
        std::size_t first_lease) noexcept {
        if (first_lease >= resource.budget_leases.size()) {
            return;
        }
        if (context.budget_coordinator != nullptr) {
            for (std::size_t index = first_lease;
                 index < resource.budget_leases.size();
                 ++index) {
                GaussianBudgetLease& lease =
                    resource.budget_leases[index];
                if (!lease.retirement_started &&
                    context.budget_coordinator->begin_retire(
                        lease.ticket_id) ==
                        SpatialBudgetResult::retirement_started) {
                    lease.retirement_started = true;
                }
                if (lease.retirement_started) {
                    (void)context.budget_coordinator->finish_retire(
                        lease.ticket_id);
                }
            }
        }
        resource.budget_leases.erase(
            resource.budget_leases.begin() +
                static_cast<std::ptrdiff_t>(first_lease),
            resource.budget_leases.end());
    }

    [[nodiscard]] bool reserve_resource_budget(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource,
        SpatialBudgetCategory category,
        std::uint64_t bytes,
        std::string_view accounting_identity = {}) noexcept {
        const std::uint64_t current_bytes =
            budget_category_bytes(resource, category);
        if (current_bytes >= bytes) {
            return true;
        }
        if (context.budget_coordinator == nullptr ||
            context.world_owner_id == 0 || bytes == 0 ||
            (category == SpatialBudgetCategory::physical_gpu &&
             accounting_identity.empty())) {
            return false;
        }
        try {
            std::string expanded_accounting_identity;
            if (category == SpatialBudgetCategory::physical_gpu &&
                current_bytes != 0) {
                expanded_accounting_identity =
                    std::string(accounting_identity) +
                    "-v4-high-water-" + std::to_string(bytes);
                accounting_identity = expanded_accounting_identity;
            }
            const SpatialBudgetTicket ticket =
                context.budget_coordinator->reserve({
                    category,
                    context.world_owner_id,
                    bytes - current_bytes,
                    SpatialBudgetFailureMode::fail_root,
                    accounting_identity,
                });
            if ((ticket.result !=
                     SpatialBudgetResult::accepted &&
                 ticket.result !=
                     SpatialBudgetResult::shared) ||
                ticket.ticket_id == 0) {
                return false;
            }
            if (ticket.result ==
                    SpatialBudgetResult::accepted &&
                context.budget_coordinator->commit(
                    ticket.ticket_id) !=
                    SpatialBudgetResult::committed) {
                (void)context.budget_coordinator->cancel(
                    ticket.ticket_id);
                return false;
            }
            try {
                resource.budget_leases.push_back({
                    ticket.ticket_id,
                    category,
                    bytes - current_bytes,
                    false,
                });
            } catch (...) {
                if (context.budget_coordinator->begin_retire(
                        ticket.ticket_id) ==
                    SpatialBudgetResult::retirement_started) {
                    (void)context.budget_coordinator->
                        finish_retire(ticket.ticket_id);
                }
                return false;
            }
            return true;
        } catch (...) {
            return false;
        }
    }

    static void release_budget_category(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource,
        SpatialBudgetCategory category) noexcept {
        if (context.budget_coordinator == nullptr) {
            return;
        }
        for (GaussianBudgetLease& lease :
             resource.budget_leases) {
            if (lease.category != category) {
                continue;
            }
            if (!lease.retirement_started &&
                context.budget_coordinator->begin_retire(
                    lease.ticket_id) ==
                    SpatialBudgetResult::retirement_started) {
                lease.retirement_started = true;
            }
            if (lease.retirement_started) {
                (void)context.budget_coordinator->
                    finish_retire(lease.ticket_id);
            }
        }
        resource.budget_leases.erase(
            std::remove_if(
                resource.budget_leases.begin(),
                resource.budget_leases.end(),
                [category](const GaussianBudgetLease& lease) {
                    return lease.category == category;
                }),
            resource.budget_leases.end());
    }

    [[nodiscard]] bool reserve_staging_budget(
        const SpatialFeaturePrepareContext& context,
        std::uint64_t bytes) noexcept {
        if (context.budget_coordinator == nullptr ||
            context.world_owner_id == 0 || bytes == 0) {
            return false;
        }
        std::uint64_t current_capacity = 0;
        {
            std::scoped_lock lock(mutex_);
            for (const GaussianBudgetLease& lease :
                 staging_budget_leases_) {
                add_saturated(current_capacity, lease.bytes);
            }
        }
        if (current_capacity >= bytes) {
            return true;
        }
        const std::uint64_t additional_bytes =
            bytes - current_capacity;
        try {
            const SpatialBudgetTicket ticket =
                context.budget_coordinator->reserve({
                    SpatialBudgetCategory::staging_upload,
                    context.world_owner_id,
                    additional_bytes,
                    SpatialBudgetFailureMode::fail_root,
                    {},
                });
            if (ticket.result !=
                    SpatialBudgetResult::accepted ||
                ticket.ticket_id == 0) {
                return false;
            }
            if (context.budget_coordinator->commit(
                    ticket.ticket_id) !=
                SpatialBudgetResult::committed) {
                (void)context.budget_coordinator->cancel(
                    ticket.ticket_id);
                return false;
            }
            try {
                std::scoped_lock lock(mutex_);
                staging_budget_leases_.push_back({
                    ticket.ticket_id,
                    SpatialBudgetCategory::staging_upload,
                    additional_bytes,
                    false,
                });
            } catch (...) {
                if (context.budget_coordinator->begin_retire(
                        ticket.ticket_id) ==
                    SpatialBudgetResult::retirement_started) {
                    (void)context.budget_coordinator->
                        finish_retire(ticket.ticket_id);
                }
                return false;
            }
            return true;
        } catch (...) {
            return false;
        }
    }

    void release_staging_budget(
        const SpatialFeaturePrepareContext& context) noexcept {
        std::vector<GaussianBudgetLease> leases;
        {
            std::scoped_lock lock(mutex_);
            leases.swap(staging_budget_leases_);
        }
        if (context.budget_coordinator == nullptr) {
            return;
        }
        for (GaussianBudgetLease& lease : leases) {
            if (!lease.retirement_started &&
                context.budget_coordinator->begin_retire(
                    lease.ticket_id) ==
                    SpatialBudgetResult::retirement_started) {
                lease.retirement_started = true;
            }
            if (lease.retirement_started) {
                (void)context.budget_coordinator->
                    finish_retire(lease.ticket_id);
            }
        }
    }

    void release_staging_budget_if_idle(
        const SpatialFeaturePrepareContext& context) noexcept {
        bool upload_pending = false;
        {
            std::scoped_lock lock(mutex_);
            upload_pending = std::ranges::any_of(
                resources_,
                [](const std::shared_ptr<GaussianResource>& resource) {
                    return resource &&
                        !resource->retirement_started &&
                        resource->main_prepared &&
                        (!resource->gpu_ready ||
                         resource->hierarchical_swap_submitted);
                });
        }
        if (!upload_pending) {
            release_staging_budget(context);
        }
    }

    [[nodiscard]] bool reserve_transition_budget(
        const SpatialFeaturePrepareContext& context,
        SpatialGeneration selection_generation,
        std::uint64_t bytes) noexcept {
        if (bytes == 0) {
            return true;
        }
        if (context.budget_coordinator == nullptr ||
            context.world_owner_id == 0 ||
            selection_generation == 0) {
            return false;
        }
        {
            std::scoped_lock lock(mutex_);
            if (transition_budget_lease_.has_value()) {
                return transition_budget_generation_ ==
                    selection_generation;
            }
        }
        try {
            const SpatialBudgetTicket ticket =
                context.budget_coordinator->reserve({
                    SpatialBudgetCategory::transition,
                    context.world_owner_id,
                    bytes,
                    SpatialBudgetFailureMode::fail_root,
                    {},
                });
            if (ticket.result !=
                    SpatialBudgetResult::accepted ||
                ticket.ticket_id == 0) {
                return false;
            }
            if (context.budget_coordinator->commit(
                    ticket.ticket_id) !=
                SpatialBudgetResult::committed) {
                (void)context.budget_coordinator->cancel(
                    ticket.ticket_id);
                return false;
            }
            bool installed = false;
            {
                std::scoped_lock lock(mutex_);
                if (!transition_budget_lease_.has_value()) {
                    transition_budget_lease_ =
                        GaussianBudgetLease{
                            ticket.ticket_id,
                            SpatialBudgetCategory::transition,
                            bytes,
                            false,
                        };
                    transition_budget_generation_ =
                        selection_generation;
                    transition_budget_published_ = false;
                    installed = true;
                }
            }
            if (!installed) {
                if (context.budget_coordinator->begin_retire(
                        ticket.ticket_id) ==
                    SpatialBudgetResult::retirement_started) {
                    (void)context.budget_coordinator->
                        finish_retire(ticket.ticket_id);
                }
            }
            return installed;
        } catch (...) {
            return false;
        }
    }

    void mark_transition_budget_published(
        SpatialGeneration selection_generation) noexcept {
        std::scoped_lock lock(mutex_);
        if (transition_budget_lease_.has_value() &&
            transition_budget_generation_ ==
                selection_generation) {
            transition_budget_published_ = true;
        }
    }

    void release_transition_budget(
        const SpatialFeaturePrepareContext& context) noexcept {
        std::optional<GaussianBudgetLease> lease;
        {
            std::scoped_lock lock(mutex_);
            lease = transition_budget_lease_;
            transition_budget_lease_.reset();
            transition_budget_generation_ = 0;
            transition_budget_published_ = false;
        }
        if (!lease.has_value() ||
            context.budget_coordinator == nullptr) {
            return;
        }
        if (!lease->retirement_started &&
            context.budget_coordinator->begin_retire(
                lease->ticket_id) ==
                SpatialBudgetResult::retirement_started) {
            lease->retirement_started = true;
        }
        if (lease->retirement_started) {
            (void)context.budget_coordinator->finish_retire(
                lease->ticket_id);
        }
    }

    // v2 PARENT_COVERED_GROUPS per-group transition_delta reservation.
    // Each publishing coverage group reserves its own retiring cover
    // ancestor's overlap through the same device-wide budget aggregate the
    // v1 whole-set lease uses. Leases are tagged with the group's commit
    // generation and released after the renderer's terminal record confirms
    // that generation (view transitions are sequential per view), or
    // unconditionally at shutdown. The v1 lease above is untouched.
    [[nodiscard]] bool reserve_group_transition_budget(
        const SpatialFeaturePrepareContext& context,
        SpatialGeneration selection_generation,
        const SpatialContentOwnerTag& cover_tag,
        std::uint64_t bytes) noexcept {
        if (bytes == 0) {
            return true;
        }
        if (context.budget_coordinator == nullptr ||
            context.world_owner_id == 0 ||
            selection_generation == 0) {
            return false;
        }
        {
            std::scoped_lock lock(mutex_);
            for (const GroupTransitionLease& entry :
                 group_transition_leases_) {
                if (entry.cover_tag == cover_tag) {
                    // The branch's retiring-ancestor overlap is already
                    // reserved and still awaits its terminal record; a
                    // second reservation would double count it.
                    return true;
                }
            }
        }
        try {
            const SpatialBudgetTicket ticket =
                context.budget_coordinator->reserve({
                    SpatialBudgetCategory::transition,
                    context.world_owner_id,
                    bytes,
                    SpatialBudgetFailureMode::fail_root,
                    {},
                });
            if (ticket.result !=
                    SpatialBudgetResult::accepted ||
                ticket.ticket_id == 0) {
                return false;
            }
            if (context.budget_coordinator->commit(
                    ticket.ticket_id) !=
                SpatialBudgetResult::committed) {
                (void)context.budget_coordinator->cancel(
                    ticket.ticket_id);
                return false;
            }
            std::scoped_lock lock(mutex_);
            group_transition_leases_.push_back(
                GroupTransitionLease{
                    GaussianBudgetLease{
                        ticket.ticket_id,
                        SpatialBudgetCategory::transition,
                        bytes,
                        false,
                    },
                    selection_generation,
                    cover_tag,
                });
            return true;
        } catch (...) {
            return false;
        }
    }

    // Releases every group transition lease committed at or before the
    // given generation, or all of them when generation is 0 (shutdown).
    // Renderer view transitions are sequential per view, so a terminal
    // (settled or cancelled) record at generation g confirms the final GPU
    // read of every cover ancestor whose group committed at g or earlier.
    void release_group_transition_leases(
        const SpatialFeaturePrepareContext& context,
        SpatialGeneration selection_generation) noexcept {
        std::vector<GroupTransitionLease> retiring;
        {
            std::scoped_lock lock(mutex_);
            for (auto it = group_transition_leases_.begin();
                 it != group_transition_leases_.end();) {
                if (selection_generation != 0 &&
                    it->selection_generation >
                        selection_generation) {
                    ++it;
                    continue;
                }
                retiring.push_back(*it);
                it = group_transition_leases_.erase(it);
            }
        }
        if (context.budget_coordinator == nullptr) {
            return;
        }
        for (GroupTransitionLease& entry : retiring) {
            if (!entry.lease.retirement_started &&
                context.budget_coordinator->begin_retire(
                    entry.lease.ticket_id) ==
                    SpatialBudgetResult::retirement_started) {
                entry.lease.retirement_started = true;
            }
            if (entry.lease.retirement_started) {
                (void)context.budget_coordinator->finish_retire(
                    entry.lease.ticket_id);
            }
        }
    }

    void release_budget_immediately(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource) noexcept {
        if (context.budget_coordinator == nullptr) {
            return;
        }
        for (GaussianBudgetLease& lease :
             resource.budget_leases) {
            if (!lease.retirement_started &&
                context.budget_coordinator->begin_retire(
                    lease.ticket_id) ==
                    SpatialBudgetResult::
                        retirement_started) {
                lease.retirement_started = true;
            }
        }
        for (const GaussianBudgetLease& lease :
             resource.budget_leases) {
            if (lease.retirement_started) {
                (void)context.budget_coordinator->
                    finish_retire(lease.ticket_id);
            }
        }
        resource.budget_leases.clear();
    }

    static void cancel_and_complete_work(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource) noexcept {
        if (resource.work_completed ||
            !resource.work_ticket.valid() ||
            context.work_ledger == nullptr) {
            return;
        }
        (void)context.work_ledger->cancel_content(
            resource.tag);
        const SpatialTilesetWorkResult result =
            context.work_ledger->complete(
                resource.work_ticket);
        if (result ==
                SpatialTilesetWorkResult::completed ||
            result ==
                SpatialTilesetWorkResult::cancelled ||
            result ==
                SpatialTilesetWorkResult::not_found) {
            resource.work_completed = true;
        }
    }

    // A claim replay has its own work ticket, but it must never logically
    // cancel by content tag: that operation can target an established owner
    // with the same Core identity. Completion is serial-scoped and therefore
    // releases only the callback attempt being discarded.
    static void complete_owned_work(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource) noexcept {
        if (resource.work_completed ||
            !resource.work_ticket.valid() ||
            context.work_ledger == nullptr) {
            return;
        }
        const SpatialTilesetWorkResult result =
            context.work_ledger->complete(resource.work_ticket);
        if (result == SpatialTilesetWorkResult::completed ||
            result == SpatialTilesetWorkResult::cancelled ||
            result == SpatialTilesetWorkResult::not_found) {
            resource.work_completed = true;
        }
    }

    void terminate_load_resource(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource,
        LoadTermination termination,
        std::string_view failure_stage,
        bool stale_completion = false) noexcept {
        {
            std::scoped_lock lock(mutex_);
            if (resource.evidence) {
                resource.evidence->failed =
                    termination != LoadTermination::cancelled;
                resource.evidence->cancelled =
                    termination == LoadTermination::cancelled;
                resource.evidence->budget_denied =
                    termination == LoadTermination::budget_denied;
                resource.evidence->stale_completion_suppressed =
                    stale_completion;
                try {
                    resource.evidence->failure_stage =
                        std::string(failure_stage);
                } catch (...) {
                    // Failure reporting must never prevent terminal cleanup.
                }
            }
        }
        if (context.readiness != nullptr) {
            switch (termination) {
                case LoadTermination::failed:
                    (void)context.readiness->fail_content(resource.tag);
                    break;
                case LoadTermination::cancelled:
                    (void)context.readiness->cancel_content(
                        resource.tag);
                    break;
                case LoadTermination::budget_denied:
                    (void)context.readiness->deny_content_by_budget(
                        resource.tag);
                    break;
            }
        }
        cancel_and_complete_work(context, resource);
        release_budget_immediately(context, resource);
        release_unclaimed_ticket(context, resource);
    }

    [[nodiscard]] bool activate_content_for_main(
        const SpatialFeaturePrepareContext& context,
        GaussianResource& resource) noexcept {
        if (resource.tag.valid()) {
            return true;
        }
        try {
            const SpatialContentRegistration ticket =
                context.selected_set_adapter->reserve_content_ticket(
                    context.tileset_generation);
            if (ticket.result !=
                SpatialCesiumAdapterResult::accepted) {
                return false;
            }
            resource.tag = ticket.tag;
            resource.ticket_claim_serial =
                ticket.claim_serial;
            resource.ticket_claimed = false;
            resource.ticket_released = false;
            resource.work_completed = false;
            if (resource.evidence) {
                resource.evidence->ticket_id =
                    resource.tag.content_id;
                resource.evidence->owner = resource.tag;
            }
            if (context.readiness->admit_content(
                    resource.tag) !=
                SpatialReadinessResult::accepted) {
                return false;
            }
            const SpatialTilesetWorkTransition admitted =
                context.work_ledger->admit_worker(
                    resource.tag);
            if (admitted.result !=
                SpatialTilesetWorkResult::admitted) {
                return false;
            }
            resource.work_ticket = admitted.ticket;
            if (resource.hierarchical_v4) {
                return true;
            }
            return context.readiness->mark_decoded(
                resource.tag) ==
                SpatialReadinessResult::accepted;
        } catch (...) {
            return false;
        }
    }

    [[nodiscard]] bool prepare_selected_resource(
        const std::shared_ptr<GaussianResource>& resource,
        const SpatialFeaturePrepareContext& context,
        Cesium3DTilesSelection::Tile& tile) noexcept {
        if (!resource) {
            return false;
        }
        const auto started = std::chrono::steady_clock::now();
        try {
            if (!activate_content_for_main(context, *resource)) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "activate_main_content_ticket");
                return false;
            }
            if (resource->hierarchical_v4) {
                if (!resource->ticket_claimed) {
                    const SpatialContentRegistration bound =
                        context.selected_set_adapter->
                            claim_reserved_content(
                                tile,
                                resource->tag,
                                resource->ticket_claim_serial);
                    if (bound.result ==
                        SpatialCesiumAdapterResult::already_registered) {
                        (void)discard_nonowning_replay(
                            resource,
                            context,
                            false,
                            "claim_reserved_content_already_registered");
                        return true;
                    }
                    if (bound.result ==
                        SpatialCesiumAdapterResult::duplicate_tile) {
                        (void)discard_nonowning_replay(
                            resource,
                            context,
                            true,
                            "claim_reserved_content_duplicate_tile");
                        return true;
                    }
                    if (bound.result !=
                        SpatialCesiumAdapterResult::accepted) {
                        (void)fail_main_resource(
                            resource,
                            context,
                            &tile,
                            "claim_reserved_content");
                        return false;
                    }
                    resource->ticket_claimed = true;
                    const SpatialGeneration selection_generation =
                        context.selected_set_adapter->snapshot()
                            .last_selection_generation;
                    if (selection_generation != 0 &&
                        contains_tag(
                            context.readiness->selected_content(),
                            resource->tag)) {
                        resource->selection_attempt_generation =
                            selection_generation;
                    }
                }

                bool coarse_ready = false;
                bool coarse_failed = false;
                {
                    std::scoped_lock lock(
                        resource->hierarchical_mutex);
                    coarse_ready =
                        resource->hierarchical_coarse_ready;
                    coarse_failed =
                        resource->hierarchical_coarse_failed;
                }
                if (coarse_failed) {
                    (void)fail_main_resource(
                        resource,
                        context,
                        &tile,
                        "hierarchical_coarse_range_failed");
                    return false;
                }
                if (!coarse_ready) {
                    if (!advance_hierarchical_coarse_load(resource)) {
                        (void)fail_main_resource(
                            resource,
                            context,
                            &tile,
                            "hierarchical_coarse_range_start");
                        return false;
                    }
                    return true;
                }
                if (!resource->page_descriptor ||
                    !reserve_resource_budget(
                        context,
                        *resource,
                        SpatialBudgetCategory::decoded_cpu,
                        resource->page_descriptor->unaligned_bytes())) {
                    {
                        std::scoped_lock lock(mutex_);
                        ++budget_denials_;
                    }
                    (void)fail_main_resource(
                        resource,
                        context,
                        &tile,
                        "hierarchical_coarse_decode_budget",
                        LoadTermination::budget_denied);
                    return false;
                }
                const SpatialReadinessResult decoded =
                    context.readiness->mark_decoded(resource->tag);
                if (decoded != SpatialReadinessResult::accepted &&
                    decoded != SpatialReadinessResult::already_applied) {
                    (void)fail_main_resource(
                        resource,
                        context,
                        &tile,
                        "hierarchical_mark_decoded");
                    return false;
                }
                {
                    std::scoped_lock lock(mutex_);
                    if (resource->evidence) {
                        resource->evidence->decoded = true;
                    }
                }
            }
            const SpatialTilesetWorkTransition main =
                context.work_ledger->advance(
                    resource->work_ticket,
                    WorkLane::main);
            if (main.result !=
                SpatialTilesetWorkResult::advanced) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "advance_main_lane");
                return false;
            }
            resource->work_ticket = main.ticket;

            // Cesium owns the Tile identity. Claim this attempt's exact Core
            // ticket before allocating or registering any Godot-side
            // resource. A duplicate Tile therefore fails as a non-owning
            // replay without constructing a second page/node/registration.
            if (!resource->hierarchical_v4) {
                const SpatialContentRegistration bound =
                    context.selected_set_adapter->
                        claim_reserved_content(
                            tile,
                            resource->tag,
                            resource->ticket_claim_serial);
                if (bound.result ==
                    SpatialCesiumAdapterResult::already_registered) {
                    (void)discard_nonowning_replay(
                        resource,
                        context,
                        false,
                        "claim_reserved_content_already_registered");
                    return true;
                }
                if (bound.result ==
                    SpatialCesiumAdapterResult::duplicate_tile) {
                    (void)discard_nonowning_replay(
                        resource,
                        context,
                        true,
                        "claim_reserved_content_duplicate_tile");
                    return true;
                }
                if (bound.result !=
                    SpatialCesiumAdapterResult::accepted) {
                    (void)fail_main_resource(
                        resource,
                        context,
                        &tile,
                        "claim_reserved_content");
                    return false;
                }
                resource->ticket_claimed = true;
                const SpatialGeneration selection_generation =
                    context.selected_set_adapter->snapshot()
                        .last_selection_generation;
                if (selection_generation != 0 &&
                    contains_tag(
                        context.readiness->selected_content(),
                        resource->tag)) {
                    resource->selection_attempt_generation =
                        selection_generation;
                }
            }

            godot::Node* tileset_node = object_node(
                context.scene_binding.tileset_node_id);
            godot::Node* manager =
                tileset_node == nullptr
                ? nullptr
                : ensure_manager(*tileset_node);
            if (tileset_node == nullptr || manager == nullptr ||
                !configure_manager_profile(
                    *manager,
                    context.scene_binding.gaussian_profile,
                    context.scene_binding.tile_occlusion,
                    context.scene_binding.tileset_node_id,
                    context.tileset_generation) ||
                !set_paged_mode(*manager)) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "ensure_paged_manager");
                return false;
            }
            const std::uint64_t resident_bytes =
                (resource->page_descriptor
                     ? resource->page_descriptor->unaligned_bytes()
                     : 0) +
                (resource->enhancement_page_descriptor
                     ? resource->enhancement_page_descriptor->
                           unaligned_bytes()
                     : 0);
            if (resident_bytes == 0) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "missing_page_descriptor");
                return false;
            }
            if (!reserve_resource_budget(
                    context,
                    *resource,
                    SpatialBudgetCategory::physical_gpu,
                    resident_bytes,
                    resource->content_identity) ||
                !reserve_staging_budget(
                    context,
                    resident_bytes)) {
                {
                    std::scoped_lock lock(mutex_);
                    ++budget_denials_;
                }
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "renderer_page_or_upload_budget",
                    LoadTermination::budget_denied);
                return false;
            }
            godot::Ref<gaussian::LegacyLdgGaussianResource>
                godot_resource = resource->godot_resource;
            if (godot_resource.is_null()) {
                godot_resource.instantiate();
                if (godot_resource.is_null() ||
                    !godot_resource->initialize(
                        resource->page_descriptor,
                        resource->content_identity,
                        resource->enhancement_page_descriptor)) {
                    (void)fail_main_resource(
                        resource,
                        context,
                        &tile,
                        "initialize_godot_resource");
                    return false;
                }
            }

            SpatialGeoreferenceSnapshot georeference_snapshot;
            const std::optional<godot::Transform3D> transform =
                compose_transform(
                    *resource,
                    *context.scene_binding.georeference,
                    georeference_snapshot);
            if (!transform) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "compose_transform");
                return false;
            }
            auto* node =
                memnew(gaussian::LegacyLdgGaussianReference3D);
            if (node == nullptr) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "allocate_reference_node");
                return false;
            }
            node->set_name(
                godot::String("LegacyLdgGaussian_") +
                godot::String::num_int64(
                    static_cast<std::int64_t>(
                        resource->tag.content_id)));
            node->configure(
                godot_resource,
                godot_string(resource->content_identity),
                static_cast<std::int64_t>(
                    resource->tag.content_generation));
            node->set_selection(false, 0);
            tileset_node->add_child(node);
            node->set_as_top_level(true);
            node->set_global_transform(*transform);
            manager->call("register_splat_node", node);

            resource->godot_resource = godot_resource;
            resource->node_id = node->get_instance_id();
            resource->manager_id = manager->get_instance_id();
            resource->manager_registered = true;
            resource->last_georeference_generation =
                georeference_snapshot.georeference_generation;
            resource->last_origin_rebase_generation =
                georeference_snapshot.origin_rebase_generation;

            const SpatialReadinessResult main_prepared =
                context.readiness->mark_main_prepared(
                    resource->tag);
            if (main_prepared !=
                    SpatialReadinessResult::accepted &&
                main_prepared !=
                    SpatialReadinessResult::already_applied) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "bind_content_or_mark_main_prepared");
                return false;
            }
            const SpatialTilesetWorkTransition render =
                context.work_ledger->advance(
                    resource->work_ticket,
                    WorkLane::render);
            if (render.result !=
                SpatialTilesetWorkResult::advanced) {
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "advance_render_lane");
                return false;
            }
            const SpatialTilesetWorkTransition device =
                context.work_ledger->advance(
                    render.ticket,
                    WorkLane::rendering_device_resource);
            if (device.result !=
                    SpatialTilesetWorkResult::advanced ||
                context.readiness->mark_upload_submitted(
                    resource->tag) !=
                    SpatialReadinessResult::accepted) {
                resource->work_ticket =
                    device.result ==
                        SpatialTilesetWorkResult::advanced
                    ? device.ticket
                    : render.ticket;
                (void)fail_main_resource(
                    resource,
                    context,
                    &tile,
                    "advance_device_or_submit_upload");
                return false;
            }
            resource->work_ticket = device.ticket;
            resource->main_prepared = true;
            resource->upload_submitted_at =
                std::chrono::steady_clock::now();
            {
                std::scoped_lock lock(mutex_);
                ++resource->evidence->upload_count;
                resource->evidence->cancelled = false;
                resource->evidence->failed = false;
                resource->evidence->budget_denied = false;
                resource->evidence->retiring = false;
                resource->evidence->
                    stale_completion_suppressed = false;
                resource->evidence->failure_stage.clear();
                const std::uint64_t activation_us =
                    elapsed_us(started);
                resource->main_prepare_us =
                    activation_us;
                record_timing(
                    activation_us,
                    last_main_prepare_us_,
                    max_main_prepare_us_,
                    total_main_prepare_us_);
            }
            return true;
        } catch (...) {
            (void)fail_main_resource(
                resource,
                context,
                &tile,
                "prepare_selected_resource_exception");
            return false;
        }
    }

    [[nodiscard]] bool deactivate_to_cesium_cache(
        const std::shared_ptr<GaussianResource>& resource,
        const SpatialFeaturePrepareContext& context) noexcept {
        if (!resource || !resource->main_prepared ||
            resource->selected || resource->gpu_ready ||
            resource->owning_tile == nullptr ||
            !resource->tag.valid()) {
            return true;
        }
        bool valid = true;
        try {
            const SpatialCesiumAdapterResult retired =
                context.selected_set_adapter->retire_content(
                    *resource->owning_tile,
                    resource->tag,
                    resource->ticket_claim_serial);
            valid =
                retired == SpatialCesiumAdapterResult::retired ||
                retired == SpatialCesiumAdapterResult::not_found;
        } catch (...) {
            valid = false;
        }
        if (context.readiness != nullptr) {
            (void)context.readiness->cancel_content(
                resource->tag);
        }
        cancel_and_complete_work(context, *resource);

        // The gpu_ready guard above proves this renderer page has never
        // entered a committed generation, so it may be removed immediately.
        // A ready outgoing parent remains owned by DG-5B until transition
        // completion or explicit retirement, even after Cesium selects its
        // replacement. Preserve the immutable Godot Resource here as the
        // single decoded payload already owned by Cesium's main handle; a
        // reverse camera trace can bind a fresh Core ticket without another
        // source read, converter invocation, or Cesium prepare callback.
        const godot::Ref<gaussian::LegacyLdgGaussianResource>
            cached_resource = resource->godot_resource;
        destroy_godot_reference(*resource);
        resource->godot_resource = cached_resource;
        release_budget_category(
            context,
            *resource,
            SpatialBudgetCategory::physical_gpu);
        {
            std::scoped_lock lock(mutex_);
            if (resource->evidence) {
                resource->evidence->ticket_id = 0;
                resource->evidence->owner = {};
                resource->evidence->selected = false;
                resource->evidence->ready = false;
                resource->evidence->resident = false;
                resource->evidence->retiring = false;
                // This payload is still owned by Cesium's content cache and
                // can be rebound if the authoritative selected set includes
                // its tile again. It is therefore neither a content failure
                // nor a cancellation. Marking it cancelled would trip the
                // public node's first-content failure latch and prevent the
                // replacement descendants from ever reaching the renderer.
                resource->evidence->cancelled = false;
                resource->evidence->failed = false;
                resource->evidence->budget_denied = false;
                resource->evidence->request_cause =
                    "cesium_cached_payload";
                resource->evidence->failure_stage.clear();
            }
        }
        resource->tag = {};
        resource->work_ticket = {};
        resource->ticket_claim_serial = 0;
        resource->renderer_selection_generation = 0;
        resource->ticket_claimed = false;
        resource->ticket_released = false;
        resource->main_prepared = false;
        resource->gpu_ready = false;
        resource->work_completed = false;
        resource->selected = false;
        release_staging_budget_if_idle(context);
        return valid;
    }

    void* discard_nonowning_replay(
        const std::shared_ptr<GaussianResource>& resource,
        const SpatialFeaturePrepareContext& context,
        bool owns_reserved_ticket,
        std::string_view failure_stage) noexcept {
        if (!resource) {
            return nullptr;
        }
        resource->hierarchical_cancelled.store(
            true,
            std::memory_order_release);
        // Claiming happens before any Godot resource/node construction. A
        // replay is therefore limited to the tentative worker state below;
        // it must not touch the existing Tile owner's readiness, Core binding
        // or Godot registration.
        if (owns_reserved_ticket) {
            {
                std::scoped_lock lock(mutex_);
                if (resource->evidence) {
                    resource->evidence->failed = true;
                    resource->evidence->cancelled = true;
                    try {
                        resource->evidence->failure_stage =
                            std::string(failure_stage);
                    } catch (...) {
                        // Observability must not prevent terminal cleanup.
                    }
                }
            }
            if (context.readiness != nullptr) {
                (void)context.readiness->fail_content(resource->tag);
            }
        }
        complete_owned_work(context, *resource);
        release_budget_immediately(context, *resource);
        if (owns_reserved_ticket) {
            release_unclaimed_ticket(context, *resource);
        }
        remove_resource(resource);
        return nullptr;
    }

    void destroy_godot_reference(
        GaussianResource& resource) noexcept {
        auto* node = reference_node(resource.node_id);
        godot::Node* manager =
            object_node(resource.manager_id);
        if (node != nullptr &&
            resource.manager_registered &&
            manager != nullptr &&
            manager->has_method(
                "unregister_splat_node")) {
            manager->call(
                "unregister_splat_node",
                node);
        }
        resource.manager_registered = false;
        if (node != nullptr) {
            node->queue_free();
        }
        resource.node_id = 0;
        resource.manager_id = 0;
        resource.godot_resource.unref();
    }

    void* fail_main_resource(
        const std::shared_ptr<GaussianResource>& resource,
        const SpatialFeaturePrepareContext& context,
        Cesium3DTilesSelection::Tile* tile,
        std::string_view failure_stage,
        LoadTermination termination =
            LoadTermination::failed) noexcept {
        if (!resource) {
            return nullptr;
        }
        resource->hierarchical_cancelled.store(
            true,
            std::memory_order_release);
        {
            std::scoped_lock lock(mutex_);
            resource->retirement_started = true;
            resource->retirement_started_at =
                std::chrono::steady_clock::now();
            if (resource->evidence) {
                resource->evidence->failed =
                    termination != LoadTermination::cancelled;
                resource->evidence->cancelled =
                    termination == LoadTermination::cancelled;
                resource->evidence->budget_denied =
                    termination ==
                        LoadTermination::budget_denied;
                resource->evidence->ready = false;
                resource->evidence->resident = false;
                resource->evidence->retiring = true;
                resource->evidence->
                    stale_completion_suppressed =
                        !context.valid() ||
                        context.tileset_generation !=
                            resource->tag.tileset_generation;
                try {
                    resource->evidence->failure_stage =
                        std::string(failure_stage);
                } catch (...) {
                    // Preserve terminal cleanup at this noexcept boundary
                    // even if optional diagnostic storage is exhausted.
                }
            }
        }
        if (resource->ticket_claimed && tile != nullptr &&
            context.selected_set_adapter != nullptr) {
            try {
                (void)context.selected_set_adapter->retire_content(
                    *tile,
                    resource->tag,
                    resource->ticket_claim_serial);
            } catch (...) {
                // Keep the owning adapter's terminal cleanup path noexcept.
                // Core retains the bound ticket for its generation-wide
                // retirement fallback if this defensive call cannot run.
            }
        }
        resource->owning_tile = nullptr;
        release_unclaimed_ticket(context, *resource);
        destroy_godot_reference(*resource);
        if (context.readiness != nullptr) {
            switch (termination) {
                case LoadTermination::failed:
                    (void)context.readiness->fail_content(
                        resource->tag);
                    break;
                case LoadTermination::cancelled:
                    (void)context.readiness->cancel_content(
                        resource->tag);
                    break;
                case LoadTermination::budget_denied:
                    (void)context.readiness->
                        deny_content_by_budget(resource->tag);
                    break;
            }
        }
        cancel_and_complete_work(context, *resource);
        release_budget_immediately(context, *resource);
        remove_resource(resource);
        release_staging_budget_if_idle(context);
        return nullptr;
    }

    [[nodiscard]] bool publish_page_ready_frontier_snapshot(
        const SpatialCesiumAdapterSnapshot& selection_snapshot,
        SpatialGeneration selection_generation,
        bool current_selection_failed,
        const std::vector<SpatialContentOwnerTag>& selected,
        const std::vector<std::shared_ptr<GaussianResource>>& resources,
        const gaussian::LegacyLdgPageReadyFrontierPlan& frontier_plan) {
        if (selection_generation == 0) {
            return true;
        }
        std::uint64_t tileset_node_id = 0;
        {
            std::scoped_lock lock(mutex_);
            if (!context_bound_) {
                return false;
            }
            tileset_node_id =
                context_.scene_binding.tileset_node_id;
        }
        if (tileset_node_id == 0) {
            return false;
        }
        godot::Node* manager = nullptr;
        std::uint64_t manager_id = 0;
        for (const auto& resource : resources) {
            if (!resource || resource->manager_id == 0) {
                continue;
            }
            manager = object_node(resource->manager_id);
            if (manager != nullptr) {
                manager_id = resource->manager_id;
                break;
            }
        }
        // Before the first selected resource reaches the Godot main thread
        // there is no manager/cache consumer yet. This is a normal bootstrap
        // state, not an infrastructure failure; the first prepared resource
        // creates the manager and the next refresh publishes the snapshot
        // before its render-thread admission.
        if (manager == nullptr) {
            return true;
        }
        if (!manager->has_method("record_cesium_frontier_snapshot") ||
            !manager->has_method(
                "advance_cesium_frontier_generation")) {
            return false;
        }

        std::uint64_t heartbeat_serial = 0;
        {
            std::scoped_lock lock(mutex_);
            if (frontier_evidence_matches_locked(
                    selection_snapshot,
                    current_selection_failed,
                    selected,
                    resources,
                    frontier_plan,
                    manager_id)) {
                if (selection_generation <
                    frontier_snapshot_selection_generation_) {
                    return false;
                }
                if (selection_generation ==
                    frontier_snapshot_selection_generation_) {
                    return true;
                }
                if (frontier_snapshot_serial_ ==
                    static_cast<std::uint64_t>(
                        std::numeric_limits<std::int64_t>::max())) {
                    return false;
                }
                ++frontier_snapshot_serial_;
                heartbeat_serial = frontier_snapshot_serial_;
            }
        }
        if (heartbeat_serial != 0) {
            const godot::Variant advanced = manager->call(
                "advance_cesium_frontier_generation",
                static_cast<std::int64_t>(heartbeat_serial),
                static_cast<std::int64_t>(
                    selection_snapshot.tileset_generation),
                static_cast<std::int64_t>(
                    selection_generation));
            const bool accepted =
                advanced.get_type() == godot::Variant::INT &&
                static_cast<std::int64_t>(advanced) ==
                    static_cast<std::int64_t>(godot::OK);
            if (accepted) {
                std::scoped_lock lock(mutex_);
                frontier_snapshot_selection_generation_ =
                    selection_generation;
                return true;
            }
            // The Godot cache can be recreated independently during an
            // editor/profile lifecycle. A rejected heartbeat invalidates
            // only the native shortcut; the same refresh falls through and
            // republishes the complete authoritative payload.
            {
                std::scoped_lock lock(mutex_);
                frontier_snapshot_payload_.reset();
                frontier_snapshot_manager_id_ = 0;
                frontier_snapshot_selection_generation_ = 0;
                frontier_snapshot_selection_load_complete_ = false;
                frontier_snapshot_current_selection_failed_ = false;
                frontier_snapshot_selected_tags_.clear();
                frontier_snapshot_resource_stamps_.clear();
            }
        }

        std::set<std::string> selected_uris;
        std::set<std::string> render_frontier_uris;
        std::map<std::string, std::string> content_uri_by_identity;
        std::map<std::string, std::string> priority_by_content_identity;
        std::vector<FrontierResourceStamp> resource_stamps(
            resources.size());
        bool selection_complete =
            selection_snapshot.selection_load_progress_complete &&
            !current_selection_failed;
        bool render_frontier_complete = true;
        bool content_uri_complete = true;

        for (const SpatialContentOwnerTag& selected_tag : selected) {
            bool found = false;
            for (const auto& resource : resources) {
                if (!resource || resource->retirement_started ||
                    !resource->main_prepared ||
                    resource->tag != selected_tag) {
                    continue;
                }
                found = true;
                if (resource->source_uri.empty()) {
                    selection_complete = false;
                } else {
                    selected_uris.insert(resource->source_uri);
                }
                break;
            }
            selection_complete = selection_complete && found;
        }

        auto add_content_uri =
            [&content_uri_by_identity, &content_uri_complete](
                std::string_view identity,
                std::string_view source_uri) {
                if (identity.empty() || source_uri.empty()) {
                    content_uri_complete = false;
                    return;
                }
                const auto [iterator, inserted] =
                    content_uri_by_identity.emplace(
                        std::string(identity),
                        std::string(source_uri));
                if (!inserted && iterator->second != source_uri) {
                    content_uri_complete = false;
                }
            };

        for (std::size_t index = 0; index < resources.size(); ++index) {
            const auto& resource = resources[index];
            FrontierResourceStamp& stamp = resource_stamps[index];
            if (!resource) {
                continue;
            }
            stamp.present = true;
            stamp.tag = resource->tag;
            stamp.retirement_started =
                resource->retirement_started;
            stamp.main_prepared = resource->main_prepared;
            stamp.selected = resource->selected;
            stamp.source_uri = resource->source_uri;
            stamp.resident_base_identity =
                resource->resident_base_identity;
            if (resource->hierarchical_swap_submitted) {
                stamp.hierarchical_candidate_identity =
                    resource->hierarchical_candidate_resident_identity;
            }
            if (resource->enhancement_page_descriptor) {
                stamp.enhancement_identity =
                    resource->enhancement_page_descriptor->
                        identity().content_identity;
            }
            const bool desired =
                contains_tag(selected, resource->tag);
            const bool covered_replacement =
                covered_replacement_for(
                    index,
                    desired,
                    frontier_plan);
            stamp.covered_replacement = covered_replacement;
            if (resource->retirement_started ||
                !resource->main_prepared) {
                continue;
            }
            if (resource->selected) {
                if (resource->source_uri.empty()) {
                    render_frontier_complete = false;
                } else {
                    render_frontier_uris.insert(resource->source_uri);
                }
            }
            add_content_uri(
                resource->resident_base_identity,
                resource->source_uri);

            if (!resource->resident_base_identity.empty()) {
                priority_by_content_identity[
                    resource->resident_base_identity] =
                    desired
                    ? (covered_replacement
                           ? "covered_replacement_base"
                           : "current_frontier_missing_base")
                    : "approved_ancestor_preload";
            }
            if (resource->enhancement_page_descriptor) {
                const std::string& enhancement_identity =
                    resource->enhancement_page_descriptor->
                        identity().content_identity;
                add_content_uri(
                    enhancement_identity,
                    resource->source_uri);
                if (!enhancement_identity.empty()) {
                    priority_by_content_identity[
                        enhancement_identity] =
                        desired
                        ? "current_frontier_enhancement"
                        : "approved_ancestor_preload";
                }
            }
            if (!stamp.hierarchical_candidate_identity.empty()) {
                add_content_uri(
                    stamp.hierarchical_candidate_identity,
                    resource->source_uri);
                priority_by_content_identity[
                    stamp.hierarchical_candidate_identity] =
                    desired
                    ? "current_frontier_enhancement"
                    : "approved_ancestor_preload";
            }
        }
        render_frontier_complete =
            render_frontier_complete && content_uri_complete;

        FrontierSnapshotPayload payload;
        payload.tileset_generation =
            selection_snapshot.tileset_generation;
        payload.selection_complete = selection_complete;
        payload.render_frontier_complete =
            render_frontier_complete;
        payload.selected_uris = std::move(selected_uris);
        payload.render_frontier_uris =
            std::move(render_frontier_uris);
        payload.content_uri_by_identity =
            std::move(content_uri_by_identity);
        payload.priority_by_content_identity =
            std::move(priority_by_content_identity);

        bool advance_generation_only = false;
        std::uint64_t snapshot_serial = 0;
        {
            std::scoped_lock lock(mutex_);
            if (
                frontier_snapshot_payload_.has_value() &&
                frontier_snapshot_manager_id_ == manager_id &&
                *frontier_snapshot_payload_ == payload) {
                if (selection_generation <
                    frontier_snapshot_selection_generation_) {
                    return false;
                }
                if (selection_generation ==
                    frontier_snapshot_selection_generation_) {
                    return true;
                }
                advance_generation_only = true;
            }
            if (frontier_snapshot_serial_ ==
                static_cast<std::uint64_t>(
                    std::numeric_limits<std::int64_t>::max())) {
                return false;
            }
            ++frontier_snapshot_serial_;
            snapshot_serial = frontier_snapshot_serial_;
        }
        godot::Variant recorded;
        if (advance_generation_only) {
            recorded = manager->call(
                "advance_cesium_frontier_generation",
                static_cast<std::int64_t>(snapshot_serial),
                static_cast<std::int64_t>(
                    payload.tileset_generation),
                static_cast<std::int64_t>(
                    selection_generation));
        } else {
            godot::Array selected_uri_array;
            for (const std::string& uri :
                 payload.selected_uris) {
                selected_uri_array.push_back(
                    godot_string(uri));
            }
            godot::Array render_frontier_uri_array;
            for (const std::string& uri :
                 payload.render_frontier_uris) {
                render_frontier_uri_array.push_back(
                    godot_string(uri));
            }
            godot::Dictionary content_uri_dictionary;
            for (const auto& [identity, uri] :
                 payload.content_uri_by_identity) {
                content_uri_dictionary[
                    godot_string(identity)] =
                    godot_string(uri);
            }
            godot::Dictionary priority_dictionary;
            for (const auto& [identity, priority] :
                 payload.priority_by_content_identity) {
                priority_dictionary[
                    godot_string(identity)] =
                    godot_string(priority);
            }
            godot::Dictionary snapshot;
            snapshot["schema"] =
                "gdspatial.gaussian.frontier_snapshot.v1";
            snapshot["snapshot_serial"] =
                static_cast<std::int64_t>(snapshot_serial);
            snapshot["tileset_generation"] =
                static_cast<std::int64_t>(
                    payload.tileset_generation);
            snapshot["tileset_node_id"] =
                static_cast<std::int64_t>(tileset_node_id);
            snapshot["selection_generation"] =
                static_cast<std::int64_t>(
                    selection_generation);
            snapshot["selection_complete"] =
                payload.selection_complete;
            snapshot["render_frontier_complete"] =
                payload.render_frontier_complete;
            snapshot["selected_uris"] = selected_uri_array;
            snapshot["render_frontier_uris"] =
                render_frontier_uri_array;
            snapshot["content_uri_by_identity"] =
                content_uri_dictionary;
            snapshot["priority_by_content_identity"] =
                priority_dictionary;
            recorded = manager->call(
                "record_cesium_frontier_snapshot",
                snapshot);
        }
        const bool accepted =
            recorded.get_type() == godot::Variant::INT &&
            static_cast<std::int64_t>(recorded) ==
                static_cast<std::int64_t>(godot::OK);
        if (accepted) {
            std::scoped_lock lock(mutex_);
            frontier_snapshot_payload_ = std::move(payload);
            frontier_snapshot_manager_id_ = manager_id;
            frontier_snapshot_selection_generation_ =
                selection_generation;
            frontier_snapshot_selection_load_complete_ =
                selection_snapshot.selection_load_progress_complete;
            frontier_snapshot_current_selection_failed_ =
                current_selection_failed;
            frontier_snapshot_selected_tags_ = selected;
            frontier_snapshot_resource_stamps_ =
                std::move(resource_stamps);
        } else {
            // Never let a rejected full publication leave an old shortcut
            // eligible. The next refresh must retry the complete payload,
            // including when a same-ID editor consumer was recreated.
            std::scoped_lock lock(mutex_);
            frontier_snapshot_payload_.reset();
            frontier_snapshot_manager_id_ = 0;
            frontier_snapshot_selection_generation_ = 0;
            frontier_snapshot_selection_load_complete_ = false;
            frontier_snapshot_current_selection_failed_ = false;
            frontier_snapshot_selected_tags_.clear();
            frontier_snapshot_resource_stamps_.clear();
        }
        return accepted;
    }

    bool refresh_scene_binding_impl() {
        SpatialFeaturePrepareContext context;
        std::shared_ptr<
            gaussian::LegacyLdgNormalizingAssetAccessor>
            accessor;
        std::vector<std::shared_ptr<GaussianResource>>
            resources;
        {
            std::scoped_lock lock(mutex_);
            if (!context_bound_ ||
                !context_.scene_binding.valid()) {
                return !context_bound_;
            }
            context = context_;
            accessor = accessor_;
            resources = resources_;
        }
        const std::vector<SpatialContentOwnerTag> selected =
            context.readiness->selected_content();
        const auto accessor_snapshot =
            accessor
            ? accessor->snapshot()
            : gaussian::LegacyLdgAssetAccessorSnapshot{};
        const SpatialCesiumAdapterSnapshot selection_snapshot =
            context.selected_set_adapter->snapshot();
        const SpatialGeneration selection_generation =
            selection_snapshot.last_selection_generation;
        SpatialGeneration failed_selection_generation = 0;
        std::vector<SpatialContentOwnerTag>
            failed_selected_content;
        bool current_selection_failed = false;
        bool shutting_down = false;
        bool transition_budget_present = false;
        bool transition_budget_published = false;
        SpatialGeneration transition_budget_generation = 0;
        {
            std::scoped_lock lock(mutex_);
            failed_selection_generation =
                failed_selection_generation_;
            failed_selected_content =
                failed_selected_content_;
            current_selection_failed =
                failed_selection_generation != 0 &&
                failed_selection_generation ==
                    selection_generation;
            shutting_down = shutting_down_;
            transition_budget_present =
                transition_budget_lease_.has_value();
            transition_budget_published =
                transition_budget_published_;
            transition_budget_generation =
                transition_budget_generation_;
        }
        if (transition_budget_present) {
            bool release_transition =
                shutting_down ||
                (current_selection_failed &&
                 transition_budget_generation ==
                     selection_generation);
            if (!release_transition &&
                transition_budget_published) {
                for (const auto& resource : resources) {
                    if (!resource || resource->manager_id == 0) {
                        continue;
                    }
                    godot::Node* manager =
                        object_node(resource->manager_id);
                    if (manager == nullptr) {
                        continue;
                    }
                    const ManagerTransitionObservation
                        observation =
                            manager_transition_observation(
                                *manager,
                                transition_budget_generation);
                    if (observation.terminal_for_generation) {
                        release_transition = true;
                    }
                    break;
                }
            }
            if (release_transition) {
                release_transition_budget(context);
            }
        }
        {
            bool has_group_leases = false;
            {
                std::scoped_lock lock(mutex_);
                has_group_leases =
                    !group_transition_leases_.empty();
            }
            if (shutting_down) {
                // Shutdown releases every group lease unconditionally; the
                // renderer produces no further terminal records.
                release_group_transition_leases(context, 0);
            } else if (has_group_leases) {
                // A terminal (settled/cancelled) view transition record
                // confirms the final GPU read of every cover ancestor
                // whose group committed at or before that generation.
                SpatialGeneration terminal_generation = 0;
                for (const auto& resource : resources) {
                    if (!resource ||
                        resource->manager_id == 0) {
                        continue;
                    }
                    godot::Node* manager =
                        object_node(resource->manager_id);
                    if (manager == nullptr) {
                        continue;
                    }
                    terminal_generation =
                        manager_last_terminal_transition_generation(
                            *manager);
                    break;
                }
                if (terminal_generation != 0) {
                    release_group_transition_leases(
                        context,
                        terminal_generation);
                }
            }
        }
        for (const auto& resource : resources) {
            if (!resource ||
                !resource->retirement_started ||
                !resource->deferred_renderer_release) {
                continue;
            }
            godot::Node* manager =
                object_node(resource->manager_id);
            bool release_safe = false;
            try {
                release_safe =
                    manager != nullptr &&
                    manager_content_release_safe(
                        *manager,
                        resource->resident_identity_prefix,
                        resource->
                            renderer_selection_generation);
            } catch (...) {
                release_safe = false;
            }
            if (
                !shutting_down &&
                (current_selection_failed ||
                 !release_safe)
            ) {
                continue;
            }
            resource->deferred_renderer_release = false;
            destroy_godot_reference(*resource);
            release_budget_immediately(context, *resource);
            remove_resource(resource);
        }
        if (failed_selection_generation != 0) {
            // A failed Cesium member has no prepare resource of its own, so
            // reject every surviving member attributed to that exact atomic
            // replacement attempt. Cesium may already have fallen back to
            // the parent set by the next refresh, so current selected-set
            // membership is not a durable attempt identity. Historical
            // prepared descendants from other generations remain valid
            // Cesium cache entries for a reverse camera trace.
            for (const auto& resource : resources) {
                if (!resource ||
                    resource->retirement_started ||
                    !resource->main_prepared ||
                    resource->selected ||
                    (!contains_tag(
                         failed_selected_content,
                         resource->tag) &&
                     (!failed_selected_content.empty() ||
                      resource->selection_attempt_generation !=
                          failed_selection_generation))) {
                    continue;
                }
                (void)fail_main_resource(
                    resource,
                    context,
                    resource->owning_tile,
                    "cesium_selected_set_member_failed");
            }
        }
        bool deactivation_valid = true;
        if (!current_selection_failed &&
            selection_snapshot
                .selection_load_progress_complete) {
            for (const auto& resource : resources) {
                if (!resource ||
                    resource->retirement_started ||
                    !resource->main_prepared ||
                    resource->selected ||
                    contains_tag(selected, resource->tag)) {
                    continue;
                }
                deactivation_valid =
                    deactivate_to_cesium_cache(
                        resource,
                        context) &&
                    deactivation_valid;
            }
        }
        const SpatialTilesetWorkSnapshot work =
            context.work_ledger == nullptr
            ? SpatialTilesetWorkSnapshot{}
            : context.work_ledger->snapshot();
        const bool selection_inputs_quiescent =
            context.work_ledger != nullptr &&
            work.active_by_lane[
                static_cast<std::size_t>(WorkLane::worker)] == 0 &&
            work.active_by_lane[
                static_cast<std::size_t>(WorkLane::main)] == 0 &&
            work.active_by_lane[
                static_cast<std::size_t>(WorkLane::render)] == 0 &&
            accessor_snapshot.in_flight_content_uris.empty();
        const bool cesium_selection_quiescent =
            selection_snapshot
                .selection_load_progress_complete;
        bool selection_publish_allowed = false;
        {
            std::scoped_lock lock(mutex_);
            if (
                !selection_inputs_quiescent ||
                !cesium_selection_quiescent
            ) {
                pending_selection_stable_refreshes_ = 0;
            } else if (
                pending_selected_content_ != selected
            ) {
                pending_selection_generation_ =
                    selection_generation;
                pending_selected_content_ = selected;
                pending_selection_stable_refreshes_ = 1;
            } else if (
                selection_generation >
                    pending_selection_generation_
            ) {
                // refresh_scene_binding() runs several times during one
                // Godot frame (main-thread pump, selection ingress and
                // readiness commit). Those repeated calls all observe the
                // same Cesium frameNumber and must not manufacture temporal
                // stability. Count only a later authoritative selection
                // generation that repeats the same quiescent content set.
                pending_selection_generation_ =
                    selection_generation;
                pending_selection_stable_refreshes_ =
                    std::min<std::uint32_t>(
                        2,
                        pending_selection_stable_refreshes_ + 1);
            }
            selection_publish_allowed =
                pending_selection_stable_refreshes_ >= 2;
            if (current_selection_failed) {
                pending_selection_stable_refreshes_ = 0;
                selection_publish_allowed = false;
            }
        }
        bool has_selection_addition = false;
        bool has_selection_removal = false;
        for (const auto& resource : resources) {
            if (!resource || !resource->main_prepared) {
                continue;
            }
            const bool desired =
                contains_tag(selected, resource->tag);
            has_selection_addition =
                has_selection_addition ||
                (desired && !resource->selected);
            has_selection_removal =
                has_selection_removal ||
                (!desired && resource->selected);
        }
        if (
            has_selection_removal &&
            !has_selection_addition
        ) {
            // A pure removal is Cesium's transient parent contraction while
            // descendants are requested (or one has failed). It is not a
            // complete REPLACE candidate, so keep the committed generation
            // unchanged. A real refinement/zoom-out publishes additions and
            // removals together at the same frame boundary.
            selection_publish_allowed = false;
        }
        // v2 PARENT_COVERED_GROUPS: derive per-branch coverage groups from
        // the same authoritative selected set and let every complete,
        // matching-generation GPU-ready group publish independently of the
        // whole-set gate. Explicit v2 hole tolerance additionally admits a
        // stable ready initial page with no displayed ancestor or descendant.
        // Blocked, ADD and reverse-refinement branches keep waiting for the
        // atomic gate, which stays the exclusive publisher on the v1 path.
        const bool group_publication_policy =
            context.scene_binding.gaussian_profile.enabled &&
            context.scene_binding.gaussian_profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v2" &&
            context.scene_binding.gaussian_profile
                .publication_policy ==
                SpatialGaussianRuntimeProfile::
                    publication_policy_parent_covered_groups;
        const SpatialGaussianRuntimeProfile& publication_profile =
            context.scene_binding.gaussian_profile;
        const bool page_ready_publication_policy =
            publication_profile.enabled &&
            !publication_profile.forbid_holes &&
            ((publication_profile.profile_identity ==
                  "gdspatial.gaussian.streaming_profile.v3" &&
              publication_profile.publication_policy ==
                  SpatialGaussianRuntimeProfile::
                      publication_policy_page_ready_frontier) ||
             (publication_profile.profile_identity ==
                  "gdspatial.gaussian.streaming_profile.v4" &&
              publication_profile.publication_policy ==
                  SpatialGaussianRuntimeProfile::
                      publication_policy_hierarchical_chunk_frontier));
        if (page_ready_publication_policy) {
            // V3 never falls back to the view-global publisher. Every flip is
            // derived from the current Cesium frontier below.
            selection_publish_allowed = false;
        }
        const bool hole_tolerant_publication =
            group_publication_policy &&
            !context.scene_binding.gaussian_profile.forbid_holes;
        const bool whole_set_budget_denial_fatal =
            gaussian::legacy_ldg_whole_set_budget_denial_is_fatal(
                group_publication_policy ||
                    page_ready_publication_policy,
                context.scene_binding.gaussian_profile.forbid_holes);
        gaussian::LegacyLdgPublicationPlan group_plan;
        std::vector<gaussian::LegacyLdgPublicationResourceView>
            group_views;
        std::vector<bool> group_admitted;
        if (group_publication_policy) {
            group_views.reserve(resources.size());
            for (const auto& resource : resources) {
                gaussian::LegacyLdgPublicationResourceView view;
                if (resource) {
                    view.tag = resource->tag;
                    view.owning_tile = resource->owning_tile;
                    view.main_prepared =
                        resource->main_prepared;
                    view.retiring =
                        resource->retirement_started;
                    view.selected = resource->selected;
                    view.gpu_ready = resource->gpu_ready;
                }
                group_views.push_back(view);
            }
            {
                std::scoped_lock lock(mutex_);
                group_plan = publication_tracker_.evaluate(
                    group_views,
                    selected,
                    selection_generation,
                    current_selection_failed,
                    hole_tolerant_publication);
            }
            if (group_plan.any_publish()) {
                group_admitted.assign(
                    group_plan.groups.size(),
                    false);
                for (std::size_t ordinal = 0;
                     ordinal < group_plan.groups.size();
                     ++ordinal) {
                    const gaussian::LegacyLdgPublicationGroup&
                        group = group_plan.groups[ordinal];
                    if (!group.publishable() ||
                        group.cover ==
                            gaussian::
                                LegacyLdgPublicationGroup::
                                    no_cover) {
                        // A self-covered singleton has no displayed
                        // ancestor to replace (reverse refinement or
                        // first-load root branch); it keeps the exact v1
                        // atomic behavior.
                        continue;
                    }
                    const auto& cover_resource =
                        resources[group.cover];
                    if (!cover_resource) {
                        continue;
                    }
                    std::uint64_t outgoing_bytes = 0;
                    for (const GaussianBudgetLease& lease :
                         cover_resource->budget_leases) {
                        if (lease.category ==
                            SpatialBudgetCategory::
                                physical_gpu) {
                            add_saturated(
                                outgoing_bytes,
                                lease.bytes);
                        }
                    }
                    if (reserve_group_transition_budget(
                            context,
                            selection_generation,
                            cover_resource->tag,
                            outgoing_bytes)) {
                        group_admitted[ordinal] = true;
                    } else {
                        // Group-scoped denial: nothing committed is
                        // rolled back, the cover ancestor is retained
                        // and every unrelated admitted group is
                        // untouched (task 4.2).
                        std::scoped_lock lock(mutex_);
                        ++budget_denials_;
                        ++group_publication_failures_;
                    }
                }
            }
        }
        gaussian::LegacyLdgPageReadyFrontierPlan frontier_plan;
        std::vector<gaussian::LegacyLdgPublicationResourceView>
            frontier_views;
        std::vector<bool> frontier_admitted;
        if (page_ready_publication_policy) {
            frontier_views.reserve(resources.size());
            for (const auto& resource : resources) {
                gaussian::LegacyLdgPublicationResourceView view;
                if (resource) {
                    view.tag = resource->tag;
                    view.owning_tile = resource->owning_tile;
                    view.main_prepared = resource->main_prepared;
                    view.retiring = resource->retirement_started;
                    view.selected = resource->selected;
                    view.gpu_ready = resource->gpu_ready;
                }
                frontier_views.push_back(view);
            }
            frontier_plan = page_ready_frontier_.evaluate(
                frontier_views,
                selected,
                current_selection_failed);
            frontier_admitted.assign(
                frontier_plan.groups.size(),
                false);
            for (std::size_t ordinal = 0;
                 ordinal < frontier_plan.groups.size();
                 ++ordinal) {
                const auto& group = frontier_plan.groups[ordinal];
                if (!group.publishable()) {
                    continue;
                }
                std::uint64_t outgoing_bytes = 0;
                for (const std::size_t outgoing : group.outgoing) {
                    if (outgoing >= resources.size() ||
                        !resources[outgoing]) {
                        outgoing_bytes =
                            std::numeric_limits<std::uint64_t>::max();
                        break;
                    }
                    for (const GaussianBudgetLease& lease :
                         resources[outgoing]->budget_leases) {
                        if (lease.category ==
                            SpatialBudgetCategory::physical_gpu) {
                            add_saturated(outgoing_bytes, lease.bytes);
                        }
                    }
                }
                const SpatialContentOwnerTag* group_key = nullptr;
                if (!group.outgoing.empty() &&
                    group.outgoing[0] < resources.size() &&
                    resources[group.outgoing[0]]) {
                    group_key = &resources[group.outgoing[0]]->tag;
                } else if (!group.incoming.empty() &&
                           group.incoming[0] < resources.size() &&
                           resources[group.incoming[0]]) {
                    group_key = &resources[group.incoming[0]]->tag;
                }
                if (group_key != nullptr &&
                    reserve_group_transition_budget(
                        context,
                        selection_generation,
                        *group_key,
                        outgoing_bytes)) {
                    frontier_admitted[ordinal] = true;
                } else {
                    std::scoped_lock lock(mutex_);
                    ++budget_denials_;
                    ++group_publication_failures_;
                }
            }
        }
        bool transition_budget_denied = false;
        if (selection_publish_allowed &&
            has_selection_addition &&
            has_selection_removal) {
            std::uint64_t outgoing_bytes = 0;
            for (const auto& resource : resources) {
                if (!resource || !resource->selected ||
                    !resource->gpu_ready ||
                    resource->retirement_started) {
                    continue;
                }
                for (const GaussianBudgetLease& lease :
                     resource->budget_leases) {
                    if (lease.category ==
                        SpatialBudgetCategory::physical_gpu) {
                        add_saturated(outgoing_bytes, lease.bytes);
                    }
                }
            }
            if (!reserve_transition_budget(
                    context,
                    selection_generation,
                    outgoing_bytes)) {
                transition_budget_denied = true;
                selection_publish_allowed = false;
                {
                    std::scoped_lock lock(mutex_);
                    if (whole_set_budget_denial_fatal) {
                        failed_selection_generation_ =
                            selection_generation;
                        failed_selected_content_ = selected;
                    }
                    ++budget_denials_;
                }
            }
        }
        // In explicit v2 hole-tolerant mode the aggregate whole-set
        // reservation is only a fallback. A denial closes that publisher for
        // this refresh, but group/no-cover publication must retain and keep
        // advancing the already-decoded candidates. v1 and forbid_holes=true
        // keep their exact fail-closed behavior.
        bool valid = deactivation_valid &&
            (!transition_budget_denied ||
             !whole_set_budget_denial_fatal);
        std::size_t publication_index_next = 0;
        for (const auto& resource : resources) {
            const std::size_t publication_index =
                publication_index_next++;
            if (!resource ||
                resource->retirement_started ||
                !resource->main_prepared) {
                continue;
            }
            auto* node = reference_node(resource->node_id);
            godot::Node* manager =
                object_node(resource->manager_id);
            if (node == nullptr || manager == nullptr) {
                {
                    std::scoped_lock lock(mutex_);
                    resource->evidence->failed = true;
                }
                (void)context.readiness->fail_content(
                    resource->tag);
                valid = false;
                continue;
            }
            const bool active =
                contains_tag(selected, resource->tag);
            if (active && !resource->selected) {
                resource->selection_attempt_generation =
                    selection_generation;
            }
            if (transition_budget_denied &&
                whole_set_budget_denial_fatal &&
                active && !resource->selected) {
                (void)fail_main_resource(
                    resource,
                    context,
                    resource->owning_tile,
                    "core_selected_set_transition_budget",
                    LoadTermination::budget_denied);
                continue;
            }
            if (active) {
                const ManagerSelectionFailure failure =
                    manager_selection_failure(
                        *manager,
                        selection_generation);
                if (failure.active &&
                    !resource->gpu_ready) {
                    // A selected-set transition failure belongs to the
                    // incoming member that has not reached GPU readiness.
                    // Existing ready members can also appear in Cesium's
                    // replacement selection (for example, unaffected sibling
                    // parents in a partially refined tree). Failing those
                    // resources would destroy the exact usable ancestor set
                    // that DG-5B has retained for the atomic rollback.
                    const LoadTermination termination =
                        failure.budget_denied
                        ? LoadTermination::budget_denied
                        : LoadTermination::failed;
                    {
                        std::scoped_lock lock(mutex_);
                        if (!page_ready_publication_policy) {
                            failed_selection_generation_ =
                                selection_generation;
                            failed_selected_content_ = selected;
                        }
                        if (last_manager_failure_generation_ !=
                            selection_generation) {
                            last_manager_failure_generation_ =
                                selection_generation;
                            ++manager_selected_set_failures_;
                        }
                        if (failure.budget_denied) {
                            ++budget_denials_;
                        }
                    }
                    (void)fail_main_resource(
                        resource,
                        context,
                        resource->owning_tile,
                        failure.budget_denied
                            ? "manager_selected_set_budget"
                            : "manager_selected_set_failure",
                        termination);
                    // V1/v2 propagate the view-global failure. V3 terminates
                    // only this page: unrelated frontier members and retained
                    // covers remain eligible on the next frame boundary.
                    if (!page_ready_publication_policy) {
                        valid = false;
                    }
                    continue;
                }
            }

            SpatialGeoreferenceSnapshot
                georeference_snapshot;
            const std::optional<godot::Transform3D>
                transform = compose_transform(
                    *resource,
                    *context.scene_binding.georeference,
                    georeference_snapshot);
            if (!transform) {
                {
                    std::scoped_lock lock(mutex_);
                    resource->evidence->failed = true;
                }
                (void)context.readiness->fail_content(
                    resource->tag);
                valid = false;
                continue;
            }
            if (resource->last_georeference_generation !=
                    georeference_snapshot
                        .georeference_generation ||
                resource->last_origin_rebase_generation !=
                    georeference_snapshot
                        .origin_rebase_generation) {
                node->set_global_transform(*transform);
                manager->call(
                    "mark_transform_dirty",
                    node);
                resource->last_georeference_generation =
                    georeference_snapshot
                        .georeference_generation;
                resource->last_origin_rebase_generation =
                    georeference_snapshot
                        .origin_rebase_generation;
            }

            // Publish only Cesium's authoritative current selection to the
            // paged renderer. Readiness displayable/fading ancestors belong
            // to the previous committed submission; DG-5B retains that
            // submission atomically until every selected replacement page is
            // complete. Re-publishing an ancestor in the incoming generation
            // would mix parent and child pages after the frame-boundary
            // switch.
            // Under the v2 PARENT_COVERED_GROUPS policy an admitted group
            // flips its own members on and its cover ancestor off at this
            // same frame boundary. Explicit v2 hole tolerance may instead
            // flip on one proven no-cover initial page. The v1 gate keeps its
            // exact behavior for everything else. V3 uses only the independent
            // current-frontier plan: initial pages and unprotected removals do
            // not require overlap budget; REPLACE groups do.
            bool group_flip_allowed = false;
            bool hole_flip_allowed = false;
            bool frontier_flip_allowed = false;
            if (group_publication_policy &&
                group_plan.any_publish() &&
                publication_index <
                    group_plan.flip_allowed.size() &&
                group_plan
                    .flip_allowed[publication_index]) {
                const std::ptrdiff_t group_ordinal =
                    group_plan.member_group_of[publication_index];
                group_flip_allowed =
                    group_ordinal >= 0 &&
                    static_cast<std::size_t>(group_ordinal) <
                        group_admitted.size() &&
                    group_admitted[static_cast<std::size_t>(
                        group_ordinal)] &&
                    group_plan
                        .flip_target[publication_index] ==
                        active;
                hole_flip_allowed =
                    hole_tolerant_publication &&
                    group_ordinal < 0 && active &&
                    group_plan
                            .flip_target[publication_index] ==
                        active;
            }
            if (page_ready_publication_policy &&
                publication_index <
                    frontier_plan.flip_allowed.size() &&
                frontier_plan.flip_allowed[publication_index] &&
                frontier_plan.flip_target[publication_index] == active) {
                const std::ptrdiff_t group_ordinal =
                    frontier_plan.group_of[publication_index];
                frontier_flip_allowed = group_ordinal < 0 ||
                    (static_cast<std::size_t>(group_ordinal) <
                         frontier_admitted.size() &&
                     frontier_admitted[static_cast<std::size_t>(
                         group_ordinal)]);
            }
            if (
                (selection_publish_allowed ||
                 group_flip_allowed ||
                 hole_flip_allowed ||
                 frontier_flip_allowed) &&
                active != resource->selected
            ) {
                resource->selected = active;
                {
                    std::scoped_lock lock(mutex_);
                    resource->evidence->selected =
                        contains_tag(
                            selected,
                            resource->tag);
                    resource->evidence->request_cause =
                        resource->evidence->selected
                        ? "selected"
                        : "cesium_content_ticket";
                }
                node->set_selection(
                    active,
                    static_cast<std::int64_t>(
                        selection_generation));
                if (active) {
                    resource->renderer_selection_generation =
                        selection_generation;
                }
                manager->call(
                    "mark_selection_dirty",
                    node);
            }

            if (!resource->gpu_ready &&
                page_ready(
                    *manager,
                    resource->resident_base_identity)) {
                const SpatialReadinessResult completion =
                    context.readiness->mark_gpu_completion(
                        resource->tag,
                        true);
                if (completion ==
                        SpatialReadinessResult::accepted ||
                    completion ==
                        SpatialReadinessResult::
                            already_applied) {
                    resource->gpu_ready = true;
                    // Upload completion is the terminal boundary for the
                    // page. The adapter-level staging high-water lease is
                    // released after every queued page reaches this boundary;
                    // decoded CPU and physical residency remain owned by
                    // Cesium/DG-5B respectively.
                    const std::uint64_t completion_us =
                        elapsed_us(
                            resource->
                                upload_submitted_at);
                    {
                        std::scoped_lock lock(mutex_);
                        resource->evidence->ready = true;
                        resource->evidence->resident = true;
                        ++ready_publications_;
                        record_timing(
                            completion_us,
                            last_upload_completion_us_,
                            max_upload_completion_us_,
                            total_upload_completion_us_);
                    }
                    if (!resource->work_completed) {
                        const SpatialTilesetWorkResult
                            completed =
                                context.work_ledger->
                                    complete(
                                        resource->
                                            work_ticket);
                        if (completed ==
                            SpatialTilesetWorkResult::
                                completed) {
                            resource->work_completed = true;
                        } else {
                            (void)context.readiness->
                                fail_content(
                                    resource->tag);
                            valid = false;
                        }
                    }
                } else {
                    valid = false;
                }
            }
        }
        if (selection_publish_allowed &&
            has_selection_addition &&
            has_selection_removal) {
            if (valid) {
                mark_transition_budget_published(
                    selection_generation);
            } else {
                release_transition_budget(context);
            }
        }
        if (group_publication_policy) {
            std::scoped_lock lock(mutex_);
            for (std::size_t ordinal = 0;
                 ordinal < group_plan.groups.size();
                 ++ordinal) {
                const gaussian::LegacyLdgPublicationGroup&
                    group = group_plan.groups[ordinal];
                if (group.cover ==
                        gaussian::LegacyLdgPublicationGroup::
                            no_cover ||
                    group.cover >= resources.size() ||
                    !resources[group.cover]) {
                    continue;
                }
                const SpatialContentOwnerTag& cover_tag =
                    resources[group.cover]->tag;
                GroupPublicationDiagnostic* diagnostic =
                    nullptr;
                for (GroupPublicationDiagnostic& entry :
                     group_diagnostics_) {
                    if (entry.cover_tag == cover_tag) {
                        diagnostic = &entry;
                        break;
                    }
                }
                if (diagnostic == nullptr) {
                    GroupPublicationDiagnostic fresh;
                    fresh.cover_tag = cover_tag;
                    group_diagnostics_.push_back(fresh);
                    diagnostic =
                        &group_diagnostics_.back();
                }
                diagnostic->selection_generation =
                    selection_generation;
                diagnostic->member_tags.clear();
                diagnostic->ready_member_tags.clear();
                for (const std::size_t member :
                     group.members) {
                    if (member >= group_views.size()) {
                        continue;
                    }
                    diagnostic->member_tags.push_back(
                        group_views[member].tag);
                    if (group_views[member].gpu_ready) {
                        diagnostic->ready_member_tags
                            .push_back(
                                group_views[member].tag);
                    }
                }
                if (ordinal < group_admitted.size() &&
                    group_admitted[ordinal]) {
                    diagnostic->admitted = true;
                    diagnostic->failed = false;
                    diagnostic->commit_generation =
                        selection_generation;
                    ++group_publication_commits_;
                } else if (group.publishable()) {
                    // Publishable but not admitted: its transition
                    // reservation was denied this refresh.
                    diagnostic->failed = true;
                }
            }
            // A committed group stays listed until its cover ancestor
            // retires so admission, commit, failure and retirement
            // remain observable (task 4.3). Retained cover ancestors
            // are never relabeled as Cesium-selected content.
            for (GroupPublicationDiagnostic& entry :
                 group_diagnostics_) {
                if (entry.retired) {
                    continue;
                }
                bool cover_retired = true;
                for (const auto& resource : resources) {
                    if (resource &&
                        resource->tag == entry.cover_tag) {
                        cover_retired =
                            resource->retirement_started;
                        break;
                    }
                }
                entry.retired = cover_retired;
            }
        }
        if (page_ready_publication_policy &&
            !publish_page_ready_frontier_snapshot(
                selection_snapshot,
                selection_generation,
                current_selection_failed,
                selected,
                resources,
                frontier_plan)) {
            valid = false;
        }
        if (valid &&
            !advance_hierarchical_refinement(context, resources)) {
            valid = false;
        } else if (!valid) {
            // A transient frontier-publication failure must not suspend the
            // terminal clock of an already-submitted v4 swap. No new work is
            // scheduled on this path; only bounded rollback can occur.
            age_hierarchical_swaps_without_renderer(context, resources);
        }
        release_staging_budget_if_idle(context);
        return valid;
    }

    void remove_resource(
        const std::shared_ptr<GaussianResource>&
            resource) noexcept {
        std::scoped_lock lock(mutex_);
        if (resource->retirement_started) {
            record_timing(
                elapsed_us(
                    resource->
                        retirement_started_at),
                last_cleanup_us_,
                max_cleanup_us_,
                total_cleanup_us_);
        }
        resources_.erase(
            std::remove(
                resources_.begin(),
                resources_.end(),
                resource),
            resources_.end());
    }

    [[nodiscard]] bool
    safe_to_release_locked() const noexcept {
        return !context_bound_ ||
            (shutting_down_ && resources_.empty() &&
             staging_budget_leases_.empty() &&
             !transition_budget_lease_.has_value() &&
             group_transition_leases_.empty());
    }

    const SpatialAdapterOwnerId owner_id_ = 0;
    mutable std::mutex mutex_;
    SpatialFeaturePrepareContext context_;
    std::shared_ptr<
        gaussian::LegacyLdgNormalizingAssetAccessor>
        accessor_;
    std::shared_ptr<HierarchicalRangeLimiter>
        hierarchical_range_limiter_;
    std::vector<std::shared_ptr<GaussianResource>>
        resources_;
    std::vector<
        std::shared_ptr<SpatialFeatureContentEvidence>>
        evidence_;
    std::map<
        std::string,
        std::pair<std::uint64_t, std::uint64_t>>
        conversion_baseline_;
    SpatialGeneration failed_selection_generation_ = 0;
    std::vector<SpatialContentOwnerTag>
        failed_selected_content_;
    SpatialGeneration pending_selection_generation_ = 0;
    std::vector<SpatialContentOwnerTag>
        pending_selected_content_;
    std::uint32_t pending_selection_stable_refreshes_ = 0;
    std::vector<GaussianBudgetLease>
        staging_budget_leases_;
    std::optional<GaussianBudgetLease>
        transition_budget_lease_;
    std::vector<GroupTransitionLease>
        group_transition_leases_;
    gaussian::LegacyLdgParentCoveredGroupTracker
        publication_tracker_;
    gaussian::LegacyLdgPageReadyFrontier page_ready_frontier_;
    std::vector<GroupPublicationDiagnostic>
        group_diagnostics_;
    std::uint64_t group_publication_commits_ = 0;
    std::uint64_t group_publication_failures_ = 0;
    std::uint64_t frontier_snapshot_serial_ = 0;
    std::optional<FrontierSnapshotPayload>
        frontier_snapshot_payload_;
    std::uint64_t frontier_snapshot_manager_id_ = 0;
    SpatialGeneration
        frontier_snapshot_selection_generation_ = 0;
    bool frontier_snapshot_selection_load_complete_ = false;
    bool frontier_snapshot_current_selection_failed_ = false;
    std::vector<SpatialContentOwnerTag>
        frontier_snapshot_selected_tags_;
    std::vector<FrontierResourceStamp>
        frontier_snapshot_resource_stamps_;
    SpatialGeneration transition_budget_generation_ = 0;
    bool transition_budget_published_ = false;
    std::string source_uri_;
    bool context_bound_ = false;
    bool accepting_work_ = false;
    bool shutting_down_ = false;
    std::uint64_t load_thread_calls_ = 0;
    std::uint64_t main_thread_calls_ = 0;
    std::uint64_t free_calls_ = 0;
    std::uint64_t ready_publications_ = 0;
    std::uint64_t budget_denials_ = 0;
    double hierarchical_pair_estimate_multiplier_ = 2.0;
    std::uint64_t hierarchical_refinement_plans_ = 0;
    std::uint64_t hierarchical_swap_submissions_ = 0;
    std::uint64_t hierarchical_swap_commits_ = 0;
    std::uint64_t hierarchical_swap_rollbacks_ = 0;
    std::uint64_t hierarchical_pair_denials_ = 0;
    std::uint64_t hierarchical_refinement_budget_denials_ = 0;
    SpatialGeneration last_manager_failure_generation_ = 0;
    std::uint64_t manager_selected_set_failures_ = 0;
    std::uint64_t last_worker_prepare_us_ = 0;
    std::uint64_t max_worker_prepare_us_ = 0;
    std::uint64_t total_worker_prepare_us_ = 0;
    std::uint64_t last_main_prepare_us_ = 0;
    std::uint64_t max_main_prepare_us_ = 0;
    std::uint64_t total_main_prepare_us_ = 0;
    std::uint64_t last_upload_completion_us_ = 0;
    std::uint64_t max_upload_completion_us_ = 0;
    std::uint64_t total_upload_completion_us_ = 0;
    std::uint64_t last_cleanup_us_ = 0;
    std::uint64_t max_cleanup_us_ = 0;
    std::uint64_t total_cleanup_us_ = 0;
};

std::atomic<SpatialAdapterOwnerId>
    next_gaussian_adapter_owner_id{1};

} // namespace

std::shared_ptr<ISpatialFeaturePrepareAdapter>
make_gaussian_feature_adapter() noexcept {
    const SpatialAdapterOwnerId owner_id =
        next_gaussian_adapter_owner_id.fetch_add(
            1,
            std::memory_order_relaxed);
    if (owner_id == 0) {
        return nullptr;
    }
    try {
        return std::make_shared<
            LegacyLdgFeatureAdapter>(owner_id);
    } catch (...) {
        return nullptr;
    }
}

bool initialize_gaussian_content_registry() noexcept {
    const gaussian::LegacyLdgPlyRegistrationResult result =
        gaussian::register_legacy_ldg_ply_converter();
    return result.status ==
            gaussian::LegacyLdgPlyRegistrationStatus::
                registered ||
        result.status ==
            gaussian::LegacyLdgPlyRegistrationStatus::
                already_registered;
}

} // namespace gdspatial
