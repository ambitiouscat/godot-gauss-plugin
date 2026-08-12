#include <gdspatial/mesh/mesh_profile_v1.h>

#include <CesiumGltf/AccessorUtility.h>
#include <CesiumGltf/AccessorView.h>
#include <CesiumGltf/Model.h>
#include <CesiumImage/ImageAsset.h>

#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/quaternion_double.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/matrix_operation.hpp>

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

namespace gdspatial::mesh {
namespace {

constexpr std::size_t max_json_bytes = 32ULL * 1024ULL * 1024ULL;
constexpr std::size_t max_bin_bytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::size_t max_container_bytes = 320ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t max_decoded_bytes = 384ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t max_texture_bytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::size_t max_primitives = 1024;
constexpr std::size_t max_nodes = 4096;
constexpr std::size_t max_meshes = 1024;
constexpr std::size_t max_accessors = 8192;
constexpr std::size_t max_buffer_views = 8192;
constexpr std::size_t max_materials = 256;
constexpr std::size_t max_textures = 256;
constexpr std::size_t max_images = 256;
constexpr std::uint64_t max_vertices_per_primitive = 4194304;
constexpr std::uint64_t max_indices_per_primitive = 12582912;
constexpr std::uint64_t max_triangles_per_tile = 8388608;
constexpr std::int32_t max_image_dimension = 4096;
constexpr std::uint64_t max_decoded_image_bytes = 64ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t glb_magic = 0x46546C67U;
constexpr std::uint32_t json_chunk_type = 0x4E4F534AU;
constexpr std::uint32_t bin_chunk_type = 0x004E4942U;

struct ParsedDocument final {
    MeshContainerValidation container;
    rapidjson::Document document;
};

struct MeshRange final {
    std::uint32_t begin = 0;
    std::uint32_t count = 0;
};

MeshContainerValidation container_failure(
    MeshProfileFailure failure,
    std::string detail) {
    MeshContainerValidation result;
    result.failure = failure;
    result.detail = std::move(detail);
    return result;
}

MeshProfileBuildResult build_failure(
    MeshProfileFailure failure,
    std::string detail) {
    MeshProfileBuildResult result;
    result.failure = failure;
    result.detail = std::move(detail);
    return result;
}

bool checked_add(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& output) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    output = left + right;
    return true;
}

bool checked_mul(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& output) noexcept {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    output = left * right;
    return true;
}

std::uint32_t read_u32_le(
    std::span<const std::byte> bytes,
    std::size_t offset) noexcept {
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data() + offset);
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

bool bytes_equal(
    std::span<const std::byte> bytes,
    std::size_t offset,
    std::string_view value) noexcept {
    if (offset > bytes.size() || value.size() > bytes.size() - offset) {
        return false;
    }
    return std::memcmp(bytes.data() + offset, value.data(), value.size()) == 0;
}

bool finite(double value) noexcept {
    return std::isfinite(value);
}

bool finite(const glm::dvec2& value) noexcept {
    return finite(value.x) && finite(value.y);
}

bool finite(const glm::dvec3& value) noexcept {
    return finite(value.x) && finite(value.y) && finite(value.z);
}

bool finite(const glm::dvec4& value) noexcept {
    return finite(value.x) && finite(value.y) && finite(value.z) &&
           finite(value.w);
}

bool finite(const glm::dmat4& value) noexcept {
    for (glm::length_t column = 0; column < 4; ++column) {
        if (!finite(value[column])) {
            return false;
        }
    }
    return true;
}

bool valid_json_padding(std::span<const std::byte> bytes) noexcept {
    // Parsing identifies the semantic JSON end. The container-level parser
    // accepts only spaces / tabs / CR / LF after that point, which is the
    // glTF JSON whitespace set. RapidJSON rejects embedded NUL and junk.
    for (std::byte value : bytes) {
        const unsigned char c = std::to_integer<unsigned char>(value);
        if (c == 0) {
            return false;
        }
    }
    return true;
}

bool parse_json_object(
    std::span<const std::byte> bytes,
    rapidjson::Document& document,
    std::string& detail) {
    if (bytes.empty() || bytes.size() > max_json_bytes ||
        !valid_json_padding(bytes)) {
        detail = "JSON chunk is empty, oversized, or contains NUL padding";
        return false;
    }
    document.Parse<rapidjson::kParseFullPrecisionFlag>(
        reinterpret_cast<const char*>(bytes.data()),
        bytes.size());
    if (document.HasParseError()) {
        detail = std::string("JSON parse failed: ") +
                 rapidjson::GetParseError_En(document.GetParseError());
        return false;
    }
    if (!document.IsObject()) {
        detail = "JSON root must be an object";
        return false;
    }
    return true;
}

MeshContainerValidation validate_glb(
    std::span<const std::byte> bytes,
    std::size_t absolute_offset,
    MeshContainerKind kind) {
    if (bytes.size() < 20) {
        return container_failure(
            MeshProfileFailure::malformed_container,
            "GLB is shorter than its header and JSON chunk header");
    }
    if (read_u32_le(bytes, 0) != glb_magic) {
        return container_failure(
            MeshProfileFailure::unsupported_profile,
            "content is not a GLB 2.0 container");
    }
    if (read_u32_le(bytes, 4) != 2) {
        return container_failure(
            MeshProfileFailure::unsupported_profile,
            "only GLB version 2 is approved");
    }
    if (bytes.size() > max_container_bytes ||
        read_u32_le(bytes, 8) != bytes.size()) {
        return container_failure(
            MeshProfileFailure::malformed_container,
            "GLB declared length does not exactly match the response");
    }

    const std::uint32_t json_length = read_u32_le(bytes, 12);
    const std::uint32_t json_type = read_u32_le(bytes, 16);
    if (json_type != json_chunk_type || json_length == 0 ||
        json_length > max_json_bytes || (json_length % 4U) != 0U ||
        static_cast<std::uint64_t>(20) + json_length > bytes.size()) {
        return container_failure(
            json_length > max_json_bytes
                ? MeshProfileFailure::resource_limit_exceeded
                : MeshProfileFailure::malformed_container,
            "GLB JSON chunk type, length, or alignment is invalid");
    }

    std::size_t cursor = 20 + json_length;
    std::size_t bin_offset = 0;
    std::size_t bin_size = 0;
    if (cursor < bytes.size()) {
        if (bytes.size() - cursor < 8) {
            return container_failure(
                MeshProfileFailure::malformed_container,
                "GLB trailing bytes do not contain a complete chunk header");
        }
        const std::uint32_t bin_length = read_u32_le(bytes, cursor);
        const std::uint32_t bin_type = read_u32_le(bytes, cursor + 4);
        if (bin_type != bin_chunk_type || bin_length > max_bin_bytes ||
            (bin_length % 4U) != 0U ||
            static_cast<std::uint64_t>(cursor) + 8ULL + bin_length !=
                bytes.size()) {
            return container_failure(
                bin_length > max_bin_bytes
                    ? MeshProfileFailure::resource_limit_exceeded
                    : MeshProfileFailure::malformed_container,
                "GLB permits one aligned BIN chunk and no trailing chunks");
        }
        bin_offset = absolute_offset + cursor + 8;
        bin_size = bin_length;
        cursor += 8 + bin_length;
    }
    if (cursor != bytes.size()) {
        return container_failure(
            MeshProfileFailure::malformed_container,
            "GLB contains unconsumed trailing bytes");
    }

    rapidjson::Document json;
    std::string detail;
    if (!parse_json_object(bytes.subspan(20, json_length), json, detail)) {
        return container_failure(
            MeshProfileFailure::malformed_container,
            std::move(detail));
    }

    MeshContainerValidation result;
    result.failure = MeshProfileFailure::none;
    result.kind = kind;
    result.glb_offset = absolute_offset;
    result.glb_size = bytes.size();
    result.json_offset = absolute_offset + 20;
    result.json_size = json_length;
    result.bin_offset = bin_offset;
    result.bin_size = bin_size;
    return result;
}

bool parse_rtc_center(
    const rapidjson::Value& value,
    glm::dvec3& center) noexcept {
    if (!value.IsArray() || value.Size() != 3) {
        return false;
    }
    for (rapidjson::SizeType index = 0; index < 3; ++index) {
        if (!value[index].IsNumber() || !finite(value[index].GetDouble())) {
            return false;
        }
        center[index] = value[index].GetDouble();
    }
    return true;
}

MeshContainerValidation validate_b3dm(std::span<const std::byte> bytes) {
    if (bytes.size() < 28 || !bytes_equal(bytes, 0, "b3dm")) {
        return container_failure(
            MeshProfileFailure::unsupported_profile,
            "only direct GLB and B3DM containers are approved");
    }
    if (read_u32_le(bytes, 4) != 1) {
        return container_failure(
            MeshProfileFailure::unsupported_profile,
            "only B3DM header version 1 is approved");
    }
    if (bytes.size() > max_container_bytes ||
        read_u32_le(bytes, 8) != bytes.size()) {
        return container_failure(
            MeshProfileFailure::malformed_container,
            "B3DM declared length does not exactly match the response");
    }

    const std::array<std::uint32_t, 4> lengths{
        read_u32_le(bytes, 12),
        read_u32_le(bytes, 16),
        read_u32_le(bytes, 20),
        read_u32_le(bytes, 24),
    };
    std::uint64_t embedded_offset = 28;
    for (std::uint32_t length : lengths) {
        if (!checked_add(embedded_offset, length, embedded_offset) ||
            embedded_offset > bytes.size()) {
            return container_failure(
                MeshProfileFailure::malformed_container,
                "B3DM table lengths overflow or exceed the response");
        }
    }
    if (lengths[0] == 0 || embedded_offset >= bytes.size()) {
        return container_failure(
            MeshProfileFailure::malformed_container,
            "B3DM requires a feature-table JSON object and embedded GLB");
    }

    rapidjson::Document feature_table;
    std::string detail;
    if (!parse_json_object(
            bytes.subspan(28, lengths[0]),
            feature_table,
            detail)) {
        return container_failure(
            MeshProfileFailure::malformed_container,
            "B3DM feature table: " + detail);
    }
    const auto batch_length = feature_table.FindMember("BATCH_LENGTH");
    if (batch_length == feature_table.MemberEnd() ||
        !batch_length->value.IsUint64()) {
        return container_failure(
            MeshProfileFailure::invalid_content,
            "B3DM feature table requires unsigned BATCH_LENGTH");
    }
    for (auto member = feature_table.MemberBegin();
         member != feature_table.MemberEnd();
         ++member) {
        const std::string_view key{
            member->name.GetString(),
            member->name.GetStringLength()};
        if (key != "BATCH_LENGTH" && key != "RTC_CENTER") {
            return container_failure(
                MeshProfileFailure::unsupported_profile,
                "B3DM feature-table key is outside mesh-profile-v1: " +
                    std::string(key));
        }
    }

    glm::dvec3 rtc_center{0.0};
    bool has_rtc = false;
    const auto rtc = feature_table.FindMember("RTC_CENTER");
    if (rtc != feature_table.MemberEnd()) {
        if (!parse_rtc_center(rtc->value, rtc_center)) {
            return container_failure(
                MeshProfileFailure::invalid_content,
                "B3DM RTC_CENTER must contain three finite numbers");
        }
        has_rtc = true;
    }

    if (lengths[2] != 0) {
        rapidjson::Document batch_table;
        const std::size_t offset = 28 + lengths[0] + lengths[1];
        if (!parse_json_object(
                bytes.subspan(offset, lengths[2]),
                batch_table,
                detail)) {
            return container_failure(
                MeshProfileFailure::malformed_container,
                "B3DM batch table: " + detail);
        }
    }

    const std::size_t glb_offset = static_cast<std::size_t>(embedded_offset);
    MeshContainerValidation result =
        validate_glb(bytes.subspan(glb_offset), glb_offset, MeshContainerKind::b3dm);
    if (result.accepted()) {
        result.kind = MeshContainerKind::b3dm;
        result.has_rtc_center = has_rtc;
        result.rtc_center = rtc_center;
    }
    return result;
}

std::optional<ParsedDocument> parse_document(
    std::span<const std::byte> source,
    MeshContainerValidation container,
    MeshProfileBuildResult& failure) {
    if (!container.accepted()) {
        failure = build_failure(container.failure, container.detail);
        return std::nullopt;
    }
    ParsedDocument parsed;
    parsed.container = std::move(container);
    std::string detail;
    if (!parse_json_object(
            source.subspan(
                parsed.container.json_offset,
                parsed.container.json_size),
            parsed.document,
            detail)) {
        failure = build_failure(
            MeshProfileFailure::malformed_container,
            std::move(detail));
        return std::nullopt;
    }
    return parsed;
}

bool finite_json(const rapidjson::Value& value) noexcept {
    if (value.IsNumber()) {
        return finite(value.GetDouble());
    }
    if (value.IsArray()) {
        for (const auto& child : value.GetArray()) {
            if (!finite_json(child)) {
                return false;
            }
        }
    } else if (value.IsObject()) {
        for (auto member = value.MemberBegin(); member != value.MemberEnd();
             ++member) {
            if (!finite_json(member->value)) {
                return false;
            }
        }
    }
    return true;
}

int hex_digit(char value) noexcept {
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

std::optional<std::string> decode_uri_once(std::string_view uri) {
    std::string decoded;
    decoded.reserve(uri.size());
    for (std::size_t index = 0; index < uri.size(); ++index) {
        const unsigned char value =
            static_cast<unsigned char>(uri[index]);
        if (value < 0x20U || value == 0x7FU) {
            return std::nullopt;
        }
        if (uri[index] != '%') {
            decoded.push_back(uri[index]);
            continue;
        }
        if (index + 2 >= uri.size()) {
            return std::nullopt;
        }
        const int high = hex_digit(uri[index + 1]);
        const int low = hex_digit(uri[index + 2]);
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        const char decoded_value =
            static_cast<char>((high << 4) | low);
        if (decoded_value == '\0') {
            return std::nullopt;
        }
        decoded.push_back(decoded_value);
        index += 2;
    }
    return decoded;
}

bool valid_relative_uri(std::string_view encoded_uri) {
    const std::optional<std::string> decoded =
        decode_uri_once(encoded_uri);
    if (!decoded) {
        return false;
    }
    const std::string_view uri = *decoded;
    if (uri.empty() || uri.front() == '/' || uri.front() == '\\' ||
        uri.find('?') != std::string_view::npos ||
        uri.find('#') != std::string_view::npos) {
        return false;
    }
    if (uri.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(uri[0])) &&
        uri[1] == ':') {
        return false;
    }
    if (uri.find('\\') != std::string_view::npos ||
        uri.find(':') != std::string_view::npos ||
        uri.find("//") == 0) {
        return false;
    }
    std::size_t begin = 0;
    while (begin <= uri.size()) {
        const std::size_t end = uri.find('/', begin);
        const std::string_view part =
            uri.substr(begin, end == std::string_view::npos
                                  ? uri.size() - begin
                                  : end - begin);
        if (part == ".." || part == "." || part.empty()) {
            return false;
        }
        if (end == std::string_view::npos) {
            break;
        }
        begin = end + 1;
    }
    return true;
}

bool valid_data_uri(std::string_view uri) noexcept {
    if (!uri.starts_with("data:")) {
        return false;
    }
    const std::size_t comma = uri.find(',');
    if (comma == std::string_view::npos ||
        uri.substr(0, comma).find(";base64") == std::string_view::npos) {
        return false;
    }
    const std::size_t encoded = uri.size() - comma - 1;
    std::uint64_t estimated = 0;
    return checked_mul(encoded, 3, estimated) &&
           estimated / 4 <= max_decoded_image_bytes;
}

MeshProfileFailure validate_uri(std::string_view uri) {
    if (uri.starts_with("data:")) {
        return valid_data_uri(uri) ? MeshProfileFailure::none
                                   : MeshProfileFailure::dependency_escaped_root;
    }
    return valid_relative_uri(uri) ? MeshProfileFailure::none
                                   : MeshProfileFailure::dependency_escaped_root;
}

bool contains_disallowed_nested_extension(
    const rapidjson::Value& value,
    bool root = true) {
    if (!value.IsObject()) {
        return false;
    }
    for (auto member = value.MemberBegin(); member != value.MemberEnd();
         ++member) {
        const std::string_view key{
            member->name.GetString(),
            member->name.GetStringLength()};
        if (key == "extensions") {
            if (!root || !member->value.IsObject()) {
                return true;
            }
            for (auto extension = member->value.MemberBegin();
                 extension != member->value.MemberEnd();
                 ++extension) {
                const std::string_view name{
                    extension->name.GetString(),
                    extension->name.GetStringLength()};
                if (name != "CESIUM_RTC") {
                    return true;
                }
            }
        } else if (member->value.IsObject()) {
            if (contains_disallowed_nested_extension(member->value, false)) {
                return true;
            }
        } else if (member->value.IsArray()) {
            for (const auto& child : member->value.GetArray()) {
                if (child.IsObject() &&
                    contains_disallowed_nested_extension(child, false)) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool array_size_within(
    const rapidjson::Document& document,
    const char* name,
    std::size_t maximum,
    std::size_t& count) {
    const auto member = document.FindMember(name);
    if (member == document.MemberEnd()) {
        count = 0;
        return true;
    }
    if (!member->value.IsArray() || member->value.Size() > maximum) {
        return false;
    }
    count = member->value.Size();
    return true;
}

std::optional<glm::dvec3> root_rtc_center(
    const rapidjson::Document& document,
    bool& malformed) {
    malformed = false;
    const auto extensions = document.FindMember("extensions");
    if (extensions == document.MemberEnd()) {
        return std::nullopt;
    }
    if (!extensions->value.IsObject()) {
        malformed = true;
        return std::nullopt;
    }
    const auto rtc = extensions->value.FindMember("CESIUM_RTC");
    if (rtc == extensions->value.MemberEnd()) {
        return std::nullopt;
    }
    if (!rtc->value.IsObject()) {
        malformed = true;
        return std::nullopt;
    }
    const auto center = rtc->value.FindMember("center");
    glm::dvec3 value{0.0};
    if (center == rtc->value.MemberEnd() ||
        !parse_rtc_center(center->value, value)) {
        malformed = true;
        return std::nullopt;
    }
    return value;
}

MeshProfileBuildResult validate_document_profile(
    const rapidjson::Document& document,
    const MeshContainerValidation& container,
    const CesiumGltf::Model& model,
    glm::dvec3& rtc_center,
    bool& has_rtc) {
    if (!finite_json(document)) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "JSON contains NaN or infinity");
    }
    const auto asset = document.FindMember("asset");
    if (asset == document.MemberEnd() || !asset->value.IsObject()) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "glTF asset object is required");
    }
    const auto version = asset->value.FindMember("version");
    if (version == asset->value.MemberEnd() ||
        !version->value.IsString() ||
        std::string_view(
            version->value.GetString(),
            version->value.GetStringLength()) != "2.0") {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "asset.version must be exactly 2.0");
    }
    const auto minimum_version = asset->value.FindMember("minVersion");
    if (minimum_version != asset->value.MemberEnd() &&
        (!minimum_version->value.IsString() ||
         std::string_view(
             minimum_version->value.GetString(),
             minimum_version->value.GetStringLength()) != "2.0")) {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "asset.minVersion may be absent or exactly 2.0");
    }

    const auto required = document.FindMember("extensionsRequired");
    if (required != document.MemberEnd() &&
        (!required->value.IsArray() || !required->value.Empty())) {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "mesh-profile-v1 approves no Required glTF extensions");
    }
    const auto used = document.FindMember("extensionsUsed");
    if (used != document.MemberEnd()) {
        if (!used->value.IsArray()) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "extensionsUsed must be an array");
        }
        for (const auto& extension : used->value.GetArray()) {
            if (!extension.IsString() ||
                std::string_view(
                    extension.GetString(),
                    extension.GetStringLength()) != "CESIUM_RTC") {
                return build_failure(
                    MeshProfileFailure::unsupported_profile,
                    "only optional CESIUM_RTC is approved");
            }
        }
    }
    if (contains_disallowed_nested_extension(document)) {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "object extension is outside mesh-profile-v1");
    }

    bool malformed_rtc = false;
    const std::optional<glm::dvec3> document_rtc =
        root_rtc_center(document, malformed_rtc);
    if (malformed_rtc) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "CESIUM_RTC.center must contain three finite numbers");
    }
    if (container.has_rtc_center && document_rtc &&
        container.rtc_center != *document_rtc) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "B3DM RTC_CENTER and CESIUM_RTC.center disagree");
    }
    has_rtc = container.has_rtc_center || document_rtc.has_value();
    rtc_center = container.has_rtc_center
                     ? container.rtc_center
                     : document_rtc.value_or(glm::dvec3{0.0});

    std::size_t primitive_count = 0;
    for (const auto& mesh : model.meshes) {
        if (mesh.primitives.size() > max_primitives - primitive_count) {
            return build_failure(
                MeshProfileFailure::resource_limit_exceeded,
                "primitive count exceeds mesh-profile-v1 limit");
        }
        primitive_count += mesh.primitives.size();
    }
    const std::array<std::tuple<const char*, std::size_t, std::size_t>, 7>
        counts{{
            {"nodes", max_nodes, model.nodes.size()},
            {"meshes", max_meshes, model.meshes.size()},
            {"accessors", max_accessors, model.accessors.size()},
            {"bufferViews", max_buffer_views, model.bufferViews.size()},
            {"materials", max_materials, model.materials.size()},
            {"textures", max_textures, model.textures.size()},
            {"images", max_images, model.images.size()},
        }};
    for (const auto& [name, maximum, model_count] : counts) {
        std::size_t document_count = 0;
        if (!array_size_within(document, name, maximum, document_count) ||
            document_count != model_count) {
            return build_failure(
                MeshProfileFailure::resource_limit_exceeded,
                std::string(name) +
                    " count exceeds profile or differs after Cesium parsing");
        }
    }
    if (model.scenes.size() != 1 || model.scene != 0) {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "exactly one default scene is required");
    }
    if (!model.animations.empty() || !model.skins.empty()) {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "animations and skins are rejected");
    }
    if (model.asset.version != "2.0" ||
        (model.asset.minVersion && *model.asset.minVersion != "2.0")) {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "Cesium model version differs from approved glTF 2.0");
    }

    for (const CesiumGltf::Buffer& buffer : model.buffers) {
        if (buffer.uri) {
            const MeshProfileFailure uri_failure = validate_uri(*buffer.uri);
            if (uri_failure != MeshProfileFailure::none) {
                return build_failure(
                    uri_failure,
                    "buffer URI escapes the approved dependency root");
            }
        }
        if (buffer.byteLength < 0 ||
            static_cast<std::uint64_t>(buffer.byteLength) >
                buffer.cesium.data.size()) {
            return build_failure(
                MeshProfileFailure::dependency_unresolved,
                "buffer bytes are unresolved or shorter than byteLength");
        }
    }
    for (const CesiumGltf::Image& image : model.images) {
        if (image.uri) {
            const MeshProfileFailure uri_failure = validate_uri(*image.uri);
            if (uri_failure != MeshProfileFailure::none) {
                return build_failure(
                    uri_failure,
                    "image URI escapes the approved dependency root");
            }
        }
        if (image.mimeType && *image.mimeType != "image/png" &&
            *image.mimeType != "image/jpeg") {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "only PNG and JPEG images are approved");
        }
    }
    return {};
}

