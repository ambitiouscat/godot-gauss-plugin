#pragma once

#include <gdspatial/gaussian/gaussian_device_arena.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

// Frozen logical contract: gdspatial.gaussian.attribute_view.v1 with the
// legacy gdgs-v1-payload physical input wrapped by the V1 adapter. The V1
// per-splat stride is an implementation detail of that adapter and is
// deliberately not published here as a cross-module ABI constant.
inline constexpr std::uint32_t gaussian_page_descriptor_schema_version = 1;
inline constexpr std::uint32_t gaussian_page_layout_legacy_v1 = 1;
inline constexpr std::uint32_t gaussian_page_layout_compact_base_v1 = 2;
inline constexpr std::uint32_t
    gaussian_page_layout_compact_enhancement_v1 = 3;
inline constexpr std::uint32_t gaussian_page_shader_legacy_v1 = 1;
inline constexpr std::uint32_t gaussian_page_shader_compact_v1 = 2;

enum class GaussianPageDescriptorResult : std::uint8_t {
    accepted,
    invalid_schema_version,
    unknown_layout_version,
    unknown_shader_version,
    invalid_identity,
    invalid_point_count,
    invalid_bounds,
    invalid_coordinate_space,
    missing_payload,
    invalid_payload_size,
    non_finite_attribute,
    arithmetic_overflow,
    unsupported_sh_degree,
};

enum class GaussianPageCoordinateSpace : std::uint8_t {
    model_local_meters,
    ecef_meters,
    rebased_local_meters,
};

class GaussianPagePayload final {
public:
    GaussianPagePayload(
        std::string storage_identity,
        std::vector<std::byte> bytes);

    GaussianPagePayload(const GaussianPagePayload&) = delete;
    GaussianPagePayload& operator=(const GaussianPagePayload&) = delete;
    GaussianPagePayload(GaussianPagePayload&&) = delete;
    GaussianPagePayload& operator=(GaussianPagePayload&&) = delete;

    [[nodiscard]] std::string_view storage_identity() const noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;

private:
    std::string storage_identity_;
    std::vector<std::byte> bytes_;
};

struct GaussianPageDescriptorInput final {
    std::uint32_t schema_version = gaussian_page_descriptor_schema_version;
    std::string content_identity;
    std::string content_hash;
    std::uint32_t layout_version = 0;
    std::uint32_t shader_version = 0;
    std::uint32_t sh_degree = 0;
    std::uint64_t point_count = 0;
    std::array<double, 3> aabb_min{};
    std::array<double, 3> aabb_max{};
    GaussianPageCoordinateSpace coordinate_space =
        GaussianPageCoordinateSpace::model_local_meters;
    std::shared_ptr<const GaussianPagePayload> payload;
};

// Non-owning validation boundary for a producer that already owns the
// canonical payload (for example Godot's PackedByteArray). This applies the
// exact same V1/V2 fail-closed rules as make_gaussian_page_descriptor()
// without copying the whole page merely to validate it before GPU admission.
// The span is used only for the duration of validation and is never retained.
struct GaussianPageDescriptorViewInput final {
    std::uint32_t schema_version = gaussian_page_descriptor_schema_version;
    std::string_view content_identity;
    std::string_view content_hash;
    std::uint32_t layout_version = 0;
    std::uint32_t shader_version = 0;
    std::uint32_t sh_degree = 0;
    std::uint64_t point_count = 0;
    std::array<double, 3> aabb_min{};
    std::array<double, 3> aabb_max{};
    GaussianPageCoordinateSpace coordinate_space =
        GaussianPageCoordinateSpace::model_local_meters;
    std::span<const std::byte> payload_bytes;
};

struct GaussianPageDescriptorBuildResult;

[[nodiscard]] GaussianPageDescriptorBuildResult make_gaussian_page_descriptor(
    const GaussianPageDescriptorInput& input);

class GaussianPageDescriptor final {
public:
    GaussianPageDescriptor(const GaussianPageDescriptor&) = delete;
    GaussianPageDescriptor& operator=(const GaussianPageDescriptor&) = delete;
    GaussianPageDescriptor(GaussianPageDescriptor&&) = delete;
    GaussianPageDescriptor& operator=(GaussianPageDescriptor&&) = delete;

    [[nodiscard]] std::uint32_t schema_version() const noexcept;
    [[nodiscard]] const GaussianArenaPageIdentity& identity() const noexcept;
    [[nodiscard]] std::uint64_t point_count() const noexcept;
    [[nodiscard]] std::uint32_t sh_degree() const noexcept;
    [[nodiscard]] const std::array<double, 3>& aabb_min() const noexcept;
    [[nodiscard]] const std::array<double, 3>& aabb_max() const noexcept;
    [[nodiscard]] GaussianPageCoordinateSpace coordinate_space()
        const noexcept;
    [[nodiscard]] std::uint64_t unaligned_bytes() const noexcept;
    [[nodiscard]] std::span<const std::byte> payload_bytes() const noexcept;
    [[nodiscard]] std::string_view payload_storage_identity() const noexcept;

private:
    friend struct GaussianPageDescriptorBuildResult;
    friend GaussianPageDescriptorBuildResult make_gaussian_page_descriptor(
        const GaussianPageDescriptorInput& input);

    GaussianPageDescriptor(
        const GaussianPageDescriptorInput& input,
        std::uint64_t unaligned_bytes);

    std::uint32_t schema_version_;
    GaussianArenaPageIdentity identity_;
    std::uint64_t point_count_;
    std::uint32_t sh_degree_;
    std::array<double, 3> aabb_min_;
    std::array<double, 3> aabb_max_;
    GaussianPageCoordinateSpace coordinate_space_;
    std::uint64_t unaligned_bytes_;
    std::shared_ptr<const GaussianPagePayload> payload_;
};

struct GaussianPageDescriptorBuildResult final {
    GaussianPageDescriptorResult result =
        GaussianPageDescriptorResult::invalid_schema_version;
    std::shared_ptr<const GaussianPageDescriptor> descriptor;

    [[nodiscard]] bool accepted() const noexcept;
};

[[nodiscard]] bool gaussian_renderer_version_accepted(
    std::uint32_t layout_version,
    std::uint32_t shader_version) noexcept;

// Validates an already-owned page through the production descriptor
// chokepoint without taking ownership or making another payload copy.
[[nodiscard]] GaussianPageDescriptorResult
validate_gaussian_page_descriptor_view(
    const GaussianPageDescriptorViewInput& input);

// Single fail-closed chokepoint: unknown layout/shader versions are
// rejected here, before any arena admission or GPU allocation.
[[nodiscard]] GaussianPageDescriptorBuildResult make_gaussian_page_descriptor(
    const GaussianPageDescriptorInput& input);

[[nodiscard]] std::string_view gaussian_page_descriptor_result_name(
    GaussianPageDescriptorResult result) noexcept;

[[nodiscard]] std::string_view gaussian_page_coordinate_space_name(
    GaussianPageCoordinateSpace space) noexcept;

} // namespace gdspatial::gaussian
