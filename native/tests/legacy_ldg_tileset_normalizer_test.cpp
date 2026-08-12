#include <gdspatial/core/core_tileset_profile_admission.h>
#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <rapidjson/document.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE
#error "GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE is required"
#endif

#ifndef GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET
#error "GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET is required"
#endif

namespace {

using gdspatial::CoreTilesetProfileAdmission;
using gdspatial::CoreTilesetProfileResult;
using gdspatial::SpatialCartesian3d;
using gdspatial::gaussian::LegacyLdgCoordinatePolicy;
using gdspatial::gaussian::LegacyLdgCoordinateProvider;
using gdspatial::gaussian::LegacyLdgLimits;
using gdspatial::gaussian::LegacyLdgMode;
using gdspatial::gaussian::LegacyLdgNormalizationResult;
using gdspatial::gaussian::LegacyLdgTilesetNormalizer;

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "[legacy-ldg-normalizer] FAIL " << message << '\n';
    std::exit(1);
}

void require(bool condition, std::string_view message) {
    if (!condition) {
        fail(message);
    }
}

[[nodiscard]] std::vector<std::byte> read_bytes(const char* path) {
    std::ifstream stream(path, std::ios::binary);
    require(stream.good(), std::string("cannot open fixture: ") + path);
    const std::vector<char> chars{
        std::istreambuf_iterator<char>(stream),
        std::istreambuf_iterator<char>(),
    };
    std::vector<std::byte> bytes(chars.size());
    std::transform(
        chars.begin(),
        chars.end(),
        bytes.begin(),
        [](char value) {
            return static_cast<std::byte>(
                static_cast<unsigned char>(value));
        });
    return bytes;
}

[[nodiscard]] bool contains(
    const std::vector<std::string>& values,
    std::string_view expected) {
    return std::find(values.begin(), values.end(), expected) != values.end();
}

[[nodiscard]] bool near(double left, double right, double tolerance) {
    return std::abs(left - right) <= tolerance;
}

void validate_normalized_document(
    const LegacyLdgNormalizationResult& result) {
    rapidjson::Document document;
    document.Parse(result.normalized_json.data(), result.normalized_json.size());
    require(
        !document.HasParseError() && document.IsObject(),
        "normalized document is not valid JSON");
    require(
        document.HasMember("asset") &&
            document["asset"].IsObject() &&
            document["asset"].HasMember("version") &&
            std::string_view(document["asset"]["version"].GetString()) ==
                "1.1",
        "synthetic asset.version drifted");
    require(
        document.HasMember("geometricError") &&
            document["geometricError"].IsNumber() &&
            document["geometricError"].GetDouble() ==
                40703.66271009213,
        "promoted geometric error drifted");
    const rapidjson::Value& root = document["root"];
    require(
        root.IsObject() && !root.HasMember("content") &&
            root.HasMember("refine") && root["refine"].IsString() &&
            std::string_view(root["refine"].GetString()) == "ADD",
        "normalized root content/refine contract drifted");
    require(
        !root.HasMember("enuCenterForWGS84") &&
            !root.HasMember("enuCenterForGCJ02") &&
            !root.HasMember("bounds"),
        "private metadata remained on the normalized root");

    require(
        document.HasMember("extras") && document["extras"].IsObject() &&
            document["extras"].HasMember("gdgsLegacyLdg"),
        "normalized private metadata envelope is absent");
    const rapidjson::Value& legacy =
        document["extras"]["gdgsLegacyLdg"];
    require(
        legacy.IsObject() && legacy.HasMember("provenance") &&
            legacy["provenance"].IsArray() &&
            legacy["provenance"].Size() == 6,
        "normalized provenance list is incomplete");
    for (const rapidjson::Value& entry :
         legacy["provenance"].GetArray()) {
        require(
            entry.IsObject() && entry.MemberCount() == 4 &&
                entry.HasMember("code") && entry.HasMember("path") &&
                entry.HasMember("from") && entry.HasMember("to"),
            "rewrite provenance schema drifted");
    }
    require(
        legacy.HasMember("node_identities") &&
            legacy["node_identities"].IsArray() &&
            legacy["node_identities"].Size() == 40,
        "normalized node identity provenance is incomplete");
}