MeshProfileFailure validate_accessor_range(
    const CesiumGltf::Model& model,
    std::int32_t accessor_index,
    std::string& detail) {
    if (accessor_index < 0 ||
        static_cast<std::size_t>(accessor_index) >= model.accessors.size()) {
        detail = "accessor index is out of range";
        return MeshProfileFailure::accessor_out_of_range;
    }
    const CesiumGltf::Accessor& accessor = model.accessors[accessor_index];
    if (accessor.sparse) {
        detail = "sparse accessors are outside mesh-profile-v1";
        return MeshProfileFailure::unsupported_profile;
    }
    if (accessor.bufferView < 0 ||
        static_cast<std::size_t>(accessor.bufferView) >=
            model.bufferViews.size() ||
        accessor.byteOffset < 0 || accessor.count < 0) {
        detail = "accessor range is invalid";
        return MeshProfileFailure::accessor_out_of_range;
    }
    const CesiumGltf::BufferView& view =
        model.bufferViews[accessor.bufferView];
    if (view.buffer < 0 ||
        static_cast<std::size_t>(view.buffer) >= model.buffers.size() ||
        view.byteOffset < 0 || view.byteLength < 0) {
        detail = "bufferView range is invalid";
        return MeshProfileFailure::accessor_out_of_range;
    }
    const std::int64_t element_bytes = accessor.computeBytesPerVertex();
    const std::int64_t stride =
        view.byteStride.value_or(element_bytes);
    if (element_bytes <= 0 || stride < element_bytes || stride > 252 ||
        (stride % accessor.computeByteSizeOfComponent()) != 0) {
        detail = "accessor stride or element size is invalid";
        return MeshProfileFailure::accessor_out_of_range;
    }

    std::uint64_t elements_span = 0;
    if (accessor.count > 0 &&
        (!checked_mul(
             static_cast<std::uint64_t>(accessor.count - 1),
             static_cast<std::uint64_t>(stride),
             elements_span) ||
         !checked_add(
             elements_span,
             static_cast<std::uint64_t>(element_bytes),
             elements_span))) {
        detail = "accessor count/stride multiplication overflows";
        return MeshProfileFailure::accessor_out_of_range;
    }
    std::uint64_t accessor_end = 0;
    if (!checked_add(
            static_cast<std::uint64_t>(accessor.byteOffset),
            elements_span,
            accessor_end) ||
        accessor_end > static_cast<std::uint64_t>(view.byteLength)) {
        detail = "accessor exceeds its bufferView";
        return MeshProfileFailure::accessor_out_of_range;
    }
    std::uint64_t view_end = 0;
    if (!checked_add(
            static_cast<std::uint64_t>(view.byteOffset),
            static_cast<std::uint64_t>(view.byteLength),
            view_end) ||
        view_end > model.buffers[view.buffer].cesium.data.size()) {
        detail = "bufferView exceeds resolved buffer bytes";
        return MeshProfileFailure::accessor_out_of_range;
    }
    return MeshProfileFailure::none;
}

