#pragma once

#include <gdspatial/core/spatial_georeference.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

inline constexpr std::string_view legacy_ldg_source_profile =
    "legacy-ldg-manifest-v1";
inline constexpr std::string_view legacy_ldg_normalizer_profile =
    "legacy-ldg-normalizer-v1";
inline constexpr std::string_view legacy_ldg_bridge_profile =
    "legacy-ldg-ply-bridge-v1";
inline constexpr std::string_view legacy_ldg_dg3_decision_id =
    "gdgs-dg3-legacy-ldg-summary-v1";
inline constexpr std::string_view legacy_ldg_dg3_record_sha256 =
    "b96369731451a73e3bf9fad0ff67dfba5d02fca3ece79356162766b4231a0c8c";
inline constexpr std::size_t legacy_ldg_locked_node_count = 40;
inline constexpr std::size_t legacy_ldg_locked_content_uri_count = 39;

struct LegacyLdgLimits final {
    std::size_t maximum_json_bytes = 1U << 20U;
    std::size_t maximum_nodes = 4096;
    std::size_t maximum_tile_depth = 64;
    std::size_t maximum_uri_bytes = 2048;
    std::size_t maximum_content_uris =
        legacy_ldg_locked_content_uri_count;
};

enum class LegacyLdgMode : std::uint8_t {
    strict,
    compatibility,
};

enum class LegacyLdgCoordinatePolicy : std::uint8_t {
    wgs84,
    gcj02,
};

// GCJ02 is deliberately provider-driven. The current product profile does not
// ship a provider; callers that select GCJ02 without an independently approved
// descriptor get a stable fail-closed result.
struct LegacyLdgCoordinateProvider final {
    std::string id;
    std::string version;
    std::string license;
    std::string approval_record_sha256;
    SpatialGeodeticPosition gcj02_input;
    SpatialGeodeticPosition wgs84_output;
    double tolerance_m = 0.0;
};

struct LegacyLdgProvenanceEnvelope final {
    std::string source_format = "legacy_ldg";
    std::string source_profile = std::string(legacy_ldg_source_profile);
    std::string normalizer_profile =
        std::string(legacy_ldg_normalizer_profile);
    std::string bridge_profile = std::string(legacy_ldg_bridge_profile);
    std::string dg3_decision_id = std::string(legacy_ldg_dg3_decision_id);
    std::string dg3_record_sha256 =
        std::string(legacy_ldg_dg3_record_sha256);
    std::string source_manifest_sha256;
    std::string source_hash_status = "not_computed";
    std::string mode = "strict";
    std::string coordinate_policy = "WGS84";
    std::string provider_id = "none";
    std::string provider_version = "none";
    std::string provider_license = "none";
};

struct LegacyLdgRewrite final {
    std::string code;
    std::string path;
};

struct LegacyLdgNodeIdentity final {
    std::string source_id;
    std::string normalized_id;
    std::string content_uri;
    std::size_t depth = 0;
};

struct LegacyLdgCoordinateEvidence final {
    LegacyLdgCoordinatePolicy policy = LegacyLdgCoordinatePolicy::wgs84;
    SpatialGeodeticPosition source_wgs84;
    SpatialGeodeticPosition source_gcj02;
    SpatialGeodeticPosition selected_wgs84;
    SpatialCartesian3d ecef_origin_m;
    SpatialMatrix4d enu_to_ecef{};
    SpatialMatrix4d ecef_to_godot_local{};
    SpatialMatrix4d enu_to_godot_local{};
    std::string provider_id = "none";
    std::string provider_version = "none";
    std::string provider_license = "none";
};

struct LegacyLdgNormalizationStats final {
    std::size_t json_bytes = 0;
    std::size_t json_values = 0;
    std::size_t node_count = 0;
    std::size_t maximum_tile_depth = 0;
    std::size_t content_uri_count = 0;
    std::size_t descendant_replace_count = 0;
    std::uint64_t content_body_reads = 0;
    std::uint64_t converter_invocations = 0;
};

struct LegacyLdgNormalizationResult final {
    bool accepted = false;
    LegacyLdgMode mode = LegacyLdgMode::strict;
    std::string primary_diagnostic = "GDGS_LDG_INVALID_JSON";
    std::vector<std::string> diagnostics;
    std::string source_sha256;
    std::string normalized_json;
    std::vector<std::string> content_uris;
    std::vector<LegacyLdgNodeIdentity> node_identities;
    std::vector<LegacyLdgRewrite> rewrites;
    LegacyLdgProvenanceEnvelope provenance;
    LegacyLdgCoordinateEvidence coordinate;
    LegacyLdgNormalizationStats stats;
};

class LegacyLdgTilesetNormalizer final {
public:
    explicit LegacyLdgTilesetNormalizer(
        LegacyLdgLimits limits = LegacyLdgLimits{});

    [[nodiscard]] LegacyLdgNormalizationResult normalize(
        std::span<const std::byte> source_json,
        LegacyLdgMode mode,
        LegacyLdgCoordinatePolicy coordinate_policy =
            LegacyLdgCoordinatePolicy::wgs84,
        const LegacyLdgCoordinateProvider* provider = nullptr) const;

    [[nodiscard]] const LegacyLdgLimits& limits() const noexcept;

private:
    LegacyLdgLimits limits_;
};

[[nodiscard]] std::string_view legacy_ldg_mode_name(
    LegacyLdgMode mode) noexcept;
[[nodiscard]] std::string_view legacy_ldg_coordinate_policy_name(
    LegacyLdgCoordinatePolicy policy) noexcept;

} // namespace gdspatial::gaussian
