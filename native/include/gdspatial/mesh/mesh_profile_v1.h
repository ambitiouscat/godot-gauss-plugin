#pragma once

#include <gdspatial/core/spatial_ownership_registry.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <CesiumGeometry/Axis.h>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CesiumGltf {
struct Model;
}

namespace gdspatial::mesh {

inline constexpr std::string_view mesh_profile_v1_id =
    "gdspatial.mesh.profile.v1";

enum class MeshProfileFailure : std::uint8_t {
    none,
    unsupported_profile,
    invalid_content,
    malformed_container,
    accessor_out_of_range,
    dependency_unresolved,
    dependency_escaped_root,
    resource_limit_exceeded,
    budget_exceeded,
    decode_failed,
    device_upload_failed,
    cancelled,
};

[[nodiscard]] std::string_view mesh_profile_failure_name(
    MeshProfileFailure failure) noexcept;

enum class MeshContainerKind : std::uint8_t {
    glb,
    b3dm,
};

struct MeshContainerValidation final {
    MeshProfileFailure failure = MeshProfileFailure::invalid_content;
    MeshContainerKind kind = MeshContainerKind::glb;
    std::string detail;
    std::size_t glb_offset = 0;
    std::size_t glb_size = 0;
    std::size_t json_offset = 0;
    std::size_t json_size = 0;
    std::size_t bin_offset = 0;
    std::size_t bin_size = 0;
    bool has_rtc_center = false;
    glm::dvec3 rtc_center{0.0};

    [[nodiscard]] bool accepted() const noexcept {
        return failure == MeshProfileFailure::none;
    }
};

struct MeshCpuByteAccounting final {
    std::uint64_t container_bytes = 0;
    std::uint64_t geometry_bytes = 0;
    std::uint64_t index_bytes = 0;
    std::uint64_t material_bytes = 0;
    std::uint64_t decoded_texture_bytes = 0;
    std::uint64_t temporary_peak_bytes = 0;

    [[nodiscard]] std::uint64_t decoded_total_bytes() const noexcept {
        return geometry_bytes + index_bytes + material_bytes +
               decoded_texture_bytes;
    }
};

struct MeshCpuTexture final {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t channels = 0;
    std::int32_t bytes_per_channel = 0;
    std::int32_t wrap_s = 10497;
    std::int32_t wrap_t = 10497;
    std::int32_t mag_filter = 9729;
    std::int32_t min_filter = 9987;
    std::vector<std::byte> pixels;
};

struct MeshCpuMaterial final {
    glm::dvec4 base_color_factor{1.0};
    double metallic_factor = 1.0;
    double roughness_factor = 1.0;
    glm::dvec3 emissive_factor{0.0};
    double normal_scale = 1.0;
    double occlusion_strength = 1.0;
    double alpha_cutoff = 0.5;
    std::int32_t base_color_texture = -1;
    std::int32_t metallic_roughness_texture = -1;
    std::int32_t normal_texture = -1;
    std::int32_t occlusion_texture = -1;
    std::int32_t emissive_texture = -1;
    std::uint8_t alpha_mode = 0; // 0 opaque, 1 mask, 2 blend.
    bool double_sided = false;
};

struct MeshCpuPrimitive final {
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    std::vector<glm::vec2> texcoords;
    std::vector<glm::vec4> colors;
    std::vector<std::uint32_t> indices;
    std::int32_t material = -1;
    glm::dvec3 minimum{0.0};
    glm::dvec3 maximum{0.0};
};

struct MeshCpuNodeInstance final {
    std::uint32_t primitive_begin = 0;
    std::uint32_t primitive_count = 0;
    glm::dmat4 node_transform{1.0};
    glm::dmat4 content_transform{1.0};
    bool flips_winding = false;
};

struct MeshTransformTrace final {
    std::uint8_t node_applications = 0;
    std::uint8_t axis_applications = 0;
    std::uint8_t rtc_applications = 0;
    std::uint8_t tile_applications = 0;
    std::uint8_t georeference_applications = 0;
    std::uint8_t world_origin_applications = 0;
};

struct MeshCpuPayload final {
    std::string profile_id{mesh_profile_v1_id};
    SpatialAdapterOwnerId owner_id = 0;
    SpatialGeneration generation = 0;
    MeshContainerKind container_kind = MeshContainerKind::glb;
    std::vector<MeshCpuPrimitive> primitives;
    std::vector<MeshCpuMaterial> materials;
    std::vector<MeshCpuTexture> textures;
    std::vector<MeshCpuNodeInstance> instances;
    MeshCpuByteAccounting bytes;
    MeshTransformTrace transform_trace;
};

struct MeshProfileBuildResult final {
    MeshProfileFailure failure = MeshProfileFailure::none;
    std::string detail;
    std::shared_ptr<const MeshCpuPayload> payload;

    [[nodiscard]] bool accepted() const noexcept {
        return failure == MeshProfileFailure::none && payload != nullptr;
    }
};

[[nodiscard]] MeshContainerValidation validate_mesh_profile_v1_container(
    std::span<const std::byte> bytes) noexcept;

[[nodiscard]] MeshProfileBuildResult build_mesh_profile_v1_payload(
    std::span<const std::byte> source_bytes,
    const CesiumGltf::Model& model,
    SpatialAdapterOwnerId owner_id,
    SpatialGeneration generation,
    const glm::dmat4& tile_transform,
    CesiumGeometry::Axis gltf_up_axis) noexcept;

} // namespace gdspatial::mesh
