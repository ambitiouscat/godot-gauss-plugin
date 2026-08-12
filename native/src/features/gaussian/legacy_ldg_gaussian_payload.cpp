#include <gdspatial/gaussian/legacy_ldg_gaussian_payload.h>

#include <CesiumGltf/Accessor.h>
#include <CesiumGltf/Buffer.h>
#include <CesiumGltf/BufferView.h>
#include <CesiumGltf/ExtensionKhrGaussianSplatting.h>
#include <CesiumGltf/MeshPrimitive.h>

#include <picosha2.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace gdspatial::gaussian {
namespace {

constexpr std::string_view internal_prefix =
    "_GDSPATIAL_LEGACY_LDG_";
struct FloatAttribute final {
    const std::byte* data = nullptr;
    std::size_t stride = 0;
    std::size_t count = 0;
    std::size_t components = 0;
};

[[nodiscard]] std::size_t component_count(
    std::string_view type) noexcept {
    if (type == CesiumGltf::Accessor::Type::SCALAR) {
        return 1;
    }
    if (type == CesiumGltf::Accessor::Type::VEC2) {
        return 2;
    }
    if (type == CesiumGltf::Accessor::Type::VEC3) {
        return 3;
    }
    if (type == CesiumGltf::Accessor::Type::VEC4) {
        return 4;
    }
    return 0;
}

[[nodiscard]] std::optional<FloatAttribute> attribute(
    const CesiumGltf::Model& model,
    const CesiumGltf::MeshPrimitive& primitive,
    std::string_view semantic,
    std::size_t expected_components) {
    const auto found =
        primitive.attributes.find(std::string(semantic));
    if (found == primitive.attributes.end() ||
        found->second < 0 ||
        static_cast<std::size_t>(found->second) >=
            model.accessors.size()) {
        return std::nullopt;
    }
    const CesiumGltf::Accessor& accessor =
        model.accessors[
            static_cast<std::size_t>(found->second)];
    if (accessor.componentType !=
            CesiumGltf::Accessor::ComponentType::FLOAT ||
        accessor.normalized || accessor.count <= 0 ||
        accessor.bufferView < 0 ||
        component_count(accessor.type) !=
            expected_components ||
        static_cast<std::size_t>(accessor.bufferView) >=
            model.bufferViews.size()) {
        return std::nullopt;
    }
    const CesiumGltf::BufferView& view =
        model.bufferViews[
            static_cast<std::size_t>(accessor.bufferView)];
    if (view.buffer < 0 || view.byteOffset < 0 ||
        view.byteLength < 0 || accessor.byteOffset < 0 ||
        static_cast<std::size_t>(view.buffer) >=
            model.buffers.size()) {
        return std::nullopt;
    }
    const CesiumGltf::Buffer& buffer =
        model.buffers[static_cast<std::size_t>(view.buffer)];
    const std::size_t element_bytes =
        expected_components * sizeof(float);
    const std::size_t stride =
        view.byteStride
        ? static_cast<std::size_t>(*view.byteStride)
        : element_bytes;
    if (stride < element_bytes) {
        return std::nullopt;
    }
    const std::uint64_t count =
        static_cast<std::uint64_t>(accessor.count);
    if (count >
        (std::numeric_limits<std::uint64_t>::max() -
         element_bytes) /
            stride) {
        return std::nullopt;
    }
    const std::uint64_t relative_end =
        static_cast<std::uint64_t>(accessor.byteOffset) +
        (count - 1U) * stride + element_bytes;
    if (relative_end >
        static_cast<std::uint64_t>(view.byteLength)) {
        return std::nullopt;
    }
    const std::uint64_t absolute =
        static_cast<std::uint64_t>(view.byteOffset) +
        static_cast<std::uint64_t>(accessor.byteOffset);
    const std::uint64_t absolute_end =
        absolute + (count - 1U) * stride + element_bytes;
    if (absolute_end > buffer.cesium.data.size()) {
        return std::nullopt;
    }
    return FloatAttribute{
        buffer.cesium.data.data() +
            static_cast<std::size_t>(absolute),
        stride,
        static_cast<std::size_t>(count),
        expected_components,
    };
}

[[nodiscard]] float read(
    const FloatAttribute& value,
    std::size_t element,
    std::size_t component) noexcept {
    float result = 0.0F;
    std::memcpy(
        &result,
        value.data + element * value.stride +
            component * sizeof(float),
        sizeof(float));
    return result;
}

[[nodiscard]] bool finite_attribute(
    const FloatAttribute& value) noexcept {
    for (std::size_t element = 0; element < value.count;
         ++element) {
        for (std::size_t component = 0;
             component < value.components;
             ++component) {
            if (!std::isfinite(
                    read(value, element, component))) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] LegacyLdgGaussianPayloadResult reject(
    LegacyLdgGaussianPayloadStatus status,
    std::string diagnostic) {
    return {status, std::move(diagnostic), {}};
}

[[nodiscard]] bool external_khr_advertised(
    const CesiumGltf::Model& model) {
    constexpr std::string_view extension =
        "KHR_gaussian_splatting";
    return std::ranges::find(
               model.extensionsUsed,
               extension) != model.extensionsUsed.end() ||
        std::ranges::find(
            model.extensionsRequired,
            extension) != model.extensionsRequired.end();
}

} // namespace

std::uint64_t legacy_ldg_compact_enhancement_bytes_per_splat(
    std::uint32_t sh_degree) noexcept {
    switch (sh_degree) {
    case 0:
        return 0;
    case 1:
        return 36;
    case 2:
        return 96;
    case 3:
        return 180;
    default:
        return std::numeric_limits<std::uint64_t>::max();
    }
}

LegacyLdgGaussianPayloadResult
build_legacy_ldg_gaussian_payload(
    const CesiumGltf::Model& model,
    LegacyLdgGaussianPayloadLayout layout) {
    if (layout != LegacyLdgGaussianPayloadLayout::canonical_v1 &&
        layout != LegacyLdgGaussianPayloadLayout::compact_v3) {
        return reject(
            LegacyLdgGaussianPayloadStatus::unsupported_layout,
            "GDGS_LDG_PAYLOAD_UNSUPPORTED_LAYOUT");
    }
    if (model.asset.generator != legacy_ldg_bridge_profile) {
        return reject(
            LegacyLdgGaussianPayloadStatus::wrong_profile,
            "GDGS_LDG_PAYLOAD_WRONG_PROFILE");
    }
    if (external_khr_advertised(model)) {
        return reject(
            LegacyLdgGaussianPayloadStatus::
                advertised_external_extension,
            "GDGS_LDG_PAYLOAD_EXTERNAL_KHR_ADVERTISED");
    }
    if (model.meshes.size() != 1 ||
        model.meshes.front().primitives.size() != 1) {
        return reject(
            LegacyLdgGaussianPayloadStatus::invalid_model,
            "GDGS_LDG_PAYLOAD_PRIMITIVE_COUNT");
    }
    const CesiumGltf::MeshPrimitive& primitive =
        model.meshes.front().primitives.front();
    if (primitive.mode !=
            CesiumGltf::MeshPrimitive::Mode::POINTS ||
        primitive.hasExtension<
            CesiumGltf::ExtensionKhrGaussianSplatting>()) {
        return reject(
            LegacyLdgGaussianPayloadStatus::invalid_model,
            "GDGS_LDG_PAYLOAD_PRIMITIVE_SHAPE");
    }

    const auto position =
        attribute(model, primitive, "POSITION", 3);
    const auto scale = attribute(
        model,
        primitive,
        std::string(internal_prefix) + "SCALE",
        3);
    const auto rotation = attribute(
        model,
        primitive,
        std::string(internal_prefix) + "ROTATION",
        4);
    const auto opacity = attribute(
        model,
        primitive,
        std::string(internal_prefix) + "OPACITY",
        1);
    const auto sh0 = attribute(
        model,
        primitive,
        std::string(internal_prefix) +
            "SH_DEGREE_0_COEF_0",
        3);
    if (!position || !scale || !rotation || !opacity || !sh0) {
        return reject(
            LegacyLdgGaussianPayloadStatus::missing_attribute,
            "GDGS_LDG_PAYLOAD_REQUIRED_ATTRIBUTE");
    }
    const std::size_t count = position->count;
    if (scale->count != count || rotation->count != count ||
        opacity->count != count || sh0->count != count) {
        return reject(
            LegacyLdgGaussianPayloadStatus::inconsistent_count,
            "GDGS_LDG_PAYLOAD_ATTRIBUTE_COUNT");
    }
    const std::uint64_t count64 =
        static_cast<std::uint64_t>(count);

    std::array<std::optional<FloatAttribute>, 15> sh_rest;
    std::size_t rest_count = 0;
    for (std::size_t coefficient = 0;
         coefficient < sh_rest.size();
         ++coefficient) {
        std::uint32_t degree =
            coefficient < 3 ? 1 : coefficient < 8 ? 2 : 3;
        const std::size_t within =
            coefficient < 3
            ? coefficient
            : coefficient < 8 ? coefficient - 3
                              : coefficient - 8;
        sh_rest[coefficient] = attribute(
            model,
            primitive,
            std::string(internal_prefix) + "SH_DEGREE_" +
                std::to_string(degree) + "_COEF_" +
                std::to_string(within),
            3);
        if (sh_rest[coefficient]) {
            if (sh_rest[coefficient]->count != count ||
                coefficient != rest_count) {
                return reject(
                    LegacyLdgGaussianPayloadStatus::
                        invalid_attribute,
                    "GDGS_LDG_PAYLOAD_SH_LAYOUT");
            }
            ++rest_count;
        }
    }
    if (rest_count != 0 && rest_count != 3 &&
        rest_count != 8 && rest_count != 15) {
        return reject(
            LegacyLdgGaussianPayloadStatus::invalid_attribute,
            "GDGS_LDG_PAYLOAD_SH_DEGREE");
    }

    const std::uint32_t sh_degree =
        rest_count == 0 ? 0 : rest_count == 3 ? 1
                         : rest_count == 8   ? 2
                                             : 3;
    const std::uint64_t primary_stride =
        layout == LegacyLdgGaussianPayloadLayout::canonical_v1
        ? legacy_ldg_bytes_per_splat
        : legacy_ldg_compact_base_bytes_per_splat;
    const std::uint64_t enhancement_stride =
        layout == LegacyLdgGaussianPayloadLayout::compact_v3
        ? legacy_ldg_compact_enhancement_bytes_per_splat(sh_degree)
        : 0;
    if (enhancement_stride ==
            std::numeric_limits<std::uint64_t>::max() ||
        count64 >
            std::numeric_limits<std::uint64_t>::max() /
                primary_stride ||
        (enhancement_stride != 0 &&
         count64 >
             std::numeric_limits<std::uint64_t>::max() /
                 enhancement_stride)) {
        return reject(
            LegacyLdgGaussianPayloadStatus::arithmetic_overflow,
            "GDGS_LDG_PAYLOAD_SIZE_OVERFLOW");
    }
    const std::uint64_t primary_bytes = count64 * primary_stride;
    const std::uint64_t enhancement_bytes =
        count64 * enhancement_stride;
    if (primary_bytes > legacy_ldg_maximum_page_bytes ||
        enhancement_bytes > legacy_ldg_maximum_page_bytes) {
        return reject(
            LegacyLdgGaussianPayloadStatus::page_budget_exceeded,
            "GDGS_LDG_PAYLOAD_PAGE_BUDGET");
    }

    if (!finite_attribute(*position) ||
        !finite_attribute(*scale) ||
        !finite_attribute(*rotation) ||
        !finite_attribute(*opacity) ||
        !finite_attribute(*sh0)) {
        return reject(
            LegacyLdgGaussianPayloadStatus::non_finite,
            "GDGS_LDG_PAYLOAD_NON_FINITE");
    }
    for (std::size_t index = 0; index < rest_count; ++index) {
        if (!finite_attribute(*sh_rest[index])) {
            return reject(
                LegacyLdgGaussianPayloadStatus::non_finite,
                "GDGS_LDG_PAYLOAD_NON_FINITE");
        }
    }

    LegacyLdgGaussianPayload output;
    output.point_count = count64;
    output.sh_degree = sh_degree;
    output.layout = layout;
    output.aabb_min.fill(
        std::numeric_limits<double>::infinity());
    output.aabb_max.fill(
        -std::numeric_limits<double>::infinity());
    for (std::size_t point = 0; point < count; ++point) {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            output.source_center[axis] +=
                static_cast<double>(
                    read(*position, point, axis));
        }
    }
    for (double& component : output.source_center) {
        component /= static_cast<double>(count);
    }
    try {
        if (layout ==
            LegacyLdgGaussianPayloadLayout::canonical_v1) {
            output.canonical_bytes.resize(
                static_cast<std::size_t>(primary_bytes));
        } else {
            output.compact_base_bytes.resize(
                static_cast<std::size_t>(primary_bytes));
            output.compact_enhancement_bytes.resize(
                static_cast<std::size_t>(enhancement_bytes));
        }
    } catch (...) {
        return reject(
            LegacyLdgGaussianPayloadStatus::
                page_budget_exceeded,
            "GDGS_LDG_PAYLOAD_ALLOCATION");
    }

    try {
        picosha2::hash256_one_by_one canonical_hasher;
        for (std::size_t point = 0; point < count; ++point) {
            // This bounded stack record is the canonical hash preimage for
            // both layouts. Compact v3 writes its two planes directly from
            // the same decode loop; it never allocates the 240-byte page or
            // performs a second source read/decode.
            std::array<float, 60> canonical_splat{};
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const double centered =
                    static_cast<double>(
                        read(*position, point, axis)) -
                    output.source_center[axis];
                output.aabb_min[axis] =
                    std::min(output.aabb_min[axis], centered);
                output.aabb_max[axis] =
                    std::max(output.aabb_max[axis], centered);
                canonical_splat[axis] =
                    static_cast<float>(centered);
            }

            const double sx = std::max(
                1.0e-6,
                static_cast<double>(read(*scale, point, 0)));
            const double sy = std::max(
                1.0e-6,
                static_cast<double>(read(*scale, point, 1)));
            const double sz = std::max(
                1.0e-6,
                static_cast<double>(read(*scale, point, 2)));
            double qx = read(*rotation, point, 0);
            double qy = read(*rotation, point, 1);
            double qz = read(*rotation, point, 2);
            double qw = read(*rotation, point, 3);
            const double q_norm = std::sqrt(
                qx * qx + qy * qy + qz * qz + qw * qw);
            if (!std::isfinite(q_norm) || q_norm <= 1.0e-12) {
                return reject(
                    LegacyLdgGaussianPayloadStatus::non_finite,
                    "GDGS_LDG_PAYLOAD_ROTATION");
            }
            qx /= q_norm;
            qy /= q_norm;
            qz /= q_norm;
            qw /= q_norm;
            const std::array<std::array<double, 3>, 3> r{{
                {{
                    1.0 - 2.0 * (qy * qy + qz * qz),
                    2.0 * (qx * qy - qz * qw),
                    2.0 * (qx * qz + qy * qw),
                }},
                {{
                    2.0 * (qx * qy + qz * qw),
                    1.0 - 2.0 * (qx * qx + qz * qz),
                    2.0 * (qy * qz - qx * qw),
                }},
                {{
                    2.0 * (qx * qz - qy * qw),
                    2.0 * (qy * qz + qx * qw),
                    1.0 - 2.0 * (qx * qx + qy * qy),
                }},
            }};
            const std::array<double, 3> scale_squared{
                sx * sx,
                sy * sy,
                sz * sz,
            };
            std::array<std::array<double, 3>, 3> covariance{};
            for (std::size_t row = 0; row < 3; ++row) {
                for (std::size_t column = 0; column < 3; ++column) {
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        covariance[row][column] +=
                            r[row][axis] * scale_squared[axis] *
                            r[column][axis];
                    }
                }
            }
            const std::array<double, 6> packed_covariance{
                covariance[0][0],
                covariance[0][1],
                covariance[0][2],
                covariance[1][1],
                covariance[1][2],
                covariance[2][2],
            };
            for (std::size_t index = 0;
                 index < packed_covariance.size();
                 ++index) {
                if (!std::isfinite(packed_covariance[index])) {
                    return reject(
                        LegacyLdgGaussianPayloadStatus::non_finite,
                        "GDGS_LDG_PAYLOAD_COVARIANCE");
                }
                canonical_splat[4 + index] =
                    static_cast<float>(packed_covariance[index]);
            }
            canonical_splat[10] = std::clamp(
                read(*opacity, point, 0), 0.0F, 1.0F);
            for (std::size_t component = 0; component < 3;
                 ++component) {
                canonical_splat[12 + component] =
                    read(*sh0, point, component);
            }
            for (std::size_t coefficient = 0;
                 coefficient < rest_count;
                 ++coefficient) {
                for (std::size_t component = 0;
                     component < 3;
                     ++component) {
                    canonical_splat[
                        15 + coefficient * 3 + component] =
                        read(
                            *sh_rest[coefficient],
                            point,
                            component);
                }
            }

            const auto* canonical_begin =
                reinterpret_cast<const std::byte*>(
                    canonical_splat.data());
            canonical_hasher.process(
                reinterpret_cast<const unsigned char*>(
                    canonical_begin),
                reinterpret_cast<const unsigned char*>(
                    canonical_begin + legacy_ldg_bytes_per_splat));
            if (layout ==
                LegacyLdgGaussianPayloadLayout::canonical_v1) {
                std::memcpy(
                    output.canonical_bytes.data() +
                        point * legacy_ldg_bytes_per_splat,
                    canonical_begin,
                    static_cast<std::size_t>(
                        legacy_ldg_bytes_per_splat));
            } else {
                std::byte* const base =
                    output.compact_base_bytes.data() +
                    point * legacy_ldg_compact_base_bytes_per_splat;
                std::memcpy(base, canonical_begin, 15 * sizeof(float));
                const float reserved_zero = 0.0F;
                std::memcpy(
                    base + 15 * sizeof(float),
                    &reserved_zero,
                    sizeof(float));
                if (enhancement_stride != 0) {
                    std::memcpy(
                        output.compact_enhancement_bytes.data() +
                            point * enhancement_stride,
                        canonical_begin + 15 * sizeof(float),
                        static_cast<std::size_t>(
                            enhancement_stride));
                }
            }
        }
        canonical_hasher.finish();
        output.canonical_sha256 =
            picosha2::get_hash_hex_string(canonical_hasher);
    } catch (...) {
        return reject(
            LegacyLdgGaussianPayloadStatus::hash_failure,
            "GDGS_LDG_PAYLOAD_HASH_FAILURE");
    }
    return {
        LegacyLdgGaussianPayloadStatus::accepted,
        "GDGS_LDG_PAYLOAD_OK",
        std::move(output),
    };
}

