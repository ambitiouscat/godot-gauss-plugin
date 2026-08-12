#include "features/mesh_3d_tiles/mesh_godot_resources.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/transform3d.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace gdspatial::mesh {
namespace {

godot::Image::Format image_format(std::int32_t channels) noexcept {
    switch (channels) {
    case 1:
        return godot::Image::FORMAT_L8;
    case 2:
        return godot::Image::FORMAT_LA8;
    case 3:
        return godot::Image::FORMAT_RGB8;
    case 4:
        return godot::Image::FORMAT_RGBA8;
    default:
        return godot::Image::FORMAT_MAX;
    }
}

SpatialMatrix4d matrix_values(const glm::dmat4& matrix) noexcept {
    SpatialMatrix4d output{};
    for (glm::length_t column = 0; column < 4; ++column) {
        for (glm::length_t row = 0; row < 4; ++row) {
            output[static_cast<std::size_t>(column * 4 + row)] =
                matrix[column][row];
        }
    }
    return output;
}

bool finite_transform(const SpatialMatrix4d& matrix) noexcept {
    return std::all_of(
        matrix.begin(),
        matrix.end(),
        [](double value) { return std::isfinite(value); });
}

std::optional<godot::Transform3D> compose_transform(
    const MeshCpuPayload& payload,
    const MeshCpuNodeInstance& instance,
    const SpatialContentOwnerTag& tag,
    SpatialGeoreference& georeference,
    SpatialGeoreferenceSnapshot& snapshot) {
    const SpatialResolvedContentTransform resolved{
        matrix_values(instance.content_transform),
        tag.content_generation,
        payload.transform_trace.tile_applications,
        payload.transform_trace.node_applications,
        payload.transform_trace.rtc_applications,
        0,
    };
    const SpatialComposedWorldTransform composed =
        georeference.compose_resolved_content(resolved);
    if (composed.result != SpatialGeoreferenceResult::accepted ||
        !finite_transform(composed.content_to_world) ||
        composed.trace.tile_transform_applications != 1 ||
        composed.trace.content_transform_applications != 1 ||
        composed.trace.rtc_transform_applications !=
            payload.transform_trace.rtc_applications ||
        composed.trace.georeference_applications != 1 ||
        composed.trace.georeference_to_world_applications != 1 ||
        !composed.trace.feature_geospatial_transform_complete) {
        return std::nullopt;
    }
    snapshot = georeference.snapshot();
    const auto value = [&composed](std::size_t column, std::size_t row) {
        return composed.content_to_world[column * 4 + row];
    };
    const double max_float =
        static_cast<double>(std::numeric_limits<float>::max());
    for (double component : composed.content_to_world) {
        if (std::abs(component) > max_float) {
            return std::nullopt;
        }
    }
    const godot::Basis basis{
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
            static_cast<godot::real_t>(value(2, 2))}};
    return godot::Transform3D{
        basis,
        godot::Vector3{
            static_cast<godot::real_t>(value(3, 0)),
            static_cast<godot::real_t>(value(3, 1)),
            static_cast<godot::real_t>(value(3, 2))}};
}

std::string filter_hint(const MeshCpuTexture& texture) {
    switch (texture.min_filter) {
    case 9728:
        return "filter_nearest";
    case 9729:
        return "filter_linear";
    case 9984:
    case 9986:
        return "filter_nearest_mipmap";
    case 9985:
    case 9987:
        return "filter_linear_mipmap";
    default:
        return "filter_linear_mipmap";
    }
}

std::string texture_declaration(
    std::string_view name,
    bool source_color,
    const MeshCpuTexture& texture) {
    std::string result = "uniform sampler2D ";
    result += name;
    result += " : ";
    if (source_color) {
        result += "source_color, ";
    }
    result += filter_hint(texture);
    result += ", repeat_disable;\n";
    result += "uniform ivec2 ";
    result += name;
    result += "_wrap;\n";
    result += "uniform int ";
    result += name;
    result += "_mag;\n";
    result += "uniform int ";
    result += name;
    result += "_min;\n";
    return result;
}