template <typename Variant>
bool accessor_variant_valid(const Variant& variant, std::int64_t count) {
    return std::visit(
        [count](const auto& view) {
            using View = std::decay_t<decltype(view)>;
            if constexpr (std::is_same_v<View, std::monostate>) {
                return false;
            } else {
                return view.status() == CesiumGltf::AccessorViewStatus::Valid &&
                       view.size() == count;
            }
        },
        variant);
}

bool exact_min_max(
    const CesiumGltf::Accessor& accessor,
    const glm::dvec3& minimum,
    const glm::dvec3& maximum) noexcept {
    if (accessor.min.size() != 3 || accessor.max.size() != 3) {
        return false;
    }
    for (glm::length_t index = 0; index < 3; ++index) {
        const double scale = std::max(
            {1.0,
             std::abs(minimum[index]),
             std::abs(maximum[index])});
        const double tolerance = scale * 1.0e-6;
        if (!finite(accessor.min[index]) || !finite(accessor.max[index]) ||
            std::abs(accessor.min[index] - minimum[index]) > tolerance ||
            std::abs(accessor.max[index] - maximum[index]) > tolerance) {
            return false;
        }
    }
    return true;
}

MeshProfileBuildResult decode_primitive(
    const CesiumGltf::Model& model,
    const CesiumGltf::MeshPrimitive& source,
    MeshCpuPrimitive& output,
    std::uint64_t& triangle_count) {
    if (source.mode != CesiumGltf::MeshPrimitive::Mode::TRIANGLES ||
        source.indices < 0 || !source.targets.empty()) {
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "only indexed TRIANGLES without morph targets are approved");
    }
    const auto position_attribute = source.attributes.find("POSITION");
    if (position_attribute == source.attributes.end()) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "primitive is missing POSITION");
    }
    for (const auto& [semantic, accessor] : source.attributes) {
        (void)accessor;
        if (semantic == "POSITION" || semantic == "NORMAL" ||
            semantic == "TEXCOORD_0" || semantic == "COLOR_0" ||
            semantic == "TANGENT" || semantic.starts_with("_")) {
            continue;
        }
        return build_failure(
            MeshProfileFailure::unsupported_profile,
            "attribute is outside mesh-profile-v1: " + semantic);
    }

    std::string detail;
    for (std::int32_t accessor_index :
         {position_attribute->second, source.indices}) {
        const MeshProfileFailure range_failure =
            validate_accessor_range(model, accessor_index, detail);
        if (range_failure != MeshProfileFailure::none) {
            return build_failure(range_failure, detail);
        }
    }
    const CesiumGltf::Accessor& position_accessor =
        model.accessors[position_attribute->second];
    if (position_accessor.componentType !=
            CesiumGltf::Accessor::ComponentType::FLOAT ||
        position_accessor.type != CesiumGltf::Accessor::Type::VEC3 ||
        position_accessor.normalized || position_accessor.count <= 0 ||
        static_cast<std::uint64_t>(position_accessor.count) >
            max_vertices_per_primitive) {
        return build_failure(
            position_accessor.count > 0 &&
                    static_cast<std::uint64_t>(position_accessor.count) >
                        max_vertices_per_primitive
                ? MeshProfileFailure::resource_limit_exceeded
                : MeshProfileFailure::unsupported_profile,
            "POSITION accessor is outside the approved float VEC3 profile");
    }
    const CesiumGltf::Accessor& index_accessor =
        model.accessors[source.indices];
    if ((index_accessor.componentType !=
             CesiumGltf::Accessor::ComponentType::UNSIGNED_SHORT &&
         index_accessor.componentType !=
             CesiumGltf::Accessor::ComponentType::UNSIGNED_INT) ||
        index_accessor.type != CesiumGltf::Accessor::Type::SCALAR ||
        index_accessor.normalized || index_accessor.count <= 0 ||
        (index_accessor.count % 3) != 0 ||
        static_cast<std::uint64_t>(index_accessor.count) >
            max_indices_per_primitive) {
        return build_failure(
            index_accessor.count > 0 &&
                    static_cast<std::uint64_t>(index_accessor.count) >
                        max_indices_per_primitive
                ? MeshProfileFailure::resource_limit_exceeded
                : MeshProfileFailure::unsupported_profile,
            "index accessor must be uint16/uint32 SCALAR triangles");
    }
    if (!checked_add(
            triangle_count,
            static_cast<std::uint64_t>(index_accessor.count / 3),
            triangle_count) ||
        triangle_count > max_triangles_per_tile) {
        return build_failure(
            MeshProfileFailure::resource_limit_exceeded,
            "triangle count exceeds mesh-profile-v1 limit");
    }

    const auto position_view =
        CesiumGltf::getPositionAccessorView(model, source);
    if (!accessor_variant_valid(position_view, position_accessor.count)) {
        return build_failure(
            MeshProfileFailure::accessor_out_of_range,
            "POSITION accessor view is invalid");
    }
    output.positions.reserve(
        static_cast<std::size_t>(position_accessor.count));
    glm::dvec3 minimum{std::numeric_limits<double>::infinity()};
    glm::dvec3 maximum{-std::numeric_limits<double>::infinity()};
    for (std::int64_t index = 0; index < position_accessor.count; ++index) {
        const auto value = std::visit(
            CesiumGltf::PositionFromAccessor{index},
            position_view);
        if (!value || !finite(*value)) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "POSITION contains NaN, infinity, or unreadable data");
        }
        minimum = glm::min(minimum, *value);
        maximum = glm::max(maximum, *value);
        output.positions.emplace_back(*value);
    }
    if (!exact_min_max(position_accessor, minimum, maximum)) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "POSITION min/max does not match decoded data");
    }
    output.minimum = minimum;
    output.maximum = maximum;

    const auto index_view =
        CesiumGltf::getIndexAccessorView(model, source);
    if (!accessor_variant_valid(index_view, index_accessor.count)) {
        return build_failure(
            MeshProfileFailure::accessor_out_of_range,
            "index accessor view is invalid");
    }
    output.indices.reserve(static_cast<std::size_t>(index_accessor.count));
    for (std::int64_t index = 0; index < index_accessor.count; ++index) {
        const std::int64_t value = std::visit(
            CesiumGltf::IndexFromAccessor{index},
            index_view);
        if (value < 0 || value >= position_accessor.count) {
            return build_failure(
                MeshProfileFailure::accessor_out_of_range,
                "index references a vertex outside POSITION");
        }
        output.indices.push_back(static_cast<std::uint32_t>(value));
    }

    const auto normal_attribute = source.attributes.find("NORMAL");
    if (normal_attribute != source.attributes.end()) {
        const MeshProfileFailure range_failure =
            validate_accessor_range(model, normal_attribute->second, detail);
        if (range_failure != MeshProfileFailure::none) {
            return build_failure(range_failure, detail);
        }
        const CesiumGltf::Accessor& accessor =
            model.accessors[normal_attribute->second];
        if (accessor.componentType !=
                CesiumGltf::Accessor::ComponentType::FLOAT ||
            accessor.type != CesiumGltf::Accessor::Type::VEC3 ||
            accessor.normalized || accessor.count != position_accessor.count) {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "NORMAL must be non-normalized float VEC3 matching POSITION");
        }
        const auto view = CesiumGltf::getNormalAccessorView(model, source);
        if (!accessor_variant_valid(view, accessor.count)) {
            return build_failure(
                MeshProfileFailure::accessor_out_of_range,
                "NORMAL accessor view is invalid");
        }
        output.normals.reserve(static_cast<std::size_t>(accessor.count));
        for (std::int64_t index = 0; index < accessor.count; ++index) {
            const auto value =
                std::visit(CesiumGltf::NormalFromAccessor{index}, view);
            if (!value || !finite(*value) ||
                glm::length(*value) <= std::numeric_limits<double>::epsilon()) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "NORMAL contains invalid or zero-length data");
            }
            output.normals.emplace_back(glm::normalize(*value));
        }
    }

    const auto texcoord_attribute = source.attributes.find("TEXCOORD_0");
    if (texcoord_attribute != source.attributes.end()) {
        const MeshProfileFailure range_failure =
            validate_accessor_range(model, texcoord_attribute->second, detail);
        if (range_failure != MeshProfileFailure::none) {
            return build_failure(range_failure, detail);
        }
        const CesiumGltf::Accessor& accessor =
            model.accessors[texcoord_attribute->second];
        const bool valid_component =
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::FLOAT ||
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::UNSIGNED_BYTE ||
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::UNSIGNED_SHORT;
        const bool normalization_valid =
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::FLOAT
                ? !accessor.normalized
                : accessor.normalized;
        if (!valid_component || !normalization_valid ||
            accessor.type != CesiumGltf::Accessor::Type::VEC2 ||
            accessor.count != position_accessor.count) {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "TEXCOORD_0 accessor is outside mesh-profile-v1");
        }
        const auto view =
            CesiumGltf::getTexCoordAccessorView(model, source, 0);
        if (!accessor_variant_valid(view, accessor.count)) {
            return build_failure(
                MeshProfileFailure::accessor_out_of_range,
                "TEXCOORD_0 accessor view is invalid");
        }
        output.texcoords.reserve(static_cast<std::size_t>(accessor.count));
        for (std::int64_t index = 0; index < accessor.count; ++index) {
            const auto value =
                std::visit(CesiumGltf::TexCoordFromAccessor{index}, view);
            if (!value || !finite(*value)) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "TEXCOORD_0 contains invalid data");
            }
            output.texcoords.emplace_back(*value);
        }
    }

    const auto color_attribute = source.attributes.find("COLOR_0");
    if (color_attribute != source.attributes.end()) {
        const MeshProfileFailure range_failure =
            validate_accessor_range(model, color_attribute->second, detail);
        if (range_failure != MeshProfileFailure::none) {
            return build_failure(range_failure, detail);
        }
        const CesiumGltf::Accessor& accessor =
            model.accessors[color_attribute->second];
        const bool valid_component =
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::FLOAT ||
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::UNSIGNED_BYTE ||
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::UNSIGNED_SHORT;
        const bool normalization_valid =
            accessor.componentType ==
                CesiumGltf::Accessor::ComponentType::FLOAT
                ? !accessor.normalized
                : accessor.normalized;
        if (!valid_component || !normalization_valid ||
            (accessor.type != CesiumGltf::Accessor::Type::VEC3 &&
             accessor.type != CesiumGltf::Accessor::Type::VEC4) ||
            accessor.count != position_accessor.count) {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "COLOR_0 accessor is outside mesh-profile-v1");
        }
        const auto view =
            CesiumGltf::getColorAccessorView(model, source, 0);
        if (!accessor_variant_valid(view, accessor.count)) {
            return build_failure(
                MeshProfileFailure::accessor_out_of_range,
                "COLOR_0 accessor view is invalid");
        }
        output.colors.reserve(static_cast<std::size_t>(accessor.count));
        for (std::int64_t index = 0; index < accessor.count; ++index) {
            const auto value =
                std::visit(CesiumGltf::ColorFromAccessor{index}, view);
            if (!value || !finite(*value)) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "COLOR_0 contains invalid data");
            }
            output.colors.emplace_back(*value);
        }
    }

    output.material = source.material;
    if (source.material >= static_cast<std::int32_t>(model.materials.size())) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "primitive material index is out of range");
    }

    if (output.normals.empty()) {
        std::vector<glm::vec3> flat_positions;
        std::vector<glm::vec3> flat_normals;
        std::vector<glm::vec2> flat_texcoords;
        std::vector<glm::vec4> flat_colors;
        std::vector<std::uint32_t> flat_indices;
        flat_positions.reserve(output.indices.size());
        flat_normals.reserve(output.indices.size());
        flat_indices.reserve(output.indices.size());
        if (!output.texcoords.empty()) {
            flat_texcoords.reserve(output.indices.size());
        }
        if (!output.colors.empty()) {
            flat_colors.reserve(output.indices.size());
        }
        for (std::size_t triangle = 0; triangle < output.indices.size();
             triangle += 3) {
            const glm::vec3 a = output.positions[output.indices[triangle]];
            const glm::vec3 b = output.positions[output.indices[triangle + 1]];
            const glm::vec3 c = output.positions[output.indices[triangle + 2]];
            const glm::vec3 cross = glm::cross(b - a, c - a);
            if (!finite(glm::dvec3{cross}) ||
                glm::length(cross) <= std::numeric_limits<float>::epsilon()) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "degenerate triangle cannot produce a flat normal");
            }
            const glm::vec3 normal = glm::normalize(cross);
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const std::uint32_t old_index =
                    output.indices[triangle + corner];
                flat_positions.push_back(output.positions[old_index]);
                flat_normals.push_back(normal);
                if (!output.texcoords.empty()) {
                    flat_texcoords.push_back(output.texcoords[old_index]);
                }
                if (!output.colors.empty()) {
                    flat_colors.push_back(output.colors[old_index]);
                }
                flat_indices.push_back(
                    static_cast<std::uint32_t>(flat_indices.size()));
            }
        }
        output.positions = std::move(flat_positions);
        output.normals = std::move(flat_normals);
        output.texcoords = std::move(flat_texcoords);
        output.colors = std::move(flat_colors);
        output.indices = std::move(flat_indices);
    }

    if (output.colors.empty()) {
        output.colors.assign(output.positions.size(), glm::vec4{1.0F});
    }
    return {};
}

