#include <gdspatial/core/core_tileset_profile_admission.h>

#include <gdspatial/core/spatial_resource_uri.h>

#include <Cesium3DTiles/BoundingVolume.h>
#include <Cesium3DTiles/Content.h>
#include <Cesium3DTiles/Tile.h>
#include <Cesium3DTiles/Tileset.h>
#include <Cesium3DTilesReader/TilesetReader.h>
#include <CesiumUtility/ExtensibleObject.h>

#include <rapidjson/memorystream.h>
#include <rapidjson/reader.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gdspatial {
namespace {

#if !defined(GDSPATIAL_TILESET_PROFILE_MAX_JSON_BYTES) ||                                          \
    !defined(GDSPATIAL_TILESET_PROFILE_MAX_URI_BYTES) ||                                           \
    !defined(GDSPATIAL_TILESET_PROFILE_MAX_JSON_DEPTH) ||                                          \
    !defined(GDSPATIAL_TILESET_PROFILE_MAX_JSON_NODES) ||                                          \
    !defined(GDSPATIAL_TILESET_PROFILE_MAX_EXPLICIT_TILE_COUNT) ||                                 \
    !defined(GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_DEPTH) ||                                      \
    !defined(GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_COUNT)
#error "Core tileset admission limits must come from core-tileset-profile-v1"
#endif

constexpr std::uint64_t max_tileset_json_bytes = GDSPATIAL_TILESET_PROFILE_MAX_JSON_BYTES;
constexpr std::uint64_t max_json_depth = GDSPATIAL_TILESET_PROFILE_MAX_JSON_DEPTH;
constexpr std::uint64_t max_json_nodes = GDSPATIAL_TILESET_PROFILE_MAX_JSON_NODES;
constexpr std::uint64_t max_explicit_tiles = GDSPATIAL_TILESET_PROFILE_MAX_EXPLICIT_TILE_COUNT;
constexpr std::uint64_t max_external_depth = GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_DEPTH;
constexpr std::uint64_t max_external_count = GDSPATIAL_TILESET_PROFILE_MAX_EXTERNAL_COUNT;

static_assert(spatial_resource_uri_max_bytes == GDSPATIAL_TILESET_PROFILE_MAX_URI_BYTES);

class JsonLimitHandler final
    : public rapidjson::BaseReaderHandler<rapidjson::UTF8<>, JsonLimitHandler> {
  public:
    bool Null() { return add_scalar(); }
    bool Bool(bool) { return add_scalar(); }
    bool Int(int) { return add_scalar(); }
    bool Uint(unsigned) { return add_scalar(); }
    bool Int64(std::int64_t) { return add_scalar(); }
    bool Uint64(std::uint64_t) { return add_scalar(); }
    bool Double(double) { return add_scalar(); }
    bool RawNumber(const char *, rapidjson::SizeType, bool) { return add_scalar(); }
    bool String(const char *, rapidjson::SizeType, bool) { return add_scalar(); }
    bool Key(const char *, rapidjson::SizeType, bool) { return true; }

    bool StartObject() { return begin_container(); }
    bool EndObject(rapidjson::SizeType) { return end_container(); }
    bool StartArray() { return begin_container(); }
    bool EndArray(rapidjson::SizeType) { return end_container(); }

    [[nodiscard]] std::uint64_t nodes() const noexcept { return nodes_; }
    [[nodiscard]] bool hit_limit() const noexcept { return hit_limit_; }

  private:
    bool add_scalar() {
        ++nodes_;
        if (nodes_ > max_json_nodes) {
            hit_limit_ = true;
            return false;
        }
        return true;
    }

    bool begin_container() {
        ++nodes_;
        ++depth_;
        if (nodes_ > max_json_nodes || depth_ > max_json_depth) {
            hit_limit_ = true;
            return false;
        }
        return true;
    }

    bool end_container() {
        if (depth_ == 0) {
            return false;
        }
        --depth_;
        return true;
    }

    std::uint64_t nodes_ = 0;
    std::uint64_t depth_ = 0;
    bool hit_limit_ = false;
};

struct JsonPreflight final {
    CoreTilesetProfileResult result = CoreTilesetProfileResult::invalid_tileset;
    std::uint64_t nodes = 0;
    std::string detail;
};

[[nodiscard]] JsonPreflight preflight_json(std::span<const std::byte> bytes) {
    if (bytes.empty()) {
        return {CoreTilesetProfileResult::invalid_tileset, 0, "tileset JSON is empty"};
    }
    if (bytes.size() > max_tileset_json_bytes) {
        return {CoreTilesetProfileResult::limit_exceeded, 0,
                "tileset JSON exceeds the 16 MiB profile limit"};
    }

    rapidjson::MemoryStream stream(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    rapidjson::Reader reader;
    JsonLimitHandler handler;
    constexpr unsigned parse_flags =
        rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag;
    if (!reader.Parse<parse_flags>(stream, handler)) {
        return {handler.hit_limit() ? CoreTilesetProfileResult::limit_exceeded
                                    : CoreTilesetProfileResult::invalid_tileset,
                handler.nodes(),
                handler.hit_limit() ? "JSON depth or node limit exceeded"
                                    : "tileset JSON syntax or UTF-8 is invalid"};
    }
    return {CoreTilesetProfileResult::profile_accepted, handler.nodes(), {}};
}

[[nodiscard]] bool finite_values(const std::vector<double> &values) noexcept {
    return std::all_of(values.begin(), values.end(),
                       [](double value) { return std::isfinite(value); });
}

[[nodiscard]] bool
has_unknown_profile_data(const CesiumUtility::ExtensibleObject &object) noexcept {
    return !object.extensions.empty() || !object.unknownProperties.empty();
}

[[nodiscard]] bool valid_bounding_volume(const Cesium3DTiles::BoundingVolume &volume) noexcept {
    const bool has_box = !volume.box.empty();
    const bool has_region = !volume.region.empty();
    const bool has_sphere = !volume.sphere.empty();
    const int selected =
        static_cast<int>(has_box) + static_cast<int>(has_region) + static_cast<int>(has_sphere);
    if (selected != 1 || has_unknown_profile_data(volume)) {
        return false;
    }
    if (has_box) {
        return volume.box.size() == 12 && finite_values(volume.box);
    }
    if (has_region) {
        return volume.region.size() == 6 && finite_values(volume.region) &&
               volume.region[1] <= volume.region[3] && volume.region[4] <= volume.region[5];
    }
    return volume.sphere.size() == 4 && finite_values(volume.sphere) && volume.sphere[3] >= 0.0;
}

[[nodiscard]] bool valid_content_uri(std::string_view uri) noexcept {
    if (uri.empty() || uri.size() > spatial_resource_uri_max_bytes) {
        return false;
    }
    for (char character : uri) {
        const auto value = static_cast<unsigned char>(character);
        if (value == 0U || value < 0x20U || value == 0x7fU || character == '\\') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool bytes_start_with(std::span<const std::byte> bytes,
                                    std::string_view magic) noexcept {
    if (bytes.size() < magic.size()) {
        return false;
    }
    for (std::size_t index = 0; index < magic.size(); ++index) {
        if (std::to_integer<unsigned char>(bytes[index]) !=
            static_cast<unsigned char>(magic[index])) {
            return false;
        }
    }
    return true;
}

struct ParsedDocument final {
    CoreTilesetProfileDocumentReport report;
};

[[nodiscard]] ParsedDocument parse_document(std::span<const std::byte> bytes) {
    ParsedDocument parsed;
    JsonPreflight preflight = preflight_json(bytes);
    parsed.report.json_nodes = preflight.nodes;
    if (preflight.result != CoreTilesetProfileResult::profile_accepted) {
        parsed.report.result = preflight.result;
        parsed.report.detail = std::move(preflight.detail);
        return parsed;
    }

    Cesium3DTilesReader::TilesetReader reader;
    auto reader_result = reader.readFromJson(bytes);
    parsed.report.parser_warnings = reader_result.warnings.size();
    if (!reader_result.value || !reader_result.errors.empty()) {
        parsed.report.result = CoreTilesetProfileResult::invalid_tileset;
        parsed.report.detail = reader_result.errors.empty()
                                   ? "Cesium reader did not produce a tileset"
                                   : reader_result.errors.front();
        return parsed;
    }

    const Cesium3DTiles::Tileset &tileset = *reader_result.value;
    if (tileset.asset.version != "1.1") {
        parsed.report.result = CoreTilesetProfileResult::unsupported_tileset_version;
        parsed.report.detail = "asset.version is not 1.1";
        return parsed;
    }
    if (!tileset.extensionsUsed.empty() || !tileset.extensionsRequired.empty() ||
        has_unknown_profile_data(tileset) || has_unknown_profile_data(tileset.asset)) {
        parsed.report.result = CoreTilesetProfileResult::unsupported_profile;
        parsed.report.detail = "tileset extensions or unknown properties are Deferred";
        return parsed;
    }
    if (!tileset.properties.empty() || tileset.schema || tileset.schemaUri || tileset.statistics ||
        !tileset.groups.empty() || tileset.metadata) {
        parsed.report.result = CoreTilesetProfileResult::unsupported_profile;
        parsed.report.detail = "structural metadata is Deferred";
        return parsed;
    }
    if (!std::isfinite(tileset.geometricError) || tileset.geometricError < 0.0) {
        parsed.report.result = CoreTilesetProfileResult::invalid_tileset;
        parsed.report.detail = "tileset geometricError is invalid";
        return parsed;
    }

    struct TileWork final {
        const Cesium3DTiles::Tile *tile = nullptr;
        bool root = false;
    };
    std::vector<TileWork> pending{{&tileset.root, true}};
    while (!pending.empty()) {
        const TileWork work = pending.back();
        pending.pop_back();
        const Cesium3DTiles::Tile &tile = *work.tile;
        ++parsed.report.explicit_tiles;
        if (parsed.report.explicit_tiles > max_explicit_tiles) {
            parsed.report.result = CoreTilesetProfileResult::limit_exceeded;
            parsed.report.detail = "explicit tile count exceeds the profile limit";
            return parsed;
        }

        if (tile.implicitTiling || !tile.contents.empty()) {
            parsed.report.result = CoreTilesetProfileResult::unsupported_profile;
            parsed.report.detail = tile.implicitTiling ? "implicit tiling is Deferred"
                                                       : "the contents array is Deferred";
            return parsed;
        }
        if (tile.metadata || has_unknown_profile_data(tile)) {
            parsed.report.result = CoreTilesetProfileResult::unsupported_profile;
            parsed.report.detail = "tile metadata, extensions, or unknown properties are Deferred";
            return parsed;
        }
        if (!valid_bounding_volume(tile.boundingVolume) ||
            (tile.viewerRequestVolume && !valid_bounding_volume(*tile.viewerRequestVolume)) ||
            tile.transform.size() != 16 || !finite_values(tile.transform) ||
            !std::isfinite(tile.geometricError) || tile.geometricError < 0.0) {
            parsed.report.result = CoreTilesetProfileResult::invalid_tileset;
            parsed.report.detail = "tile geometry, transform, or error is invalid";
            return parsed;
        }
        if ((work.root && !tile.refine) ||
            (tile.refine && *tile.refine != Cesium3DTiles::Tile::Refine::ADD &&
             *tile.refine != Cesium3DTiles::Tile::Refine::REPLACE)) {
            parsed.report.result = CoreTilesetProfileResult::invalid_tileset;
            parsed.report.detail = "tile refinement is missing or invalid";
            return parsed;
        }

        if (tile.content) {
            const Cesium3DTiles::Content &content = *tile.content;
            if (content.metadata || content.group || has_unknown_profile_data(content)) {
                parsed.report.result = CoreTilesetProfileResult::unsupported_profile;
                parsed.report.detail =
                    "content metadata, extensions, or unknown properties are Deferred";
                return parsed;
            }
            if ((content.boundingVolume && !valid_bounding_volume(*content.boundingVolume)) ||
                !valid_content_uri(content.uri)) {
                parsed.report.result = content.uri.size() > spatial_resource_uri_max_bytes
                                           ? CoreTilesetProfileResult::limit_exceeded
                                           : CoreTilesetProfileResult::invalid_tileset;
                parsed.report.detail = "content bounding volume or URI is invalid";
                return parsed;
            }
            parsed.report.content_references.push_back({content.uri, !tile.children.empty()});
        }
        for (const Cesium3DTiles::Tile &child : tile.children) {
            pending.push_back({&child, false});
        }
    }

    parsed.report.result = CoreTilesetProfileResult::profile_accepted;
    return parsed;
}

} // namespace

CoreTilesetProfileDocumentReport
CoreTilesetProfileAdmission::admit_document(std::span<const std::byte> bytes) const {
    return parse_document(bytes).report;
}

CoreTilesetProfileGraphReport CoreTilesetProfileAdmission::admit_graph(
    std::string_view declared_root_uri, std::string_view root_document_uri,
    const std::vector<CoreTilesetProfileDocument> &documents) const {
    CoreTilesetProfileGraphReport report;
    if (documents.empty()) {
        report.detail = "document graph is empty";
        return report;
    }
    if (documents.size() > max_external_count + 1) {
        report.result = CoreTilesetProfileResult::limit_exceeded;
        report.detail = "external tileset count exceeds the profile limit";
        return report;
    }

    SpatialResourceUriResolver resolver(declared_root_uri);
    if (!resolver.valid()) {
        report.detail = "declared resource root is invalid";
        return report;
    }
    SpatialResourceUriResolution canonical_root = resolver.canonicalize_absolute(root_document_uri);
    if (!canonical_root.accepted()) {
        report.detail = "root document URI is invalid";
        report.rejected_uri = std::string(root_document_uri);
        return report;
    }

    struct GraphDocument final {
        std::string uri;
        CoreTilesetProfileDocumentReport admission;
        std::vector<std::size_t> external_edges;
    };
    std::vector<GraphDocument> graph;
    graph.reserve(documents.size());
    std::unordered_map<std::string, std::size_t> index_by_uri;
    for (const CoreTilesetProfileDocument &document : documents) {
        SpatialResourceUriResolution canonical = resolver.canonicalize_absolute(document.uri);
        if (!canonical.accepted()) {
            report.detail = "document URI is invalid or outside the declared root";
            report.rejected_uri = document.uri;
            return report;
        }
        const std::size_t index = graph.size();
        if (!index_by_uri.emplace(canonical.canonical_uri, index).second) {
            report.detail = "document graph contains a duplicate canonical URI";
            report.rejected_uri = canonical.canonical_uri;
            return report;
        }
        CoreTilesetProfileDocumentReport admission = admit_document(document.bytes);
        if (admission.result != CoreTilesetProfileResult::profile_accepted) {
            report.result = admission.result;
            report.detail = admission.detail;
            report.rejected_uri = canonical.canonical_uri;
            return report;
        }
        if (report.explicit_tiles > max_explicit_tiles - admission.explicit_tiles) {
            report.result = CoreTilesetProfileResult::limit_exceeded;
            report.detail = "graph explicit tile count exceeds the profile limit";
            report.rejected_uri = canonical.canonical_uri;
            return report;
        }
        report.explicit_tiles += admission.explicit_tiles;
        graph.push_back({std::move(canonical.canonical_uri), std::move(admission), {}});
    }

    const auto root_it = index_by_uri.find(canonical_root.canonical_uri);
    if (root_it == index_by_uri.end()) {
        report.detail = "root document is absent from the supplied graph";
        report.rejected_uri = canonical_root.canonical_uri;
        return report;
    }

    for (std::size_t source_index = 0; source_index < graph.size(); ++source_index) {
        GraphDocument &source = graph[source_index];
        for (const CoreTilesetProfileContentReference &reference :
             source.admission.content_references) {
            SpatialResourceUriResolution resolved =
                resolver.resolve_document_relative(source.uri, reference.uri);
            if (!resolved.accepted()) {
                report.detail = "content URI failed canonical relative resolution";
                report.rejected_uri = reference.uri;
                return report;
            }
            const auto external_it = index_by_uri.find(resolved.canonical_uri);
            if (external_it == index_by_uri.end()) {
                ++report.feature_dispatch_references;
                continue;
            }
            if (reference.source_tile_has_children) {
                report.detail = "an external tileset reference tile has children";
                report.rejected_uri = source.uri;
                return report;
            }
            source.external_edges.push_back(external_it->second);
        }
    }

    std::vector<std::uint8_t> colors(graph.size(), 0);
    std::uint64_t visited = 0;
    std::vector<std::size_t> finish_order;
    finish_order.reserve(graph.size());
    std::function<bool(std::size_t)> visit = [&](std::size_t index) {
        if (colors[index] == 1) {
            report.result = CoreTilesetProfileResult::invalid_tileset;
            report.detail = "external tileset cycle detected";
            report.rejected_uri = graph[index].uri;
            return false;
        }
        if (colors[index] == 2) {
            return true;
        }
        colors[index] = 1;
        ++visited;
        for (std::size_t target : graph[index].external_edges) {
            if (!visit(target)) {
                return false;
            }
        }
        colors[index] = 2;
        finish_order.push_back(index);
        return true;
    };
    if (!visit(root_it->second)) {
        return report;
    }
    if (visited != graph.size()) {
        report.result = CoreTilesetProfileResult::invalid_tileset;
        report.detail = "document graph contains an unreachable external tileset";
        return report;
    }

    std::vector<std::uint64_t> depths(graph.size(), 0);
    std::vector<bool> has_depth(graph.size(), false);
    has_depth[root_it->second] = true;
    for (auto it = finish_order.rbegin(); it != finish_order.rend(); ++it) {
        const std::size_t source = *it;
        if (!has_depth[source]) {
            continue;
        }
        report.maximum_external_depth = std::max(report.maximum_external_depth, depths[source]);
        for (std::size_t target : graph[source].external_edges) {
            const std::uint64_t target_depth = depths[source] + 1;
            if (target_depth > max_external_depth) {
                report.result = CoreTilesetProfileResult::limit_exceeded;
                report.detail = "external tileset depth exceeds the profile limit";
                report.rejected_uri = graph[target].uri;
                return report;
            }
            depths[target] = std::max(depths[target], target_depth);
            has_depth[target] = true;
        }
    }

    report.result = CoreTilesetProfileResult::profile_accepted;
    report.documents = graph.size();
    report.external_tilesets = graph.size() - 1;
    return report;
}

CoreTilesetProfileResult CoreTilesetProfileAdmission::classify_content_magic(
    std::span<const std::byte> bytes) const noexcept {
    if (bytes_start_with(bytes, "i3dm") || bytes_start_with(bytes, "pnts") ||
        bytes_start_with(bytes, "cmpt")) {
        return CoreTilesetProfileResult::unsupported_profile;
    }
    return CoreTilesetProfileResult::feature_dispatch_required;
}

CoreTilesetProfileResult
CoreTilesetProfileAdmission::admit_runtime_features(bool raster_overlays_enabled,
                                                    std::size_t tiles_fading_out) const noexcept {
    return raster_overlays_enabled || tiles_fading_out != 0
               ? CoreTilesetProfileResult::unsupported_profile
               : CoreTilesetProfileResult::profile_accepted;
}

const CoreTilesetProfileAdmissionContract &core_tileset_profile_admission_contract() noexcept {
    static constexpr CoreTilesetProfileAdmissionContract contract{
        "gdspatial.core.tileset_profile_admission.internal.v1",
        "core-tileset-profile-v1",
        "Cesium3DTilesReader::TilesetReader",
        max_tileset_json_bytes,
        spatial_resource_uri_max_bytes,
        max_json_depth,
        max_json_nodes,
        max_explicit_tiles,
        max_external_depth,
        max_external_count,
        false,
    };
    return contract;
}

std::string_view core_tileset_profile_result_name(CoreTilesetProfileResult result) noexcept {
    switch (result) {
    case CoreTilesetProfileResult::profile_accepted:
        return "PROFILE_ACCEPTED";
    case CoreTilesetProfileResult::feature_dispatch_required:
        return "FEATURE_DISPATCH_REQUIRED";
    case CoreTilesetProfileResult::missing_feature:
        return "MISSING_FEATURE";
    case CoreTilesetProfileResult::unsupported_profile:
        return "UNSUPPORTED_PROFILE";
    case CoreTilesetProfileResult::unsupported_tileset_version:
        return "UNSUPPORTED_TILESET_VERSION";
    case CoreTilesetProfileResult::invalid_tileset:
        return "INVALID_TILESET";
    case CoreTilesetProfileResult::limit_exceeded:
        return "LIMIT_EXCEEDED";
    }
    return "INVALID_TILESET_PROFILE_RESULT";
}

} // namespace gdspatial
