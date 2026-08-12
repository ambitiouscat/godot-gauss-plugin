#pragma once

#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <CesiumGltf/Model.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

inline constexpr std::string_view legacy_ldg_gaussian_payload_id =
    "gdspatial.gaussian.legacy_ldg_payload.v1";
inline constexpr std::uint64_t legacy_ldg_bytes_per_splat = 240;
inline constexpr std::uint64_t legacy_ldg_compact_base_bytes_per_splat = 64;
inline constexpr std::uint64_t legacy_ldg_maximum_page_bytes =
    268'435'456;

enum class LegacyLdgGaussianPayloadLayout : std::uint8_t {
    canonical_v1,
    compact_v3,
};

enum class LegacyLdgGaussianPayloadStatus : std::uint8_t {
    accepted,
    wrong_profile,
    advertised_external_extension,
    invalid_model,
    missing_attribute,
    invalid_attribute,
    inconsistent_count,
    non_finite,
    page_budget_exceeded,
    arithmetic_overflow,
    hash_failure,
    unsupported_layout,
};

struct LegacyLdgGaussianPayload final {
    std::uint64_t point_count = 0;
    std::vector<std::byte> canonical_bytes;
    std::vector<std::byte> compact_base_bytes;
    std::vector<std::byte> compact_enhancement_bytes;
    std::string canonical_sha256;
    std::array<double, 3> source_center{};
    std::array<double, 3> aabb_min{};
    std::array<double, 3> aabb_max{};
    std::uint32_t sh_degree = 0;
    LegacyLdgGaussianPayloadLayout layout =
        LegacyLdgGaussianPayloadLayout::canonical_v1;
};

struct LegacyLdgGaussianPayloadResult final {
    LegacyLdgGaussianPayloadStatus status =
        LegacyLdgGaussianPayloadStatus::invalid_model;
    std::string diagnostic = "GDGS_LDG_PAYLOAD_INVALID_MODEL";
    LegacyLdgGaussianPayload payload;

    [[nodiscard]] bool accepted() const noexcept {
        return status ==
            LegacyLdgGaussianPayloadStatus::accepted;
    }
};

// Consumes only the converter-produced in-memory model. No source bytes or
// asset accessor are accepted by this API, making prepare-stage re-read and
// second PLY decode structurally impossible.
[[nodiscard]] LegacyLdgGaussianPayloadResult
build_legacy_ldg_gaussian_payload(
    const CesiumGltf::Model& model,
    LegacyLdgGaussianPayloadLayout layout =
        LegacyLdgGaussianPayloadLayout::canonical_v1);

[[nodiscard]] std::uint64_t
legacy_ldg_compact_enhancement_bytes_per_splat(
    std::uint32_t sh_degree) noexcept;

[[nodiscard]] std::string_view
legacy_ldg_gaussian_payload_status_name(
    LegacyLdgGaussianPayloadStatus status) noexcept;

} // namespace gdspatial::gaussian