bool valid_texture_info(
    const CesiumGltf::TextureInfo& info,
    std::size_t texture_count) noexcept {
    return info.texCoord == 0 && info.index >= 0 &&
           static_cast<std::size_t>(info.index) < texture_count;
}

MeshProfileBuildResult decode_materials_and_textures(
    const CesiumGltf::Model& model,
    MeshCpuPayload& payload) {
    payload.materials.reserve(model.materials.size());
    for (const CesiumGltf::Material& material : model.materials) {
        if (!material.extensions.empty() ||
            (material.alphaMode != "OPAQUE" &&
             material.alphaMode != "MASK" &&
             material.alphaMode != "BLEND") ||
            !finite(material.alphaCutoff) ||
            material.emissiveFactor.size() != 3) {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "material extension, alpha mode, or factor is outside profile");
        }
        MeshCpuMaterial output;
        output.alpha_mode =
            material.alphaMode == "MASK" ? 1U
            : material.alphaMode == "BLEND" ? 2U
                                             : 0U;
        output.alpha_cutoff = material.alphaCutoff;
        output.double_sided = material.doubleSided;
        output.emissive_factor = glm::dvec3{
            material.emissiveFactor[0],
            material.emissiveFactor[1],
            material.emissiveFactor[2]};
        if (!finite(output.emissive_factor)) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "emissive factor contains NaN or infinity");
        }
        if (material.pbrMetallicRoughness) {
            const auto& pbr = *material.pbrMetallicRoughness;
            if (!pbr.extensions.empty() || pbr.baseColorFactor.size() != 4 ||
                !finite(pbr.metallicFactor) ||
                !finite(pbr.roughnessFactor)) {
                return build_failure(
                    MeshProfileFailure::unsupported_profile,
                    "PBR material fields are outside mesh-profile-v1");
            }
            output.base_color_factor = glm::dvec4{
                pbr.baseColorFactor[0],
                pbr.baseColorFactor[1],
                pbr.baseColorFactor[2],
                pbr.baseColorFactor[3]};
            output.metallic_factor = pbr.metallicFactor;
            output.roughness_factor = pbr.roughnessFactor;
            if (!finite(output.base_color_factor)) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "base color factor contains NaN or infinity");
            }
            if (pbr.baseColorTexture) {
                if (!valid_texture_info(
                        *pbr.baseColorTexture,
                        model.textures.size())) {
                    return build_failure(
                        MeshProfileFailure::unsupported_profile,
                        "base color texture requires valid TEXCOORD_0");
                }
                output.base_color_texture = pbr.baseColorTexture->index;
            }
            if (pbr.metallicRoughnessTexture) {
                if (!valid_texture_info(
                        *pbr.metallicRoughnessTexture,
                        model.textures.size())) {
                    return build_failure(
                        MeshProfileFailure::unsupported_profile,
                        "metallic-roughness texture requires valid TEXCOORD_0");
                }
                output.metallic_roughness_texture =
                    pbr.metallicRoughnessTexture->index;
            }
        }
        if (material.normalTexture) {
            if (!valid_texture_info(
                    *material.normalTexture,
                    model.textures.size()) ||
                !finite(material.normalTexture->scale)) {
                return build_failure(
                    MeshProfileFailure::unsupported_profile,
                    "normal texture requires valid TEXCOORD_0 and scale");
            }
            output.normal_texture = material.normalTexture->index;
            output.normal_scale = material.normalTexture->scale;
        }
        if (material.occlusionTexture) {
            if (!valid_texture_info(
                    *material.occlusionTexture,
                    model.textures.size()) ||
                !finite(material.occlusionTexture->strength)) {
                return build_failure(
                    MeshProfileFailure::unsupported_profile,
                    "occlusion texture requires valid TEXCOORD_0 and strength");
            }
            output.occlusion_texture = material.occlusionTexture->index;
            output.occlusion_strength = material.occlusionTexture->strength;
        }
        if (material.emissiveTexture) {
            if (!valid_texture_info(
                    *material.emissiveTexture,
                    model.textures.size())) {
                return build_failure(
                    MeshProfileFailure::unsupported_profile,
                    "emissive texture requires valid TEXCOORD_0");
            }
            output.emissive_texture = material.emissiveTexture->index;
        }
        payload.materials.push_back(std::move(output));
    }

    std::uint64_t total_texture_bytes = 0;
    payload.textures.reserve(model.textures.size());
    for (const CesiumGltf::Texture& texture : model.textures) {
        if (!texture.extensions.empty() || texture.source < 0 ||
            static_cast<std::size_t>(texture.source) >= model.images.size() ||
            texture.sampler >= static_cast<std::int32_t>(model.samplers.size())) {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "texture source, sampler, or extension is outside profile");
        }
        const CesiumGltf::Image& image = model.images[texture.source];
        if (!image.pAsset) {
            return build_failure(
                MeshProfileFailure::dependency_unresolved,
                "texture image has not been resolved and decoded");
        }
        const CesiumImage::ImageAsset& asset = *image.pAsset;
        std::uint64_t expected_bytes = 0;
        std::uint64_t pixels = 0;
        if (asset.width < 1 || asset.width > max_image_dimension ||
            asset.height < 1 || asset.height > max_image_dimension ||
            asset.channels < 1 || asset.channels > 4 ||
            asset.bytesPerChannel != 1 ||
            asset.compressedPixelFormat !=
                CesiumImage::GpuCompressedPixelFormat::NONE ||
            !asset.mipPositions.empty() ||
            !checked_mul(
                static_cast<std::uint64_t>(asset.width),
                static_cast<std::uint64_t>(asset.height),
                pixels) ||
            !checked_mul(
                pixels,
                static_cast<std::uint64_t>(asset.channels),
                expected_bytes) ||
            expected_bytes != asset.pixelData.size() ||
            expected_bytes > max_decoded_image_bytes ||
            !checked_add(
                total_texture_bytes,
                expected_bytes,
                total_texture_bytes) ||
            total_texture_bytes > max_texture_bytes) {
            return build_failure(
                asset.width > max_image_dimension ||
                        asset.height > max_image_dimension ||
                        expected_bytes > max_decoded_image_bytes ||
                        total_texture_bytes > max_texture_bytes
                    ? MeshProfileFailure::resource_limit_exceeded
                    : MeshProfileFailure::decode_failed,
                "decoded texture violates dimension, format, mip, or byte limit");
        }
        MeshCpuTexture output;
        output.width = asset.width;
        output.height = asset.height;
        output.channels = asset.channels;
        output.bytes_per_channel = asset.bytesPerChannel;
        if (texture.sampler >= 0) {
            const CesiumGltf::Sampler& sampler =
                model.samplers[texture.sampler];
            const auto valid_wrap = [](std::int32_t value) {
                return value == 10497 || value == 33071 || value == 33648;
            };
            const auto valid_mag = [](std::int32_t value) {
                return value == 9728 || value == 9729;
            };
            const auto valid_min = [](std::int32_t value) {
                return value == 9728 || value == 9729 || value == 9984 ||
                       value == 9985 || value == 9986 || value == 9987;
            };
            if (!sampler.extensions.empty() ||
                !valid_wrap(sampler.wrapS) ||
                !valid_wrap(sampler.wrapT) ||
                (sampler.magFilter && !valid_mag(*sampler.magFilter)) ||
                (sampler.minFilter && !valid_min(*sampler.minFilter))) {
                return build_failure(
                    MeshProfileFailure::unsupported_profile,
                    "texture sampler is outside mesh-profile-v1");
            }
            output.wrap_s = sampler.wrapS;
            output.wrap_t = sampler.wrapT;
            output.mag_filter = sampler.magFilter.value_or(9729);
            output.min_filter = sampler.minFilter.value_or(9987);
        }
        output.pixels = asset.pixelData;
        payload.textures.push_back(std::move(output));
    }
    payload.bytes.decoded_texture_bytes = total_texture_bytes;
    return {};
}

