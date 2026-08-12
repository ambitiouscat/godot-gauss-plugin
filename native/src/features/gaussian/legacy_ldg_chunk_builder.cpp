#include <gdspatial/gaussian/legacy_ldg_chunk_builder.h>
#include <gdspatial/gaussian/hierarchical_gaussian_sidecar.h>

#include <picosha2.h>
#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace gdspatial::gaussian {
namespace {

constexpr auto& source_properties = hierarchical_chunk_source_properties;
constexpr auto& lod_fractions = hierarchical_chunk_lod_fractions;
constexpr auto& lod_names = hierarchical_chunk_lod_names;
constexpr std::uint64_t source_record_bytes =
    hierarchical_chunk_source_record_bytes;
constexpr std::uint64_t compact_record_bytes =
    hierarchical_chunk_payload_record_bytes;
constexpr std::uint64_t maximum_header_bytes = 1ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t morton_bits = 21;

struct SourceRecord final {
    std::array<float, 17> values{};
};

struct ParsedPly final {
    std::vector<std::byte> source_bytes;
    std::vector<SourceRecord> records;
    std::uint64_t header_bytes = 0;
    std::string sha256;
};

struct LodArtifact final {
    std::uint32_t index = 0;
    double fraction = 0.0;
    std::uint64_t count = 0;
    std::uint64_t delta_count = 0;
    double object_error = 0.0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::string sha256;
    bool protected_level = false;
};

struct ChunkArtifact final {
    std::uint32_t id = 0;
    std::uint64_t count = 0;
    std::array<double, 3> source_center{};
    std::array<double, 3> aabb_min{};
    std::array<double, 3> aabb_max{};
    std::array<double, 3> world_aabb_min{};
    std::array<double, 3> world_aabb_max{};
    double density = 0.0;
    std::vector<LodArtifact> lods;
};

struct ContentArtifact final {
    std::string source_relative_uri;
    std::string payload_relative_uri;
    std::uint64_t source_bytes = 0;
    std::uint64_t header_bytes = 0;
    std::uint64_t point_count = 0;
    std::string source_sha256;
    std::uint64_t payload_bytes = 0;
    std::string payload_sha256;
    std::string payload_artifact_id;
    std::vector<ChunkArtifact> chunks;
};

[[nodiscard]] LegacyLdgChunkBuildResult reject(std::string diagnostic) {
    LegacyLdgChunkBuildResult result;
    result.diagnostic = std::move(diagnostic);
    return result;
}

[[nodiscard]] LegacyLdgChunkVerifyResult verify_reject(
    std::string diagnostic) {
    LegacyLdgChunkVerifyResult result;
    result.diagnostic = std::move(diagnostic);
    return result;
}

[[nodiscard]] bool checked_multiply(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (left != 0 && right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

[[nodiscard]] bool checked_add(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

[[nodiscard]] std::string sha256(std::span<const std::byte> bytes) {
    const char* first = reinterpret_cast<const char*>(bytes.data());
    return picosha2::hash256_hex_string(first, first + bytes.size());
}

[[nodiscard]] std::optional<std::vector<std::byte>> read_file(
    const std::filesystem::path& path,
    std::uint64_t maximum_bytes,
    std::string& diagnostic) {
    std::error_code error;
    const std::uint64_t size = std::filesystem::file_size(path, error);
    if (error || size == 0 || size > maximum_bytes ||
        size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        diagnostic = "GDGS_V4_SOURCE_SIZE_INVALID";
        return std::nullopt;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        diagnostic = "GDGS_V4_SOURCE_OPEN_FAILED";
        return std::nullopt;
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    stream.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    if (!stream || static_cast<std::uint64_t>(stream.gcount()) != size) {
        diagnostic = "GDGS_V4_SOURCE_READ_FAILED";
        return std::nullopt;
    }
    return bytes;
}

[[nodiscard]] float read_float_le(const std::byte* source) noexcept {
    const std::uint32_t bits =
        static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(source[0])) |
        (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(source[1])) << 8U) |
        (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(source[2])) << 16U) |
        (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(source[3])) << 24U);
    return std::bit_cast<float>(bits);
}

void append_float_le(std::vector<std::byte>& destination, float value) {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    destination.push_back(static_cast<std::byte>(bits & 0xffU));
    destination.push_back(static_cast<std::byte>((bits >> 8U) & 0xffU));
    destination.push_back(static_cast<std::byte>((bits >> 16U) & 0xffU));
    destination.push_back(static_cast<std::byte>((bits >> 24U) & 0xffU));
}

[[nodiscard]] std::optional<std::uint64_t> parse_u64(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::uint64_t result = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return std::nullopt;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(character - '0');
        if (result > (std::numeric_limits<std::uint64_t>::max() - digit) / 10ULL) {
            return std::nullopt;
        }
        result = result * 10ULL + digit;
    }
    return result;
}

struct ParsedPlyHeader final {
    std::uint64_t header_bytes = 0;
    std::uint64_t point_count = 0;
};

[[nodiscard]] std::optional<ParsedPlyHeader> parse_ply_header(
    std::span<const std::byte> source_prefix,
    std::uint64_t source_bytes,
    const LegacyLdgChunkBuildOptions& options,
    std::string& diagnostic) {
    const std::string_view text(
        reinterpret_cast<const char*>(source_prefix.data()),
        source_prefix.size());
    std::size_t header_bytes = 0;
    std::size_t line_start = 0;
    while (line_start < text.size()) {
        const std::size_t newline = text.find('\n', line_start);
        if (newline == std::string_view::npos) {
            break;
        }
        std::string_view candidate =
            text.substr(line_start, newline - line_start);
        if (!candidate.empty() && candidate.back() == '\r') {
            candidate.remove_suffix(1);
        }
        if (candidate == "end_header") {
            header_bytes = newline + 1;
            break;
        }
        line_start = newline + 1;
    }
    if (header_bytes == 0) {
        diagnostic = "GDGS_V4_PLY_HEADER_MISSING";
        return std::nullopt;
    }
    std::istringstream lines(std::string(text.substr(0, header_bytes)));
    std::string line;
    bool saw_ply = false;
    bool saw_format = false;
    bool saw_end_header = false;
    bool in_vertex = false;
    std::optional<std::uint64_t> point_count;
    std::vector<std::string> properties;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!saw_ply) {
            if (line != "ply") {
                diagnostic = "GDGS_V4_PLY_MAGIC_INVALID";
                return std::nullopt;
            }
            saw_ply = true;
            continue;
        }
        if (line == "format binary_little_endian 1.0") {
            if (saw_format) {
                diagnostic = "GDGS_V4_PLY_FORMAT_DUPLICATE";
                return std::nullopt;
            }
            saw_format = true;
        } else if (line.starts_with("element ")) {
            std::istringstream fields(line);
            std::string keyword;
            std::string name;
            std::string count;
            std::string trailing;
            fields >> keyword >> name >> count;
            if (keyword != "element" || name.empty() || count.empty() ||
                (fields >> trailing)) {
                diagnostic = "GDGS_V4_PLY_ELEMENT_SYNTAX_INVALID";
                return std::nullopt;
            }
            in_vertex = name == "vertex";
            if (in_vertex) {
                if (point_count) {
                    diagnostic = "GDGS_V4_PLY_VERTEX_DUPLICATE";
                    return std::nullopt;
                }
                point_count = parse_u64(count);
            } else {
                diagnostic = "GDGS_V4_PLY_ELEMENT_UNSUPPORTED";
                return std::nullopt;
            }
        } else if (line.starts_with("property ")) {
            if (!in_vertex) {
                diagnostic = "GDGS_V4_PLY_PROPERTY_SCOPE_INVALID";
                return std::nullopt;
            }
            std::istringstream fields(line);
            std::string keyword;
            std::string type;
            std::string name;
            std::string trailing;
            fields >> keyword >> type >> name;
            if (type != "float" || name.empty() || (fields >> trailing)) {
                diagnostic = "GDGS_V4_PLY_PROPERTY_TYPE_INVALID";
                return std::nullopt;
            }
            properties.push_back(std::move(name));
        } else if (line == "end_header") {
            saw_end_header = true;
            break;
        } else if (!line.empty() && !line.starts_with("comment ") &&
                   !line.starts_with("obj_info ")) {
            diagnostic = "GDGS_V4_PLY_HEADER_DIRECTIVE_INVALID";
            return std::nullopt;
        }
    }
    if (!saw_format || !saw_end_header || !point_count || *point_count == 0 ||
        *point_count > options.maximum_source_points_per_content ||
        properties.size() != source_properties.size()) {
        diagnostic = "GDGS_V4_PLY_SCHEMA_INVALID";
        return std::nullopt;
    }
    for (std::size_t index = 0; index < source_properties.size(); ++index) {
        if (properties[index] != source_properties[index]) {
            diagnostic = "GDGS_V4_PLY_PROPERTY_ORDER_INVALID";
            return std::nullopt;
        }
    }
    std::uint64_t payload_bytes = 0;
    std::uint64_t expected_bytes = 0;
    if (!checked_multiply(*point_count, source_record_bytes, payload_bytes) ||
        !checked_add(header_bytes, payload_bytes, expected_bytes) ||
        expected_bytes != source_bytes) {
        diagnostic = "GDGS_V4_PLY_SIZE_INVALID";
        return std::nullopt;
    }
    return ParsedPlyHeader{
        static_cast<std::uint64_t>(header_bytes),
        *point_count,
    };
}

