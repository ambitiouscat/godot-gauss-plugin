#pragma once

#include <gdspatial/mesh/mesh_profile_v1.h>

#include <cstdint>

namespace gdspatial::mesh {

struct MeshResourceBudgetPlan final {
    std::uint64_t geometry_bytes = 0;
    std::uint64_t index_bytes = 0;
    std::uint64_t material_metadata_bytes = 0;
    std::uint64_t decoded_texture_bytes = 0;
    std::uint64_t generated_mipmap_bytes = 0;
    std::uint64_t device_texture_bytes = 0;
    std::uint64_t decoded_cpu_bytes = 0;
    std::uint64_t transition_bytes = 0;
    std::uint64_t staging_bytes = 0;
    std::uint64_t estimated_device_bytes = 0;
    std::uint64_t temporary_peak_bytes = 0;

    [[nodiscard]] bool valid() const noexcept;
};

[[nodiscard]] MeshResourceBudgetPlan make_mesh_resource_budget_plan(
    const MeshCpuPayload& payload) noexcept;

} // namespace gdspatial::mesh