std::string sample_expression(
    std::string_view name,
    std::string_view uv = "UV") {
    std::string result = "sample_profile_texture(";
    result += name;
    result += ", ";
    result += uv;
    result += ", ";
    result += name;
    result += "_wrap, ";
    result += name;
    result += "_mag, ";
    result += name;
    result += "_min)";
    return result;
}

std::string make_shader_code(
    const MeshCpuMaterial& material,
    const std::vector<MeshCpuTexture>& textures,
    bool flip_winding) {
    std::ostringstream code;
    code << "shader_type spatial;\nrender_mode ";
    code << (material.double_sided
                 ? "cull_disabled"
                 : flip_winding ? "cull_front" : "cull_back");
    if (material.alpha_mode == 2) {
        code << ", blend_mix, depth_draw_opaque";
    }
    code << ";\n";
    code << "uniform vec4 u_base_color : source_color = vec4(1.0);\n"
            "uniform float u_metallic = 1.0;\n"
            "uniform float u_roughness = 1.0;\n"
            "uniform vec3 u_emission : source_color = vec3(0.0);\n"
            "uniform float u_alpha_cutoff = 0.5;\n"
            "uniform float u_normal_scale = 1.0;\n"
            "uniform float u_ao_strength = 1.0;\n"
            "varying vec4 v_vertex_color;\n";
    const auto declare = [&](std::int32_t index,
                             std::string_view name,
                             bool source_color) {
        if (index >= 0) {
            code << texture_declaration(
                name,
                source_color,
                textures[static_cast<std::size_t>(index)]);
        }
    };
    declare(material.base_color_texture, "u_base_tex", true);
    declare(
        material.metallic_roughness_texture,
        "u_mr_tex",
        false);
    declare(material.normal_texture, "u_normal_tex", false);
    declare(material.occlusion_texture, "u_ao_tex", false);
    declare(material.emissive_texture, "u_emission_tex", true);
    code << "int wrap_texel(int value, int size, int mode) {\n"
            "  if (mode == 33071) return clamp(value, 0, size - 1);\n"
            "  int period = mode == 33648 ? size * 2 : size;\n"
            "  int wrapped = ((value % period) + period) % period;\n"
            "  if (mode == 33648 && wrapped >= size) {\n"
            "    return period - 1 - wrapped;\n"
            "  }\n"
            "  return wrapped;\n"
            "}\n"
            "vec4 profile_fetch(sampler2D source, ivec2 texel, int lod, "
            "ivec2 wrap_mode) {\n"
            "  ivec2 size = textureSize(source, lod);\n"
            "  ivec2 wrapped = ivec2(\n"
            "    wrap_texel(texel.x, size.x, wrap_mode.x),\n"
            "    wrap_texel(texel.y, size.y, wrap_mode.y));\n"
            "  return texelFetch(source, wrapped, lod);\n"
            "}\n"
            "vec4 profile_sample_level(sampler2D source, vec2 uv, int lod, "
            "ivec2 wrap_mode, bool linear_filter) {\n"
            "  vec2 size = vec2(textureSize(source, lod));\n"
            "  if (!linear_filter) {\n"
            "    return profile_fetch(source, ivec2(floor(uv * size)), "
            "lod, wrap_mode);\n"
            "  }\n"
            "  vec2 position = uv * size - vec2(0.5);\n"
            "  ivec2 base = ivec2(floor(position));\n"
            "  vec2 weight = fract(position);\n"
            "  vec4 top = mix(\n"
            "    profile_fetch(source, base, lod, wrap_mode),\n"
            "    profile_fetch(source, base + ivec2(1, 0), lod, wrap_mode),\n"
            "    weight.x);\n"
            "  vec4 bottom = mix(\n"
            "    profile_fetch(source, base + ivec2(0, 1), lod, "
            "wrap_mode),\n"
            "    profile_fetch(source, base + ivec2(1, 1), lod, "
            "wrap_mode),\n"
            "    weight.x);\n"
            "  return mix(top, bottom, weight.y);\n"
            "}\n"
            "vec4 sample_profile_texture(sampler2D source, vec2 uv, "
            "ivec2 wrap_mode, int mag_filter, int min_filter) {\n"
            "  vec2 base_size = vec2(textureSize(source, 0));\n"
            "  float footprint = max(\n"
            "    length(dFdx(uv * base_size)),\n"
            "    length(dFdy(uv * base_size)));\n"
            "  float requested_lod = max(0.0, log2(max(footprint, "
            "0.000001)));\n"
            "  if (footprint <= 1.0) {\n"
            "    return profile_sample_level(source, uv, 0, wrap_mode, "
            "mag_filter == 9729);\n"
            "  }\n"
            "  if (min_filter == 9728 || min_filter == 9729) {\n"
            "    return profile_sample_level(source, uv, 0, wrap_mode, "
            "min_filter == 9729);\n"
            "  }\n"
            "  int maximum_lod = max(0, textureQueryLevels(source) - 1);\n"
            "  float lod = clamp(requested_lod, 0.0, float(maximum_lod));\n"
            "  bool linear_texel = min_filter == 9985 || "
            "min_filter == 9987;\n"
            "  bool linear_mipmap = min_filter == 9986 || "
            "min_filter == 9987;\n"
            "  if (!linear_mipmap) {\n"
            "    int level = int(floor(lod + 0.5));\n"
            "    return profile_sample_level(source, uv, level, wrap_mode, "
            "linear_texel);\n"
            "  }\n"
            "  int lower = int(floor(lod));\n"
            "  int upper = min(maximum_lod, lower + 1);\n"
            "  return mix(\n"
            "    profile_sample_level(source, uv, lower, wrap_mode, "
            "linear_texel),\n"
            "    profile_sample_level(source, uv, upper, wrap_mode, "
            "linear_texel),\n"
            "    fract(lod));\n"
            "}\n"
            "void vertex() { v_vertex_color = COLOR; }\n"
            "void fragment() {\n"
            "  vec4 base = u_base_color * v_vertex_color;\n";
    if (material.base_color_texture >= 0) {
        code << "  base *= " << sample_expression("u_base_tex") << ";\n";
    }
    code << "  ALBEDO = base.rgb;\n"
            "  float metallic = u_metallic;\n"
            "  float roughness = u_roughness;\n";
    if (material.metallic_roughness_texture >= 0) {
        code << "  vec4 mr = " << sample_expression("u_mr_tex") << ";\n"
                "  roughness *= mr.g;\n"
                "  metallic *= mr.b;\n";
    }
    code << "  METALLIC = metallic;\n"
            "  ROUGHNESS = roughness;\n";
    if (material.normal_texture >= 0) {
        code << "  NORMAL_MAP = "
             << sample_expression("u_normal_tex")
             << ".rgb;\n  NORMAL_MAP_DEPTH = u_normal_scale;\n";
    }
    if (material.occlusion_texture >= 0) {
        code << "  AO = mix(1.0, "
             << sample_expression("u_ao_tex")
             << ".r, u_ao_strength);\n";
    }
    code << "  vec3 emission = u_emission;\n";
    if (material.emissive_texture >= 0) {
        code << "  emission *= "
             << sample_expression("u_emission_tex")
             << ".rgb;\n";
    }
    code << "  EMISSION = emission;\n";
    if (material.alpha_mode == 1) {
        code << "  ALPHA = base.a;\n"
                "  ALPHA_SCISSOR_THRESHOLD = u_alpha_cutoff;\n";
    } else if (material.alpha_mode == 2) {
        code << "  ALPHA = base.a;\n";
    }
    code << "}\n";
    return code.str();
}

