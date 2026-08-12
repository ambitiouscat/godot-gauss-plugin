#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

enum class HierarchicalGaussianSidecarResult : std::uint8_t {
    accepted,
    empty,
    too_large,
    invalid_json,
    non_canonical_json,
    unknown_identity,
    stale_source_tileset,
    invalid_source_tileset,
    invalid_aggregate,
    invalid_content,
    invalid_source,
    invalid_payload,
    invalid_chunk,
    invalid_lod,
    invalid_uri,
    invalid_hash,
    invalid_bounds,
    duplicate_identity,
    arithmetic_overflow,
    range_misaligned,
    range_overlap,
    range_out_of_bounds,
    aggregate_mismatch,
};

struct HierarchicalGaussianSidecarSourceBinding final {
    std::string_view relative_uri;
    std::uint64_t bytes = 0;
    std::string_view sha256;
};

struct HierarchicalGaussianLodRange final {
    std::uint32_t index = 0;
    double fraction = 0.0;
    std::uint32_t cumulative_count = 0;
    std::uint32_t delta_count = 0;
    double object_error = 0.0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::string sha256;
    bool protected_level = false;
};

struct HierarchicalGaussianChunk final {
    std::uint32_t id = 0;
    std::uint32_t point_count = 0;
    std::array<double, 3> source_center{};
    std::array<double, 3> aabb_min{};
    std::array<double, 3> aabb_max{};
    std::array<double, 3> world_aabb_min{};
    std::array<double, 3> world_aabb_max{};
    double density = 0.0;
    bool protected_chunk = false;
    std::array<HierarchicalGaussianLodRange, 5> lods{};
};

struct HierarchicalGaussianContent final {
    std::string source_relative_uri;
    std::uint64_t source_bytes = 0;
    std::uint64_t source_header_bytes = 0;
    std::uint64_t source_point_count = 0;
    std::string source_sha256;

    std::string payload_relative_uri;
    std::string payload_artifact_id;
    std::uint64_t payload_bytes = 0;
    std::string payload_sha256;
    std::vector<HierarchicalGaussianChunk> chunks;
};

struct HierarchicalGaussianSidecar final {
    std::string source_tileset_relative_uri;
    std::uint64_t source_tileset_bytes = 0;
    std::string source_tileset_sha256;
    std::vector<HierarchicalGaussianContent> contents;
    std::uint64_t total_chunks = 0;
    std::uint64_t total_points = 0;
    std::uint64_t total_payload_bytes = 0;
};

struct HierarchicalGaussianSidecarParseResult final {
    HierarchicalGaussianSidecarResult result =
        HierarchicalGaussianSidecarResult::invalid_json;
    std::string diagnostic;
    HierarchicalGaussianSidecar sidecar;

    [[nodiscard]] bool accepted() const noexcept {
        return result == HierarchicalGaussianSidecarResult::accepted;
    }
};

// Strictly parses the approved v4 sidecar before payload I/O/allocation. The
// expected source binding is the already-fetched tileset document; a mismatch
// is stale-source failure and never falls back to raw PLY under policy v4.
[[nodiscard]] HierarchicalGaussianSidecarParseResult
parse_hierarchical_gaussian_sidecar(
    std::span<const std::byte> bytes,
    const HierarchicalGaussianSidecarSourceBinding& expected_source);

[[nodiscard]] std::string_view hierarchical_gaussian_sidecar_result_name(
    HierarchicalGaussianSidecarResult result) noexcept;

// Derives the immutable payload identity from the exact canonical metadata
// tuple used by both the offline builder and the runtime sidecar verifier.
[[nodiscard]] std::string hierarchical_gaussian_payload_artifact_id(
    std::string_view source_sha256,
    std::string_view payload_sha256,
    std::uint64_t payload_bytes,
    std::uint64_t chunk_count);

} // namespace gdspatial::gaussian