glm::dmat4 node_local_transform(
    const CesiumGltf::Node& node,
    const rapidjson::Value& json_node,
    bool& valid) {
    valid = false;
    const bool has_matrix = json_node.HasMember("matrix");
    const bool has_trs = json_node.HasMember("translation") ||
                         json_node.HasMember("rotation") ||
                         json_node.HasMember("scale");
    if (has_matrix && has_trs) {
        return glm::dmat4{1.0};
    }
    if (has_matrix) {
        if (node.matrix.size() != 16) {
            return glm::dmat4{1.0};
        }
        glm::dmat4 output{1.0};
        for (glm::length_t column = 0; column < 4; ++column) {
            for (glm::length_t row = 0; row < 4; ++row) {
                output[column][row] = node.matrix[column * 4 + row];
            }
        }
        valid = finite(output);
        return output;
    }
    if (node.translation.size() != 3 || node.rotation.size() != 4 ||
        node.scale.size() != 3) {
        return glm::dmat4{1.0};
    }
    const glm::dvec3 translation{
        node.translation[0],
        node.translation[1],
        node.translation[2]};
    glm::dquat rotation{
        node.rotation[3],
        node.rotation[0],
        node.rotation[1],
        node.rotation[2]};
    const glm::dvec3 scale{node.scale[0], node.scale[1], node.scale[2]};
    if (!finite(translation) ||
        !finite(glm::dvec4{
            rotation.x,
            rotation.y,
            rotation.z,
            rotation.w}) ||
        !finite(scale) ||
        glm::length(rotation) <= std::numeric_limits<double>::epsilon() ||
        scale.x == 0.0 || scale.y == 0.0 || scale.z == 0.0) {
        return glm::dmat4{1.0};
    }
    rotation = glm::normalize(rotation);
    const glm::dmat4 output =
        glm::translate(glm::dmat4{1.0}, translation) *
        glm::mat4_cast(rotation) *
        glm::scale(glm::dmat4{1.0}, scale);
    valid = finite(output);
    return output;
}