godot::Vector2i wrap_value(const MeshCpuTexture& texture) {
    return godot::Vector2i{texture.wrap_s, texture.wrap_t};
}

bool set_texture_parameter(
    godot::ShaderMaterial* material,
    const char* name,
    std::int32_t index,
    const std::vector<MeshCpuTexture>& descriptions,
    const std::vector<godot::Ref<godot::ImageTexture>>& textures) {
    if (index < 0) {
        return true;
    }
    if (material == nullptr) {
        return false;
    }
    const std::size_t typed_index = static_cast<std::size_t>(index);
    if (typed_index >= textures.size() || textures[typed_index].is_null()) {
        return false;
    }
    material->set_shader_parameter(name, textures[typed_index]);
    const std::string wrap_name = std::string(name) + "_wrap";
    material->set_shader_parameter(
        godot::StringName(wrap_name.c_str()),
        wrap_value(descriptions[typed_index]));
    const std::string mag_name = std::string(name) + "_mag";
    material->set_shader_parameter(
        godot::StringName(mag_name.c_str()),
        descriptions[typed_index].mag_filter);
    const std::string min_name = std::string(name) + "_min";
    material->set_shader_parameter(
        godot::StringName(min_name.c_str()),
        descriptions[typed_index].min_filter);
    return true;
}