void validate_result(
    const LegacyLdgNormalizationResult& result,
    std::string_view expected_sha256) {
    require(result.accepted, "compatibility normalization was rejected");
    require(
        result.primary_diagnostic == "GDGS_LDG_COMPAT_ACCEPTED",
        "compatibility success diagnostic drifted");
    require(result.diagnostics.empty(), "successful result retained errors");
    require(result.source_sha256 == expected_sha256, "source SHA-256 drifted");
    require(result.stats.node_count == 40, "node count is not 40");
    require(result.stats.content_uri_count == 39, "URI count is not 39");
    require(
        result.stats.descendant_replace_count == 39,
        "descendant REPLACE count is not 39");
    require(
        result.stats.content_body_reads == 0,
        "manifest normalization read a content body");
    require(
        result.stats.converter_invocations == 0,
        "manifest normalization invoked a content converter");
    require(result.content_uris.size() == 39, "URI list is incomplete");
    require(result.node_identities.size() == 40, "node identity map is incomplete");
    require(result.rewrites.size() == 6, "rewrite count is not frozen at six");
    require(
        result.provenance.source_format == "legacy_ldg" &&
            result.provenance.source_profile ==
                "legacy-ldg-manifest-v1" &&
            result.provenance.normalizer_profile ==
                "legacy-ldg-normalizer-v1" &&
            result.provenance.bridge_profile ==
                "legacy-ldg-ply-bridge-v1" &&
            result.provenance.dg3_decision_id ==
                "gdgs-dg3-legacy-ldg-summary-v1" &&
            result.provenance.dg3_record_sha256 ==
                "b96369731451a73e3bf9fad0ff67dfba5d02fca3ece79356162766b4231a0c8c" &&
            result.provenance.source_manifest_sha256 == expected_sha256 &&
            result.provenance.source_hash_status == "computed" &&
            result.provenance.mode == "compat" &&
            result.provenance.coordinate_policy == "WGS84",
        "mandatory provenance envelope is incomplete");

    const std::array<std::string_view, 6> expected_rewrites{
        "GDGS_LDG_ADD_ASSET",
        "GDGS_LDG_PROMOTE_GEOMETRIC_ERROR",
        "GDGS_LDG_REMOVE_EMPTY_CONTENT",
        "GDGS_LDG_MAP_CONTENTLESS_ROOT_NONE_TO_ADD",
        "GDGS_LDG_MOVE_PRIVATE_ROOT_METADATA",
        "GDGS_LDG_REPLACE_ROOT_TRANSFORM_WITH_ENU_TO_ECEF",
    };
    for (std::size_t index = 0; index < expected_rewrites.size(); ++index) {
        require(
            result.rewrites[index].code == expected_rewrites[index],
            "rewrite order or code drifted");
    }

    require(
        near(result.coordinate.ecef_origin_m.x, -2151607.31994503, 0.01) &&
            near(result.coordinate.ecef_origin_m.y, 4375691.70101426, 0.01) &&
            near(result.coordinate.ecef_origin_m.z, 4097727.9383945, 0.01),
        "WGS84 ECEF golden drifted");
    require(
        result.coordinate.provider_id == "none",
        "WGS84 unexpectedly selected a provider");
    require(
        result.normalized_json.find("\"asset\":{\"version\":\"1.1\"}") !=
            std::string::npos,
        "synthetic asset.version is absent");
    require(
        result.normalized_json.find("\"refine\":\"ADD\"") !=
            std::string::npos,
        "contentless root NONE was not mapped to ADD");
    require(
        result.normalized_json.find("\"source_profile\":\"legacy-ldg-manifest-v1\"") !=
            std::string::npos &&
            result.normalized_json.find(
                "\"normalizer_profile\":\"legacy-ldg-normalizer-v1\"") !=
                std::string::npos &&
            result.normalized_json.find(
                "\"bridge_profile\":\"legacy-ldg-ply-bridge-v1\"") !=
                std::string::npos,
        "profile provenance envelope is incomplete");
    require(
        result.normalized_json.find("KHR_gaussian_splatting") ==
            std::string::npos,
        "Legacy internal bridge was advertised as external KHR");
    validate_normalized_document(result);

    const std::span<const std::byte> normalized(
        reinterpret_cast<const std::byte*>(result.normalized_json.data()),
        result.normalized_json.size());
    CoreTilesetProfileAdmission admission;
    const auto report = admission.admit_document(normalized);
    require(
        report.result == CoreTilesetProfileResult::profile_accepted,
        std::string("normalized standard profile rejection: ") + report.detail);
    require(report.explicit_tiles == 40, "normalized core profile lost nodes");
    require(
        report.content_references.size() == 39,
        "normalized core profile lost content references");
}

} // namespace

