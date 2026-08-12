#pragma once

#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <Cesium3DTilesContent/GltfConverters.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

inline constexpr std::string_view legacy_ldg_ply_converter_id =
    "gdspatial.gaussian.legacy_ldg_ply_converter.v1";
inline constexpr std::uint64_t legacy_ldg_max_ply_points = 4'000'000;

enum class LegacyLdgPlyRegistrationStatus : std::uint8_t {
    registered,
    already_registered,
    conflict,
};

struct LegacyLdgPlyRegistrationResult final {
    LegacyLdgPlyRegistrationStatus status =
        LegacyLdgPlyRegistrationStatus::conflict;
    std::string diagnostic;

    [[nodiscard]] bool accepted() const noexcept {
        return status == LegacyLdgPlyRegistrationStatus::registered ||
            status ==
                LegacyLdgPlyRegistrationStatus::already_registered;
    }
};

struct LegacyLdgPlyConversionMetrics final {
    bool success = false;
    std::uint64_t input_bytes = 0;
    std::uint64_t header_bytes = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t output_bytes = 0;
    std::uint64_t point_count = 0;
    std::uint64_t property_count = 0;
    std::uint32_t sh_degree = 0;
    std::uint64_t conversion_microseconds = 0;
};

struct LegacyLdgPlyConversionRecord final {
    std::string source_uri;
    std::string converter_content_identity;
    std::uint64_t invocations = 0;
    std::uint64_t successes = 0;
    LegacyLdgPlyConversionMetrics last_metrics;
};

[[nodiscard]] LegacyLdgPlyRegistrationResult
register_legacy_ldg_ply_converter();

CesiumAsync::Future<Cesium3DTilesContent::GltfConverterResult>
convert_legacy_ldg_ply(
    const std::span<const std::byte>& content,
    const CesiumGltfReader::GltfReaderOptions& options,
    const Cesium3DTilesContent::AssetFetcher& asset_fetcher);

[[nodiscard]] LegacyLdgPlyConversionMetrics
last_legacy_ldg_ply_conversion_metrics() noexcept;

// Process journal used only for attributable acceptance telemetry. It owns no
// model bytes and is not a transport/decoded cache. Source URIs are redacted
// before insertion; records are keyed and returned in lexical opaque-identity
// order so query- or body-distinct inputs cannot collapse into one event.
[[nodiscard]] std::vector<LegacyLdgPlyConversionRecord>
legacy_ldg_ply_conversion_journal();

[[nodiscard]] std::string_view
legacy_ldg_ply_registration_status_name(
    LegacyLdgPlyRegistrationStatus status) noexcept;

} // namespace gdspatial::gaussian