bool build_texture(
    const MeshCpuTexture& source,
    godot::Ref<godot::ImageTexture>& output) {
    const godot::Image::Format format = image_format(source.channels);
    if (format == godot::Image::FORMAT_MAX ||
        source.bytes_per_channel != 1) {
        return false;
    }
    godot::PackedByteArray bytes;
    bytes.resize(static_cast<std::int64_t>(source.pixels.size()));
    if (!source.pixels.empty()) {
        std::memcpy(
            bytes.ptrw(),
            source.pixels.data(),
            source.pixels.size());
    }
    const godot::Ref<godot::Image> image =
        godot::Image::create_from_data(
            source.width,
            source.height,
            false,
            format,
            bytes);
    if (image.is_null() || image->is_empty()) {
        return false;
    }
    const bool requires_mipmaps =
        source.min_filter >= 9984 && source.min_filter <= 9987;
    if (requires_mipmaps &&
        image->generate_mipmaps(false) != godot::OK) {
        return false;
    }
    output = godot::ImageTexture::create_from_image(image);
    return output.is_valid() && output->get_rid().is_valid();
}

bool build_material(
    const MeshCpuMaterial& source,
    const MeshCpuPayload& payload,
    const std::vector<godot::Ref<godot::ImageTexture>>& textures,
    bool flip_winding,
    godot::Ref<godot::Shader>& shader,
    godot::Ref<godot::ShaderMaterial>& material) {
    shader.instantiate();
    material.instantiate();
    if (shader.is_null() || material.is_null()) {
        return false;
    }
    const std::string code =
        make_shader_code(source, payload.textures, flip_winding);
    shader->set_code(godot::String::utf8(code.c_str()));
    material->set_shader(shader);
    material->set_shader_parameter(
        "u_base_color",
        godot::Color{
            static_cast<float>(source.base_color_factor.x),
            static_cast<float>(source.base_color_factor.y),
            static_cast<float>(source.base_color_factor.z),
            static_cast<float>(source.base_color_factor.w)});
    material->set_shader_parameter(
        "u_metallic",
        static_cast<float>(source.metallic_factor));
    material->set_shader_parameter(
        "u_roughness",
        static_cast<float>(source.roughness_factor));
    material->set_shader_parameter(
        "u_emission",
        godot::Vector3{
            static_cast<godot::real_t>(source.emissive_factor.x),
            static_cast<godot::real_t>(source.emissive_factor.y),
            static_cast<godot::real_t>(source.emissive_factor.z)});
    material->set_shader_parameter(
        "u_alpha_cutoff",
        static_cast<float>(source.alpha_cutoff));
    material->set_shader_parameter(
        "u_normal_scale",
        static_cast<float>(source.normal_scale));
    material->set_shader_parameter(
        "u_ao_strength",
        static_cast<float>(source.occlusion_strength));
    return set_texture_parameter(
               material.ptr(),
               "u_base_tex",
               source.base_color_texture,
               payload.textures,
               textures) &&
           set_texture_parameter(
               material.ptr(),
               "u_mr_tex",
               source.metallic_roughness_texture,
               payload.textures,
               textures) &&
           set_texture_parameter(
               material.ptr(),
               "u_normal_tex",
               source.normal_texture,
               payload.textures,
               textures) &&
           set_texture_parameter(
               material.ptr(),
               "u_ao_tex",
               source.occlusion_texture,
               payload.textures,
               textures) &&
           set_texture_parameter(
               material.ptr(),
               "u_emission_tex",
               source.emissive_texture,
               payload.textures,
               textures) &&
           material->get_rid().is_valid();
}

