#pragma once

#include <gdspatial/gaussian/hierarchical_gaussian_chunk_contract.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

inline constexpr std::string_view legacy_ldg_chunk_builder_identity =
    hierarchical_chunk_builder_identity;
inline constexpr std::string_view legacy_ldg_chunk_sidecar_schema =
    hierarchical_chunk_sidecar_schema;
inline constexpr std::string_view legacy_ldg_chunk_profile_identity =
    hierarchical_chunk_profile_identity;
inline constexpr std::string_view legacy_ldg_chunk_layout_identity =
    hierarchical_chunk_layout_identity;

struct LegacyLdgChunkBuildOptions final {
    std::uint32_t maximum_source_splats_per_chunk =
        hierarchical_chunk_maximum_splats;
    std::uint64_t maximum_tileset_json_bytes =
        hierarchical_chunk_maximum_sidecar_bytes;
    std::uint64_t maximum_source_bytes_per_content =
        hierarchical_chunk_maximum_source_bytes_per_content;
    std::uint64_t maximum_source_points_per_content =
        hierarchical_chunk_maximum_source_points_per_content;
    std::uint32_t maximum_content_entries =
        hierarchical_chunk_maximum_content_entries;
    std::uint32_t maximum_chunks_per_content =
        hierarchical_chunk_maximum_chunks_per_content;
    std::uint32_t maximum_total_chunks =
        hierarchical_chunk_maximum_total_chunks;
    std::uint64_t maximum_payload_bytes_per_content =
        hierarchical_chunk_maximum_payload_bytes_per_content;
    std::uint64_t maximum_total_payload_bytes =
        hierarchical_chunk_maximum_total_payload_bytes;
    bool overwrite = false;
};

struct LegacyLdgChunkBuildResult final {
    bool success = false;
    std::string diagnostic;
    std::filesystem::path sidecar_path;
    std::vector<std::filesystem::path> payload_paths;
    std::uint64_t content_count = 0;
    std::uint64_t chunk_count = 0;
    std::uint64_t point_count = 0;
    std::uint64_t payload_bytes = 0;

    [[nodiscard]] bool accepted() const noexcept { return success; }
};

struct LegacyLdgChunkVerifyResult final {
    bool success = false;
    std::string diagnostic;
    std::uint64_t content_count = 0;
    std::uint64_t chunk_count = 0;
    std::uint64_t point_count = 0;
    std::uint64_t payload_bytes = 0;

    [[nodiscard]] bool accepted() const noexcept { return success; }
};

// Builds source-bound sibling artifacts without modifying the input tileset
// or PLY files. The output root is a staging root whose relative layout must
// be copied beside the original assets for runtime use.
[[nodiscard]] LegacyLdgChunkBuildResult build_legacy_ldg_chunk_artifacts(
    const std::filesystem::path& tileset_path,
    const std::filesystem::path& output_root,
    const LegacyLdgChunkBuildOptions& options = {});

// Offline/package verification for an artifact tree emitted by the builder.
// This intentionally re-reads and hashes source PLYs; the normal v4 runtime
// instead trusts the package binding and verifies only requested payload
// ranges, so readiness never incurs a full raw-Ply read.
[[nodiscard]] LegacyLdgChunkVerifyResult verify_legacy_ldg_chunk_artifacts(
    const std::filesystem::path& tileset_path,
    const std::filesystem::path& artifact_root);

} // namespace gdspatial::gaussian
