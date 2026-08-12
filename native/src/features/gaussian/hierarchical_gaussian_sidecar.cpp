#include <gdspatial/gaussian/hierarchical_gaussian_sidecar.h>

#include <gdspatial/gaussian/hierarchical_gaussian_chunk_contract.h>

#include <picosha2.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gdspatial::gaussian {

std::string hierarchical_gaussian_payload_artifact_id(
    std::string_view source_sha256,
    std::string_view payload_sha256,
    std::uint64_t payload_bytes,
    std::uint64_t chunk_count) {
    const std::string canonical =
        "{\"chunk_count\":" + std::to_string(chunk_count) +
        ",\"identity_version\":\"" +
        std::string(hierarchical_chunk_payload_identity) +
        "\",\"layout_identity\":\"" +
        std::string(hierarchical_chunk_layout_identity) +
        "\",\"payload_bytes\":" + std::to_string(payload_bytes) +
        ",\"payload_sha256\":\"" + std::string(payload_sha256) +
        "\",\"schema_version\":\"" +
        std::string(hierarchical_chunk_manifest_schema) +
        "\",\"source_sha256\":\"" + std::string(source_sha256) + "\"}";
    return std::string(hierarchical_chunk_payload_identity) + "-" +
        picosha2::hash256_hex_string(canonical.begin(), canonical.end());
}