bool build_mesh(
    const MeshCpuPrimitive& primitive,
    const godot::Ref<godot::ShaderMaterial>& material,
    godot::Ref<godot::ArrayMesh>& mesh) {
    godot::PackedVector3Array vertices;
    godot::PackedVector3Array normals;
    godot::PackedVector2Array texcoords;
    godot::PackedColorArray colors;
    godot::PackedInt32Array indices;
    vertices.resize(static_cast<std::int64_t>(primitive.positions.size()));
    normals.resize(static_cast<std::int64_t>(primitive.normals.size()));
    colors.resize(static_cast<std::int64_t>(primitive.colors.size()));
    if (!primitive.texcoords.empty()) {
        texcoords.resize(
            static_cast<std::int64_t>(primitive.texcoords.size()));
    }
    indices.resize(static_cast<std::int64_t>(primitive.indices.size()));
    for (std::size_t index = 0; index < primitive.positions.size(); ++index) {
        vertices.ptrw()[index] = godot::Vector3{
            primitive.positions[index].x,
            primitive.positions[index].y,
            primitive.positions[index].z};
        normals.ptrw()[index] = godot::Vector3{
            primitive.normals[index].x,
            primitive.normals[index].y,
            primitive.normals[index].z};
        colors.ptrw()[index] = godot::Color{
            primitive.colors[index].x,
            primitive.colors[index].y,
            primitive.colors[index].z,
            primitive.colors[index].w};
        if (!primitive.texcoords.empty()) {
            texcoords.ptrw()[index] = godot::Vector2{
                primitive.texcoords[index].x,
                primitive.texcoords[index].y};
        }
    }
    for (std::size_t index = 0; index < primitive.indices.size(); ++index) {
        if (primitive.indices[index] >
            static_cast<std::uint32_t>(
                std::numeric_limits<std::int32_t>::max())) {
            return false;
        }
        indices.ptrw()[index] =
            static_cast<std::int32_t>(primitive.indices[index]);
    }
    godot::Array arrays;
    arrays.resize(godot::Mesh::ARRAY_MAX);
    arrays[godot::Mesh::ARRAY_VERTEX] = vertices;
    arrays[godot::Mesh::ARRAY_NORMAL] = normals;
    arrays[godot::Mesh::ARRAY_COLOR] = colors;
    if (!texcoords.is_empty()) {
        arrays[godot::Mesh::ARRAY_TEX_UV] = texcoords;
    }
    arrays[godot::Mesh::ARRAY_INDEX] = indices;
    mesh.instantiate();
    if (mesh.is_null()) {
        return false;
    }
    mesh->add_surface_from_arrays(
        godot::Mesh::PRIMITIVE_TRIANGLES,
        arrays);
    if (mesh->get_surface_count() != 1 || !mesh->get_rid().is_valid()) {
        return false;
    }
    mesh->surface_set_material(0, material);
    return true;
}

std::size_t primitive_material_index(
    const MeshCpuPayload& payload,
    std::uint32_t primitive) noexcept {
    if (primitive >= payload.primitives.size()) {
        return std::numeric_limits<std::size_t>::max();
    }
    const MeshCpuPrimitive& source = payload.primitives[primitive];
    return source.material >= 0
               ? static_cast<std::size_t>(source.material)
               : payload.materials.size();
}

