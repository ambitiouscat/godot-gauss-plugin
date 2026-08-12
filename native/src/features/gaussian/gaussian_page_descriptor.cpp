#include <gdspatial/gaussian/gaussian_page_descriptor.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace gdspatial::gaussian {
namespace {

// V1 adapter profile. The legacy gdgs-v1-payload physical stride is an
// implementation detail of this adapter; it is not a public cross-module
// ABI and must not be re-published by other modules. A V2 backend must
// register a new explicit layout/shader version pair instead of
// reinterpreting these values.
constexpr std::uint64_t kV1StrideBytes = 240;
constexpr std::uint64_t kCompactBaseStrideBytes = 64;
constexpr std::uint64_t kV1MaxPointCount = 100000000;

[[nodiscard]] bool checked_multiply(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

[[nodiscard]] bool valid_identity(std::string_view value) noexcept {
    if (value.empty() ||
        value.size() > gaussian_device_arena_max_identity_bytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
    });
}

[[nodiscard]] bool layout_registered(std::uint32_t layout_version) noexcept {
    return layout_version == gaussian_page_layout_legacy_v1 ||
        layout_version == gaussian_page_layout_compact_base_v1 ||
        layout_version ==
            gaussian_page_layout_compact_enhancement_v1;
}

[[nodiscard]] bool shader_registered(
    std::uint32_t layout_version,
    std::uint32_t shader_version) noexcept {
    return
        (layout_version == gaussian_page_layout_legacy_v1 &&
         shader_version == gaussian_page_shader_legacy_v1) ||
        ((layout_version == gaussian_page_layout_compact_base_v1 ||
          layout_version ==
              gaussian_page_layout_compact_enhancement_v1) &&
         shader_version == gaussian_page_shader_compact_v1);
}

[[nodiscard]] bool valid_coordinate_space(
    std::uint32_t layout_version,
    GaussianPageCoordinateSpace space) noexcept {
    if (layout_registered(layout_version)) {
        // Every registered payload belongs to the same centered logical page;
        // ECEF input must be rebased before either plane can be wrapped.
        return space == GaussianPageCoordinateSpace::model_local_meters ||
            space == GaussianPageCoordinateSpace::rebased_local_meters;
    }
    return false;
}

// Target platforms are little-endian (Windows x86_64, Linux x86_64,
// Kylin ARM64); float words are read with memcpy to avoid aliasing UB.
[[nodiscard]] bool payload_floats_finite(
    std::span<const std::byte> payload,
    std::uint64_t point_count,
    std::size_t floats_per_splat) noexcept {
    const std::size_t stride =
        floats_per_splat * sizeof(float);
    for (std::uint64_t index = 0; index < point_count; ++index) {
        const std::byte* const splat =
            payload.data() + index * stride;
        for (std::size_t component = 0; component < floats_per_splat;
             ++component) {
            float value = 0.0F;
            std::memcpy(
                &value,
                splat + component * sizeof(float),
                sizeof(float));
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] std::uint64_t enhancement_stride_bytes(
    std::uint32_t sh_degree) noexcept {
    switch (sh_degree) {
        case 1:
            return 36;
        case 2:
            return 96;
        case 3:
            return 180;
        default:
            return 0;
    }
}

[[nodiscard]] bool valid_sh_degree(
    std::uint32_t layout_version,
    std::uint32_t sh_degree) noexcept {
    if (layout_version ==
        gaussian_page_layout_compact_enhancement_v1) {
        return sh_degree >= 1 && sh_degree <= 3;
    }
    return sh_degree <= 3;
}

[[nodiscard]] std::uint64_t stride_bytes(
    std::uint32_t layout_version,
    std::uint32_t sh_degree) noexcept {
    if (layout_version == gaussian_page_layout_legacy_v1) {
        return kV1StrideBytes;
    }
    if (layout_version == gaussian_page_layout_compact_base_v1) {
        return kCompactBaseStrideBytes;
    }
    if (layout_version ==
        gaussian_page_layout_compact_enhancement_v1) {
        return enhancement_stride_bytes(sh_degree);
    }
    return 0;
}

[[nodiscard]] GaussianPageDescriptorResult validate_descriptor_fields(
    std::uint32_t schema_version,
    std::string_view content_identity,
    std::string_view content_hash,
    std::uint32_t layout_version,
    std::uint32_t shader_version,
    std::uint32_t sh_degree,
    std::uint64_t point_count,
    const std::array<double, 3>& aabb_min,
    const std::array<double, 3>& aabb_max,
    GaussianPageCoordinateSpace coordinate_space,
    std::span<const std::byte> payload) {
    if (schema_version != gaussian_page_descriptor_schema_version) {
        return GaussianPageDescriptorResult::invalid_schema_version;
    }
    if (!layout_registered(layout_version)) {
        return GaussianPageDescriptorResult::unknown_layout_version;
    }
    if (!shader_registered(layout_version, shader_version)) {
        return GaussianPageDescriptorResult::unknown_shader_version;
    }
    if (!valid_sh_degree(layout_version, sh_degree)) {
        return GaussianPageDescriptorResult::unsupported_sh_degree;
    }
    if (!valid_identity(content_identity) ||
        !valid_identity(content_hash)) {
        return GaussianPageDescriptorResult::invalid_identity;
    }
    if (point_count == 0 || point_count > kV1MaxPointCount) {
        return GaussianPageDescriptorResult::invalid_point_count;
    }
    bool bounds_valid = true;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        bounds_valid = bounds_valid &&
            std::isfinite(aabb_min[axis]) &&
            std::isfinite(aabb_max[axis]) &&
            aabb_min[axis] <= aabb_max[axis];
    }
    if (!bounds_valid) {
        return GaussianPageDescriptorResult::invalid_bounds;
    }
    if (!valid_coordinate_space(layout_version, coordinate_space)) {
        return GaussianPageDescriptorResult::invalid_coordinate_space;
    }
    if (payload.empty()) {
        return GaussianPageDescriptorResult::missing_payload;
    }
    std::uint64_t expected_bytes = 0;
    const std::uint64_t stride =
        stride_bytes(layout_version, sh_degree);
    if (stride == 0 ||
        !checked_multiply(point_count, stride, expected_bytes)) {
        return GaussianPageDescriptorResult::arithmetic_overflow;
    }
    if (payload.size() != expected_bytes) {
        return GaussianPageDescriptorResult::invalid_payload_size;
    }
    if (!payload_floats_finite(
            payload,
            point_count,
            static_cast<std::size_t>(stride / sizeof(float)))) {
        return GaussianPageDescriptorResult::non_finite_attribute;
    }
    return GaussianPageDescriptorResult::accepted;
}

} // namespace

GaussianPagePayload::GaussianPagePayload(
    std::string storage_identity,
    std::vector<std::byte> bytes)
    : storage_identity_(std::move(storage_identity)),
      bytes_(std::move(bytes)) {}

std::string_view GaussianPagePayload::storage_identity() const noexcept {
    return storage_identity_;
}

std::span<const std::byte> GaussianPagePayload::bytes() const noexcept {
    return bytes_;
}

GaussianPageDescriptor::GaussianPageDescriptor(
    const GaussianPageDescriptorInput& input,
    std::uint64_t unaligned_bytes)
    : schema_version_(input.schema_version),
      identity_{
          input.content_identity,
          input.content_hash,
          input.layout_version,
          input.shader_version,
      },
      point_count_(input.point_count),
      sh_degree_(input.sh_degree),
      aabb_min_(input.aabb_min),
      aabb_max_(input.aabb_max),
      coordinate_space_(input.coordinate_space),
      unaligned_bytes_(unaligned_bytes),
      payload_(input.payload) {}

std::uint32_t GaussianPageDescriptor::schema_version() const noexcept {
    return schema_version_;
}

const GaussianArenaPageIdentity& GaussianPageDescriptor::identity()
    const noexcept {
    return identity_;
}

std::uint64_t GaussianPageDescriptor::point_count() const noexcept {
    return point_count_;
}

std::uint32_t GaussianPageDescriptor::sh_degree() const noexcept {
    return sh_degree_;
}

const std::array<double, 3>& GaussianPageDescriptor::aabb_min()
    const noexcept {
    return aabb_min_;
}

const std::array<double, 3>& GaussianPageDescriptor::aabb_max()
    const noexcept {
    return aabb_max_;
}

GaussianPageCoordinateSpace GaussianPageDescriptor::coordinate_space()
    const noexcept {
    return coordinate_space_;
}

std::uint64_t GaussianPageDescriptor::unaligned_bytes() const noexcept {
    return unaligned_bytes_;
}

std::span<const std::byte> GaussianPageDescriptor::payload_bytes()
    const noexcept {
    return payload_->bytes();
}

std::string_view GaussianPageDescriptor::payload_storage_identity()
    const noexcept {
    return payload_->storage_identity();
}

bool GaussianPageDescriptorBuildResult::accepted() const noexcept {
    return result == GaussianPageDescriptorResult::accepted &&
        static_cast<bool>(descriptor);
}

bool gaussian_renderer_version_accepted(
    std::uint32_t layout_version,
    std::uint32_t shader_version) noexcept {
    return shader_registered(layout_version, shader_version);
}

GaussianPageDescriptorResult validate_gaussian_page_descriptor_view(
    const GaussianPageDescriptorViewInput& input) {
    return validate_descriptor_fields(
        input.schema_version,
        input.content_identity,
        input.content_hash,
        input.layout_version,
        input.shader_version,
        input.sh_degree,
        input.point_count,
        input.aabb_min,
        input.aabb_max,
        input.coordinate_space,
        input.payload_bytes);
}

GaussianPageDescriptorBuildResult make_gaussian_page_descriptor(
    const GaussianPageDescriptorInput& input) {
    GaussianPageDescriptorBuildResult outcome;
    const std::span<const std::byte> payload =
        input.payload ? input.payload->bytes()
                      : std::span<const std::byte>{};
    const GaussianPageDescriptorResult validation =
        validate_descriptor_fields(
            input.schema_version,
            input.content_identity,
            input.content_hash,
            input.layout_version,
            input.shader_version,
            input.sh_degree,
            input.point_count,
            input.aabb_min,
            input.aabb_max,
            input.coordinate_space,
            payload);
    if (validation != GaussianPageDescriptorResult::accepted) {
        outcome.result = validation;
        return outcome;
    }
    const std::uint64_t expected_bytes = payload.size();
    outcome.descriptor = std::shared_ptr<const GaussianPageDescriptor>(
        new GaussianPageDescriptor(input, expected_bytes));
    outcome.result = GaussianPageDescriptorResult::accepted;
    return outcome;
}

std::string_view gaussian_page_descriptor_result_name(
    GaussianPageDescriptorResult result) noexcept {
    switch (result) {
        case GaussianPageDescriptorResult::accepted:
            return "ACCEPTED";
        case GaussianPageDescriptorResult::invalid_schema_version:
            return "INVALID_SCHEMA_VERSION";
        case GaussianPageDescriptorResult::unknown_layout_version:
            return "UNKNOWN_LAYOUT_VERSION";
        case GaussianPageDescriptorResult::unknown_shader_version:
            return "UNKNOWN_SHADER_VERSION";
        case GaussianPageDescriptorResult::invalid_identity:
            return "INVALID_IDENTITY";
        case GaussianPageDescriptorResult::invalid_point_count:
            return "INVALID_POINT_COUNT";
        case GaussianPageDescriptorResult::invalid_bounds:
            return "INVALID_BOUNDS";
        case GaussianPageDescriptorResult::invalid_coordinate_space:
            return "INVALID_COORDINATE_SPACE";
        case GaussianPageDescriptorResult::missing_payload:
            return "MISSING_PAYLOAD";
        case GaussianPageDescriptorResult::invalid_payload_size:
            return "INVALID_PAYLOAD_SIZE";
        case GaussianPageDescriptorResult::non_finite_attribute:
            return "NON_FINITE_ATTRIBUTE";
        case GaussianPageDescriptorResult::arithmetic_overflow:
            return "ARITHMETIC_OVERFLOW";
        case GaussianPageDescriptorResult::unsupported_sh_degree:
            return "UNSUPPORTED_SH_DEGREE";
    }
    return "UNKNOWN";
}

std::string_view gaussian_page_coordinate_space_name(
    GaussianPageCoordinateSpace space) noexcept {
    switch (space) {
        case GaussianPageCoordinateSpace::model_local_meters:
            return "model_local_meters";
        case GaussianPageCoordinateSpace::ecef_meters:
            return "ecef_meters";
        case GaussianPageCoordinateSpace::rebased_local_meters:
            return "rebased_local_meters";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