MeshProfileBuildResult build_instances(
    const rapidjson::Document& document,
    const CesiumGltf::Model& model,
    const std::vector<MeshRange>& mesh_ranges,
    const glm::dmat4& axis_transform,
    const glm::dvec3& rtc_center,
    const glm::dmat4& tile_transform,
    MeshCpuPayload& payload) {
    const auto json_nodes_member = document.FindMember("nodes");
    if (json_nodes_member == document.MemberEnd() ||
        !json_nodes_member->value.IsArray() ||
        json_nodes_member->value.Size() != model.nodes.size()) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "node JSON and Cesium model differ");
    }
    const auto& roots = model.scenes[0].nodes;
    std::vector<std::uint8_t> state(model.nodes.size(), 0);
    std::vector<std::uint16_t> parent_count(model.nodes.size(), 0);
    for (const CesiumGltf::Node& node : model.nodes) {
        for (std::int32_t child : node.children) {
            if (child < 0 ||
                static_cast<std::size_t>(child) >= model.nodes.size() ||
                ++parent_count[child] > 1) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "node child is invalid or has multiple parents");
            }
        }
    }
    for (std::int32_t root : roots) {
        if (root < 0 || static_cast<std::size_t>(root) >= model.nodes.size() ||
            parent_count[root] != 0) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "scene root is invalid or has a parent");
        }
    }

    const glm::dmat4 rtc_transform =
        glm::translate(glm::dmat4{1.0}, rtc_center);
    std::function<MeshProfileBuildResult(
        std::int32_t,
        std::uint32_t,
        const glm::dmat4&)>
        visit;
    visit = [&](std::int32_t node_index,
                std::uint32_t depth,
                const glm::dmat4& parent_transform)
        -> MeshProfileBuildResult {
        if (depth > 16) {
            return build_failure(
                MeshProfileFailure::resource_limit_exceeded,
                "node hierarchy exceeds depth 16");
        }
        if (state[node_index] == 1) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "cyclic node hierarchy is rejected");
        }
        if (state[node_index] == 2) {
            return {};
        }
        state[node_index] = 1;
        const CesiumGltf::Node& node = model.nodes[node_index];
        const rapidjson::Value& json_node =
            json_nodes_member->value[static_cast<rapidjson::SizeType>(
                node_index)];
        if (!json_node.IsObject() || node.skin >= 0 ||
            !node.weights.empty()) {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "node skins, weights, or malformed objects are rejected");
        }
        bool valid_transform = false;
        const glm::dmat4 local =
            node_local_transform(node, json_node, valid_transform);
        if (!valid_transform) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "node matrix/TRS is mixed, singular, or non-finite");
        }
        const glm::dmat4 cumulative = parent_transform * local;
        if (!finite(cumulative)) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "cumulative node transform is non-finite");
        }
        if (node.mesh >= 0) {
            if (static_cast<std::size_t>(node.mesh) >= mesh_ranges.size()) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "node mesh index is out of range");
            }
            const MeshRange range = mesh_ranges[node.mesh];
            const glm::dmat4 content_transform =
                tile_transform * rtc_transform * axis_transform * cumulative;
            const double determinant =
                glm::determinant(glm::dmat3{content_transform});
            if (!finite(content_transform) || !finite(determinant) ||
                determinant == 0.0) {
                return build_failure(
                    MeshProfileFailure::invalid_content,
                    "composed content transform is singular or non-finite");
            }
            payload.instances.push_back({
                range.begin,
                range.count,
                cumulative,
                content_transform,
                determinant < 0.0,
            });
        }
        for (std::int32_t child : node.children) {
            MeshProfileBuildResult child_result =
                visit(child, depth + 1, cumulative);
            if (child_result.failure != MeshProfileFailure::none) {
                return child_result;
            }
        }
        state[node_index] = 2;
        return {};
    };

    for (std::int32_t root : roots) {
        MeshProfileBuildResult result = visit(root, 1, glm::dmat4{1.0});
        if (result.failure != MeshProfileFailure::none) {
            return result;
        }
    }
    if (payload.instances.empty()) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "default scene contains no mesh instances");
    }
    return {};
}