bool apply_winding_material(
    godot::RenderingServer& server,
    const MeshGodotResources& resources,
    const godot::RID& rid,
    std::uint32_t primitive,
    bool flips_winding) {
    if (!flips_winding) {
        server.instance_geometry_set_material_override(rid, godot::RID{});
        return true;
    }
    const std::size_t material_index =
        primitive_material_index(*resources.payload, primitive);
    if (material_index >= resources.shared->flipped_materials.size() ||
        resources.shared->flipped_materials[material_index].is_null()) {
        return false;
    }
    server.instance_geometry_set_material_override(
        rid,
        resources.shared->flipped_materials[material_index]->get_rid());
    return true;
}

MeshCpuMaterial default_material() {
    return MeshCpuMaterial{};
}

std::mutex shared_cache_mutex;
std::unordered_map<
    std::string,
    std::weak_ptr<MeshGodotSharedResources>>
    shared_cache;
std::atomic<std::uint64_t> shared_cache_builds{0};
std::atomic<std::uint64_t> shared_cache_hits{0};

void prune_shared_cache_locked() {
    std::erase_if(
        shared_cache,
        [](const auto& entry) { return entry.second.expired(); });
}

bool cache_compatible(
    const MeshGodotSharedResources& cached,
    const MeshCpuPayload& payload) noexcept {
    return cached.bytes.container_bytes == payload.bytes.container_bytes &&
           cached.bytes.geometry_bytes == payload.bytes.geometry_bytes &&
           cached.bytes.index_bytes == payload.bytes.index_bytes &&
           cached.bytes.material_bytes == payload.bytes.material_bytes &&
           cached.bytes.decoded_texture_bytes ==
               payload.bytes.decoded_texture_bytes &&
           cached.meshes.size() == payload.primitives.size() &&
           cached.textures.size() == payload.textures.size() &&
           cached.materials.size() == payload.materials.size() + 1U;
}

bool build_shared_resources(
    const MeshCpuPayload& payload,
    std::string_view immutable_identity,
    MeshGodotSharedResources& shared) {
    shared.immutable_identity = immutable_identity;
    shared.bytes = payload.bytes;
    shared.textures.resize(payload.textures.size());
    for (std::size_t index = 0; index < shared.textures.size(); ++index) {
        if (!build_texture(payload.textures[index], shared.textures[index])) {
            return false;
        }
    }

    const std::size_t material_count = payload.materials.size() + 1U;
    shared.shaders.resize(material_count);
    shared.flipped_shaders.resize(material_count);
    shared.materials.resize(material_count);
    shared.flipped_materials.resize(material_count);
    for (std::size_t index = 0; index < material_count; ++index) {
        const MeshCpuMaterial source =
            index < payload.materials.size()
                ? payload.materials[index]
                : default_material();
        if (!build_material(
                source,
                payload,
                shared.textures,
                false,
                shared.shaders[index],
                shared.materials[index])) {
            return false;
        }
        if (source.double_sided) {
            shared.flipped_shaders[index] = shared.shaders[index];
            shared.flipped_materials[index] = shared.materials[index];
        } else if (!build_material(
                       source,
                       payload,
                       shared.textures,
                       true,
                       shared.flipped_shaders[index],
                       shared.flipped_materials[index])) {
            return false;
        }
    }

    shared.meshes.resize(payload.primitives.size());
    for (std::size_t index = 0; index < shared.meshes.size(); ++index) {
        const MeshCpuPrimitive& primitive = payload.primitives[index];
        const std::size_t material_index =
            primitive.material >= 0
                ? static_cast<std::size_t>(primitive.material)
                : payload.materials.size();
        if (material_index >= shared.materials.size() ||
            !build_mesh(
                primitive,
                shared.materials[material_index],
                shared.meshes[index])) {
            return false;
        }
        if (primitive.material >= 0 &&
            payload.materials[material_index].normal_texture >= 0) {
            shared.meshes[index]->regen_normal_maps();
        }
    }
    return true;
}