std::string_view legacy_ldg_gaussian_payload_status_name(
    LegacyLdgGaussianPayloadStatus status) noexcept {
    switch (status) {
    case LegacyLdgGaussianPayloadStatus::accepted:
        return "accepted";
    case LegacyLdgGaussianPayloadStatus::wrong_profile:
        return "wrong_profile";
    case LegacyLdgGaussianPayloadStatus::
        advertised_external_extension:
        return "advertised_external_extension";
    case LegacyLdgGaussianPayloadStatus::invalid_model:
        return "invalid_model";
    case LegacyLdgGaussianPayloadStatus::missing_attribute:
        return "missing_attribute";
    case LegacyLdgGaussianPayloadStatus::invalid_attribute:
        return "invalid_attribute";
    case LegacyLdgGaussianPayloadStatus::inconsistent_count:
        return "inconsistent_count";
    case LegacyLdgGaussianPayloadStatus::non_finite:
        return "non_finite";
    case LegacyLdgGaussianPayloadStatus::page_budget_exceeded:
        return "page_budget_exceeded";
    case LegacyLdgGaussianPayloadStatus::arithmetic_overflow:
        return "arithmetic_overflow";
    case LegacyLdgGaussianPayloadStatus::hash_failure:
        return "hash_failure";
    case LegacyLdgGaussianPayloadStatus::unsupported_layout:
        return "unsupported_layout";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