void finalize_byte_accounting(MeshCpuPayload& payload) {
    for (const MeshCpuPrimitive& primitive : payload.primitives) {
        payload.bytes.geometry_bytes +=
            primitive.positions.size() * sizeof(glm::vec3) +
            primitive.normals.size() * sizeof(glm::vec3) +
            primitive.texcoords.size() * sizeof(glm::vec2) +
            primitive.colors.size() * sizeof(glm::vec4);
        payload.bytes.index_bytes +=
            primitive.indices.size() * sizeof(std::uint32_t);
    }
    payload.bytes.material_bytes =
        payload.materials.size() * sizeof(MeshCpuMaterial);
    payload.bytes.temporary_peak_bytes =
        payload.bytes.container_bytes + payload.bytes.decoded_total_bytes();
}

} // namespace

std::string_view mesh_profile_failure_name(
    MeshProfileFailure failure) noexcept {
    switch (failure) {
    case MeshProfileFailure::none:
        return "NONE";
    case MeshProfileFailure::unsupported_profile:
        return "UNSUPPORTED_PROFILE";
    case MeshProfileFailure::invalid_content:
        return "INVALID_CONTENT";
    case MeshProfileFailure::malformed_container:
        return "MALFORMED_CONTAINER";
    case MeshProfileFailure::accessor_out_of_range:
        return "ACCESSOR_OUT_OF_RANGE";
    case MeshProfileFailure::dependency_unresolved:
        return "DEPENDENCY_UNRESOLVED";
    case MeshProfileFailure::dependency_escaped_root:
        return "DEPENDENCY_ESCAPED_ROOT";
    case MeshProfileFailure::resource_limit_exceeded:
        return "RESOURCE_LIMIT_EXCEEDED";
    case MeshProfileFailure::budget_exceeded:
        return "BUDGET_EXCEEDED";
    case MeshProfileFailure::decode_failed:
        return "DECODE_FAILED";
    case MeshProfileFailure::device_upload_failed:
        return "DEVICE_UPLOAD_FAILED";
    case MeshProfileFailure::cancelled:
        return "CANCELLED";
    }
    return "INVALID_CONTENT";
}