std::shared_ptr<MeshGodotSharedResources> acquire_shared_resources(
    const MeshCpuPayload& payload,
    std::string_view immutable_identity,
    bool& cache_hit) {
    {
        std::scoped_lock lock(shared_cache_mutex);
        prune_shared_cache_locked();
        const auto entry =
            shared_cache.find(std::string(immutable_identity));
        if (entry != shared_cache.end()) {
            std::shared_ptr<MeshGodotSharedResources> cached =
                entry->second.lock();
            if (!cached || !cache_compatible(*cached, payload)) {
                return nullptr;
            }
            cache_hit = true;
            shared_cache_hits.fetch_add(1, std::memory_order_relaxed);
            return cached;
        }
    }

    auto created = std::make_shared<MeshGodotSharedResources>();
    if (!build_shared_resources(payload, immutable_identity, *created)) {
        return nullptr;
    }
    {
        std::scoped_lock lock(shared_cache_mutex);
        prune_shared_cache_locked();
        const auto existing =
            shared_cache.find(std::string(immutable_identity));
        if (existing != shared_cache.end()) {
            std::shared_ptr<MeshGodotSharedResources> cached =
                existing->second.lock();
            if (!cached || !cache_compatible(*cached, payload)) {
                return nullptr;
            }
            cache_hit = true;
            shared_cache_hits.fetch_add(1, std::memory_order_relaxed);
            return cached;
        }
        shared_cache.emplace(created->immutable_identity, created);
        shared_cache_builds.fetch_add(1, std::memory_order_relaxed);
    }
    cache_hit = false;
    return created;
}

} // namespace

bool create_mesh_godot_resources(
    MeshGodotResources& resources,
    std::shared_ptr<const MeshCpuPayload> payload,
    const SpatialContentOwnerTag& tag,
    std::int64_t scenario_id,
    std::string_view immutable_identity,
    SpatialGeoreference& georeference) {
    if (!payload || !tag.valid() || scenario_id <= 0 ||
        immutable_identity.empty() || !resources.instances.empty() ||
        resources.payload || resources.shared ||
        payload->transform_trace.node_applications != 1 ||
        payload->transform_trace.axis_applications != 1 ||
        payload->transform_trace.tile_applications != 1 ||
        payload->transform_trace.rtc_applications > 1 ||
        payload->transform_trace.georeference_applications != 0 ||
        payload->transform_trace.world_origin_applications != 0) {
        return false;
    }
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    if (server == nullptr) {
        return false;
    }
    const godot::RID scenario =
        godot::UtilityFunctions::rid_from_int64(scenario_id);
    if (!scenario.is_valid()) {
        return false;
    }
    resources.payload = std::move(payload);
    resources.shared = acquire_shared_resources(
        *resources.payload,
        immutable_identity,
        resources.shared_cache_hit);
    if (!resources.shared) {
        destroy_mesh_godot_resources(resources);
        return false;
    }

    std::vector<godot::Transform3D> transforms;
    transforms.reserve(resources.payload->instances.size());
    SpatialGeoreferenceSnapshot snapshot;
    for (const MeshCpuNodeInstance& instance :
         resources.payload->instances) {
        const std::optional<godot::Transform3D> transform =
            compose_transform(
                *resources.payload,
                instance,
                tag,
                georeference,
                snapshot);
        if (!transform) {
            destroy_mesh_godot_resources(resources);
            return false;
        }
        transforms.push_back(*transform);
    }

    for (std::size_t instance_index = 0;
         instance_index < resources.payload->instances.size();
         ++instance_index) {
        const MeshCpuNodeInstance& source =
            resources.payload->instances[instance_index];
        for (std::uint32_t offset = 0; offset < source.primitive_count;
             ++offset) {
            const std::uint32_t primitive = source.primitive_begin + offset;
            if (primitive >= resources.shared->meshes.size()) {
                destroy_mesh_godot_resources(resources);
                return false;
            }
            const godot::RID rid = server->instance_create2(
                resources.shared->meshes[primitive]->get_rid(),
                scenario);
            if (!rid.is_valid()) {
                destroy_mesh_godot_resources(resources);
                return false;
            }
            const bool flips_winding =
                transforms[instance_index].basis.determinant() < 0.0;
            if (!apply_winding_material(
                    *server,
                    resources,
                    rid,
                    primitive,
                    flips_winding)) {
                server->free_rid(rid);
                destroy_mesh_godot_resources(resources);
                return false;
            }
            server->instance_set_transform(rid, transforms[instance_index]);
            server->instance_set_visible(rid, false);
            resources.instances.push_back({
                rid,
                static_cast<std::uint32_t>(instance_index),
                primitive,
                flips_winding,
            });
        }
    }
    resources.georeference_generation = snapshot.georeference_generation;
    resources.origin_rebase_generation = snapshot.origin_rebase_generation;
    resources.world_transform_generation = snapshot.world_transform_generation;
    return !resources.instances.empty();
}