[[nodiscard]] std::optional<ParsedPly> parse_ply(
    std::vector<std::byte> source,
    const LegacyLdgChunkBuildOptions& options,
    std::string& diagnostic) {
    const std::size_t prefix_bytes = std::min<std::size_t>(
        source.size(), maximum_header_bytes);
    const std::optional<ParsedPlyHeader> header = parse_ply_header(
        std::span<const std::byte>(source.data(), prefix_bytes),
        source.size(),
        options,
        diagnostic);
    if (!header) {
        return std::nullopt;
    }
    ParsedPly result;
    result.header_bytes = header->header_bytes;
    result.sha256 = sha256(source);
    result.records.resize(static_cast<std::size_t>(header->point_count));
    const std::byte* cursor = source.data() + header->header_bytes;
    for (SourceRecord& record : result.records) {
        for (float& value : record.values) {
            value = read_float_le(cursor);
            cursor += sizeof(float);
            if (!std::isfinite(value)) {
                diagnostic = "GDGS_V4_PLY_NON_FINITE";
                return std::nullopt;
            }
        }
        const double quaternion_norm_squared =
            static_cast<double>(record.values[13]) * record.values[13] +
            static_cast<double>(record.values[14]) * record.values[14] +
            static_cast<double>(record.values[15]) * record.values[15] +
            static_cast<double>(record.values[16]) * record.values[16];
        if (!std::isfinite(quaternion_norm_squared) ||
            quaternion_norm_squared <= 1.0e-24) {
            diagnostic = "GDGS_V4_PLY_ROTATION_ZERO";
            return std::nullopt;
        }
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const float activated_scale =
                std::exp(record.values[10 + axis]);
            if (!std::isfinite(activated_scale) ||
                activated_scale <= 0.0F) {
                diagnostic = "GDGS_V4_SCALE_ACTIVATION_INVALID";
                return std::nullopt;
            }
        }
    }
    result.source_bytes = std::move(source);
    return result;
}

struct PlyFilePreflight final {
    std::uint64_t source_bytes = 0;
    std::uint64_t point_count = 0;
    std::uint64_t chunk_count = 0;
    std::uint64_t payload_bytes = 0;
};

[[nodiscard]] std::optional<PlyFilePreflight> preflight_ply_file(
    const std::filesystem::path& path,
    const LegacyLdgChunkBuildOptions& options,
    std::string& diagnostic) {
    std::error_code error;
    const std::uint64_t source_bytes =
        std::filesystem::file_size(path, error);
    if (error) {
        diagnostic = "GDGS_V4_SOURCE_SIZE_FAILED";
        return std::nullopt;
    }
    if (source_bytes == 0 ||
        source_bytes > options.maximum_source_bytes_per_content) {
        diagnostic = "GDGS_V4_SOURCE_SIZE_LIMIT";
        return std::nullopt;
    }
    const std::uint64_t prefix_length = std::min<std::uint64_t>(
        source_bytes, maximum_header_bytes);
    std::vector<std::byte> prefix(static_cast<std::size_t>(prefix_length));
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        diagnostic = "GDGS_V4_SOURCE_OPEN_FAILED";
        return std::nullopt;
    }
    stream.read(
        reinterpret_cast<char*>(prefix.data()),
        static_cast<std::streamsize>(prefix.size()));
    if (stream.gcount() != static_cast<std::streamsize>(prefix.size())) {
        diagnostic = "GDGS_V4_SOURCE_HEADER_READ_FAILED";
        return std::nullopt;
    }
    const std::optional<ParsedPlyHeader> header = parse_ply_header(
        prefix,
        source_bytes,
        options,
        diagnostic);
    if (!header) {
        return std::nullopt;
    }
    PlyFilePreflight result;
    result.source_bytes = source_bytes;
    result.point_count = header->point_count;
    result.chunk_count =
        (result.point_count + options.maximum_source_splats_per_chunk - 1ULL) /
        options.maximum_source_splats_per_chunk;
    if (result.chunk_count == 0 ||
        result.chunk_count > options.maximum_chunks_per_content ||
        !checked_multiply(
            result.point_count,
            compact_record_bytes,
            result.payload_bytes) ||
        result.payload_bytes > options.maximum_payload_bytes_per_content) {
        diagnostic = "GDGS_V4_PREFLIGHT_LIMIT_EXCEEDED";
        return std::nullopt;
    }
    return result;
}

