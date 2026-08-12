#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial {

enum class CoreTilesetProfileResult {
    profile_accepted,
    feature_dispatch_required,
    missing_feature,
    unsupported_profile,
    unsupported_tileset_version,
    invalid_tileset,
    limit_exceeded,
};

struct CoreTilesetProfileContentReference final {
    std::string uri;
    bool source_tile_has_children = false;
};

struct CoreTilesetProfileDocumentReport final {
    CoreTilesetProfileResult result = CoreTilesetProfileResult::invalid_tileset;
    std::uint64_t json_nodes = 0;
    std::uint64_t explicit_tiles = 0;
    std::uint64_t parser_warnings = 0;
    std::vector<CoreTilesetProfileContentReference> content_references;
    std::string detail;
};

struct CoreTilesetProfileDocument final {
    std::string uri;
    std::vector<std::byte> bytes;
};

struct CoreTilesetProfileGraphReport final {
    CoreTilesetProfileResult result = CoreTilesetProfileResult::invalid_tileset;
    std::uint64_t documents = 0;
    std::uint64_t external_tilesets = 0;
    std::uint64_t explicit_tiles = 0;
    std::uint64_t feature_dispatch_references = 0;
    std::uint64_t maximum_external_depth = 0;
    std::string rejected_uri;
    std::string detail;
};

struct CoreTilesetProfileAdmissionContract final {
    std::string_view id;
    std::string_view profile_id;
    std::string_view parser;
    std::uint64_t max_tileset_json_bytes;
    std::uint64_t max_uri_bytes;
    std::uint64_t max_json_depth;
    std::uint64_t max_json_nodes;
    std::uint64_t max_explicit_tiles;
    std::uint64_t max_external_depth;
    std::uint64_t max_external_count;
    bool performs_resource_access;
};

class CoreTilesetProfileAdmission final {
  public:
    [[nodiscard]] CoreTilesetProfileDocumentReport
    admit_document(std::span<const std::byte> bytes) const;

    [[nodiscard]] CoreTilesetProfileGraphReport
    admit_graph(std::string_view declared_root_uri, std::string_view root_document_uri,
                const std::vector<CoreTilesetProfileDocument> &documents) const;

    [[nodiscard]] CoreTilesetProfileResult
    classify_content_magic(std::span<const std::byte> bytes) const noexcept;

    [[nodiscard]] CoreTilesetProfileResult
    admit_runtime_features(bool raster_overlays_enabled,
                           std::size_t tiles_fading_out) const noexcept;
};

[[nodiscard]] const CoreTilesetProfileAdmissionContract &
core_tileset_profile_admission_contract() noexcept;

[[nodiscard]] std::string_view
core_tileset_profile_result_name(CoreTilesetProfileResult result) noexcept;

} // namespace gdspatial