bool refresh_mesh_godot_resources(
    MeshGodotResources& resources,
    const SpatialContentOwnerTag& tag,
    SpatialGeoreference& georeference,
    bool visible) {
    if (!resources.payload || !tag.valid()) {
        return false;
    }
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    if (server == nullptr) {
        return false;
    }
    const SpatialGeoreferenceSnapshot current = georeference.snapshot();
    const bool transform_changed =
        current.georeference_generation !=
            resources.georeference_generation ||
        current.origin_rebase_generation !=
            resources.origin_rebase_generation ||
        current.world_transform_generation !=
            resources.world_transform_generation;
    if (transform_changed) {
        std::vector<godot::Transform3D> transforms;
        transforms.reserve(resources.payload->instances.size());
        SpatialGeoreferenceSnapshot snapshot;
        for (const MeshCpuNodeInstance& instance :
             resources.payload->instances) {
            const std::optional<godot::Transform3D> transform =
                compose_transform(
                    *resources.payload,
                    instance,
                    tag,
                    georeference,
                    snapshot);
            if (!transform) {
                return false;
            }
            transforms.push_back(*transform);
        }
        for (MeshGodotInstance& instance : resources.instances) {
            if (!instance.rid.is_valid() ||
                instance.payload_instance >= transforms.size()) {
                return false;
            }
            const bool flips_winding =
                transforms[instance.payload_instance]
                    .basis.determinant() < 0.0;
            if (flips_winding != instance.flips_winding) {
                if (!apply_winding_material(
                        *server,
                        resources,
                        instance.rid,
                        instance.primitive,
                        flips_winding)) {
                    return false;
                }
                instance.flips_winding = flips_winding;
            }
            server->instance_set_transform(
                instance.rid,
                transforms[instance.payload_instance]);
        }
        resources.georeference_generation =
            snapshot.georeference_generation;
        resources.origin_rebase_generation =
            snapshot.origin_rebase_generation;
        resources.world_transform_generation =
            snapshot.world_transform_generation;
        ++resources.transform_refreshes;
    }
    if (resources.published_visible != visible) {
        for (const MeshGodotInstance& instance : resources.instances) {
            if (!instance.rid.is_valid()) {
                return false;
            }
            server->instance_set_visible(instance.rid, visible);
        }
        resources.published_visible = visible;
    }
    return true;
}

void destroy_mesh_godot_resources(
    MeshGodotResources& resources) noexcept {
    if (godot::RenderingServer* server =
            godot::RenderingServer::get_singleton()) {
        for (const MeshGodotInstance& instance : resources.instances) {
            if (instance.rid.is_valid()) {
                server->free_rid(instance.rid);
            }
        }
    }
    resources.instances.clear();
    resources.shared.reset();
    resources.payload.reset();
    resources.georeference_generation = 0;
    resources.origin_rebase_generation = 0;
    resources.world_transform_generation = 0;
    resources.transform_refreshes = 0;
    resources.shared_cache_hit = false;
    resources.published_visible = false;
}

MeshGodotResourceCacheSnapshot
mesh_godot_resource_cache_snapshot() noexcept {
    std::scoped_lock lock(shared_cache_mutex);
    prune_shared_cache_locked();
    return {
        shared_cache_builds.load(std::memory_order_relaxed),
        shared_cache_hits.load(std::memory_order_relaxed),
        shared_cache.size(),
    };
}

} // namespace gdspatial::mesh
