#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <picosha2.h>
#include <rapidjson/document.h>
#include <rapidjson/memorystream.h>
#include <rapidjson/reader.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gdspatial::gaussian {
namespace {

using JsonAllocator = rapidjson::Document::AllocatorType;
using JsonValue = rapidjson::Value;

constexpr double locked_root_geometric_error = 40703.66271009213;
constexpr std::size_t maximum_json_nesting_overhead = 8;
constexpr std::size_t maximum_json_values_per_tile = 256;
constexpr std::size_t locked_maximum_json_bytes = 1U << 20U;
constexpr std::size_t locked_maximum_nodes = 4096;
constexpr std::size_t locked_maximum_tile_depth = 64;
constexpr std::size_t locked_maximum_uri_bytes = 2048;

constexpr std::array<std::string_view, 1> allowed_top_level_fields{"root"};
constexpr std::array<std::string_view, 9> allowed_root_fields{
    "boundingVolume",
    "bounds",
    "children",
    "content",
    "enuCenterForGCJ02",
    "enuCenterForWGS84",
    "geometricError",
    "refine",
    "transform",
};
constexpr std::array<std::string_view, 6> allowed_content_node_fields{
    "boundingVolume",
    "children",
    "content",
    "geometricError",
    "refine",
    "transform",
};
constexpr std::array<std::string_view, 5> allowed_leaf_content_node_fields{
    "boundingVolume",
    "content",
    "geometricError",
    "refine",
    "transform",
};

class JsonLimitHandler final
    : public rapidjson::BaseReaderHandler<rapidjson::UTF8<>, JsonLimitHandler> {
public:
    JsonLimitHandler(std::size_t maximum_depth, std::size_t maximum_values)
        : maximum_depth_(maximum_depth), maximum_values_(maximum_values) {}

    bool Null() { return add_value(); }
    bool Bool(bool) { return add_value(); }
    bool Int(int) { return add_value(); }
    bool Uint(unsigned) { return add_value(); }
    bool Int64(std::int64_t) { return add_value(); }
    bool Uint64(std::uint64_t) { return add_value(); }
    bool Double(double) { return add_value(); }
    bool RawNumber(const char*, rapidjson::SizeType, bool) { return add_value(); }
    bool String(const char*, rapidjson::SizeType, bool) { return add_value(); }
    bool Key(const char*, rapidjson::SizeType, bool) { return true; }

    bool StartObject() { return begin_container(); }
    bool EndObject(rapidjson::SizeType) { return end_container(); }
    bool StartArray() { return begin_container(); }
    bool EndArray(rapidjson::SizeType) { return end_container(); }

    [[nodiscard]] bool depth_limit_hit() const noexcept {
        return depth_limit_hit_;
    }
    [[nodiscard]] bool value_limit_hit() const noexcept {
        return value_limit_hit_;
    }
    [[nodiscard]] std::size_t values() const noexcept { return values_; }

private:
    bool add_value() {
        ++values_;
        if (values_ > maximum_values_) {
            value_limit_hit_ = true;
            return false;
        }
        return true;
    }

    bool begin_container() {
        ++values_;
        ++depth_;
        if (depth_ > maximum_depth_) {
            depth_limit_hit_ = true;
            return false;
        }
        if (values_ > maximum_values_) {
            value_limit_hit_ = true;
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

    std::size_t maximum_depth_ = 0;
    std::size_t maximum_values_ = 0;
    std::size_t depth_ = 0;
    std::size_t values_ = 0;
    bool depth_limit_hit_ = false;
    bool value_limit_hit_ = false;
};

struct ScanState final {
    std::size_t nodes = 0;
    std::size_t maximum_depth = 0;
    std::size_t replace_count = 0;
    std::vector<std::string> uris;
    std::vector<LegacyLdgNodeIdentity> identities;
    std::unordered_set<std::string> unique_uris;
};

[[nodiscard]] bool finite_number(const JsonValue& value) noexcept {
    return value.IsNumber() && std::isfinite(value.GetDouble());
}

[[nodiscard]] bool exact_object_fields(
    const JsonValue& object,
    std::span<const std::string_view> allowed) {
    if (!object.IsObject() || object.MemberCount() != allowed.size()) {
        return false;
    }
    for (auto member = object.MemberBegin(); member != object.MemberEnd();
         ++member) {
        const std::string_view name(member->name.GetString(), member->name.GetStringLength());
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end()) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool only_allowed_object_fields(
    const JsonValue& object,
    std::span<const std::string_view> allowed) {
    if (!object.IsObject()) {
        return false;
    }
    for (auto member = object.MemberBegin(); member != object.MemberEnd();
         ++member) {
        const std::string_view name(
            member->name.GetString(),
            member->name.GetStringLength());
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end()) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool finite_array(
    const JsonValue& value,
    std::size_t expected_size) noexcept {
    if (!value.IsArray() || value.Size() != expected_size) {
        return false;
    }
    return std::all_of(value.Begin(), value.End(), finite_number);
}

[[nodiscard]] bool valid_bounding_volume(const JsonValue& value) noexcept {
    if (!value.IsObject() || value.MemberCount() != 1) {
        return false;
    }
    if (value.HasMember("box")) {
        if (!finite_array(value["box"], 12)) {
            return false;
        }
        const JsonValue& box = value["box"];
        const double ax = box[3].GetDouble();
        const double ay = box[4].GetDouble();
        const double az = box[5].GetDouble();
        const double bx = box[6].GetDouble();
        const double by = box[7].GetDouble();
        const double bz = box[8].GetDouble();
        const double cx = box[9].GetDouble();
        const double cy = box[10].GetDouble();
        const double cz = box[11].GetDouble();
        const double determinant =
            ax * (by * cz - bz * cy) -
            bx * (ay * cz - az * cy) +
            cx * (ay * bz - az * by);
        return determinant != 0.0;
    }
    if (value.HasMember("sphere")) {
        return finite_array(value["sphere"], 4) &&
            value["sphere"][3].GetDouble() > 0.0;
    }
    if (value.HasMember("region")) {
        return finite_array(value["region"], 6) &&
            value["region"][1].GetDouble() <= value["region"][3].GetDouble() &&
            value["region"][4].GetDouble() <= value["region"][5].GetDouble();
    }
    return false;
}

[[nodiscard]] bool valid_root_bounding_volume(
    const JsonValue& value) noexcept {
    return value.IsObject() && value.MemberCount() == 1 &&
        value.HasMember("sphere") && finite_array(value["sphere"], 4) &&
        value["sphere"][3].GetDouble() > 0.0;
}

[[nodiscard]] bool valid_bounds(const JsonValue& value) noexcept {
    return finite_array(value, 6) &&
        value[0].GetDouble() <= value[3].GetDouble() &&
        value[1].GetDouble() <= value[4].GetDouble() &&
        value[2].GetDouble() <= value[5].GetDouble();
}

[[nodiscard]] bool valid_geodetic_array(const JsonValue& value) noexcept {
    return finite_array(value, 3) &&
        value[0].GetDouble() >= -180.0 && value[0].GetDouble() <= 180.0 &&
        value[1].GetDouble() >= -90.0 && value[1].GetDouble() <= 90.0;
}

[[nodiscard]] SpatialGeodeticPosition geodetic_from_json(
    const JsonValue& value) noexcept {
    return {
        value[0].GetDouble(),
        value[1].GetDouble(),
        value[2].GetDouble(),
    };
}

[[nodiscard]] bool ascii_ends_with_ply(std::string_view uri) noexcept {
    if (uri.size() < 4) {
        return false;
    }
    const std::string_view suffix = uri.substr(uri.size() - 4);
    return suffix[0] == '.' &&
        (suffix[1] == 'p' || suffix[1] == 'P') &&
        (suffix[2] == 'l' || suffix[2] == 'L') &&
        (suffix[3] == 'y' || suffix[3] == 'Y');
}

[[nodiscard]] bool unsafe_encoded_uri(std::string_view uri) {
    std::string lowered(uri);
    std::transform(
        lowered.begin(),
        lowered.end(),
        lowered.begin(),
        [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    return lowered.find("%2e") != std::string::npos ||
        lowered.find("%2f") != std::string::npos ||
        lowered.find("%5c") != std::string::npos;
}

[[nodiscard]] bool safe_relative_ply_uri(std::string_view uri) {
    if (uri.empty() || uri.front() == '/' || uri.front() == '\\' ||
        uri.find('\\') != std::string_view::npos ||
        uri.find(':') != std::string_view::npos ||
        uri.find('?') != std::string_view::npos ||
        uri.find('#') != std::string_view::npos ||
        unsafe_encoded_uri(uri) || !ascii_ends_with_ply(uri)) {
        return false;
    }
    if (std::any_of(uri.begin(), uri.end(), [](unsigned char value) {
            return value < 0x20U || value == 0x7fU;
        })) {
        return false;
    }
    std::size_t begin = 0;
    while (begin <= uri.size()) {
        const std::size_t slash = uri.find('/', begin);
        const std::size_t end =
            slash == std::string_view::npos ? uri.size() : slash;
        const std::string_view segment = uri.substr(begin, end - begin);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        begin = slash + 1;
    }
    return true;
}

void reject(
    LegacyLdgNormalizationResult& result,
    std::string diagnostic) {
    result.accepted = false;
    result.primary_diagnostic = diagnostic;
    result.diagnostics.push_back(std::move(diagnostic));
}

void reject_once(
    LegacyLdgNormalizationResult& result,
    std::string diagnostic) {
    if (std::find(
            result.diagnostics.begin(),
            result.diagnostics.end(),
            diagnostic) == result.diagnostics.end()) {
        if (result.diagnostics.empty()) {
            result.primary_diagnostic = diagnostic;
        }
        result.diagnostics.push_back(std::move(diagnostic));
    }
    result.accepted = false;
}

[[nodiscard]] bool scan_node(
    const JsonValue& node,
    std::string path,
    std::size_t depth,
    bool root,
    const LegacyLdgLimits& limits,
    ScanState& scan,
    LegacyLdgNormalizationResult& result) {
    if (depth > limits.maximum_tile_depth) {
        reject_once(result, "GDGS_LDG_LIMIT_DEPTH");
        return false;
    }
    ++scan.nodes;
    if (scan.nodes > limits.maximum_nodes) {
        reject_once(result, "GDGS_LDG_LIMIT_NODES");
        return false;
    }
    scan.maximum_depth = std::max(scan.maximum_depth, depth);

    const bool has_children = node.IsObject() && node.HasMember("children");
    const auto allowed = root
        ? std::span<const std::string_view>(allowed_root_fields)
        : has_children
            ? std::span<const std::string_view>(allowed_content_node_fields)
            : std::span<const std::string_view>(allowed_leaf_content_node_fields);
    if (!exact_object_fields(node, allowed)) {
        reject_once(
            result,
            root ? "GDGS_LDG_INVALID_TOP_LEVEL_FIELD"
                 : "GDGS_LDG_INVALID_CHILD");
        return false;
    }

    if (!valid_bounding_volume(node["boundingVolume"])) {
        reject_once(result, "GDGS_LDG_INVALID_BOUNDING_VOLUME");
    }
    if (root && !valid_root_bounding_volume(node["boundingVolume"])) {
        reject_once(result, "GDGS_LDG_INVALID_BOUNDING_VOLUME");
    }
    if (!finite_number(node["geometricError"]) ||
        node["geometricError"].GetDouble() < 0.0) {
        reject_once(result, "GDGS_LDG_INVALID_NODE_GEOMETRIC_ERROR");
    }
    if (!finite_array(node["transform"], 16)) {
        reject_once(result, "GDGS_LDG_INVALID_TRANSFORM");
    }
    if (!node["refine"].IsString()) {
        reject_once(result, "GDGS_LDG_INVALID_REFINE");
    }
    const std::string_view refine = node["refine"].IsString()
        ? std::string_view(
              node["refine"].GetString(),
              node["refine"].GetStringLength())
        : std::string_view();
    if (root) {
        if (refine != "NONE") {
            reject_once(result, "GDGS_LDG_INVALID_REFINE");
        }
    } else if (refine == "NONE") {
        reject_once(result, "GDGS_LDG_NON_ROOT_REFINE_NONE");
    } else if (refine != "REPLACE") {
        reject_once(result, "GDGS_LDG_INVALID_REFINE");
    } else {
        ++scan.replace_count;
    }

    if (!node["content"].IsObject() ||
        node["content"].MemberCount() != 1 ||
        !node["content"].HasMember("uri") ||
        !node["content"]["uri"].IsString()) {
        reject_once(result, "GDGS_LDG_INVALID_CONTENT");
        return false;
    }
    const std::string uri(
        node["content"]["uri"].GetString(),
        node["content"]["uri"].GetStringLength());
    if (root) {
        if (!uri.empty()) {
            reject_once(result, "GDGS_LDG_ROOT_NONE_WITH_CONTENT_UNSUPPORTED");
        }
    } else if (uri.empty()) {
        reject_once(result, "GDGS_LDG_INVALID_CONTENT_URI");
    } else if (uri.size() > limits.maximum_uri_bytes) {
        reject_once(result, "GDGS_LDG_LIMIT_URI_BYTES");
    } else if (!safe_relative_ply_uri(uri)) {
        reject_once(result, "GDGS_LDG_UNSAFE_CONTENT_URI");
    } else if (!scan.unique_uris.insert(uri).second) {
        reject_once(result, "GDGS_LDG_DUPLICATE_CONTENT_URI");
    } else {
        scan.uris.push_back(uri);
    }

    scan.identities.push_back({path, path, uri, depth});
    if (has_children) {
        if (!node["children"].IsArray()) {
            reject_once(result, "GDGS_LDG_INVALID_CHILDREN");
            return false;
        }
        std::size_t index = 0;
        for (const JsonValue& child : node["children"].GetArray()) {
            if (!child.IsObject()) {
                reject_once(result, "GDGS_LDG_INVALID_CHILD");
                return false;
            }
            if (!scan_node(
                    child,
                    path + "/children/" + std::to_string(index),
                    depth + 1,
                    false,
                    limits,
                    scan,
                    result)) {
                return false;
            }
            ++index;
        }
    }
    return result.diagnostics.empty();
}

JsonValue json_string(std::string_view value, JsonAllocator& allocator) {
    JsonValue result;
    result.SetString(
        value.data(),
        static_cast<rapidjson::SizeType>(value.size()),
        allocator);
    return result;
}

JsonValue matrix_json(const SpatialMatrix4d& matrix, JsonAllocator& allocator) {
    JsonValue result(rapidjson::kArrayType);
    for (double value : matrix) {
        result.PushBack(value, allocator);
    }
    return result;
}

JsonValue geodetic_json(
    const SpatialGeodeticPosition& position,
    JsonAllocator& allocator) {
    JsonValue result(rapidjson::kArrayType);
    result.PushBack(position.longitude_degrees, allocator);
    result.PushBack(position.latitude_degrees, allocator);
    result.PushBack(position.ellipsoidal_height_m, allocator);
    return result;
}

JsonValue cartesian_json(
    const SpatialCartesian3d& position,
    JsonAllocator& allocator) {
    JsonValue result(rapidjson::kArrayType);
    result.PushBack(position.x, allocator);
    result.PushBack(position.y, allocator);
    result.PushBack(position.z, allocator);
    return result;
}

void add_rewrite(
    JsonValue& provenance,
    std::vector<LegacyLdgRewrite>& rewrites,
    std::string_view code,
    std::string_view path,
    const JsonValue* from,
    const JsonValue* to,
    JsonAllocator& allocator) {
    JsonValue entry(rapidjson::kObjectType);
    entry.AddMember("code", json_string(code, allocator), allocator);
    entry.AddMember("path", json_string(path, allocator), allocator);
    JsonValue from_copy;
    if (from != nullptr) {
        from_copy.CopyFrom(*from, allocator);
    } else {
        from_copy.SetNull();
    }
    JsonValue to_copy;
    if (to != nullptr) {
        to_copy.CopyFrom(*to, allocator);
    } else {
        to_copy.SetNull();
    }
    entry.AddMember("from", std::move(from_copy), allocator);
    entry.AddMember("to", std::move(to_copy), allocator);
    provenance.PushBack(std::move(entry), allocator);
    rewrites.push_back({std::string(code), std::string(path)});
}

[[nodiscard]] std::optional<LegacyLdgCoordinateEvidence> coordinate_evidence(
    const SpatialGeodeticPosition& source_wgs84,
    const SpatialGeodeticPosition& source_gcj02,
    LegacyLdgCoordinatePolicy policy,
    const LegacyLdgCoordinateProvider* provider,
    LegacyLdgNormalizationResult& result) {
    LegacyLdgCoordinateEvidence evidence;
    evidence.policy = policy;
    evidence.source_wgs84 = source_wgs84;
    evidence.source_gcj02 = source_gcj02;
    evidence.selected_wgs84 = source_wgs84;

    if (policy == LegacyLdgCoordinatePolicy::gcj02) {
        if (provider == nullptr) {
            reject_once(result, "GDGS_LDG_GCJ02_PROVIDER_REQUIRED");
            return std::nullopt;
        }
        // The entry contract records that no production GCJ02 provider has
        // been approved. A caller-provided descriptor cannot approve itself;
        // a future provider must be admitted by a separately frozen record.
        reject_once(result, "GDGS_LDG_GCJ02_PROVIDER_NOT_APPROVED");
        return std::nullopt;
    }

    SpatialGeoreference georeference(1, 2, "/legacy_ldg");
    if (georeference.configure_wgs84_origin(evidence.selected_wgs84) !=
        SpatialGeoreferenceResult::accepted) {
        reject_once(result, "GDGS_LDG_INVALID_WGS84_CENTER");
        return std::nullopt;
    }
    const SpatialGeoreferenceSnapshot snapshot = georeference.snapshot();
    evidence.ecef_origin_m = snapshot.origin_ecef_m;
    evidence.enu_to_ecef = snapshot.enu_to_ecef;
    evidence.ecef_to_godot_local = snapshot.ecef_to_rebased_local;
    evidence.enu_to_godot_local = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 0.0, -1.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    return evidence;
}

[[nodiscard]] std::string sha256(std::span<const std::byte> bytes) {
    const char* first = reinterpret_cast<const char*>(bytes.data());
    return picosha2::hash256_hex_string(first, first + bytes.size());
}

[[nodiscard]] std::string serialize_json(const rapidjson::Document& document) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    document.Accept(writer);
    return {buffer.GetString(), buffer.GetSize()};
}

[[nodiscard]] LegacyLdgLimits sanitize_limits(
    LegacyLdgLimits requested) noexcept {
    requested.maximum_json_bytes =
        std::min(requested.maximum_json_bytes, locked_maximum_json_bytes);
    requested.maximum_nodes =
        std::min(requested.maximum_nodes, locked_maximum_nodes);
    requested.maximum_tile_depth =
        std::min(requested.maximum_tile_depth, locked_maximum_tile_depth);
    requested.maximum_uri_bytes =
        std::min(requested.maximum_uri_bytes, locked_maximum_uri_bytes);
    requested.maximum_content_uris = std::min(
        requested.maximum_content_uris,
        legacy_ldg_locked_content_uri_count);
    return requested;
}

} // namespace

LegacyLdgTilesetNormalizer::LegacyLdgTilesetNormalizer(LegacyLdgLimits limits)
    : limits_(sanitize_limits(limits)) {}

LegacyLdgNormalizationResult LegacyLdgTilesetNormalizer::normalize(
    std::span<const std::byte> source_json,
    LegacyLdgMode mode,
    LegacyLdgCoordinatePolicy coordinate_policy,
    const LegacyLdgCoordinateProvider* provider) const {
    LegacyLdgNormalizationResult result;
    result.mode = mode;
    result.provenance.mode = std::string(legacy_ldg_mode_name(mode));
    result.provenance.coordinate_policy = std::string(
        legacy_ldg_coordinate_policy_name(coordinate_policy));
    if (provider != nullptr) {
        result.provenance.provider_id =
            provider->id.empty() ? "unidentified" : provider->id;
        result.provenance.provider_version =
            provider->version.empty() ? "unidentified" : provider->version;
        result.provenance.provider_license =
            provider->license.empty() ? "unidentified" : provider->license;
    }
    result.stats.json_bytes = source_json.size();
    result.stats.content_body_reads = 0;
    result.stats.converter_invocations = 0;

    if (source_json.empty()) {
        reject(result, "GDGS_LDG_INVALID_JSON");
        return result;
    }
    if (source_json.size() > limits_.maximum_json_bytes) {
        reject(result, "GDGS_LDG_LIMIT_JSON_BYTES");
        return result;
    }
    result.source_sha256 = sha256(source_json);
    result.provenance.source_manifest_sha256 = result.source_sha256;
    result.provenance.source_hash_status = "computed";

    rapidjson::MemoryStream stream(
        reinterpret_cast<const char*>(source_json.data()),
        source_json.size());
    rapidjson::Reader reader;
    JsonLimitHandler handler(
        limits_.maximum_tile_depth * 2U + maximum_json_nesting_overhead,
        limits_.maximum_nodes * maximum_json_values_per_tile);
    constexpr unsigned reader_flags =
        rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag;
    if (!reader.Parse<reader_flags>(stream, handler)) {
        reject(
            result,
            handler.depth_limit_hit()
                ? "GDGS_LDG_LIMIT_DEPTH"
                : handler.value_limit_hit()
                    ? "GDGS_LDG_LIMIT_NODES"
                    : "GDGS_LDG_INVALID_JSON");
        result.stats.json_values = handler.values();
        return result;
    }
    result.stats.json_values = handler.values();
    rapidjson::Document document;
    constexpr unsigned document_flags = rapidjson::kParseValidateEncodingFlag;
    document.Parse<document_flags>(
        reinterpret_cast<const char*>(source_json.data()),
        source_json.size());
    if (document.HasParseError() || !document.IsObject()) {
        reject(result, "GDGS_LDG_INVALID_JSON");
        return result;
    }
    if (!exact_object_fields(document, allowed_top_level_fields) ||
        !document.HasMember("root") || !document["root"].IsObject()) {
        reject(
            result,
            document.HasMember("root")
                ? "GDGS_LDG_INVALID_TOP_LEVEL_FIELD"
                : "GDGS_LDG_MISSING_ROOT");
        return result;
    }

    if (mode == LegacyLdgMode::strict) {
        result.primary_diagnostic = "GDGS_LDG_PROFILE_REQUIRED";
        result.diagnostics = {
            "GDGS_LDG_PROFILE_REQUIRED",
            "GDGS_LDG_STRICT_MISSING_ASSET",
            "GDGS_LDG_STRICT_MISSING_GEOMETRIC_ERROR",
            "GDGS_LDG_STRICT_INVALID_REFINE_NONE",
        };
        return result;
    }

    JsonValue& root = document["root"];
    if (!only_allowed_object_fields(root, allowed_root_fields)) {
        reject(result, "GDGS_LDG_INVALID_TOP_LEVEL_FIELD");
        return result;
    }
    if (!root.HasMember("enuCenterForWGS84") ||
        !valid_geodetic_array(root["enuCenterForWGS84"])) {
        reject(result, "GDGS_LDG_INVALID_WGS84_CENTER");
        return result;
    }
    if (!root.HasMember("enuCenterForGCJ02") ||
        !valid_geodetic_array(root["enuCenterForGCJ02"])) {
        reject(result, "GDGS_LDG_INVALID_GCJ02_CENTER");
        return result;
    }
    if (!root.HasMember("bounds") || !valid_bounds(root["bounds"])) {
        reject(result, "GDGS_LDG_INVALID_BOUNDS");
        return result;
    }

    ScanState scan;
    const bool scan_accepted = scan_node(
            root,
            "/root",
            0,
            true,
            limits_,
            scan,
            result);
    result.stats.node_count = scan.nodes;
    result.stats.maximum_tile_depth = scan.maximum_depth;
    result.stats.content_uri_count = scan.uris.size();
    result.stats.descendant_replace_count = scan.replace_count;
    result.content_uris = scan.uris;
    result.node_identities = scan.identities;
    if (!scan_accepted) {
        return result;
    }

    if (scan.uris.size() > limits_.maximum_content_uris ||
        scan.uris.size() != legacy_ldg_locked_content_uri_count) {
        reject(result, "GDGS_LDG_LIMIT_URI_COUNT");
        return result;
    }
    if (scan.nodes != legacy_ldg_locked_node_count) {
        reject(result, "GDGS_LDG_LIMIT_NODES");
        return result;
    }
    if (scan.replace_count != legacy_ldg_locked_content_uri_count ||
        !finite_number(root["geometricError"]) ||
        root["geometricError"].GetDouble() != locked_root_geometric_error) {
        reject(result, "GDGS_LDG_INVALID_NODE_GEOMETRIC_ERROR");
        return result;
    }

    const SpatialGeodeticPosition source_wgs84 =
        geodetic_from_json(root["enuCenterForWGS84"]);
    const SpatialGeodeticPosition source_gcj02 =
        geodetic_from_json(root["enuCenterForGCJ02"]);
    std::optional<LegacyLdgCoordinateEvidence> coordinate =
        coordinate_evidence(
            source_wgs84,
            source_gcj02,
            coordinate_policy,
            provider,
            result);
    if (!coordinate) {
        return result;
    }
    result.coordinate = *coordinate;
    result.provenance.provider_id = result.coordinate.provider_id;
    result.provenance.provider_version = result.coordinate.provider_version;
    result.provenance.provider_license = result.coordinate.provider_license;

    JsonAllocator& allocator = document.GetAllocator();
    JsonValue provenance(rapidjson::kArrayType);

    JsonValue asset(rapidjson::kObjectType);
    asset.AddMember("version", json_string("1.1", allocator), allocator);
    add_rewrite(
        provenance,
        result.rewrites,
        "GDGS_LDG_ADD_ASSET",
        "/asset",
        nullptr,
        &asset,
        allocator);

    JsonValue promoted_error;
    promoted_error.CopyFrom(root["geometricError"], allocator);
    add_rewrite(
        provenance,
        result.rewrites,
        "GDGS_LDG_PROMOTE_GEOMETRIC_ERROR",
        "/geometricError",
        nullptr,
        &promoted_error,
        allocator);

    JsonValue root_content;
    root_content.CopyFrom(root["content"], allocator);
    add_rewrite(
        provenance,
        result.rewrites,
        "GDGS_LDG_REMOVE_EMPTY_CONTENT",
        "/root/content",
        &root_content,
        nullptr,
        allocator);
    root.RemoveMember("content");

    JsonValue previous_refine;
    previous_refine.CopyFrom(root["refine"], allocator);
    JsonValue add_refine = json_string("ADD", allocator);
    add_rewrite(
        provenance,
        result.rewrites,
        "GDGS_LDG_MAP_CONTENTLESS_ROOT_NONE_TO_ADD",
        "/root/refine",
        &previous_refine,
        &add_refine,
        allocator);
    root["refine"].SetString("ADD", allocator);

    JsonValue private_metadata(rapidjson::kObjectType);
    private_metadata.AddMember(
        "enuCenterForWGS84",
        geodetic_json(source_wgs84, allocator),
        allocator);
    private_metadata.AddMember(
        "enuCenterForGCJ02",
        geodetic_json(source_gcj02, allocator),
        allocator);
    JsonValue bounds;
    bounds.CopyFrom(root["bounds"], allocator);
    private_metadata.AddMember("bounds", std::move(bounds), allocator);
    JsonValue private_metadata_copy;
    private_metadata_copy.CopyFrom(private_metadata, allocator);
    JsonValue private_target =
        json_string("/extras/gdgsLegacyLdg", allocator);
    add_rewrite(
        provenance,
        result.rewrites,
        "GDGS_LDG_MOVE_PRIVATE_ROOT_METADATA",
        "/root",
        &private_metadata_copy,
        &private_target,
        allocator);
    root.RemoveMember("enuCenterForWGS84");
    root.RemoveMember("enuCenterForGCJ02");
    root.RemoveMember("bounds");

    SpatialMatrix4d source_transform{};
    for (std::size_t index = 0; index < source_transform.size(); ++index) {
        source_transform[index] =
            root["transform"][static_cast<rapidjson::SizeType>(index)].GetDouble();
    }
    const SpatialMatrix4d normalized_transform = spatial_multiply_matrix4d(
        result.coordinate.enu_to_ecef,
        source_transform);
    JsonValue old_transform;
    old_transform.CopyFrom(root["transform"], allocator);
    JsonValue new_transform = matrix_json(normalized_transform, allocator);
    add_rewrite(
        provenance,
        result.rewrites,
        "GDGS_LDG_REPLACE_ROOT_TRANSFORM_WITH_ENU_TO_ECEF",
        "/root/transform",
        &old_transform,
        &new_transform,
        allocator);
    root["transform"] = std::move(new_transform);

    private_metadata.AddMember(
        "source_format",
        json_string("legacy_ldg", allocator),
        allocator);
    private_metadata.AddMember(
        "source_profile",
        json_string(legacy_ldg_source_profile, allocator),
        allocator);
    private_metadata.AddMember(
        "normalizer_profile",
        json_string(legacy_ldg_normalizer_profile, allocator),
        allocator);
    private_metadata.AddMember(
        "bridge_profile",
        json_string(legacy_ldg_bridge_profile, allocator),
        allocator);
    private_metadata.AddMember(
        "dg3_decision_id",
        json_string(legacy_ldg_dg3_decision_id, allocator),
        allocator);
    private_metadata.AddMember(
        "dg3_record_sha256",
        json_string(legacy_ldg_dg3_record_sha256, allocator),
        allocator);
    private_metadata.AddMember(
        "source_manifest_sha256",
        json_string(result.source_sha256, allocator),
        allocator);
    private_metadata.AddMember(
        "coordinate_policy",
        json_string(
            legacy_ldg_coordinate_policy_name(coordinate_policy),
            allocator),
        allocator);
    private_metadata.AddMember(
        "coordinate_provider_id",
        json_string(result.coordinate.provider_id, allocator),
        allocator);
    private_metadata.AddMember(
        "coordinate_provider_version",
        json_string(result.coordinate.provider_version, allocator),
        allocator);
    private_metadata.AddMember(
        "coordinate_provider_license",
        json_string(result.coordinate.provider_license, allocator),
        allocator);
    private_metadata.AddMember(
        "ecef_origin_m",
        cartesian_json(result.coordinate.ecef_origin_m, allocator),
        allocator);
    private_metadata.AddMember(
        "enu_to_ecef_column_major",
        matrix_json(result.coordinate.enu_to_ecef, allocator),
        allocator);
    private_metadata.AddMember(
        "ecef_to_godot_local_column_major",
        matrix_json(result.coordinate.ecef_to_godot_local, allocator),
        allocator);
    private_metadata.AddMember(
        "enu_to_godot_local_column_major",
        matrix_json(result.coordinate.enu_to_godot_local, allocator),
        allocator);
    private_metadata.AddMember(
        "godot_axes",
        json_string("X=east,Y=up,Z=-north", allocator),
        allocator);
    private_metadata.AddMember(
        "handedness",
        json_string("right", allocator),
        allocator);
    private_metadata.AddMember(
        "units",
        json_string("meters", allocator),
        allocator);
    private_metadata.AddMember(
        "matrix_order",
        json_string("column-major", allocator),
        allocator);
    private_metadata.AddMember(
        "transform_composition",
        json_string(
            "ENU_TO_ECEF * SOURCE_ROOT_TRANSFORM",
            allocator),
        allocator);

    JsonValue identities(rapidjson::kArrayType);
    for (const LegacyLdgNodeIdentity& identity : result.node_identities) {
        JsonValue entry(rapidjson::kObjectType);
        entry.AddMember(
            "source_id",
            json_string(identity.source_id, allocator),
            allocator);
        entry.AddMember(
            "normalized_id",
            json_string(identity.normalized_id, allocator),
            allocator);
        entry.AddMember(
            "content_uri",
            json_string(identity.content_uri, allocator),
            allocator);
        entry.AddMember(
            "depth",
            static_cast<std::uint64_t>(identity.depth),
            allocator);
        identities.PushBack(std::move(entry), allocator);
    }
    private_metadata.AddMember(
        "node_identities",
        std::move(identities),
        allocator);
    private_metadata.AddMember(
        "provenance",
        std::move(provenance),
        allocator);
    // Adding members to the top-level object may reallocate its member array
    // and invalidate the cached `root` reference. Keep every root mutation
    // above this point, then append the three synthetic top-level members.
    document.AddMember("asset", std::move(asset), allocator);
    document.AddMember(
        "geometricError",
        std::move(promoted_error),
        allocator);
    JsonValue extras(rapidjson::kObjectType);
    extras.AddMember(
        "gdgsLegacyLdg",
        std::move(private_metadata),
        allocator);
    document.AddMember("extras", std::move(extras), allocator);

    result.normalized_json = serialize_json(document);
    result.accepted = true;
    result.primary_diagnostic = "GDGS_LDG_COMPAT_ACCEPTED";
    result.diagnostics.clear();
    return result;
}

const LegacyLdgLimits& LegacyLdgTilesetNormalizer::limits() const noexcept {
    return limits_;
}

std::string_view legacy_ldg_mode_name(LegacyLdgMode mode) noexcept {
    return mode == LegacyLdgMode::strict ? "strict" : "compat";
}

std::string_view legacy_ldg_coordinate_policy_name(
    LegacyLdgCoordinatePolicy policy) noexcept {
    return policy == LegacyLdgCoordinatePolicy::wgs84 ? "WGS84" : "GCJ02";
}

} // namespace gdspatial::gaussian
