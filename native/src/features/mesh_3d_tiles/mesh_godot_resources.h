#pragma once

#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>
#include <gdspatial/mesh/mesh_profile_v1.h>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::mesh {

struct MeshGodotInstance final {
    godot::RID rid;
    std::uint32_t payload_instance = 0;
    std::uint32_t primitive = 0;
    bool flips_winding = false;
};

struct MeshGodotSharedResources final {
    std::string immutable_identity;
    std::vector<godot::Ref<godot::ImageTexture>> textures;
    std::vector<godot::Ref<godot::Shader>> shaders;
    std::vector<godot::Ref<godot::Shader>> flipped_shaders;
    std::vector<godot::Ref<godot::ShaderMaterial>> materials;
    std::vector<godot::Ref<godot::ShaderMaterial>> flipped_materials;
    std::vector<godot::Ref<godot::ArrayMesh>> meshes;
    MeshCpuByteAccounting bytes;
};

struct MeshGodotResources final {
    std::shared_ptr<const MeshCpuPayload> payload;
    std::shared_ptr<MeshGodotSharedResources> shared;
    std::vector<MeshGodotInstance> instances;
    std::uint64_t georeference_generation = 0;
    std::uint64_t origin_rebase_generation = 0;
    std::uint64_t world_transform_generation = 0;
    std::uint64_t transform_refreshes = 0;
    bool shared_cache_hit = false;
    bool published_visible = false;
};

struct MeshGodotResourceCacheSnapshot final {
    std::uint64_t builds = 0;
    std::uint64_t hits = 0;
    std::uint64_t live_entries = 0;
};

[[nodiscard]] bool create_mesh_godot_resources(
    MeshGodotResources& resources,
    std::shared_ptr<const MeshCpuPayload> payload,
    const SpatialContentOwnerTag& tag,
    std::int64_t scenario_id,
    std::string_view immutable_identity,
    SpatialGeoreference& georeference);

[[nodiscard]] bool refresh_mesh_godot_resources(
    MeshGodotResources& resources,
    const SpatialContentOwnerTag& tag,
    SpatialGeoreference& georeference,
    bool visible);

void destroy_mesh_godot_resources(
    MeshGodotResources& resources) noexcept;

[[nodiscard]] MeshGodotResourceCacheSnapshot
mesh_godot_resource_cache_snapshot() noexcept;

} // namespace gdspatial::mesh