namespace {

using JsonValue = rapidjson::Value;

[[nodiscard]] HierarchicalGaussianSidecarParseResult reject(
    HierarchicalGaussianSidecarResult result,
    std::string diagnostic) {
    HierarchicalGaussianSidecarParseResult output;
    output.result = result;
    output.diagnostic = std::move(diagnostic);
    return output;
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

[[nodiscard]] bool checked_multiply(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

[[nodiscard]] const JsonValue* member(
    const JsonValue& object,
    std::string_view name) noexcept {
    if (!object.IsObject()) {
        return nullptr;
    }
    const auto found = object.FindMember(rapidjson::StringRef(
        name.data(), static_cast<rapidjson::SizeType>(name.size())));
    return found == object.MemberEnd() ? nullptr : &found->value;
}

[[nodiscard]] bool exact_string(
    const JsonValue* value,
    std::string_view expected) noexcept {
    return value != nullptr && value->IsString() &&
        std::string_view(value->GetString(), value->GetStringLength()) ==
            expected;
}

[[nodiscard]] bool read_string(
    const JsonValue& object,
    std::string_view name,
    std::string& output) {
    const JsonValue* value = member(object, name);
    if (value == nullptr || !value->IsString()) {
        return false;
    }
    output.assign(value->GetString(), value->GetStringLength());
    return true;
}

[[nodiscard]] bool read_u64(
    const JsonValue& object,
    std::string_view name,
    std::uint64_t& output) noexcept {
    const JsonValue* value = member(object, name);
    if (value == nullptr || !value->IsUint64()) {
        return false;
    }
    output = value->GetUint64();
    return true;
}

[[nodiscard]] bool read_u32(
    const JsonValue& object,
    std::string_view name,
    std::uint32_t& output) noexcept {
    const JsonValue* value = member(object, name);
    if (value == nullptr || !value->IsUint()) {
        return false;
    }
    output = value->GetUint();
    return true;
}

[[nodiscard]] bool exact_u64(
    const JsonValue& object,
    std::string_view name,
    std::uint64_t expected) noexcept {
    std::uint64_t actual = 0;
    return read_u64(object, name, actual) && actual == expected;
}

[[nodiscard]] bool read_double(
    const JsonValue& object,
    std::string_view name,
    double& output) noexcept {
    const JsonValue* value = member(object, name);
    if (value == nullptr || !value->IsNumber()) {
        return false;
    }
    output = value->GetDouble();
    return std::isfinite(output);
}

[[nodiscard]] bool read_bool(
    const JsonValue& object,
    std::string_view name,
    bool& output) noexcept {
    const JsonValue* value = member(object, name);
    if (value == nullptr || !value->IsBool()) {
        return false;
    }
    output = value->GetBool();
    return true;
}

[[nodiscard]] bool read_vector3(
    const JsonValue& object,
    std::string_view name,
    std::array<double, 3>& output) noexcept {
    const JsonValue* value = member(object, name);
    if (value == nullptr || !value->IsArray() || value->Size() != 3) {
        return false;
    }
    for (rapidjson::SizeType axis = 0; axis < 3; ++axis) {
        if (!(*value)[axis].IsNumber()) {
            return false;
        }
        output[axis] = (*value)[axis].GetDouble();
        if (!std::isfinite(output[axis])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_hash(std::string_view hash) noexcept {
    return hash.size() == 64 &&
        std::all_of(hash.begin(), hash.end(), [](char character) {
            return (character >= '0' && character <= '9') ||
                (character >= 'a' && character <= 'f');
        });
}

[[nodiscard]] bool valid_normalized_relative_uri(
    std::string_view uri,
    std::string_view extension) noexcept {
    if (uri.empty() || uri.size() > hierarchical_chunk_maximum_uri_bytes ||
        uri.front() == '/' || uri.front() == '\\' ||
        uri.find('\\') != std::string_view::npos ||
        uri.find('?') != std::string_view::npos ||
        uri.find('#') != std::string_view::npos ||
        uri.find(':') != std::string_view::npos ||
        uri.find('%') != std::string_view::npos || !uri.ends_with(extension)) {
        return false;
    }
    std::size_t start = 0;
    while (start <= uri.size()) {
        const std::size_t end = uri.find('/', start);
        const std::string_view component = uri.substr(
            start,
            end == std::string_view::npos ? uri.size() - start
                                          : end - start);
        if (component.empty() || component == "." || component == "..") {
            return false;
        }
        for (const unsigned char character : component) {
            if (character < 0x20U || character == 0x7fU) {
                return false;
            }
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return true;
}

// Keep runtime duplicate detection aligned with the builder's local-file
// identity. Windows resource paths are case-insensitive, while the sidecar
// intentionally retains the URI spelling for diagnostics and routing.
[[nodiscard]] std::string filesystem_identity(std::string_view uri) {
    std::string result(uri);
    for (char& character : result) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return result;
}

[[nodiscard]] bool valid_bounds(
    const std::array<double, 3>& minimum,
    const std::array<double, 3>& maximum) noexcept {
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(minimum[axis]) ||
            !std::isfinite(maximum[axis]) ||
            minimum[axis] > maximum[axis]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool equivalent_world_bounds(
    const HierarchicalGaussianChunk& chunk) noexcept {
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double expected_min =
            chunk.source_center[axis] + chunk.aabb_min[axis];
        const double expected_max =
            chunk.source_center[axis] + chunk.aabb_max[axis];
        const double scale = std::max({
            1.0,
            std::abs(expected_min),
            std::abs(expected_max),
        });
        const double tolerance = scale * 1.0e-12;
        if (std::abs(expected_min - chunk.world_aabb_min[axis]) > tolerance ||
            std::abs(expected_max - chunk.world_aabb_max[axis]) > tolerance) {
            return false;
        }
    }
    return true;
}

template <typename Writer>
[[nodiscard]] bool write_canonical_value(
    const JsonValue& value,
    Writer& writer) {
    if (value.IsObject()) {
        using Member = JsonValue::Member;
        std::vector<const Member*> members;
        members.reserve(value.MemberCount());
        for (auto iterator = value.MemberBegin();
             iterator != value.MemberEnd(); ++iterator) {
            members.push_back(&*iterator);
        }
        std::sort(
            members.begin(),
            members.end(),
            [](const Member* left, const Member* right) {
                return std::string_view(
                           left->name.GetString(),
                           left->name.GetStringLength()) <
                    std::string_view(
                           right->name.GetString(),
                           right->name.GetStringLength());
            });
        for (std::size_t index = 1; index < members.size(); ++index) {
            if (std::string_view(
                    members[index - 1]->name.GetString(),
                    members[index - 1]->name.GetStringLength()) ==
                std::string_view(
                    members[index]->name.GetString(),
                    members[index]->name.GetStringLength())) {
                return false;
            }
        }
        writer.StartObject();
        for (const Member* entry : members) {
            writer.Key(entry->name.GetString(), entry->name.GetStringLength());
            if (!write_canonical_value(entry->value, writer)) {
                return false;
            }
        }
        writer.EndObject();
        return true;
    }
    if (value.IsArray()) {
        writer.StartArray();
        for (const JsonValue& element : value.GetArray()) {
            if (!write_canonical_value(element, writer)) {
                return false;
            }
        }
        writer.EndArray();
        return true;
    }
    if (value.IsString()) {
        writer.String(value.GetString(), value.GetStringLength());
        return true;
    }
    if (value.IsBool()) {
        writer.Bool(value.GetBool());
        return true;
    }
    if (value.IsUint64()) {
        writer.Uint64(value.GetUint64());
        return true;
    }
    if (value.IsInt64()) {
        writer.Int64(value.GetInt64());
        return true;
    }
    if (value.IsDouble()) {
        writer.Double(value.GetDouble());
        return true;
    }
    if (value.IsNull()) {
        writer.Null();
        return true;
    }
    return false;
}

[[nodiscard]] bool canonical_json_matches(
    const rapidjson::Document& document,
    std::span<const std::byte> source) {
    if (source.size() < 2 || source.back() != std::byte{'\n'} ||
        source[source.size() - 2] != std::byte{'}'}) {
        return false;
    }
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    if (!write_canonical_value(document, writer)) {
        return false;
    }
    const std::string_view canonical(buffer.GetString(), buffer.GetSize());
    const std::string_view actual(
        reinterpret_cast<const char*>(source.data()), source.size() - 1);
    return canonical == actual;
}

[[nodiscard]] HierarchicalGaussianSidecarResult parse_lod(
    const JsonValue& value,
    std::uint32_t expected_index,
    std::uint32_t chunk_count,
    std::uint32_t previous_count,
    std::uint64_t expected_offset,
    HierarchicalGaussianLodRange& output) {
    if (!value.IsObject() ||
        !read_u32(value, "index", output.index) ||
        !read_double(value, "fraction", output.fraction) ||
        !read_u32(value, "count", output.cumulative_count) ||
        !read_u32(value, "delta_count", output.delta_count) ||
        !read_double(value, "object_error", output.object_error) ||
        !read_u64(value, "offset", output.offset) ||
        !read_u64(value, "length", output.length) ||
        !read_string(value, "sha256", output.sha256) ||
        !read_bool(value, "protected", output.protected_level) ||
        output.index != expected_index ||
        !exact_string(
            member(value, "name"),
            hierarchical_chunk_lod_names[expected_index]) ||
        output.fraction !=
            hierarchical_chunk_lod_fractions[expected_index] ||
        !valid_hash(output.sha256)) {
        return HierarchicalGaussianSidecarResult::invalid_lod;
    }
    const std::uint32_t expected_count = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(
            chunk_count,
            std::max<std::uint64_t>(
                1,
                static_cast<std::uint64_t>(std::ceil(
                    static_cast<double>(chunk_count) * output.fraction)))));
    if (output.cumulative_count != expected_count ||
        output.cumulative_count < previous_count ||
        output.delta_count != output.cumulative_count - previous_count) {
        return HierarchicalGaussianSidecarResult::invalid_lod;
    }
    std::uint64_t expected_length = 0;
    if (!checked_multiply(
            output.delta_count,
            hierarchical_chunk_payload_record_bytes,
            expected_length)) {
        return HierarchicalGaussianSidecarResult::arithmetic_overflow;
    }
    if (output.length != expected_length) {
        return HierarchicalGaussianSidecarResult::invalid_lod;
    }
    if (output.offset % hierarchical_chunk_payload_range_alignment != 0 ||
        output.length % hierarchical_chunk_payload_range_alignment != 0) {
        return HierarchicalGaussianSidecarResult::range_misaligned;
    }
    if (output.offset < expected_offset) {
        return HierarchicalGaussianSidecarResult::range_overlap;
    }
    if (output.offset != expected_offset) {
        return HierarchicalGaussianSidecarResult::invalid_lod;
    }
    if (output.protected_level != (expected_index <= 1U) ||
        (expected_index == 4U
             ? output.object_error != 0.0
             : output.object_error < 0.0)) {
        return HierarchicalGaussianSidecarResult::invalid_lod;
    }
    return HierarchicalGaussianSidecarResult::accepted;
}

[[nodiscard]] HierarchicalGaussianSidecarResult parse_chunk(
    const JsonValue& value,
    std::uint32_t expected_id,
    std::uint64_t& payload_cursor,
    std::uint64_t payload_bytes,
    HierarchicalGaussianChunk& output) {
    if (!value.IsObject() || !read_u32(value, "id", output.id) ||
        !read_u32(value, "count", output.point_count) ||
        !read_vector3(value, "source_center", output.source_center) ||
        !read_vector3(value, "aabb_min", output.aabb_min) ||
        !read_vector3(value, "aabb_max", output.aabb_max) ||
        !read_vector3(value, "world_aabb_min", output.world_aabb_min) ||
        !read_vector3(value, "world_aabb_max", output.world_aabb_max) ||
        !read_double(value, "density", output.density) ||
        !read_bool(value, "protected", output.protected_chunk) ||
        output.id != expected_id || output.point_count == 0 ||
        output.point_count > hierarchical_chunk_maximum_splats ||
        output.density <= 0.0 || !output.protected_chunk ||
        !valid_bounds(output.aabb_min, output.aabb_max) ||
        !valid_bounds(output.world_aabb_min, output.world_aabb_max) ||
        !equivalent_world_bounds(output)) {
        return HierarchicalGaussianSidecarResult::invalid_chunk;
    }
    const JsonValue* lods = member(value, "lods");
    if (lods == nullptr || !lods->IsArray() ||
        lods->Size() != hierarchical_chunk_exact_lod_count) {
        return HierarchicalGaussianSidecarResult::invalid_lod;
    }
    std::uint32_t previous_count = 0;
    double previous_error = std::numeric_limits<double>::infinity();
    for (std::uint32_t index = 0;
         index < hierarchical_chunk_exact_lod_count; ++index) {
        HierarchicalGaussianSidecarResult result = parse_lod(
            (*lods)[index],
            index,
            output.point_count,
            previous_count,
            payload_cursor,
            output.lods[index]);
        if (result != HierarchicalGaussianSidecarResult::accepted) {
            return result;
        }
        if (output.lods[index].object_error > previous_error) {
            return HierarchicalGaussianSidecarResult::invalid_lod;
        }
        previous_error = output.lods[index].object_error;
        previous_count = output.lods[index].cumulative_count;
        if (!checked_add(
                payload_cursor,
                output.lods[index].length,
                payload_cursor)) {
            return HierarchicalGaussianSidecarResult::arithmetic_overflow;
        }
        if (payload_cursor > payload_bytes) {
            return HierarchicalGaussianSidecarResult::range_out_of_bounds;
        }
    }
    return previous_count == output.point_count
        ? HierarchicalGaussianSidecarResult::accepted
        : HierarchicalGaussianSidecarResult::invalid_lod;
}

[[nodiscard]] HierarchicalGaussianSidecarResult parse_content(
    const JsonValue& value,
    HierarchicalGaussianContent& output) {
    const JsonValue* source = member(value, "source");
    const JsonValue* payload = member(value, "payload");
    const JsonValue* chunks = member(value, "chunks");
    if (!value.IsObject() || source == nullptr || payload == nullptr ||
        chunks == nullptr || !source->IsObject() || !payload->IsObject() ||
        !chunks->IsArray() || chunks->Empty() ||
        chunks->Size() > hierarchical_chunk_maximum_chunks_per_content) {
        return HierarchicalGaussianSidecarResult::invalid_content;
    }

    std::uint64_t record_stride = 0;
    std::string source_format;
    std::string ply_version;
    std::string scalar;
    std::string source_schema;
    const JsonValue* properties = member(*source, "property_names");
    if (!read_string(*source, "relative_uri", output.source_relative_uri) ||
        !read_u64(*source, "bytes", output.source_bytes) ||
        !read_u64(*source, "header_bytes", output.source_header_bytes) ||
        !read_u64(*source, "point_count", output.source_point_count) ||
        !read_u64(*source, "record_stride_bytes", record_stride) ||
        !read_string(*source, "sha256", output.source_sha256) ||
        !read_string(*source, "format", source_format) ||
        !read_string(*source, "ply_version", ply_version) ||
        !read_string(*source, "scalar", scalar) ||
        !read_string(*source, "schema_identity", source_schema) ||
        properties == nullptr || !properties->IsArray() ||
        properties->Size() != hierarchical_chunk_source_properties.size() ||
        !valid_normalized_relative_uri(output.source_relative_uri, ".ply") ||
        !valid_hash(output.source_sha256) ||
        source_format != "binary_little_endian" || ply_version != "1.0" ||
        scalar != "IEEE-754 binary32" ||
        source_schema != hierarchical_chunk_source_schema ||
        record_stride != hierarchical_chunk_source_record_bytes ||
        output.source_point_count == 0 ||
        output.source_point_count >
            hierarchical_chunk_maximum_source_points_per_content ||
        output.source_bytes == 0 ||
        output.source_bytes >
            hierarchical_chunk_maximum_source_bytes_per_content ||
        output.source_header_bytes == 0 ||
        output.source_header_bytes >= output.source_bytes) {
        return HierarchicalGaussianSidecarResult::invalid_source;
    }
    for (rapidjson::SizeType index = 0; index < properties->Size(); ++index) {
        if (!exact_string(
                &(*properties)[index],
                hierarchical_chunk_source_properties[index])) {
            return HierarchicalGaussianSidecarResult::invalid_source;
        }
    }
    std::uint64_t source_payload_bytes = 0;
    std::uint64_t expected_source_bytes = 0;
    if (!checked_multiply(
            output.source_point_count,
            hierarchical_chunk_source_record_bytes,
            source_payload_bytes) ||
        !checked_add(
            output.source_header_bytes,
            source_payload_bytes,
            expected_source_bytes)) {
        return HierarchicalGaussianSidecarResult::arithmetic_overflow;
    }
    if (output.source_bytes != expected_source_bytes) {
        return HierarchicalGaussianSidecarResult::invalid_source;
    }

    std::uint64_t payload_chunk_count = 0;
    std::uint64_t range_alignment = 0;
    std::uint64_t record_bytes = 0;
    if (!read_string(
            *payload, "relative_uri", output.payload_relative_uri) ||
        !read_string(
            *payload, "artifact_id", output.payload_artifact_id) ||
        !read_u64(*payload, "bytes", output.payload_bytes) ||
        !read_u64(*payload, "chunk_count", payload_chunk_count) ||
        !read_u64(*payload, "range_alignment_bytes", range_alignment) ||
        !read_u64(*payload, "record_bytes", record_bytes) ||
        !read_string(*payload, "sha256", output.payload_sha256) ||
        !valid_normalized_relative_uri(
            output.payload_relative_uri,
            ".gaussian.chunks.bin") ||
        !output.payload_artifact_id.starts_with(
            std::string(hierarchical_chunk_payload_identity) + "-") ||
        output.payload_artifact_id.size() !=
            hierarchical_chunk_payload_identity.size() + 1U + 64U ||
        !valid_hash(std::string_view(output.payload_artifact_id).substr(
            hierarchical_chunk_payload_identity.size() + 1U)) ||
        !valid_hash(output.payload_sha256) || output.payload_bytes == 0 ||
        output.payload_bytes >
            hierarchical_chunk_maximum_payload_bytes_per_content ||
        range_alignment != hierarchical_chunk_payload_range_alignment ||
        record_bytes != hierarchical_chunk_payload_record_bytes ||
        payload_chunk_count != chunks->Size() ||
        output.payload_artifact_id !=
            hierarchical_gaussian_payload_artifact_id(
                output.source_sha256,
                output.payload_sha256,
                output.payload_bytes,
                payload_chunk_count)) {
        return HierarchicalGaussianSidecarResult::invalid_payload;
    }

    output.chunks.resize(chunks->Size());
    std::uint64_t payload_cursor = 0;
    std::uint64_t chunk_point_sum = 0;
    for (rapidjson::SizeType index = 0; index < chunks->Size(); ++index) {
        HierarchicalGaussianSidecarResult result = parse_chunk(
            (*chunks)[index],
            index,
            payload_cursor,
            output.payload_bytes,
            output.chunks[index]);
        if (result != HierarchicalGaussianSidecarResult::accepted) {
            return result;
        }
        if (!checked_add(
                chunk_point_sum,
                output.chunks[index].point_count,
                chunk_point_sum)) {
            return HierarchicalGaussianSidecarResult::arithmetic_overflow;
        }
    }
    if (payload_cursor != output.payload_bytes ||
        chunk_point_sum != output.source_point_count) {
        return HierarchicalGaussianSidecarResult::aggregate_mismatch;
    }
    return HierarchicalGaussianSidecarResult::accepted;
}

} // namespace

HierarchicalGaussianSidecarParseResult parse_hierarchical_gaussian_sidecar(
    std::span<const std::byte> bytes,
    const HierarchicalGaussianSidecarSourceBinding& expected_source) {
    if (bytes.empty()) {
        return reject(HierarchicalGaussianSidecarResult::empty,
                      "GDGS_V4_SIDECAR_EMPTY");
    }
    if (bytes.size() > hierarchical_chunk_maximum_sidecar_bytes) {
        return reject(HierarchicalGaussianSidecarResult::too_large,
                      "GDGS_V4_SIDECAR_LIMIT");
    }
    rapidjson::Document document;
    document.Parse<rapidjson::kParseValidateEncodingFlag>(
        reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (document.HasParseError() || !document.IsObject()) {
        return reject(HierarchicalGaussianSidecarResult::invalid_json,
                      "GDGS_V4_SIDECAR_JSON_INVALID");
    }
    if (!canonical_json_matches(document, bytes)) {
        return reject(HierarchicalGaussianSidecarResult::non_canonical_json,
                      "GDGS_V4_SIDECAR_JSON_NON_CANONICAL");
    }
    if (!exact_string(
            member(document, "schema_version"),
            hierarchical_chunk_sidecar_schema) ||
        !exact_string(
            member(document, "profile_identity"),
            hierarchical_chunk_profile_identity) ||
        !exact_string(
            member(document, "builder_identity"),
            hierarchical_chunk_builder_identity) ||
        !exact_string(
            member(document, "layout_identity"),
            hierarchical_chunk_layout_identity) ||
        !exact_string(member(document, "payload_endianness"), "little")) {
        return reject(HierarchicalGaussianSidecarResult::unknown_identity,
                      "GDGS_V4_SIDECAR_IDENTITY_UNKNOWN");
    }
    const JsonValue* security = member(document, "security_ceilings");
    if (security == nullptr || !security->IsObject() ||
        !exact_u64(*security, "checked_integer_width", 64) ||
        !exact_u64(
            *security,
            "exact_lod_count_per_chunk",
            hierarchical_chunk_exact_lod_count) ||
        !exact_u64(
            *security,
            "maximum_chunks_per_content",
            hierarchical_chunk_maximum_chunks_per_content) ||
        !exact_u64(
            *security,
            "maximum_content_entries",
            hierarchical_chunk_maximum_content_entries) ||
        !exact_u64(
            *security,
            "maximum_normalized_uri_bytes",
            hierarchical_chunk_maximum_uri_bytes) ||
        !exact_u64(
            *security,
            "maximum_payload_bytes_per_content",
            hierarchical_chunk_maximum_payload_bytes_per_content) ||
        !exact_u64(
            *security,
            "maximum_sidecar_bytes",
            hierarchical_chunk_maximum_sidecar_bytes) ||
        !exact_u64(
            *security,
            "maximum_source_bytes_per_content",
            hierarchical_chunk_maximum_source_bytes_per_content) ||
        !exact_u64(
            *security,
            "maximum_source_points_per_content",
            hierarchical_chunk_maximum_source_points_per_content) ||
        !exact_u64(
            *security,
            "maximum_total_chunks",
            hierarchical_chunk_maximum_total_chunks) ||
        !exact_u64(
            *security,
            "maximum_total_payload_bytes",
            hierarchical_chunk_maximum_total_payload_bytes)) {
        return reject(HierarchicalGaussianSidecarResult::unknown_identity,
                      "GDGS_V4_SIDECAR_SECURITY_CEILINGS_UNKNOWN");
    }

    HierarchicalGaussianSidecarParseResult output;
    const JsonValue* source_tileset = member(document, "source_tileset");
    if (source_tileset == nullptr || !source_tileset->IsObject() ||
        !read_string(
            *source_tileset,
            "relative_uri",
            output.sidecar.source_tileset_relative_uri) ||
        !read_u64(
            *source_tileset,
            "bytes",
            output.sidecar.source_tileset_bytes) ||
        !read_string(
            *source_tileset,
            "sha256",
            output.sidecar.source_tileset_sha256) ||
        !valid_normalized_relative_uri(
            output.sidecar.source_tileset_relative_uri,
            ".json") ||
        !valid_hash(output.sidecar.source_tileset_sha256)) {
        return reject(HierarchicalGaussianSidecarResult::invalid_source_tileset,
                      "GDGS_V4_SIDECAR_SOURCE_TILESET_INVALID");
    }
    if (expected_source.relative_uri.empty() ||
        !valid_hash(expected_source.sha256) ||
        output.sidecar.source_tileset_relative_uri !=
            expected_source.relative_uri ||
        output.sidecar.source_tileset_bytes != expected_source.bytes ||
        output.sidecar.source_tileset_sha256 != expected_source.sha256) {
        return reject(HierarchicalGaussianSidecarResult::stale_source_tileset,
                      "GDGS_V4_SIDECAR_SOURCE_TILESET_STALE");
    }

    const JsonValue* aggregate = member(document, "aggregate");
    std::uint64_t declared_content_count = 0;
    if (aggregate == nullptr || !aggregate->IsObject() ||
        !read_u64(*aggregate, "content_count", declared_content_count) ||
        !read_u64(
            *aggregate,
            "total_chunks",
            output.sidecar.total_chunks) ||
        !read_u64(
            *aggregate,
            "point_count",
            output.sidecar.total_points) ||
        !read_u64(
            *aggregate,
            "payload_bytes",
            output.sidecar.total_payload_bytes)) {
        return reject(HierarchicalGaussianSidecarResult::invalid_aggregate,
                      "GDGS_V4_SIDECAR_AGGREGATE_INVALID");
    }
    const JsonValue* contents = member(document, "contents");
    if (contents == nullptr || !contents->IsArray() || contents->Empty() ||
        contents->Size() > hierarchical_chunk_maximum_content_entries ||
        declared_content_count != contents->Size() ||
        output.sidecar.total_chunks == 0 ||
        output.sidecar.total_chunks > hierarchical_chunk_maximum_total_chunks ||
        output.sidecar.total_payload_bytes == 0 ||
        output.sidecar.total_payload_bytes >
            hierarchical_chunk_maximum_total_payload_bytes) {
        return reject(HierarchicalGaussianSidecarResult::invalid_aggregate,
                      "GDGS_V4_SIDECAR_AGGREGATE_LIMIT");
    }

    output.sidecar.contents.resize(contents->Size());
    std::set<std::string> source_uri_identities;
    std::set<std::string> payload_uri_identities;
    std::set<std::string> artifact_ids;
    std::uint64_t actual_chunks = 0;
    std::uint64_t actual_points = 0;
    std::uint64_t actual_payload_bytes = 0;
    for (rapidjson::SizeType index = 0; index < contents->Size(); ++index) {
        const HierarchicalGaussianSidecarResult result = parse_content(
            (*contents)[index], output.sidecar.contents[index]);
        if (result != HierarchicalGaussianSidecarResult::accepted) {
            return reject(
                result,
                "GDGS_V4_SIDECAR_CONTENT_" +
                    std::string(hierarchical_gaussian_sidecar_result_name(result)));
        }
        const HierarchicalGaussianContent& content =
            output.sidecar.contents[index];
        if (!source_uri_identities
                 .insert(filesystem_identity(content.source_relative_uri))
                 .second ||
            !payload_uri_identities
                 .insert(filesystem_identity(content.payload_relative_uri))
                 .second ||
            !artifact_ids.insert(content.payload_artifact_id).second) {
            return reject(HierarchicalGaussianSidecarResult::duplicate_identity,
                          "GDGS_V4_SIDECAR_IDENTITY_DUPLICATE");
        }
        if (!checked_add(actual_chunks, content.chunks.size(), actual_chunks) ||
            !checked_add(
                actual_points,
                content.source_point_count,
                actual_points) ||
            !checked_add(
                actual_payload_bytes,
                content.payload_bytes,
                actual_payload_bytes)) {
            return reject(HierarchicalGaussianSidecarResult::arithmetic_overflow,
                          "GDGS_V4_SIDECAR_AGGREGATE_OVERFLOW");
        }
    }
    if (actual_chunks != output.sidecar.total_chunks ||
        actual_points != output.sidecar.total_points ||
        actual_payload_bytes != output.sidecar.total_payload_bytes) {
        return reject(HierarchicalGaussianSidecarResult::aggregate_mismatch,
                      "GDGS_V4_SIDECAR_AGGREGATE_MISMATCH");
    }
    output.result = HierarchicalGaussianSidecarResult::accepted;
    return output;
}

std::string_view hierarchical_gaussian_sidecar_result_name(
    HierarchicalGaussianSidecarResult result) noexcept {
    switch (result) {
    case HierarchicalGaussianSidecarResult::accepted: return "ACCEPTED";
    case HierarchicalGaussianSidecarResult::empty: return "EMPTY";
    case HierarchicalGaussianSidecarResult::too_large: return "TOO_LARGE";
    case HierarchicalGaussianSidecarResult::invalid_json: return "INVALID_JSON";
    case HierarchicalGaussianSidecarResult::non_canonical_json: return "NON_CANONICAL_JSON";
    case HierarchicalGaussianSidecarResult::unknown_identity: return "UNKNOWN_IDENTITY";
    case HierarchicalGaussianSidecarResult::stale_source_tileset: return "STALE_SOURCE_TILESET";
    case HierarchicalGaussianSidecarResult::invalid_source_tileset: return "INVALID_SOURCE_TILESET";
    case HierarchicalGaussianSidecarResult::invalid_aggregate: return "INVALID_AGGREGATE";
    case HierarchicalGaussianSidecarResult::invalid_content: return "INVALID_CONTENT";
    case HierarchicalGaussianSidecarResult::invalid_source: return "INVALID_SOURCE";
    case HierarchicalGaussianSidecarResult::invalid_payload: return "INVALID_PAYLOAD";
    case HierarchicalGaussianSidecarResult::invalid_chunk: return "INVALID_CHUNK";
    case HierarchicalGaussianSidecarResult::invalid_lod: return "INVALID_LOD";
    case HierarchicalGaussianSidecarResult::invalid_uri: return "INVALID_URI";
    case HierarchicalGaussianSidecarResult::invalid_hash: return "INVALID_HASH";
    case HierarchicalGaussianSidecarResult::invalid_bounds: return "INVALID_BOUNDS";
    case HierarchicalGaussianSidecarResult::duplicate_identity: return "DUPLICATE_IDENTITY";
    case HierarchicalGaussianSidecarResult::arithmetic_overflow: return "ARITHMETIC_OVERFLOW";
    case HierarchicalGaussianSidecarResult::range_misaligned: return "RANGE_MISALIGNED";
    case HierarchicalGaussianSidecarResult::range_overlap: return "RANGE_OVERLAP";
    case HierarchicalGaussianSidecarResult::range_out_of_bounds: return "RANGE_OUT_OF_BOUNDS";
    case HierarchicalGaussianSidecarResult::aggregate_mismatch: return "AGGREGATE_MISMATCH";
    }
    return "UNKNOWN";
}

} // namespace gdspatial::gaussian
