#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::experimental {

inline constexpr std::uint32_t kGaussianAttributeSchemaVersion = 1;
inline constexpr std::uint32_t kGaussianAttributeLayoutVersion = 1;
inline constexpr std::uint64_t kGaussianAttributeMaxPointCount = 100000000;
inline constexpr std::size_t kGaussianAttributeMaxIdentityBytes = 1024;
inline constexpr std::size_t kGaussianAttributeMaxBufferCount = 64;
inline constexpr std::size_t kGaussianAttributeMaxCount = 7;
inline constexpr std::uint64_t kGaussianAttributeMaxAlignmentBytes = 4096;
inline constexpr std::uint32_t kGaussianAttributeMaxShDegree = 3;

enum class GaussianAttributeViewError : std::uint8_t {
    accepted,
    invalid_schema_version,
    invalid_layout_version,
    invalid_source_identity,
    invalid_point_count,
    invalid_bounds,
    invalid_coordinate_space,
    invalid_transform,
    invalid_transform_contract,
    owner_expired,
    invalid_owner,
    too_many_attributes,
    duplicate_semantic,
    missing_required_attribute,
    invalid_shape_encoding,
    invalid_sh_declaration,
    invalid_component_type,
    invalid_attribute_shape,
    invalid_alignment,
    arithmetic_overflow,
    attribute_out_of_bounds,
};

enum class GaussianAttributeSemantic : std::uint8_t {
    position,
    scale,
    rotation,
    covariance,
    opacity,
    dc_color,
    sh_coefficients,
};

enum class GaussianAttributeComponentType : std::uint8_t {
    float32,
};

enum class GaussianShapeEncoding : std::uint8_t {
    scale_rotation,
    covariance,
};

enum class GaussianCoordinateSpace : std::uint8_t {
    model_local_meters,
    ecef_meters,
    rebased_local_meters,
};

enum class GaussianShRepresentation : std::uint8_t {
    none,
    rgb_interleaved,
    channel_major,
};

struct GaussianAttributeSpanDescriptor final {
    GaussianAttributeSemantic semantic = GaussianAttributeSemantic::position;
    GaussianAttributeComponentType component_type =
        GaussianAttributeComponentType::float32;
    std::uint32_t component_count = 0;
    std::uint64_t element_count = 0;
    std::size_t buffer_index = 0;
    std::uint64_t byte_offset = 0;
    std::uint64_t byte_length = 0;
    std::uint64_t byte_stride = 0;
    std::uint64_t byte_alignment = 0;
};

class GaussianAttributeStorage final {
public:
    GaussianAttributeStorage(
        std::string identity,
        std::vector<std::vector<std::byte>> buffers);

    GaussianAttributeStorage(const GaussianAttributeStorage&) = delete;
    GaussianAttributeStorage& operator=(const GaussianAttributeStorage&) = delete;
    GaussianAttributeStorage(GaussianAttributeStorage&&) = delete;
    GaussianAttributeStorage& operator=(GaussianAttributeStorage&&) = delete;

    [[nodiscard]] std::string_view identity() const noexcept;
    [[nodiscard]] std::size_t buffer_count() const noexcept;
    [[nodiscard]] std::span<const std::byte> buffer(
        std::size_t index) const noexcept;
    [[nodiscard]] std::uint64_t total_bytes() const noexcept;

private:
    std::string identity_;
    std::vector<std::vector<std::byte>> buffers_;
};

struct GaussianAttributeViewInput final {
    std::uint32_t schema_version = kGaussianAttributeSchemaVersion;
    std::uint32_t layout_version = kGaussianAttributeLayoutVersion;
    std::string source_identity;
    std::uint64_t point_count = 0;
    std::array<double, 3> aabb_min{};
    std::array<double, 3> aabb_max{};
    GaussianCoordinateSpace coordinate_space =
        GaussianCoordinateSpace::model_local_meters;
    std::array<double, 16> resolved_content_to_world{};
    std::string transform_contract_id;
    GaussianShapeEncoding shape_encoding =
        GaussianShapeEncoding::scale_rotation;
    std::uint32_t sh_degree = 0;
    GaussianShRepresentation sh_representation =
        GaussianShRepresentation::none;
    std::weak_ptr<const GaussianAttributeStorage> owner;
    std::vector<GaussianAttributeSpanDescriptor> attributes;
};