[[nodiscard]] bool path_is_within(
    const std::filesystem::path& root,
    const std::filesystem::path& candidate) {
    auto root_part = root.begin();
    auto candidate_part = candidate.begin();
    for (; root_part != root.end(); ++root_part, ++candidate_part) {
        if (candidate_part == candidate.end() || *root_part != *candidate_part) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::optional<std::string> normalize_relative_uri(
    std::string_view uri,
    std::string& diagnostic) {
    if (uri.empty() || uri.size() > 1024 || uri.front() == '/' ||
        uri.front() == '\\' || uri.find('\\') != std::string_view::npos ||
        uri.find('?') != std::string_view::npos ||
        uri.find('#') != std::string_view::npos ||
        uri.find(':') != std::string_view::npos ||
        uri.find('%') != std::string_view::npos) {
        diagnostic = "GDGS_V4_URI_INVALID";
        return std::nullopt;
    }
    std::filesystem::path normalized;
    std::size_t start = 0;
    while (start <= uri.size()) {
        const std::size_t end = uri.find('/', start);
        const std::string_view component = uri.substr(
            start,
            end == std::string_view::npos ? uri.size() - start : end - start);
        if (component.empty() || component == "." || component == "..") {
            diagnostic = "GDGS_V4_URI_TRAVERSAL";
            return std::nullopt;
        }
        for (const unsigned char character : component) {
            if (character < 0x20U || character == 0x7fU) {
                diagnostic = "GDGS_V4_URI_CONTROL_CHARACTER";
                return std::nullopt;
            }
        }
        normalized /= std::filesystem::path(std::string(component));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    if (normalized.extension() != ".ply") {
        diagnostic = "GDGS_V4_URI_EXTENSION_INVALID";
        return std::nullopt;
    }
    return normalized.generic_string();
}

[[nodiscard]] std::string filesystem_identity(std::string_view uri) {
    std::string result(uri);
    for (char& character : result) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return result;
}

[[nodiscard]] bool collect_content_uris(
    const rapidjson::Value& node,
    std::vector<std::string>& uris,
    std::uint32_t maximum_content_entries,
    std::string& diagnostic) {
    if (!node.IsObject()) {
        diagnostic = "GDGS_V4_TILESET_NODE_INVALID";
        return false;
    }
    if (node.HasMember("content")) {
        const rapidjson::Value& content = node["content"];
        if (!content.IsObject()) {
            diagnostic = "GDGS_V4_TILESET_CONTENT_INVALID";
            return false;
        }
        const rapidjson::Value* uri = nullptr;
        if (content.HasMember("uri")) {
            uri = &content["uri"];
        } else if (content.HasMember("url")) {
            uri = &content["url"];
        }
        if (uri == nullptr || !uri->IsString()) {
            diagnostic = "GDGS_V4_TILESET_CONTENT_URI_MISSING";
            return false;
        }
        // The controlled Legacy tileset carries one root placeholder with an
        // explicitly empty URI. It owns no content ticket or source bytes and
        // is therefore equivalent to an absent content member for artifact
        // discovery; non-empty descendants remain strict.
        if (uri->GetStringLength() == 0) {
            uri = nullptr;
        }
        if (uri == nullptr) {
            // Continue with children below.
        } else {
        if (uris.size() >= maximum_content_entries) {
            diagnostic = "GDGS_V4_CONTENT_COUNT_EXCEEDED";
            return false;
        }
        uris.emplace_back(uri->GetString(), uri->GetStringLength());
        }
    }
    if (node.HasMember("children")) {
        const rapidjson::Value& children = node["children"];
        if (!children.IsArray()) {
            diagnostic = "GDGS_V4_TILESET_CHILDREN_INVALID";
            return false;
        }
        for (const rapidjson::Value& child : children.GetArray()) {
            if (!collect_content_uris(
                    child, uris, maximum_content_entries, diagnostic)) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool valid_document_reference(std::string_view uri) noexcept {
    if (uri.empty() || uri.size() > 1024 || uri.front() == '/' ||
        uri.front() == '\\' || uri.find('\\') != std::string_view::npos ||
        uri.find('?') != std::string_view::npos ||
        uri.find('#') != std::string_view::npos ||
        uri.find(':') != std::string_view::npos ||
        uri.find('%') != std::string_view::npos) {
        return false;
    }
    for (const unsigned char character : uri) {
        if (character < 0x20U || character == 0x7fU) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool collect_tileset_document(
    const std::filesystem::path& document_path,
    const std::filesystem::path& source_root,
    const LegacyLdgChunkBuildOptions& options,
    std::set<std::filesystem::path>& visited_documents,
    std::vector<std::string>& content_uris,
    const std::vector<std::byte>* supplied_bytes,
    std::string& diagnostic) {
    std::error_code error;
    const std::filesystem::path canonical_document =
        std::filesystem::weakly_canonical(document_path, error);
    if (error || !path_is_within(source_root, canonical_document) ||
        canonical_document.extension() != ".json") {
        diagnostic = "GDGS_V4_TILESET_DOCUMENT_ESCAPE";
        return false;
    }
    if (visited_documents.size() >= options.maximum_content_entries) {
        diagnostic = "GDGS_V4_TILESET_DOCUMENT_LIMIT";
        return false;
    }
    if (!visited_documents.insert(canonical_document).second) {
        diagnostic = "GDGS_V4_TILESET_DOCUMENT_CYCLE";
        return false;
    }
    std::optional<std::vector<std::byte>> owned_bytes;
    const std::vector<std::byte>* bytes = supplied_bytes;
    if (bytes == nullptr) {
        owned_bytes = read_file(
            canonical_document,
            options.maximum_tileset_json_bytes,
            diagnostic);
        if (!owned_bytes) {
            return false;
        }
        bytes = &*owned_bytes;
    }
    rapidjson::Document document;
    document.Parse<rapidjson::kParseValidateEncodingFlag>(
        reinterpret_cast<const char*>(bytes->data()), bytes->size());
    if (document.HasParseError() || !document.IsObject() ||
        !document.HasMember("root") || !document["root"].IsObject()) {
        diagnostic = "GDGS_V4_TILESET_JSON_INVALID:" +
            canonical_document.filename().generic_string();
        if (document.HasParseError()) {
            diagnostic += ":";
            diagnostic += rapidjson::GetParseError_En(document.GetParseError());
        }
        return false;
    }
    std::vector<std::string> references;
    if (!collect_content_uris(
            document["root"], references, options.maximum_content_entries, diagnostic)) {
        return false;
    }
    for (const std::string& reference : references) {
        if (!valid_document_reference(reference)) {
            diagnostic = "GDGS_V4_URI_INVALID";
            return false;
        }
        const std::filesystem::path resolved = std::filesystem::weakly_canonical(
            canonical_document.parent_path() / std::filesystem::path(reference), error);
        if (error || !path_is_within(source_root, resolved)) {
            diagnostic = "GDGS_V4_URI_TRAVERSAL";
            return false;
        }
        if (resolved.extension() == ".json") {
            if (!collect_tileset_document(
                    resolved,
                    source_root,
                    options,
                    visited_documents,
                    content_uris,
                    nullptr,
                    diagnostic)) {
                return false;
            }
            continue;
        }
        if (resolved.extension() != ".ply" ||
            content_uris.size() >= options.maximum_content_entries) {
            diagnostic = resolved.extension() != ".ply"
                ? "GDGS_V4_URI_EXTENSION_INVALID"
                : "GDGS_V4_CONTENT_COUNT_EXCEEDED";
            return false;
        }
        const std::filesystem::path relative =
            resolved.lexically_relative(source_root);
        if (relative.empty()) {
            diagnostic = "GDGS_V4_URI_TRAVERSAL";
            return false;
        }
        content_uris.push_back(relative.generic_string());
    }
    return true;
}

[[nodiscard]] std::uint64_t morton_code(
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t z) noexcept {
    std::uint64_t result = 0;
    for (std::uint32_t bit = 0; bit < morton_bits; ++bit) {
        const std::uint32_t shift = 3U * bit;
        result |= static_cast<std::uint64_t>((x >> bit) & 1U) << shift;
        result |= static_cast<std::uint64_t>((y >> bit) & 1U) << (shift + 1U);
        result |= static_cast<std::uint64_t>((z >> bit) & 1U) << (shift + 2U);
    }
    return result;
}

[[nodiscard]] std::uint32_t round_to_nearest_even_u32(
    double value,
    double maximum) noexcept {
    const double clamped = std::clamp(value, 0.0, maximum);
    const double lower = std::floor(clamped);
    const double fraction = clamped - lower;
    double rounded = lower;
    if (fraction > 0.5 ||
        (fraction == 0.5 &&
         std::fmod(lower, 2.0) != 0.0)) {
        rounded = lower + 1.0;
    }
    return static_cast<std::uint32_t>(std::min(rounded, maximum));
}

[[nodiscard]] std::vector<std::size_t> morton_order(
    const std::vector<SourceRecord>& records) {
    std::array<double, 3> minimum{
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
    };
    std::array<double, 3> maximum{
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
    };
    for (const SourceRecord& record : records) {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            minimum[axis] = std::min(minimum[axis], static_cast<double>(record.values[axis]));
            maximum[axis] = std::max(maximum[axis], static_cast<double>(record.values[axis]));
        }
    }
    struct Entry final {
        std::uint64_t code = 0;
        std::size_t source_index = 0;
    };
    std::vector<Entry> entries;
    entries.reserve(records.size());
    constexpr double maximum_quantized = static_cast<double>((1U << morton_bits) - 1U);
    for (std::size_t index = 0; index < records.size(); ++index) {
        std::array<std::uint32_t, 3> quantized{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const double extent = maximum[axis] - minimum[axis];
            if (extent > 0.0) {
                const double scaled =
                    (static_cast<double>(records[index].values[axis]) - minimum[axis]) *
                    maximum_quantized / extent;
                quantized[axis] = round_to_nearest_even_u32(
                    scaled,
                    maximum_quantized);
            }
        }
        entries.push_back({morton_code(quantized[0], quantized[1], quantized[2]), index});
    }
    std::stable_sort(
        entries.begin(), entries.end(),
        [](const Entry& left, const Entry& right) { return left.code < right.code; });
    std::vector<std::size_t> result;
    result.reserve(entries.size());
    for (const Entry& entry : entries) {
        result.push_back(entry.source_index);
    }
    return result;
}

[[nodiscard]] std::vector<std::size_t> van_der_corput_order(std::size_t count) {
    std::uint32_t bits = 1;
    while ((std::uint64_t{1} << bits) < count && bits < 63U) {
        ++bits;
    }
    struct Entry final {
        std::uint64_t reversed = 0;
        std::size_t index = 0;
    };
    std::vector<Entry> entries;
    entries.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        std::uint64_t reversed = 0;
        for (std::uint32_t bit = 0; bit < bits; ++bit) {
            reversed = (reversed << 1U) |
                ((static_cast<std::uint64_t>(index) >> bit) & 1ULL);
        }
        entries.push_back({reversed, index});
    }
    std::stable_sort(
        entries.begin(), entries.end(),
        [](const Entry& left, const Entry& right) {
            return left.reversed < right.reversed;
        });
    std::vector<std::size_t> result;
    result.reserve(count);
    for (const Entry& entry : entries) {
        result.push_back(entry.index);
    }
    return result;
}

[[nodiscard]] bool compact_record(
    const SourceRecord& source,
    const std::array<double, 3>& center,
    std::array<float, 16>& output,
    std::string& diagnostic) {
    output = {};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        output[axis] = static_cast<float>(
            static_cast<double>(source.values[axis]) - center[axis]);
    }
    const float opacity_logit = source.values[9];
    if (opacity_logit >= 0.0F) {
        output[10] = 1.0F / (1.0F + std::exp(-opacity_logit));
    } else {
        const float exponential = std::exp(opacity_logit);
        output[10] = exponential / (1.0F + exponential);
    }
    std::array<double, 3> squared_scale{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float scale = std::exp(source.values[10 + axis]);
        if (!std::isfinite(scale) || scale <= 0.0F) {
            diagnostic = "GDGS_V4_SCALE_ACTIVATION_INVALID";
            return false;
        }
        squared_scale[axis] = static_cast<double>(scale) * scale;
    }
    const double qw_source = source.values[13];
    const double qx_source = source.values[14];
    const double qy_source = source.values[15];
    const double qz_source = source.values[16];
    const double norm = std::sqrt(
        qw_source * qw_source + qx_source * qx_source +
        qy_source * qy_source + qz_source * qz_source);
    if (!std::isfinite(norm) || norm <= 1.0e-12) {
        diagnostic = "GDGS_V4_ROTATION_ACTIVATION_INVALID";
        return false;
    }
    const double qw = qw_source / norm;
    const double qx = qx_source / norm;
    const double qy = qy_source / norm;
    const double qz = qz_source / norm;
    const std::array<std::array<double, 3>, 3> rotation{{
        {{1.0 - 2.0 * (qy * qy + qz * qz), 2.0 * (qx * qy - qz * qw), 2.0 * (qx * qz + qy * qw)}},
        {{2.0 * (qx * qy + qz * qw), 1.0 - 2.0 * (qx * qx + qz * qz), 2.0 * (qy * qz - qx * qw)}},
        {{2.0 * (qx * qz - qy * qw), 2.0 * (qy * qz + qx * qw), 1.0 - 2.0 * (qx * qx + qy * qy)}},
    }};
    std::array<std::array<double, 3>, 3> covariance{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                covariance[row][column] +=
                    rotation[row][axis] * squared_scale[axis] * rotation[column][axis];
            }
        }
    }
    const std::array<double, 6> packed{
        covariance[0][0], covariance[0][1], covariance[0][2],
        covariance[1][1], covariance[1][2], covariance[2][2],
    };
    for (std::size_t index = 0; index < packed.size(); ++index) {
        output[4 + index] = static_cast<float>(packed[index]);
    }
    output[12] = source.values[6];
    output[13] = source.values[7];
    output[14] = source.values[8];
    for (const float value : output) {
        if (!std::isfinite(value)) {
            diagnostic = "GDGS_V4_COMPACT_RECORD_NON_FINITE";
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::uint64_t lod_count(
    std::uint64_t point_count,
    double fraction) noexcept {
    return std::min<std::uint64_t>(
        point_count,
        std::max<std::uint64_t>(
            1,
            static_cast<std::uint64_t>(
                std::ceil(static_cast<double>(point_count) * fraction))));
}

[[nodiscard]] std::optional<ContentArtifact> build_content_payload(
    const ParsedPly& parsed,
    std::string source_relative_uri,
    std::string payload_relative_uri,
    const std::filesystem::path& payload_path,
    const LegacyLdgChunkBuildOptions& options,
    std::string& diagnostic) {
    const std::uint64_t chunk_count =
        (parsed.records.size() + options.maximum_source_splats_per_chunk - 1ULL) /
        options.maximum_source_splats_per_chunk;
    if (chunk_count == 0 || chunk_count > options.maximum_chunks_per_content) {
        diagnostic = "GDGS_V4_CHUNK_COUNT_EXCEEDED";
        return std::nullopt;
    }
    const std::vector<std::size_t> ordered = morton_order(parsed.records);
    ContentArtifact artifact;
    artifact.source_relative_uri = std::move(source_relative_uri);
    artifact.payload_relative_uri = std::move(payload_relative_uri);
    artifact.source_bytes = parsed.source_bytes.size();
    artifact.header_bytes = parsed.header_bytes;
    artifact.point_count = parsed.records.size();
    artifact.source_sha256 = parsed.sha256;
    artifact.chunks.reserve(static_cast<std::size_t>(chunk_count));
    std::vector<std::byte> payload;
    std::uint64_t expected_payload_bytes = 0;
    if (!checked_multiply(
            artifact.point_count, compact_record_bytes, expected_payload_bytes) ||
        expected_payload_bytes > options.maximum_payload_bytes_per_content ||
        expected_payload_bytes > static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max())) {
        diagnostic = "GDGS_V4_PAYLOAD_SIZE_EXCEEDED";
        return std::nullopt;
    }
    payload.reserve(static_cast<std::size_t>(expected_payload_bytes));

    for (std::uint64_t chunk_index = 0; chunk_index < chunk_count; ++chunk_index) {
        const std::size_t begin = static_cast<std::size_t>(
            chunk_index * options.maximum_source_splats_per_chunk);
        const std::size_t end = std::min<std::size_t>(
            ordered.size(), begin + options.maximum_source_splats_per_chunk);
        const std::size_t count = end - begin;
        ChunkArtifact chunk;
        chunk.id = static_cast<std::uint32_t>(chunk_index);
        chunk.count = count;
        chunk.aabb_min.fill(std::numeric_limits<double>::infinity());
        chunk.aabb_max.fill(-std::numeric_limits<double>::infinity());
        chunk.world_aabb_min.fill(std::numeric_limits<double>::infinity());
        chunk.world_aabb_max.fill(-std::numeric_limits<double>::infinity());
        for (std::size_t offset = begin; offset < end; ++offset) {
            const SourceRecord& record = parsed.records[ordered[offset]];
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const double value = record.values[axis];
                chunk.source_center[axis] += value;
                chunk.world_aabb_min[axis] = std::min(chunk.world_aabb_min[axis], value);
                chunk.world_aabb_max[axis] = std::max(chunk.world_aabb_max[axis], value);
            }
        }
        for (double& component : chunk.source_center) {
            component /= static_cast<double>(count);
        }
        for (std::size_t offset = begin; offset < end; ++offset) {
            const SourceRecord& record = parsed.records[ordered[offset]];
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const double local =
                    static_cast<double>(record.values[axis]) - chunk.source_center[axis];
                chunk.aabb_min[axis] = std::min(chunk.aabb_min[axis], local);
                chunk.aabb_max[axis] = std::max(chunk.aabb_max[axis], local);
            }
        }
        std::array<double, 3> extent{};
        double diagonal_squared = 0.0;
        double volume = 1.0;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            extent[axis] = chunk.world_aabb_max[axis] - chunk.world_aabb_min[axis];
            diagonal_squared += extent[axis] * extent[axis];
            volume *= std::max(extent[axis], 1.0e-12);
        }
        const double diagonal = std::sqrt(diagonal_squared);
        chunk.density = volume > 0.0 && std::isfinite(volume)
            ? static_cast<double>(count) / volume
            : 0.0;
        if (!std::isfinite(diagonal) || !std::isfinite(chunk.density)) {
            diagnostic = "GDGS_V4_CHUNK_BOUNDS_INVALID";
            return std::nullopt;
        }
        const std::vector<std::size_t> priority = van_der_corput_order(count);
        std::vector<std::array<float, 16>> compact;
        compact.resize(count);
        for (std::size_t priority_index = 0; priority_index < count; ++priority_index) {
            const SourceRecord& source =
                parsed.records[ordered[begin + priority[priority_index]]];
            if (!compact_record(
                    source, chunk.source_center, compact[priority_index], diagnostic)) {
                return std::nullopt;
            }
        }
        std::uint64_t previous_count = 0;
        chunk.lods.reserve(lod_fractions.size());
        for (std::size_t level_index = 0; level_index < lod_fractions.size(); ++level_index) {
            LodArtifact level;
            level.index = static_cast<std::uint32_t>(level_index);
            level.fraction = lod_fractions[level_index];
            level.count = lod_count(count, level.fraction);
            level.delta_count = level.count - previous_count;
            level.offset = payload.size();
            std::uint64_t level_length = 0;
            if (!checked_multiply(level.delta_count, compact_record_bytes, level_length)) {
                diagnostic = "GDGS_V4_RANGE_SIZE_OVERFLOW";
                return std::nullopt;
            }
            level.length = level_length;
            level.object_error = level_index == lod_fractions.size() - 1U
                ? 0.0
                : diagonal / std::cbrt(static_cast<double>(level.count));
            level.protected_level = level_index <= 1;
            const std::size_t range_begin = payload.size();
            for (std::uint64_t point = previous_count; point < level.count; ++point) {
                for (const float value : compact[static_cast<std::size_t>(point)]) {
                    append_float_le(payload, value);
                }
            }
            level.sha256 = sha256(std::span<const std::byte>(
                payload.data() + range_begin,
                payload.size() - range_begin));
            if (payload.size() != level.offset + level.length ||
                level.offset % compact_record_bytes != 0 ||
                level.length % compact_record_bytes != 0 ||
                !std::isfinite(level.object_error) || level.object_error < 0.0) {
                diagnostic = "GDGS_V4_RANGE_CONTRACT_INVALID";
                return std::nullopt;
            }
            previous_count = level.count;
            chunk.lods.push_back(std::move(level));
        }
        artifact.chunks.push_back(std::move(chunk));
    }
    if (payload.size() != expected_payload_bytes) {
        diagnostic = "GDGS_V4_PAYLOAD_COUNT_MISMATCH";
        return std::nullopt;
    }
    artifact.payload_bytes = payload.size();
    artifact.payload_sha256 = sha256(payload);
    artifact.payload_artifact_id = hierarchical_gaussian_payload_artifact_id(
        artifact.source_sha256,
        artifact.payload_sha256,
        artifact.payload_bytes,
        artifact.chunks.size());
    std::error_code error;
    std::filesystem::create_directories(payload_path.parent_path(), error);
    if (error) {
        diagnostic = "GDGS_V4_OUTPUT_DIRECTORY_FAILED";
        return std::nullopt;
    }
    std::ofstream output(payload_path, std::ios::binary | std::ios::trunc);
    if (!output) {
        diagnostic = "GDGS_V4_PAYLOAD_OPEN_FAILED";
        return std::nullopt;
    }
    output.write(reinterpret_cast<const char*>(payload.data()),
                 static_cast<std::streamsize>(payload.size()));
    output.close();
    if (!output) {
        diagnostic = "GDGS_V4_PAYLOAD_WRITE_FAILED";
        return std::nullopt;
    }
    return artifact;
}

using JsonAllocator = rapidjson::Document::AllocatorType;

[[nodiscard]] rapidjson::Value json_string(
    std::string_view value,
    JsonAllocator& allocator) {
    rapidjson::Value result;
    result.SetString(
        value.data(),
        static_cast<rapidjson::SizeType>(value.size()),
        allocator);
    return result;
}

[[nodiscard]] rapidjson::Value json_vec3(
    const std::array<double, 3>& value,
    JsonAllocator& allocator) {
    rapidjson::Value result(rapidjson::kArrayType);
    for (const double component : value) {
        result.PushBack(component, allocator);
    }
    return result;
}

[[nodiscard]] rapidjson::Value content_json(
    const ContentArtifact& content,
    JsonAllocator& allocator) {
    rapidjson::Value chunks(rapidjson::kArrayType);
    for (const ChunkArtifact& chunk : content.chunks) {
        rapidjson::Value item(rapidjson::kObjectType);
        item.AddMember("aabb_max", json_vec3(chunk.aabb_max, allocator), allocator);
        item.AddMember("aabb_min", json_vec3(chunk.aabb_min, allocator), allocator);
        item.AddMember("count", chunk.count, allocator);
        item.AddMember("density", chunk.density, allocator);
        item.AddMember("id", chunk.id, allocator);
        rapidjson::Value lods(rapidjson::kArrayType);
        for (const LodArtifact& level : chunk.lods) {
            rapidjson::Value lod(rapidjson::kObjectType);
            lod.AddMember("count", level.count, allocator);
            lod.AddMember("delta_count", level.delta_count, allocator);
            lod.AddMember("fraction", level.fraction, allocator);
            lod.AddMember("index", level.index, allocator);
            lod.AddMember("length", level.length, allocator);
            lod.AddMember(
                "name",
                json_string(lod_names[level.index], allocator),
                allocator);
            lod.AddMember("object_error", level.object_error, allocator);
            lod.AddMember("offset", level.offset, allocator);
            lod.AddMember("protected", level.protected_level, allocator);
            lod.AddMember("sha256", json_string(level.sha256, allocator), allocator);
            lods.PushBack(std::move(lod), allocator);
        }
        item.AddMember("lods", std::move(lods), allocator);
        item.AddMember("protected", true, allocator);
        item.AddMember(
            "source_center", json_vec3(chunk.source_center, allocator), allocator);
        item.AddMember(
            "world_aabb_max", json_vec3(chunk.world_aabb_max, allocator), allocator);
        item.AddMember(
            "world_aabb_min", json_vec3(chunk.world_aabb_min, allocator), allocator);
        chunks.PushBack(std::move(item), allocator);
    }

    rapidjson::Value payload(rapidjson::kObjectType);
    payload.AddMember(
        "artifact_id", json_string(content.payload_artifact_id, allocator), allocator);
    payload.AddMember("bytes", content.payload_bytes, allocator);
    payload.AddMember(
        "chunk_count", static_cast<std::uint64_t>(content.chunks.size()), allocator);
    payload.AddMember("range_alignment_bytes", compact_record_bytes, allocator);
    payload.AddMember("record_bytes", compact_record_bytes, allocator);
    payload.AddMember(
        "relative_uri", json_string(content.payload_relative_uri, allocator), allocator);
    payload.AddMember(
        "sha256", json_string(content.payload_sha256, allocator), allocator);

    rapidjson::Value property_names(rapidjson::kArrayType);
    for (const std::string_view property : source_properties) {
        property_names.PushBack(json_string(property, allocator), allocator);
    }
    rapidjson::Value source(rapidjson::kObjectType);
    source.AddMember("bytes", content.source_bytes, allocator);
    source.AddMember("format", json_string("binary_little_endian", allocator), allocator);
    source.AddMember("header_bytes", content.header_bytes, allocator);
    source.AddMember("ply_version", json_string("1.0", allocator), allocator);
    source.AddMember("point_count", content.point_count, allocator);
    source.AddMember("property_names", std::move(property_names), allocator);
    source.AddMember("record_stride_bytes", source_record_bytes, allocator);
    source.AddMember(
        "relative_uri", json_string(content.source_relative_uri, allocator), allocator);
    source.AddMember(
        "scalar", json_string("IEEE-754 binary32", allocator), allocator);
    source.AddMember(
        "schema_identity",
        json_string(hierarchical_chunk_source_schema, allocator),
        allocator);
    source.AddMember(
        "sha256", json_string(content.source_sha256, allocator), allocator);

    rapidjson::Value result(rapidjson::kObjectType);
    result.AddMember("chunks", std::move(chunks), allocator);
    result.AddMember("payload", std::move(payload), allocator);
    result.AddMember("source", std::move(source), allocator);
    return result;
}

[[nodiscard]] std::string make_sidecar(
    const std::filesystem::path& tileset_path,
    std::span<const std::byte> tileset_bytes,
    const std::vector<ContentArtifact>& contents,
    std::uint64_t total_chunks,
    std::uint64_t total_points,
    std::uint64_t total_payload_bytes) {
    rapidjson::Document document(rapidjson::kObjectType);
    JsonAllocator& allocator = document.GetAllocator();
    rapidjson::Value aggregate(rapidjson::kObjectType);
    aggregate.AddMember(
        "content_count", static_cast<std::uint64_t>(contents.size()), allocator);
    aggregate.AddMember("payload_bytes", total_payload_bytes, allocator);
    aggregate.AddMember("point_count", total_points, allocator);
    aggregate.AddMember("total_chunks", total_chunks, allocator);
    document.AddMember("aggregate", std::move(aggregate), allocator);
    document.AddMember(
        "builder_identity",
        json_string(legacy_ldg_chunk_builder_identity, allocator),
        allocator);
    rapidjson::Value content_array(rapidjson::kArrayType);
    for (const ContentArtifact& content : contents) {
        content_array.PushBack(content_json(content, allocator), allocator);
    }
    document.AddMember("contents", std::move(content_array), allocator);
    document.AddMember(
        "layout_identity",
        json_string(legacy_ldg_chunk_layout_identity, allocator),
        allocator);
    document.AddMember(
        "payload_endianness", json_string("little", allocator), allocator);
    document.AddMember(
        "profile_identity",
        json_string(legacy_ldg_chunk_profile_identity, allocator),
        allocator);
    document.AddMember(
        "schema_version",
        json_string(legacy_ldg_chunk_sidecar_schema, allocator),
        allocator);
    rapidjson::Value security_ceilings(rapidjson::kObjectType);
    security_ceilings.AddMember("checked_integer_width", 64, allocator);
    security_ceilings.AddMember(
        "exact_lod_count_per_chunk",
        hierarchical_chunk_exact_lod_count,
        allocator);
    security_ceilings.AddMember(
        "maximum_chunks_per_content",
        hierarchical_chunk_maximum_chunks_per_content,
        allocator);
    security_ceilings.AddMember(
        "maximum_content_entries",
        hierarchical_chunk_maximum_content_entries,
        allocator);
    security_ceilings.AddMember(
        "maximum_normalized_uri_bytes",
        hierarchical_chunk_maximum_uri_bytes,
        allocator);
    security_ceilings.AddMember(
        "maximum_payload_bytes_per_content",
        hierarchical_chunk_maximum_payload_bytes_per_content,
        allocator);
    security_ceilings.AddMember(
        "maximum_sidecar_bytes",
        hierarchical_chunk_maximum_sidecar_bytes,
        allocator);
    security_ceilings.AddMember(
        "maximum_source_bytes_per_content",
        hierarchical_chunk_maximum_source_bytes_per_content,
        allocator);
    security_ceilings.AddMember(
        "maximum_source_points_per_content",
        hierarchical_chunk_maximum_source_points_per_content,
        allocator);
    security_ceilings.AddMember(
        "maximum_total_chunks",
        hierarchical_chunk_maximum_total_chunks,
        allocator);
    security_ceilings.AddMember(
        "maximum_total_payload_bytes",
        hierarchical_chunk_maximum_total_payload_bytes,
        allocator);
    document.AddMember(
        "security_ceilings", std::move(security_ceilings), allocator);
    rapidjson::Value source_tileset(rapidjson::kObjectType);
    source_tileset.AddMember(
        "bytes", static_cast<std::uint64_t>(tileset_bytes.size()), allocator);
    source_tileset.AddMember(
        "relative_uri", json_string(tileset_path.filename().generic_string(), allocator), allocator);
    source_tileset.AddMember("sha256", json_string(sha256(tileset_bytes), allocator), allocator);
    document.AddMember("source_tileset", std::move(source_tileset), allocator);
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    document.Accept(writer);
    // RapidJSON's first formatting of a computed binary64 can land on a
    // decimal spelling whose parse result is the adjacent representable
    // value. Reparse once and serialize that parsed value so the sidecar is a
    // fixed point of the runtime canonical-json check on real-world bounds,
    // not only on small synthetic coordinates.
    rapidjson::Document normalized;
    normalized.Parse(buffer.GetString(), buffer.GetSize());
    if (normalized.HasParseError() || !normalized.IsObject()) {
        return {};
    }
    rapidjson::StringBuffer canonical_buffer;
    rapidjson::Writer<rapidjson::StringBuffer> canonical_writer(
        canonical_buffer);
    if (!normalized.Accept(canonical_writer)) {
        return {};
    }
    std::string result(
        canonical_buffer.GetString(),
        canonical_buffer.GetSize());
    result.push_back('\n');
    return result;
}

[[nodiscard]] bool write_text_file(
    const std::filesystem::path& path,
    std::string_view text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
    return static_cast<bool>(output);
}

void remove_outputs(
    const std::vector<std::filesystem::path>& paths) noexcept {
    for (const std::filesystem::path& path : paths) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
}

struct ScopedDirectoryCleanup final {
    std::filesystem::path path;
    bool active = true;

    ~ScopedDirectoryCleanup() {
        if (active && !path.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    }
};

[[nodiscard]] bool publish_staged_outputs(
    const std::filesystem::path& output_root,
    const std::filesystem::path& staging_root,
    const std::vector<std::filesystem::path>& staged_paths,
    const std::vector<std::filesystem::path>& final_paths,
    bool overwrite,
    std::string& diagnostic) {
    if (staged_paths.size() != final_paths.size() || staged_paths.empty()) {
        diagnostic = "GDGS_V4_PUBLISH_INPUT_INVALID";
        return false;
    }
    const std::filesystem::path backup_root = staging_root / ".backup";
    std::vector<std::filesystem::path> backup_paths(final_paths.size());
    std::vector<bool> backed_up(final_paths.size(), false);
    std::vector<bool> published(final_paths.size(), false);
    const auto restore = [&]() noexcept {
        for (std::size_t reverse = final_paths.size(); reverse-- > 0;) {
            std::error_code ignored;
            if (published[reverse]) {
                std::filesystem::remove(final_paths[reverse], ignored);
            }
            if (backed_up[reverse]) {
                std::filesystem::create_directories(
                    final_paths[reverse].parent_path(), ignored);
                std::filesystem::rename(
                    backup_paths[reverse], final_paths[reverse], ignored);
            }
        }
    };

    // Payloads are published before the discovery sidecar. The sidecar is the
    // commit marker, so no new artifact set is discoverable until every range
    // file is already in its final location.
    std::vector<std::size_t> publish_order;
    publish_order.reserve(final_paths.size());
    for (std::size_t index = 1; index < final_paths.size(); ++index) {
        publish_order.push_back(index);
    }
    publish_order.push_back(0);
    std::vector<std::size_t> backup_order;
    backup_order.reserve(final_paths.size());
    backup_order.push_back(0);
    for (std::size_t index = 1; index < final_paths.size(); ++index) {
        backup_order.push_back(index);
    }

    std::error_code error;
    for (const std::size_t index : backup_order) {
        if (!std::filesystem::exists(final_paths[index], error)) {
            if (error) {
                diagnostic = "GDGS_V4_PUBLISH_STATUS_FAILED";
                restore();
                return false;
            }
            continue;
        }
        if (!overwrite) {
            diagnostic = "GDGS_V4_OUTPUT_EXISTS";
            restore();
            return false;
        }
        const std::filesystem::path relative =
            final_paths[index].lexically_relative(output_root);
        if (relative.empty()) {
            diagnostic = "GDGS_V4_PUBLISH_PATH_INVALID";
            restore();
            return false;
        }
        backup_paths[index] = backup_root / relative;
        std::filesystem::create_directories(
            backup_paths[index].parent_path(), error);
        if (error) {
            diagnostic = "GDGS_V4_PUBLISH_BACKUP_DIRECTORY_FAILED";
            restore();
            return false;
        }
        std::filesystem::rename(
            final_paths[index], backup_paths[index], error);
        if (error) {
            diagnostic = "GDGS_V4_PUBLISH_BACKUP_FAILED";
            restore();
            return false;
        }
        backed_up[index] = true;
    }
    for (const std::size_t index : publish_order) {
        std::filesystem::rename(staged_paths[index], final_paths[index], error);
        if (error) {
            diagnostic = "GDGS_V4_PUBLISH_RENAME_FAILED";
            restore();
            return false;
        }
        published[index] = true;
    }
    std::filesystem::remove_all(backup_root, error);
    return true;
}

} // namespace

LegacyLdgChunkBuildResult build_legacy_ldg_chunk_artifacts(
    const std::filesystem::path& tileset_path,
    const std::filesystem::path& output_root,
    const LegacyLdgChunkBuildOptions& options) {
    if (options.maximum_source_splats_per_chunk == 0 ||
        options.maximum_source_splats_per_chunk >
            hierarchical_chunk_maximum_splats ||
        options.maximum_tileset_json_bytes == 0 ||
        options.maximum_tileset_json_bytes >
            hierarchical_chunk_maximum_sidecar_bytes ||
        options.maximum_source_bytes_per_content == 0 ||
        options.maximum_source_bytes_per_content >
            hierarchical_chunk_maximum_source_bytes_per_content ||
        options.maximum_source_points_per_content == 0 ||
        options.maximum_source_points_per_content >
            hierarchical_chunk_maximum_source_points_per_content ||
        options.maximum_content_entries == 0 ||
        options.maximum_content_entries >
            hierarchical_chunk_maximum_content_entries ||
        options.maximum_chunks_per_content == 0 ||
        options.maximum_chunks_per_content >
            hierarchical_chunk_maximum_chunks_per_content ||
        options.maximum_total_chunks == 0 ||
        options.maximum_total_chunks >
            hierarchical_chunk_maximum_total_chunks ||
        options.maximum_payload_bytes_per_content == 0 ||
        options.maximum_payload_bytes_per_content >
            hierarchical_chunk_maximum_payload_bytes_per_content ||
        options.maximum_total_payload_bytes == 0 ||
        options.maximum_total_payload_bytes >
            hierarchical_chunk_maximum_total_payload_bytes) {
        return reject("GDGS_V4_BUILD_OPTIONS_INVALID");
    }
    std::string diagnostic;
    std::optional<std::vector<std::byte>> tileset_bytes = read_file(
        tileset_path, options.maximum_tileset_json_bytes, diagnostic);
    if (!tileset_bytes) {
        return reject(std::move(diagnostic));
    }
    std::error_code error;
    const std::filesystem::path source_root =
        std::filesystem::weakly_canonical(tileset_path.parent_path(), error);
    if (error || source_root.empty()) {
        return reject("GDGS_V4_SOURCE_ROOT_INVALID");
    }
    std::set<std::filesystem::path> visited_documents;
    std::vector<std::string> discovered_uris;
    if (!collect_tileset_document(
            tileset_path,
            source_root,
            options,
            visited_documents,
            discovered_uris,
            &*tileset_bytes,
            diagnostic) ||
        discovered_uris.empty()) {
        return reject(
            diagnostic.empty() ? "GDGS_V4_TILESET_CONTENT_EMPTY" : diagnostic);
    }
    std::set<std::string> identities;
    std::vector<std::string> uris;
    uris.reserve(discovered_uris.size());
    for (const std::string& discovered : discovered_uris) {
        std::optional<std::string> normalized =
            normalize_relative_uri(discovered, diagnostic);
        if (!normalized) {
            return reject(std::move(diagnostic));
        }
        if (!identities.insert(filesystem_identity(*normalized)).second) {
            return reject("GDGS_V4_URI_DUPLICATE");
        }
        uris.push_back(std::move(*normalized));
    }
    std::vector<std::filesystem::path> source_paths;
    std::vector<PlyFilePreflight> source_preflights;
    source_paths.reserve(uris.size());
    source_preflights.reserve(uris.size());
    std::uint64_t preflight_total_chunks = 0;
    std::uint64_t preflight_total_points = 0;
    std::uint64_t preflight_total_payload_bytes = 0;
    for (const std::string& uri : uris) {
        const std::filesystem::path source_path =
            std::filesystem::weakly_canonical(
                source_root / std::filesystem::path(uri), error);
        if (error || !path_is_within(source_root, source_path)) {
            return reject("GDGS_V4_SOURCE_SYMLINK_ESCAPE");
        }
        const std::optional<PlyFilePreflight> preflight =
            preflight_ply_file(source_path, options, diagnostic);
        if (!preflight) {
            return reject(std::move(diagnostic));
        }
        if (!checked_add(
                preflight_total_chunks,
                preflight->chunk_count,
                preflight_total_chunks) ||
            !checked_add(
                preflight_total_points,
                preflight->point_count,
                preflight_total_points) ||
            !checked_add(
                preflight_total_payload_bytes,
                preflight->payload_bytes,
                preflight_total_payload_bytes) ||
            preflight_total_chunks > options.maximum_total_chunks ||
            preflight_total_payload_bytes >
                options.maximum_total_payload_bytes) {
            return reject("GDGS_V4_TILESET_AGGREGATE_EXCEEDED");
        }
        source_paths.push_back(source_path);
        source_preflights.push_back(*preflight);
    }
    std::filesystem::create_directories(output_root, error);
    if (error) {
        return reject("GDGS_V4_OUTPUT_ROOT_INVALID");
    }
    const std::filesystem::path canonical_output_root =
        std::filesystem::weakly_canonical(output_root, error);
    if (error || canonical_output_root.empty()) {
        return reject("GDGS_V4_OUTPUT_ROOT_INVALID");
    }
    const std::filesystem::path sidecar_path =
        canonical_output_root /
        (tileset_path.stem().string() + ".gdgs-chunks.json");
    std::vector<std::filesystem::path> output_paths{sidecar_path};
    output_paths.reserve(uris.size() + 1);
    for (const std::string& uri : uris) {
        const std::filesystem::path relative(uri);
        output_paths.push_back(
            canonical_output_root / relative.parent_path() /
            (relative.stem().string() + ".gaussian.chunks.bin"));
    }
    for (const std::filesystem::path& output : output_paths) {
        if (std::filesystem::exists(output, error) && !options.overwrite) {
            return reject("GDGS_V4_OUTPUT_EXISTS");
        }
        if (error) {
            return reject("GDGS_V4_OUTPUT_STATUS_FAILED");
        }
    }
    const std::string staging_name =
        ".gdgs-chunk-stage-" + sha256(*tileset_bytes).substr(0, 16);
    const std::filesystem::path staging_root =
        canonical_output_root / staging_name;
    if (std::filesystem::exists(staging_root, error) || error) {
        return reject(
            error ? "GDGS_V4_STAGING_STATUS_FAILED"
                  : "GDGS_V4_STAGING_EXISTS");
    }
    std::filesystem::create_directory(staging_root, error);
    if (error) {
        return reject("GDGS_V4_STAGING_CREATE_FAILED");
    }
    ScopedDirectoryCleanup staging_cleanup{staging_root};
    std::vector<std::filesystem::path> staged_output_paths;
    staged_output_paths.reserve(output_paths.size());
    for (const std::filesystem::path& output : output_paths) {
        const std::filesystem::path relative =
            output.lexically_relative(canonical_output_root);
        if (relative.empty()) {
            return reject("GDGS_V4_STAGING_PATH_INVALID");
        }
        staged_output_paths.push_back(staging_root / relative);
    }

    std::vector<ContentArtifact> artifacts;
    std::vector<std::filesystem::path> created_payloads;
    artifacts.reserve(uris.size());
    created_payloads.reserve(uris.size());
    std::uint64_t total_chunks = 0;
    std::uint64_t total_points = 0;
    std::uint64_t total_payload_bytes = 0;
    for (std::size_t index = 0; index < uris.size(); ++index) {
        std::optional<std::vector<std::byte>> source_bytes = read_file(
            source_paths[index],
            options.maximum_source_bytes_per_content,
            diagnostic);
        if (!source_bytes) {
            remove_outputs(created_payloads);
            return reject(std::move(diagnostic));
        }
        std::optional<ParsedPly> parsed = parse_ply(
            std::move(*source_bytes), options, diagnostic);
        if (!parsed) {
            remove_outputs(created_payloads);
            return reject(std::move(diagnostic));
        }
        if (parsed->source_bytes.size() !=
                source_preflights[index].source_bytes ||
            parsed->records.size() !=
                source_preflights[index].point_count) {
            remove_outputs(created_payloads);
            return reject("GDGS_V4_SOURCE_CHANGED_AFTER_PREFLIGHT");
        }
        const std::filesystem::path& final_payload_path =
            output_paths[index + 1];
        const std::filesystem::path& payload_path =
            staged_output_paths[index + 1];
        std::filesystem::create_directories(
            final_payload_path.parent_path(), error);
        const std::filesystem::path canonical_parent =
            std::filesystem::weakly_canonical(
                final_payload_path.parent_path(), error);
        if (error || !path_is_within(canonical_output_root, canonical_parent)) {
            remove_outputs(created_payloads);
            return reject("GDGS_V4_OUTPUT_SYMLINK_ESCAPE");
        }
        const std::filesystem::path relative(uris[index]);
        const std::string payload_uri =
            (relative.parent_path() /
             (relative.stem().string() + ".gaussian.chunks.bin")).generic_string();
        std::optional<ContentArtifact> artifact = build_content_payload(
            *parsed,
            uris[index],
            payload_uri,
            payload_path,
            options,
            diagnostic);
        if (!artifact) {
            remove_outputs(created_payloads);
            std::error_code ignored;
            std::filesystem::remove(payload_path, ignored);
            return reject(std::move(diagnostic));
        }
        created_payloads.push_back(payload_path);
        if (!checked_add(total_chunks, artifact->chunks.size(), total_chunks) ||
            !checked_add(total_points, artifact->point_count, total_points) ||
            !checked_add(total_payload_bytes, artifact->payload_bytes, total_payload_bytes) ||
            total_chunks > options.maximum_total_chunks ||
            total_payload_bytes > options.maximum_total_payload_bytes) {
            remove_outputs(created_payloads);
            return reject("GDGS_V4_TILESET_AGGREGATE_EXCEEDED");
        }
        artifacts.push_back(std::move(*artifact));
    }
    if (total_chunks != preflight_total_chunks ||
        total_points != preflight_total_points ||
        total_payload_bytes != preflight_total_payload_bytes) {
        remove_outputs(created_payloads);
        return reject("GDGS_V4_PREFLIGHT_AGGREGATE_MISMATCH");
    }
    const std::string sidecar = make_sidecar(
        tileset_path,
        *tileset_bytes,
        artifacts,
        total_chunks,
        total_points,
        total_payload_bytes);
    if (sidecar.empty() ||
        sidecar.size() > hierarchical_chunk_maximum_sidecar_bytes ||
        !write_text_file(staged_output_paths.front(), sidecar)) {
        remove_outputs(created_payloads);
        std::error_code ignored;
        std::filesystem::remove(staged_output_paths.front(), ignored);
        return reject("GDGS_V4_SIDECAR_WRITE_FAILED");
    }
    if (!publish_staged_outputs(
            canonical_output_root,
            staging_root,
            staged_output_paths,
            output_paths,
            options.overwrite,
            diagnostic)) {
        return reject(std::move(diagnostic));
    }
    LegacyLdgChunkBuildResult result;
    result.success = true;
    result.sidecar_path = sidecar_path;
    result.payload_paths.assign(output_paths.begin() + 1, output_paths.end());
    result.content_count = artifacts.size();
    result.chunk_count = total_chunks;
    result.point_count = total_points;
    result.payload_bytes = total_payload_bytes;
    return result;
}

LegacyLdgChunkVerifyResult verify_legacy_ldg_chunk_artifacts(
    const std::filesystem::path& tileset_path,
    const std::filesystem::path& artifact_root) {
    std::string diagnostic;
    std::optional<std::vector<std::byte>> tileset_bytes = read_file(
        tileset_path,
        hierarchical_chunk_maximum_sidecar_bytes,
        diagnostic);
    if (!tileset_bytes) {
        return verify_reject("GDGS_V4_VERIFY_TILESET_READ_FAILED");
    }

    std::error_code error;
    const std::filesystem::path source_root =
        std::filesystem::weakly_canonical(tileset_path.parent_path(), error);
    if (error || source_root.empty()) {
        return verify_reject("GDGS_V4_VERIFY_SOURCE_ROOT_INVALID");
    }
    const std::filesystem::path canonical_artifact_root =
        std::filesystem::weakly_canonical(artifact_root, error);
    if (error || canonical_artifact_root.empty()) {
        return verify_reject("GDGS_V4_VERIFY_ARTIFACT_ROOT_INVALID");
    }
    const std::filesystem::path sidecar_path =
        canonical_artifact_root /
        (tileset_path.stem().string() + ".gdgs-chunks.json");
    std::optional<std::vector<std::byte>> sidecar_bytes = read_file(
        sidecar_path,
        hierarchical_chunk_maximum_sidecar_bytes,
        diagnostic);
    if (!sidecar_bytes) {
        return verify_reject("GDGS_V4_VERIFY_SIDECAR_READ_FAILED");
    }

    const std::string source_tileset_uri =
        tileset_path.filename().generic_string();
    const std::string tileset_hash = sha256(*tileset_bytes);
    const HierarchicalGaussianSidecarSourceBinding source_binding{
        source_tileset_uri,
        static_cast<std::uint64_t>(tileset_bytes->size()),
        tileset_hash,
    };
    HierarchicalGaussianSidecarParseResult parsed =
        parse_hierarchical_gaussian_sidecar(*sidecar_bytes, source_binding);
    if (!parsed.accepted()) {
        return verify_reject(parsed.diagnostic);
    }

    for (const HierarchicalGaussianContent& content :
         parsed.sidecar.contents) {
        const std::filesystem::path source_path =
            std::filesystem::weakly_canonical(
                source_root /
                    std::filesystem::path(content.source_relative_uri),
                error);
        if (error || !path_is_within(source_root, source_path)) {
            return verify_reject("GDGS_V4_VERIFY_SOURCE_SYMLINK_ESCAPE");
        }
        const std::uint64_t source_size =
            std::filesystem::file_size(source_path, error);
        if (error || source_size != content.source_bytes) {
            return verify_reject("GDGS_V4_VERIFY_SOURCE_STALE");
        }
        std::optional<std::vector<std::byte>> source_bytes = read_file(
            source_path,
            hierarchical_chunk_maximum_source_bytes_per_content,
            diagnostic);
        if (!source_bytes || sha256(*source_bytes) != content.source_sha256) {
            return verify_reject("GDGS_V4_VERIFY_SOURCE_STALE");
        }

        const std::filesystem::path payload_path =
            std::filesystem::weakly_canonical(
                canonical_artifact_root /
                    std::filesystem::path(content.payload_relative_uri),
                error);
        if (error ||
            !path_is_within(canonical_artifact_root, payload_path)) {
            return verify_reject("GDGS_V4_VERIFY_PAYLOAD_SYMLINK_ESCAPE");
        }
        const std::uint64_t payload_size =
            std::filesystem::file_size(payload_path, error);
        if (error || payload_size != content.payload_bytes) {
            return verify_reject("GDGS_V4_VERIFY_PAYLOAD_STALE");
        }
        std::optional<std::vector<std::byte>> payload_bytes = read_file(
            payload_path,
            hierarchical_chunk_maximum_payload_bytes_per_content,
            diagnostic);
        if (!payload_bytes ||
            sha256(*payload_bytes) != content.payload_sha256) {
            return verify_reject("GDGS_V4_VERIFY_PAYLOAD_STALE");
        }
        for (const HierarchicalGaussianChunk& chunk : content.chunks) {
            for (const HierarchicalGaussianLodRange& lod : chunk.lods) {
                const std::size_t offset =
                    static_cast<std::size_t>(lod.offset);
                const std::size_t length =
                    static_cast<std::size_t>(lod.length);
                if (offset > payload_bytes->size() ||
                    length > payload_bytes->size() - offset ||
                    sha256(std::span<const std::byte>(
                        payload_bytes->data() + offset,
                        length)) != lod.sha256) {
                    return verify_reject("GDGS_V4_VERIFY_RANGE_STALE");
                }
            }
        }
    }

    LegacyLdgChunkVerifyResult result;
    result.success = true;
    result.content_count = parsed.sidecar.contents.size();
    result.chunk_count = parsed.sidecar.total_chunks;
    result.point_count = parsed.sidecar.total_points;
    result.payload_bytes = parsed.sidecar.total_payload_bytes;
    return result;
}

} // namespace gdspatial::gaussian
