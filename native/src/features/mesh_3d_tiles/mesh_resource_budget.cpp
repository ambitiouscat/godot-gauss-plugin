#include <gdspatial/mesh/mesh_resource_budget.h>

#include <algorithm>
#include <limits>

namespace gdspatial::mesh {
namespace {

bool add(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& output) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        output = 0;
        return false;
    }
    output = left + right;
    return true;
}

bool multiply(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& output) noexcept {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        output = 0;
        return false;
    }
    output = left * right;
    return true;
}

bool uses_mipmaps(std::int32_t min_filter) noexcept {
    return min_filter >= 9984 && min_filter <= 9987;
}

bool accumulate_generated_mipmap_bytes(
    const MeshCpuTexture& texture,
    std::uint64_t& total) noexcept {
    if (!uses_mipmaps(texture.min_filter)) {
        return true;
    }
    if (texture.width <= 0 || texture.height <= 0 ||
        texture.channels <= 0 || texture.bytes_per_channel <= 0) {
        return false;
    }
    std::uint64_t width = static_cast<std::uint64_t>(texture.width);
    std::uint64_t height = static_cast<std::uint64_t>(texture.height);
    const std::uint64_t pixel_bytes =
        static_cast<std::uint64_t>(texture.channels) *
        static_cast<std::uint64_t>(texture.bytes_per_channel);
    while (width > 1 || height > 1) {
        width = std::max<std::uint64_t>(1, width >> 1U);
        height = std::max<std::uint64_t>(1, height >> 1U);
        std::uint64_t pixels = 0;
        std::uint64_t level_bytes = 0;
        if (!multiply(width, height, pixels) ||
            !multiply(pixels, pixel_bytes, level_bytes) ||
            !add(total, level_bytes, total)) {
            return false;
        }
    }
    return true;
}

} // namespace

bool MeshResourceBudgetPlan::valid() const noexcept {
    const bool decoded_and_transition_fit =
        transition_bytes <=
        std::numeric_limits<std::uint64_t>::max() -
            decoded_cpu_bytes;
    const bool texture_sum_fits =
        generated_mipmap_bytes <=
        std::numeric_limits<std::uint64_t>::max() -
            decoded_texture_bytes;
    return decoded_cpu_bytes != 0 && transition_bytes != 0 &&
           staging_bytes != 0 && estimated_device_bytes != 0 &&
           decoded_and_transition_fit &&
           temporary_peak_bytes >=
               decoded_cpu_bytes + transition_bytes &&
           decoded_cpu_bytes >= geometry_bytes &&
           decoded_cpu_bytes >= index_bytes &&
           decoded_cpu_bytes >= material_metadata_bytes &&
           decoded_cpu_bytes >= decoded_texture_bytes &&
           device_texture_bytes >= decoded_texture_bytes &&
           texture_sum_fits &&
           device_texture_bytes ==
               decoded_texture_bytes + generated_mipmap_bytes;
}

MeshResourceBudgetPlan make_mesh_resource_budget_plan(
    const MeshCpuPayload& payload) noexcept {
    const MeshCpuByteAccounting& bytes = payload.bytes;
    MeshResourceBudgetPlan plan;
    plan.geometry_bytes = bytes.geometry_bytes;
    plan.index_bytes = bytes.index_bytes;
    plan.material_metadata_bytes = bytes.material_bytes;
    plan.decoded_texture_bytes = bytes.decoded_texture_bytes;
    plan.transition_bytes = bytes.container_bytes;
    for (const MeshCpuTexture& texture : payload.textures) {
        if (!accumulate_generated_mipmap_bytes(
                texture,
                plan.generated_mipmap_bytes)) {
            return {};
        }
    }
    if (!add(
            plan.decoded_texture_bytes,
            plan.generated_mipmap_bytes,
            plan.device_texture_bytes)) {
        return {};
    }

    std::uint64_t geometry_and_indices = 0;
    std::uint64_t with_materials = 0;
    if (!add(bytes.geometry_bytes, bytes.index_bytes, geometry_and_indices) ||
        !add(geometry_and_indices, bytes.material_bytes, with_materials) ||
        !add(
            with_materials,
            bytes.decoded_texture_bytes,
            plan.decoded_cpu_bytes)) {
        return {};
    }

    // The selected Godot path creates a normal and flipped-winding material
    // variant. Geometry and textures remain single immutable allocations.
    std::uint64_t doubled_materials = 0;
    std::uint64_t device_geometry = 0;
    if (!add(bytes.material_bytes, bytes.material_bytes, doubled_materials) ||
        !add(bytes.geometry_bytes, bytes.index_bytes, device_geometry) ||
        !add(device_geometry, plan.device_texture_bytes, plan.staging_bytes) ||
        !add(
            plan.staging_bytes,
            doubled_materials,
            plan.estimated_device_bytes)) {
        return {};
    }
    std::uint64_t cpu_peak = 0;
    if (!add(plan.transition_bytes, plan.decoded_cpu_bytes, cpu_peak) ||
        !add(cpu_peak, plan.staging_bytes, cpu_peak)) {
        return {};
    }
    plan.temporary_peak_bytes =
        std::max(bytes.temporary_peak_bytes, cpu_peak);
    if (!plan.valid()) {
        return {};
    }
    return plan;
}

} // namespace gdspatial::mesh