class GaussianAttributeView;

struct GaussianAttributeViewBuildResult final {
    GaussianAttributeViewError error =
        GaussianAttributeViewError::invalid_schema_version;
    std::shared_ptr<const GaussianAttributeView> view;

    [[nodiscard]] bool accepted() const noexcept;
};

[[nodiscard]] GaussianAttributeViewBuildResult make_gaussian_attribute_view(
    const GaussianAttributeViewInput& input);

class GaussianAttributeView final {
public:
    GaussianAttributeView(const GaussianAttributeView&) = delete;
    GaussianAttributeView& operator=(const GaussianAttributeView&) = delete;
    GaussianAttributeView(GaussianAttributeView&&) = delete;
    GaussianAttributeView& operator=(GaussianAttributeView&&) = delete;

    [[nodiscard]] std::uint32_t schema_version() const noexcept;
    [[nodiscard]] std::uint32_t layout_version() const noexcept;
    [[nodiscard]] std::string_view source_identity() const noexcept;
    [[nodiscard]] std::uint64_t point_count() const noexcept;
    [[nodiscard]] const std::array<double, 3>& aabb_min() const noexcept;
    [[nodiscard]] const std::array<double, 3>& aabb_max() const noexcept;
    [[nodiscard]] GaussianCoordinateSpace coordinate_space() const noexcept;
    [[nodiscard]] const std::array<double, 16>&
    resolved_content_to_world() const noexcept;
    [[nodiscard]] std::string_view transform_contract_id() const noexcept;
    [[nodiscard]] GaussianShapeEncoding shape_encoding() const noexcept;
    [[nodiscard]] std::uint32_t sh_degree() const noexcept;
    [[nodiscard]] GaussianShRepresentation sh_representation() const noexcept;
    [[nodiscard]] std::string_view owner_identity() const noexcept;
    [[nodiscard]] const std::vector<GaussianAttributeSpanDescriptor>&
    attributes() const noexcept;
    [[nodiscard]] const GaussianAttributeSpanDescriptor* find_attribute(
        GaussianAttributeSemantic semantic) const noexcept;
    [[nodiscard]] std::span<const std::byte> attribute_bytes(
        GaussianAttributeSemantic semantic) const noexcept;

private:
    friend GaussianAttributeViewBuildResult make_gaussian_attribute_view(
        const GaussianAttributeViewInput& input);

    GaussianAttributeView(
        const GaussianAttributeViewInput& input,
        std::shared_ptr<const GaussianAttributeStorage> owner);

    std::uint32_t schema_version_;
    std::uint32_t layout_version_;
    std::string source_identity_;
    std::uint64_t point_count_;
    std::array<double, 3> aabb_min_;
    std::array<double, 3> aabb_max_;
    GaussianCoordinateSpace coordinate_space_;
    std::array<double, 16> resolved_content_to_world_;
    std::string transform_contract_id_;
    GaussianShapeEncoding shape_encoding_;
    std::uint32_t sh_degree_;
    GaussianShRepresentation sh_representation_;
    std::shared_ptr<const GaussianAttributeStorage> owner_;
    std::vector<GaussianAttributeSpanDescriptor> attributes_;
};

[[nodiscard]] std::string_view gaussian_attribute_view_error_name(
    GaussianAttributeViewError error) noexcept;

[[nodiscard]] std::string_view gaussian_attribute_semantic_name(
    GaussianAttributeSemantic semantic) noexcept;

} // namespace gdspatial::experimental