int main() {
    LegacyLdgTilesetNormalizer normalizer;
    const std::vector<std::byte> mini =
        read_bytes(GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE);
    const std::vector<std::byte> mini_snapshot = mini;

    const LegacyLdgNormalizationResult strict = normalizer.normalize(
        mini,
        LegacyLdgMode::strict,
        LegacyLdgCoordinatePolicy::wgs84);
    require(!strict.accepted, "strict mode accepted Legacy LDG input");
    require(
        strict.primary_diagnostic == "GDGS_LDG_PROFILE_REQUIRED",
        "strict primary diagnostic drifted");
    require(
        contains(strict.diagnostics, "GDGS_LDG_STRICT_MISSING_ASSET") &&
            contains(
                strict.diagnostics,
                "GDGS_LDG_STRICT_MISSING_GEOMETRIC_ERROR") &&
            contains(
                strict.diagnostics,
                "GDGS_LDG_STRICT_INVALID_REFINE_NONE"),
        "strict frozen detail diagnostics are incomplete");
    require(
        strict.stats.content_body_reads == 0 &&
            strict.stats.converter_invocations == 0,
        "strict profile detection touched content");
    require(
        strict.provenance.source_manifest_sha256 ==
                "c1f27690773eae623005d5bd7f1087adaffa3ea4a19349e18ece8e5f1b6c9291" &&
            strict.provenance.mode == "strict" &&
            strict.provenance.coordinate_policy == "WGS84",
        "strict rejection lost its provenance envelope");
    require(mini == mini_snapshot, "strict mode mutated input bytes");

    const LegacyLdgNormalizationResult mini_compat = normalizer.normalize(
        mini,
        LegacyLdgMode::compatibility,
        LegacyLdgCoordinatePolicy::wgs84);
    validate_result(
        mini_compat,
        "c1f27690773eae623005d5bd7f1087adaffa3ea4a19349e18ece8e5f1b6c9291");
    const LegacyLdgNormalizationResult mini_repeat = normalizer.normalize(
        mini,
        LegacyLdgMode::compatibility,
        LegacyLdgCoordinatePolicy::wgs84);
    require(
        mini_repeat.normalized_json == mini_compat.normalized_json,
        "identical manifest normalization was not deterministic");
    require(mini == mini_snapshot, "compatibility mode mutated input bytes");

    const LegacyLdgNormalizationResult gcj_without_provider =
        normalizer.normalize(
            mini,
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::gcj02);
    require(
        !gcj_without_provider.accepted &&
            gcj_without_provider.primary_diagnostic ==
                "GDGS_LDG_GCJ02_PROVIDER_REQUIRED",
        "GCJ02 without provider did not fail closed");
    LegacyLdgCoordinateProvider self_declared_provider;
    self_declared_provider.id = "caller-self-approved";
    self_declared_provider.version = "1";
    self_declared_provider.license = "unknown";
    self_declared_provider.approval_record_sha256 = std::string(64, '0');
    self_declared_provider.gcj02_input = {
        116.19035331311177,
        40.2337976447043,
        0.0,
    };
    self_declared_provider.wgs84_output = {
        116.18418608646236,
        40.232498008481,
        0.0,
    };
    self_declared_provider.tolerance_m = 1000000.0;
    const LegacyLdgNormalizationResult gcj_self_declared =
        normalizer.normalize(
            mini,
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::gcj02,
            &self_declared_provider);
    require(
        !gcj_self_declared.accepted &&
            gcj_self_declared.primary_diagnostic ==
                "GDGS_LDG_GCJ02_PROVIDER_NOT_APPROVED",
        "caller-provided GCJ02 descriptor self-approved");
    require(
        gcj_self_declared.provenance.provider_id ==
                "caller-self-approved" &&
            gcj_self_declared.provenance.coordinate_policy == "GCJ02",
        "rejected GCJ02 provider was not attributable");

    LegacyLdgLimits loosened_limits;
    loosened_limits.maximum_json_bytes = 1U << 24U;
    loosened_limits.maximum_nodes = 1U << 20U;
    loosened_limits.maximum_tile_depth = 1024;
    loosened_limits.maximum_uri_bytes = 1U << 20U;
    loosened_limits.maximum_content_uris = 1000;
    const LegacyLdgTilesetNormalizer bounded_normalizer(loosened_limits);
    require(
        bounded_normalizer.limits().maximum_json_bytes == (1U << 20U) &&
            bounded_normalizer.limits().maximum_nodes == 4096 &&
            bounded_normalizer.limits().maximum_tile_depth == 64 &&
            bounded_normalizer.limits().maximum_uri_bytes == 2048 &&
            bounded_normalizer.limits().maximum_content_uris == 39,
        "caller loosened a frozen compatibility-profile limit");

    const std::vector<std::byte> controlled =
        read_bytes(GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET);
    const std::vector<std::byte> controlled_snapshot = controlled;
    const LegacyLdgNormalizationResult controlled_compat =
        normalizer.normalize(
            controlled,
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::wgs84);
    validate_result(
        controlled_compat,
        "e55c27caf6f08112ae8db32a07e3fb49c65ea2f241d5f919b90c32e628057201");
    require(
        controlled == controlled_snapshot,
        "controlled manifest bytes were mutated");

    const SpatialCartesian3d local_test{137.25, -64.5, 22.0};
    const SpatialCartesian3d ecef = gdspatial::spatial_transform_point(
        controlled_compat.coordinate.enu_to_ecef,
        local_test);
    require(
        std::isfinite(ecef.x) && std::isfinite(ecef.y) &&
            std::isfinite(ecef.z),
        "normalized transform produced a non-finite ECEF point");

    std::cout
        << "[legacy-ldg-normalizer] PASS strict=fail_closed compat=2 "
           "nodes=40 uris=39 body_reads=0 converter_calls=0 gcj02=fail_closed\n";
    return 0;
}