MeshContainerValidation validate_mesh_profile_v1_container(
    std::span<const std::byte> bytes) noexcept {
    try {
        if (bytes.size() > max_container_bytes) {
            return container_failure(
                MeshProfileFailure::resource_limit_exceeded,
                "container exceeds 320 MiB mesh-profile-v1 limit");
        }
        if (bytes_equal(bytes, 0, "glTF")) {
            return validate_glb(bytes, 0, MeshContainerKind::glb);
        }
        return validate_b3dm(bytes);
    } catch (const std::bad_alloc&) {
        return container_failure(
            MeshProfileFailure::resource_limit_exceeded,
            "container validation allocation failed");
    } catch (...) {
        return container_failure(
            MeshProfileFailure::invalid_content,
            "container validation raised an unexpected exception");
    }
}

MeshProfileBuildResult build_mesh_profile_v1_payload(
    std::span<const std::byte> source_bytes,
    const CesiumGltf::Model& model,
    SpatialAdapterOwnerId owner_id,
    SpatialGeneration generation,
    const glm::dmat4& tile_transform,
    CesiumGeometry::Axis gltf_up_axis) noexcept {
    try {
        if (owner_id == 0 || generation == 0 || !finite(tile_transform)) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "payload owner, generation, and tile transform must be valid");
        }
        if (gltf_up_axis != CesiumGeometry::Axis::Y) {
            return build_failure(
                MeshProfileFailure::unsupported_profile,
                "mesh-profile-v1 freezes glTF Y-up input");
        }

        MeshProfileBuildResult failure;
        std::optional<ParsedDocument> parsed = parse_document(
            source_bytes,
            validate_mesh_profile_v1_container(source_bytes),
            failure);
        if (!parsed) {
            return failure;
        }

        glm::dvec3 rtc_center{0.0};
        bool has_rtc = false;
        MeshProfileBuildResult document_result = validate_document_profile(
            parsed->document,
            parsed->container,
            model,
            rtc_center,
            has_rtc);
        if (document_result.failure != MeshProfileFailure::none) {
            return document_result;
        }

        auto payload = std::make_shared<MeshCpuPayload>();
        payload->owner_id = owner_id;
        payload->generation = generation;
        payload->container_kind = parsed->container.kind;
        payload->bytes.container_bytes = source_bytes.size();

        std::vector<MeshRange> mesh_ranges;
        mesh_ranges.reserve(model.meshes.size());
        std::uint64_t triangle_count = 0;
        for (const CesiumGltf::Mesh& mesh : model.meshes) {
            MeshRange range{
                static_cast<std::uint32_t>(payload->primitives.size()),
                static_cast<std::uint32_t>(mesh.primitives.size())};
            for (const CesiumGltf::MeshPrimitive& primitive : mesh.primitives) {
                MeshCpuPrimitive decoded;
                MeshProfileBuildResult primitive_result = decode_primitive(
                    model,
                    primitive,
                    decoded,
                    triangle_count);
                if (primitive_result.failure != MeshProfileFailure::none) {
                    return primitive_result;
                }
                payload->primitives.push_back(std::move(decoded));
            }
            mesh_ranges.push_back(range);
        }
        if (payload->primitives.empty()) {
            return build_failure(
                MeshProfileFailure::invalid_content,
                "model contains no approved primitives");
        }

        MeshProfileBuildResult material_result =
            decode_materials_and_textures(model, *payload);
        if (material_result.failure != MeshProfileFailure::none) {
            return material_result;
        }
        for (const MeshCpuPrimitive& primitive : payload->primitives) {
            const bool uses_texture =
                primitive.material >= 0 &&
                (payload->materials[primitive.material].base_color_texture >= 0 ||
                 payload->materials[primitive.material]
                         .metallic_roughness_texture >= 0 ||
                 payload->materials[primitive.material].normal_texture >= 0 ||
                 payload->materials[primitive.material].occlusion_texture >= 0 ||
                 payload->materials[primitive.material].emissive_texture >= 0);
            if (uses_texture && primitive.texcoords.empty()) {
                return build_failure(
                    MeshProfileFailure::unsupported_profile,
                    "textured primitive is missing TEXCOORD_0");
            }
        }

        const glm::dmat4 axis_transform{
            1.0, 0.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, -1.0, 0.0, 0.0,
            0.0, 0.0, 0.0, 1.0};
        MeshProfileBuildResult instance_result = build_instances(
            parsed->document,
            model,
            mesh_ranges,
            axis_transform,
            rtc_center,
            tile_transform,
            *payload);
        if (instance_result.failure != MeshProfileFailure::none) {
            return instance_result;
        }
        payload->transform_trace = {
            1,
            1,
            static_cast<std::uint8_t>(has_rtc ? 1 : 0),
            1,
            0,
            0,
        };
        finalize_byte_accounting(*payload);
        if (payload->bytes.decoded_total_bytes() > max_decoded_bytes) {
            return build_failure(
                MeshProfileFailure::resource_limit_exceeded,
                "decoded payload exceeds 384 MiB mesh-profile-v1 limit");
        }

        MeshProfileBuildResult result;
        result.failure = MeshProfileFailure::none;
        result.payload = std::move(payload);
        return result;
    } catch (const std::bad_alloc&) {
        return build_failure(
            MeshProfileFailure::resource_limit_exceeded,
            "payload allocation failed");
    } catch (...) {
        return build_failure(
            MeshProfileFailure::invalid_content,
            "payload construction raised an unexpected exception");
    }
}

} // namespace gdspatial::mesh
