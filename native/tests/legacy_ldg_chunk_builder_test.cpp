#include <gdspatial/gaussian/legacy_ldg_chunk_builder.h>
#include <gdspatial/gaussian/hierarchical_gaussian_sidecar.h>

#include <picosha2.h>

#include <rapidjson/document.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

using gdspatial::gaussian::LegacyLdgChunkBuildOptions;
using gdspatial::gaussian::LegacyLdgChunkBuildResult;
using gdspatial::gaussian::LegacyLdgChunkVerifyResult;
using gdspatial::gaussian::HierarchicalGaussianSidecarResult;

constexpr std::size_t compact_record_bytes = 64U;

enum class FixtureMode {
    valid,
    fourteen_properties,
    reordered_properties,
    non_float_property,
    f_rest_property,
    comment_fake_end_header,
    element_trailing_token,
    nan_value,
    inf_value,
    scale_overflow,
    zero_quaternion,
    truncated_body,
    trailing_body,
    traversal_uri,
    absolute_uri,
    scheme_uri,
    backslash_uri,
    long_uri,
    duplicate_uri,
};

struct Fixture final {
    std::filesystem::path root;
    std::filesystem::path tileset;
    std::filesystem::path nested_tileset;
    std::filesystem::path first_ply;
    std::filesystem::path second_ply;
};

struct TemporaryDirectory final {
    std::filesystem::path path;

    TemporaryDirectory() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        path = std::filesystem::temp_directory_path() /
            ("gdspatial-legacy-ldg-chunk-builder-" +
             std::to_string(now.count()));
        std::filesystem::create_directories(path);
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

[[noreturn]] void fail(std::string_view message) {
    throw std::runtime_error(std::string(message));
}

void require(bool condition, std::string_view message) {
    if (!condition) {
        fail(message);
    }
}

[[nodiscard]] std::vector<std::byte> read_bytes(
    const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    require(stream.good(), "expected file is not readable");
    const std::vector<char> chars{
        std::istreambuf_iterator<char>(stream),
        std::istreambuf_iterator<char>(),
    };
    std::vector<std::byte> bytes(chars.size());
    for (std::size_t index = 0; index < chars.size(); ++index) {
        bytes[index] = static_cast<std::byte>(
            static_cast<unsigned char>(chars[index]));
    }
    return bytes;
}

[[nodiscard]] std::string sha256(std::span<const std::byte> bytes) {
    const auto* first = reinterpret_cast<const unsigned char*>(bytes.data());
    return picosha2::hash256_hex_string(first, first + bytes.size());
}

[[nodiscard]] std::string sha256(const std::vector<std::byte>& bytes) {
    return sha256(std::span<const std::byte>(bytes));
}

[[nodiscard]] std::vector<std::byte> bytes_from_string(
    std::string_view text) {
    return {
        reinterpret_cast<const std::byte*>(text.data()),
        reinterpret_cast<const std::byte*>(text.data() + text.size()),
    };
}

[[nodiscard]] float read_little_endian_float(
    std::span<const std::byte> bytes,
    std::size_t byte_offset) {
    require(
        byte_offset <= bytes.size() &&
            bytes.size() - byte_offset >= sizeof(std::uint32_t),
        "compact float read is out of bounds");
    std::uint32_t bits = 0;
    for (std::size_t byte = 0; byte < sizeof(bits); ++byte) {
        bits |= static_cast<std::uint32_t>(
                    std::to_integer<std::uint8_t>(bytes[byte_offset + byte]))
            << (byte * 8U);
    }
    return std::bit_cast<float>(bits);
}

void require_near(
    float actual,
    float expected,
    float tolerance,
    std::string_view message) {
    require(
        std::isfinite(actual) &&
            std::abs(actual - expected) <= tolerance,
        message);
}

void write_bytes(
    const std::filesystem::path& path,
    std::span<const std::byte> bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    require(stream.good(), "cannot create fixture file");
    if (!bytes.empty()) {
        stream.write(
            reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    }
    require(stream.good(), "cannot write fixture file");
}

void write_text(
    const std::filesystem::path& path,
    std::string_view text) {
    write_bytes(
        path,
        std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(text.data()),
            text.size()));
}

void append_little_endian_float(
    std::vector<std::byte>& bytes,
    float value) {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    for (std::size_t byte = 0; byte < sizeof(bits); ++byte) {
        bytes.push_back(static_cast<std::byte>(
            (bits >> (byte * 8U)) & 0xffU));
    }
}

constexpr std::array<std::string_view, 17> ordered_properties{
    "x",
    "y",
    "z",
    "nx",
    "ny",
    "nz",
    "f_dc_0",
    "f_dc_1",
    "f_dc_2",
    "opacity",
    "scale_0",
    "scale_1",
    "scale_2",
    "rot_0",
    "rot_1",
    "rot_2",
    "rot_3",
};

[[nodiscard]] std::array<float, 17> fixture_record(
    std::size_t source_index,
    std::size_t point_index) {
    const float base = static_cast<float>(
        100U * source_index + 10U * point_index);
    return {
        base + 1.0F,
        base + 2.0F,
        base + 3.0F,
        0.0F,
        0.0F,
        1.0F,
        0.1F,
        0.2F,
        0.3F,
        0.0F,
        0.0F,
        0.1F,
        -0.1F,
        1.0F,
        0.0F,
        0.0F,
        0.0F,
    };
}

void write_ply(
    const std::filesystem::path& path,
    std::size_t source_index,
    FixtureMode mode,
    std::size_t point_count = 2U) {
    const std::size_t property_count =
        mode == FixtureMode::fourteen_properties ? 14U
        : mode == FixtureMode::f_rest_property ? 18U
                                                : 17U;
    const std::array<std::size_t, 17> declaration_indices{
        mode == FixtureMode::reordered_properties ? 1U : 0U,
        mode == FixtureMode::reordered_properties ? 0U : 1U,
        2U,
        3U,
        4U,
        5U,
        6U,
        7U,
        8U,
        9U,
        10U,
        11U,
        12U,
        13U,
        14U,
        15U,
        16U,
    };

    std::ostringstream header;
    header << "ply\n"
           << "format binary_little_endian 1.0\n"
           << "element vertex " << point_count
           << (mode == FixtureMode::element_trailing_token ? " trailing\n"
                                                           : "\n");
    for (std::size_t property = 0; property < property_count; ++property) {
        const std::string_view property_name =
            property < ordered_properties.size()
                ? ordered_properties[declaration_indices[property]]
                : "f_rest_0";
        const std::string_view property_type =
            mode == FixtureMode::non_float_property && property == 0U
                ? "uchar"
                : "float";
        header << "property " << property_type << ' ' << property_name << '\n';
    }
    if (mode == FixtureMode::comment_fake_end_header) {
        header << "comment end_header\n";
    } else {
        header << "end_header\n";
    }

    std::vector<std::byte> bytes;
    const std::string header_text = header.str();
    const std::size_t body_point_count =
        mode == FixtureMode::truncated_body ? point_count - 1U
        : mode == FixtureMode::trailing_body ? point_count + 1U
                                             : point_count;
    bytes.reserve(
        header_text.size() + body_point_count * property_count * sizeof(float));
    bytes.insert(
        bytes.end(),
        reinterpret_cast<const std::byte*>(header_text.data()),
        reinterpret_cast<const std::byte*>(
            header_text.data() + header_text.size()));
    for (std::size_t point = 0; point < body_point_count; ++point) {
        auto record = fixture_record(source_index, point);
        if (mode == FixtureMode::nan_value && point == 0U) {
            record[0] = std::numeric_limits<float>::quiet_NaN();
        } else if (mode == FixtureMode::inf_value && point == 0U) {
            record[0] = std::numeric_limits<float>::infinity();
        } else if (mode == FixtureMode::scale_overflow && point == 0U) {
            record[10] = 100.0F;
        } else if (mode == FixtureMode::zero_quaternion && point == 0U) {
            record[13] = 0.0F;
            record[14] = 0.0F;
            record[15] = 0.0F;
            record[16] = 0.0F;
        }
        for (std::size_t property = 0; property < property_count;
             ++property) {
            const float value = property < ordered_properties.size()
                ? record[declaration_indices[property]]
                : 0.0F;
            append_little_endian_float(bytes, value);
        }
    }
    write_bytes(path, bytes);
}

[[nodiscard]] std::string nested_tileset_json(FixtureMode mode) {
    const std::string second_uri =
        mode == FixtureMode::traversal_uri ? "../../escape.ply"
        : mode == FixtureMode::absolute_uri ? "/absolute.ply"
        : mode == FixtureMode::scheme_uri ? "https://example.com/two.ply"
        // Keep the backslash escaped in the JSON document so RapidJSON sees
        // the URI character that the builder must reject.
        : mode == FixtureMode::backslash_uri ? "nested\\\\two.ply"
        : mode == FixtureMode::long_uri ? std::string(1021U, 'a') + ".ply"
        : mode == FixtureMode::duplicate_uri ? "../one.ply"
                                             : "../two.ply";
    return "{\"asset\":{\"version\":\"1.1\"},\"geometricError\":0,"
           "\"root\":{\"boundingVolume\":{\"box\":[0,0,0,1,0,0,0,1,0,0,0,1]},"
           "\"geometricError\":0,\"refine\":\"ADD\",\"children\":["
           "{\"boundingVolume\":{\"box\":[0,0,0,1,0,0,0,1,0,0,0,1]},"
           "\"geometricError\":0,\"content\":{\"uri\":\"../one.ply\"}},"
           "{\"boundingVolume\":{\"box\":[0,0,0,1,0,0,0,1,0,0,0,1]},"
           "\"geometricError\":0,\"content\":{\"uri\":\"" +
        second_uri + "\"}}]}}";
}

[[nodiscard]] Fixture make_fixture(
    const std::filesystem::path& parent,
    FixtureMode mode) {
    Fixture fixture;
    fixture.root = parent / "source";
    fixture.tileset = fixture.root / "tileSet.json";
    fixture.nested_tileset = fixture.root / "nested" / "nestedTileset.json";
    fixture.first_ply = fixture.root / "one.ply";
    fixture.second_ply = fixture.root / "two.ply";
    std::filesystem::create_directories(fixture.nested_tileset.parent_path());

    write_text(
        fixture.tileset,
        "{\"asset\":{\"version\":\"1.1\"},\"geometricError\":1,"
        "\"root\":{\"boundingVolume\":{\"box\":[0,0,0,1,0,0,0,1,0,0,0,1]},"
        "\"geometricError\":1,\"refine\":\"ADD\",\"children\":[{"
        "\"boundingVolume\":{\"box\":[0,0,0,1,0,0,0,1,0,0,0,1]},"
        "\"geometricError\":0,\"content\":{\"uri\":"
        "\"nested/nestedTileset.json\"}}]}}");
    write_text(fixture.nested_tileset, nested_tileset_json(mode));
    write_ply(fixture.first_ply, 1U, FixtureMode::valid);
    write_ply(
        fixture.second_ply,
        2U,
        mode == FixtureMode::fourteen_properties ||
                mode == FixtureMode::reordered_properties ||
                mode == FixtureMode::non_float_property ||
                mode == FixtureMode::f_rest_property ||
                mode == FixtureMode::comment_fake_end_header ||
                mode == FixtureMode::element_trailing_token ||
                mode == FixtureMode::nan_value ||
                mode == FixtureMode::inf_value ||
                mode == FixtureMode::scale_overflow ||
                mode == FixtureMode::zero_quaternion ||
                mode == FixtureMode::truncated_body ||
                mode == FixtureMode::trailing_body
            ? mode
            : FixtureMode::valid);
    return fixture;
}

[[nodiscard]] Fixture make_single_point_fixture(
    const std::filesystem::path& parent) {
    Fixture fixture;
    fixture.root = parent / "source";
    fixture.tileset = fixture.root / "tileSet.json";
    fixture.first_ply = fixture.root / "single.ply";
    std::filesystem::create_directories(fixture.root);
    write_text(
        fixture.tileset,
        "{\"asset\":{\"version\":\"1.1\"},\"geometricError\":0,"
        "\"root\":{\"boundingVolume\":{\"box\":[0,0,0,1,0,0,0,1,0,0,0,1]},"
        "\"geometricError\":0,\"refine\":\"ADD\","
        "\"content\":{\"uri\":\"single.ply\"}}}");
    write_ply(fixture.first_ply, 1U, FixtureMode::valid, 1U);
    return fixture;
}

[[nodiscard]] Fixture make_chunk_boundary_fixture(
    const std::filesystem::path& parent,
    std::size_t point_count) {
    Fixture fixture;
    fixture.root = parent / "source";
    fixture.tileset = fixture.root / "tileSet.json";
    fixture.first_ply = fixture.root / "boundary.ply";
    std::filesystem::create_directories(fixture.root);
    write_text(
        fixture.tileset,
        "{\"asset\":{\"version\":\"1.1\"},\"geometricError\":0,"
        "\"root\":{\"boundingVolume\":{\"box\":[0,0,0,1,0,0,0,1,0,0,0,1]},"
        "\"geometricError\":0,\"refine\":\"ADD\","
        "\"content\":{\"uri\":\"boundary.ply\"}}}");
    write_ply(fixture.first_ply, 1U, FixtureMode::valid, point_count);
    return fixture;
}

[[nodiscard]] const rapidjson::Value* member(
    const rapidjson::Value& object,
    std::string_view name) {
    if (!object.IsObject()) {
        return nullptr;
    }
    for (const auto& entry : object.GetObject()) {
        if (std::string_view(
                entry.name.GetString(),
                entry.name.GetStringLength()) == name) {
            return &entry.value;
        }
    }
    return nullptr;
}

[[nodiscard]] bool contains_string(
    const rapidjson::Value& value,
    std::string_view expected) {
    if (value.IsString()) {
        return std::string_view(
                   value.GetString(), value.GetStringLength()) == expected;
    }
    if (value.IsArray()) {
        for (const auto& child : value.GetArray()) {
            if (contains_string(child, expected)) {
                return true;
            }
        }
    } else if (value.IsObject()) {
        for (const auto& entry : value.GetObject()) {
            if (contains_string(entry.value, expected)) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] bool contains_member_name(
    const rapidjson::Value& value,
    std::string_view expected) {
    if (value.IsObject()) {
        for (const auto& entry : value.GetObject()) {
            if (std::string_view(
                    entry.name.GetString(), entry.name.GetStringLength()) ==
                    expected ||
                contains_member_name(entry.value, expected)) {
                return true;
            }
        }
    } else if (value.IsArray()) {
        for (const auto& child : value.GetArray()) {
            if (contains_member_name(child, expected)) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] bool is_uri_key(std::string_view key) {
    return key == "relative_uri" || key == "uri" || key == "path" ||
        key == "source_uri";
}

[[nodiscard]] bool is_hash_key(std::string_view key) {
    return key == "sha256" || key.ends_with("_sha256");
}

[[nodiscard]] bool contains_source_hash(
    const rapidjson::Value& value,
    std::string_view file_name,
    std::string_view expected_hash) {
    if (value.IsObject()) {
        bool uri_match = false;
        bool hash_match = false;
        for (const auto& entry : value.GetObject()) {
            const std::string_view key(
                entry.name.GetString(), entry.name.GetStringLength());
            if (is_uri_key(key) && entry.value.IsString()) {
                const std::string_view uri(
                    entry.value.GetString(), entry.value.GetStringLength());
                uri_match = uri_match ||
                    uri.find(file_name) != std::string_view::npos;
            }
            if (is_hash_key(key) && entry.value.IsString()) {
                hash_match = std::string_view(
                                 entry.value.GetString(),
                                 entry.value.GetStringLength()) == expected_hash;
            }
        }
        if (uri_match && hash_match) {
            return true;
        }
        for (const auto& entry : value.GetObject()) {
            if (contains_source_hash(entry.value, file_name, expected_hash)) {
                return true;
            }
        }
    } else if (value.IsArray()) {
        for (const auto& child : value.GetArray()) {
            if (contains_source_hash(child, file_name, expected_hash)) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] bool contains_ordered_property_list(
    const rapidjson::Value& value) {
    if (value.IsObject()) {
        if (const rapidjson::Value* properties =
                member(value, "property_names");
            properties != nullptr && properties->IsArray() &&
            properties->Size() == ordered_properties.size()) {
            bool matches = true;
            for (rapidjson::SizeType index = 0;
                 index < properties->Size();
                 ++index) {
                const rapidjson::Value& property = (*properties)[index];
                if (!property.IsString() ||
                    std::string_view(
                        property.GetString(),
                        property.GetStringLength()) !=
                        ordered_properties[index]) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                return true;
            }
        }
        for (const auto& entry : value.GetObject()) {
            if (contains_ordered_property_list(entry.value)) {
                return true;
            }
        }
    } else if (value.IsArray()) {
        for (const auto& child : value.GetArray()) {
            if (contains_ordered_property_list(child)) {
                return true;
            }
        }
    }
    return false;
}

void collect_chunks(
    const rapidjson::Value& value,
    std::vector<const rapidjson::Value*>& chunks) {
    if (value.IsObject()) {
        if (const rapidjson::Value* chunk_array = member(value, "chunks");
            chunk_array != nullptr && chunk_array->IsArray()) {
            for (const rapidjson::Value& chunk : chunk_array->GetArray()) {
                if (chunk.IsObject()) {
                    chunks.push_back(&chunk);
                }
            }
        }
        for (const auto& entry : value.GetObject()) {
            collect_chunks(entry.value, chunks);
        }
    } else if (value.IsArray()) {
        for (const rapidjson::Value& child : value.GetArray()) {
            collect_chunks(child, chunks);
        }
    }
}

void assert_no_regular_files(const std::filesystem::path& root) {
    if (!std::filesystem::exists(root)) {
        return;
    }
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(root)) {
        require(
            !entry.is_regular_file(),
            "rejected build left a sidecar or payload artifact");
    }
}

void assert_no_publish_residue(const std::filesystem::path& root) {
    if (!std::filesystem::exists(root)) {
        return;
    }
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(root)) {
        const std::string name = entry.path().filename().string();
        require(
            !name.starts_with(".gdgs-chunk-stage-"),
            "artifact publish left a staging directory behind");
        require(
            name != ".backup",
            "artifact publish left a backup directory behind");
    }
}

[[nodiscard]] std::uint64_t unsigned_member(
    const rapidjson::Value& object,
    std::string_view name) {
    const rapidjson::Value* value = member(object, name);
    require(value != nullptr && value->IsUint64(), "range field is not uint64");
    return value->GetUint64();
}

void assert_sidecar_contract(
    const std::filesystem::path& sidecar_path,
    const Fixture& fixture,
    const LegacyLdgChunkBuildResult& result) {
    const std::vector<std::byte> sidecar_bytes = read_bytes(sidecar_path);
    rapidjson::Document document;
    document.Parse(
        reinterpret_cast<const char*>(sidecar_bytes.data()),
        sidecar_bytes.size());
    require(
        !document.HasParseError() && document.IsObject(),
        "chunk sidecar is not valid RapidJSON");

    require(
        contains_string(
            document,
            gdspatial::gaussian::legacy_ldg_chunk_profile_identity),
        "sidecar does not identify the v4 streaming profile");
    require(
        contains_string(
            document,
            gdspatial::gaussian::legacy_ldg_chunk_builder_identity),
        "sidecar does not identify its builder");
    require(
        contains_string(
            document,
            gdspatial::gaussian::legacy_ldg_chunk_layout_identity),
        "sidecar does not identify its compact layout");
    require(
        contains_string(
            document,
            gdspatial::gaussian::legacy_ldg_chunk_sidecar_schema),
        "sidecar does not identify its schema");

    const std::vector<std::byte> tileset_bytes = read_bytes(fixture.tileset);
    const std::vector<std::byte> first_ply_bytes = read_bytes(fixture.first_ply);
    const std::vector<std::byte> second_ply_bytes = read_bytes(fixture.second_ply);
    const std::string tileset_hash = sha256(tileset_bytes);
    const std::string first_ply_hash = sha256(first_ply_bytes);
    const std::string second_ply_hash = sha256(second_ply_bytes);
    require(
        contains_string(document, tileset_hash),
        "sidecar does not retain the complete source tileset hash");
    require(
        contains_source_hash(document, "one.ply", first_ply_hash),
        "sidecar does not bind the first source PLY hash");
    require(
        contains_source_hash(document, "two.ply", second_ply_hash),
        "sidecar does not bind the second source PLY hash");

    require(
        contains_string(document, "binary_little_endian"),
        "sidecar does not retain source endianness");
    require(
        contains_string(document, "little"),
        "sidecar does not retain little-endian payload metadata");
    require(
        contains_ordered_property_list(document),
        "sidecar does not retain source attribute provenance");

    std::vector<const rapidjson::Value*> chunks;
    collect_chunks(document, chunks);
    require(chunks.size() == 2U, "sidecar does not contain two source chunks");
    for (const rapidjson::Value* chunk : chunks) {
        const rapidjson::Value* lods = member(*chunk, "lods");
        require(
            lods != nullptr && lods->IsArray() && lods->Size() == 5U,
            "each source chunk must expose exactly five LODs");
        for (rapidjson::SizeType index = 0; index < lods->Size(); ++index) {
            const rapidjson::Value& lod = (*lods)[index];
            require(lod.IsObject(), "LOD entry is not an object");
            const std::uint64_t offset = unsigned_member(lod, "offset");
            const std::uint64_t length = unsigned_member(lod, "length");
            require(
                offset % compact_record_bytes == 0U &&
                    length % compact_record_bytes == 0U,
                "LOD range is not 64-byte aligned");
            const rapidjson::Value* object_error =
                member(lod, "object_error");
            require(
                object_error != nullptr && object_error->IsNumber(),
                "LOD object_error is missing");
            if (index == 4U) {
                require(
                    object_error->GetDouble() == 0.0,
                    "100% LOD must have exact zero object_error");
            } else {
                require(
                    object_error->GetDouble() > 0.0,
                    "non-degenerate LOD0-3 must retain projected object error");
            }
        }
    }

    require(
        contains_member_name(document, "range_alignment_bytes") ||
            contains_member_name(document, "record_bytes"),
        "sidecar does not expose compact range alignment metadata");
    require(result.payload_paths.size() == 2U, "result lost one payload path");
    for (const auto& payload_path : result.payload_paths) {
        const std::vector<std::byte> payload_bytes = read_bytes(payload_path);
        require(
            !payload_bytes.empty() &&
                payload_bytes.size() % compact_record_bytes == 0U,
            "payload is not a non-empty sequence of 64-byte records");
        require(
            contains_string(document, sha256(payload_bytes)),
            "sidecar does not retain a complete payload hash");
    }
}

void assert_payload_range_hashes(
    const std::filesystem::path& sidecar_path) {
    const std::vector<std::byte> sidecar_bytes = read_bytes(sidecar_path);
    rapidjson::Document document;
    document.Parse(
        reinterpret_cast<const char*>(sidecar_bytes.data()),
        sidecar_bytes.size());
    require(
        !document.HasParseError() && document.IsObject(),
        "payload hash fixture sidecar is not valid RapidJSON");
    const rapidjson::Value* contents = member(document, "contents");
    require(
        contents != nullptr && contents->IsArray() && !contents->Empty(),
        "payload hash fixture sidecar has no contents");

    for (rapidjson::SizeType content_index = 0;
         content_index < contents->Size();
         ++content_index) {
        const rapidjson::Value& content = (*contents)[content_index];
        const rapidjson::Value* payload = member(content, "payload");
        const rapidjson::Value* chunks = member(content, "chunks");
        require(
            payload != nullptr && payload->IsObject() &&
                chunks != nullptr && chunks->IsArray(),
            "payload hash fixture content is missing payload or chunks");
        const rapidjson::Value* relative_uri =
            member(*payload, "relative_uri");
        const rapidjson::Value* declared_sha256 = member(*payload, "sha256");
        require(
            relative_uri != nullptr && relative_uri->IsString() &&
                declared_sha256 != nullptr && declared_sha256->IsString(),
            "payload hash fixture is missing payload metadata");
        const std::filesystem::path payload_path =
            sidecar_path.parent_path() /
            std::filesystem::path(std::string(
                relative_uri->GetString(), relative_uri->GetStringLength()));
        const std::vector<std::byte> payload_bytes = read_bytes(payload_path);
        const std::uint64_t declared_bytes = unsigned_member(*payload, "bytes");
        require(
            payload_bytes.size() == declared_bytes,
            "payload byte count disagrees with sidecar metadata");
        const std::string actual_payload_sha256 = sha256(payload_bytes);
        require(
            std::string_view(
                declared_sha256->GetString(),
                declared_sha256->GetStringLength()) == actual_payload_sha256,
            "complete payload SHA-256 disagrees with sidecar");

        for (rapidjson::SizeType chunk_index = 0;
             chunk_index < chunks->Size();
             ++chunk_index) {
            const rapidjson::Value& chunk = (*chunks)[chunk_index];
            const rapidjson::Value* lods = member(chunk, "lods");
            require(
                lods != nullptr && lods->IsArray() && !lods->Empty(),
                "payload hash fixture chunk has no LODs");
            for (rapidjson::SizeType lod_index = 0;
                 lod_index < lods->Size();
                 ++lod_index) {
                const rapidjson::Value& lod = (*lods)[lod_index];
                const std::uint64_t offset = unsigned_member(lod, "offset");
                const std::uint64_t length = unsigned_member(lod, "length");
                require(
                    offset <= static_cast<std::uint64_t>(payload_bytes.size()) &&
                        length <=
                            static_cast<std::uint64_t>(payload_bytes.size()) -
                                offset,
                    "LOD range is outside its payload while hashing");
                const std::span<const std::byte> range =
                    std::span<const std::byte>(payload_bytes).subspan(
                        static_cast<std::size_t>(offset),
                        static_cast<std::size_t>(length));
                const rapidjson::Value* range_sha256 = member(lod, "sha256");
                require(
                    range_sha256 != nullptr && range_sha256->IsString(),
                    "LOD range is missing its SHA-256");
                require(
                    std::string_view(
                        range_sha256->GetString(),
                        range_sha256->GetStringLength()) == sha256(range),
                    "LOD range SHA-256 disagrees with payload bytes");
            }
        }
    }
}

void assert_tampered_payload_artifact_id_rejected(
    const Fixture& fixture,
    const LegacyLdgChunkBuildResult& result,
    const std::vector<std::byte>& source_tileset_bytes) {
    const std::vector<std::byte> sidecar_bytes = read_bytes(result.sidecar_path);
    rapidjson::Document document;
    document.Parse(
        reinterpret_cast<const char*>(sidecar_bytes.data()),
        sidecar_bytes.size());
    require(
        !document.HasParseError() && document.IsObject(),
        "artifact-id fixture sidecar is not valid RapidJSON");
    const rapidjson::Value* contents = member(document, "contents");
    require(
        contents != nullptr && contents->IsArray() && !contents->Empty(),
        "artifact-id fixture sidecar has no contents");
    const rapidjson::Value* payload = member((*contents)[0], "payload");
    const rapidjson::Value* artifact_id =
        payload == nullptr ? nullptr : member(*payload, "artifact_id");
    require(
        artifact_id != nullptr && artifact_id->IsString(),
        "artifact-id fixture sidecar has no payload artifact_id");
    const std::string original_id(
        artifact_id->GetString(), artifact_id->GetStringLength());
    const std::string prefix =
        std::string(gdspatial::gaussian::hierarchical_chunk_payload_identity) +
        "-";
    require(
        original_id.starts_with(prefix) &&
            original_id.size() == prefix.size() + 64U,
        "fixture payload artifact_id has an unexpected shape");

    std::string tampered_sidecar(
        reinterpret_cast<const char*>(sidecar_bytes.data()),
        sidecar_bytes.size());
    const std::string needle = "\"artifact_id\":\"" + original_id + "\"";
    const std::size_t needle_offset = tampered_sidecar.find(needle);
    require(
        needle_offset != std::string::npos,
        "fixture sidecar payload artifact_id could not be located");
    const std::size_t digest_offset =
        needle_offset + std::string_view("\"artifact_id\":\"").size();
    const std::size_t last_hex_offset = digest_offset + original_id.size() - 1U;
    tampered_sidecar[last_hex_offset] =
        tampered_sidecar[last_hex_offset] == '0' ? '1' : '0';

    const std::string source_hash = sha256(source_tileset_bytes);
    const std::string source_relative_uri =
        fixture.tileset.filename().generic_string();
    const gdspatial::gaussian::HierarchicalGaussianSidecarSourceBinding binding{
        source_relative_uri,
        source_tileset_bytes.size(),
        source_hash,
    };
    const auto parsed =
        gdspatial::gaussian::parse_hierarchical_gaussian_sidecar(
            bytes_from_string(tampered_sidecar),
            binding);
    require(
        parsed.result == HierarchicalGaussianSidecarResult::invalid_payload,
        "runtime parser accepted a sidecar with a tampered payload artifact_id");
}

void assert_case_fold_duplicate_rejected_before_payload(
    const Fixture& fixture,
    const LegacyLdgChunkBuildResult& result,
    const std::vector<std::byte>& source_tileset_bytes) {
    const std::vector<std::byte> sidecar_bytes = read_bytes(result.sidecar_path);
    const std::string source_hash = sha256(source_tileset_bytes);
    const std::string source_relative_uri =
        fixture.tileset.filename().generic_string();
    const gdspatial::gaussian::HierarchicalGaussianSidecarSourceBinding binding{
        source_relative_uri,
        source_tileset_bytes.size(),
        source_hash,
    };

    auto assert_duplicate = [&](std::string_view original,
                                std::string_view case_variant,
                                std::string_view label) {
        require(
            original.size() == case_variant.size(),
            "case-fold duplicate fixture changed URI length");
        std::string mutated(
            reinterpret_cast<const char*>(sidecar_bytes.data()),
            sidecar_bytes.size());
        const std::size_t offset = mutated.find(original);
        require(
            offset != std::string::npos,
            "case-fold duplicate fixture URI was not found");
        mutated.replace(offset, original.size(), case_variant);

        // The sidecar parser is the admission boundary. Hide every payload so
        // a result of DUPLICATE_IDENTITY proves rejection before payload I/O.
        std::vector<std::pair<std::filesystem::path, std::filesystem::path>>
            hidden_payloads;
        hidden_payloads.reserve(result.payload_paths.size());
        std::error_code error;
        for (const std::filesystem::path& payload_path : result.payload_paths) {
            const std::filesystem::path hidden_path =
                payload_path.string() + ".parser-must-not-read";
            require(
                !std::filesystem::exists(hidden_path),
                "case-fold duplicate fixture has stale hidden payload");
            std::filesystem::rename(payload_path, hidden_path, error);
            require(
                !error,
                "case-fold duplicate fixture could not hide payload");
            hidden_payloads.emplace_back(payload_path, hidden_path);
        }

        const auto parsed =
            gdspatial::gaussian::parse_hierarchical_gaussian_sidecar(
                bytes_from_string(mutated),
                binding);

        for (const auto& [payload_path, hidden_path] : hidden_payloads) {
            std::filesystem::rename(hidden_path, payload_path, error);
            require(
                !error,
                "case-fold duplicate fixture could not restore payload");
        }
        require(
            parsed.result == HierarchicalGaussianSidecarResult::duplicate_identity,
            "runtime parser accepted case-fold duplicate URI: " +
                std::string(label));
    };

    assert_duplicate(
        "\"relative_uri\":\"two.ply\"",
        "\"relative_uri\":\"ONE.ply\"",
        "source");
    assert_duplicate(
        "\"relative_uri\":\"two.gaussian.chunks.bin\"",
        "\"relative_uri\":\"ONE.gaussian.chunks.bin\"",
        "payload");
}

void assert_compact_payload_semantics(
    const LegacyLdgChunkBuildResult& result) {
    const auto first_payload = std::find_if(
        result.payload_paths.begin(),
        result.payload_paths.end(),
        [](const std::filesystem::path& path) {
            return path.filename() == "one.gaussian.chunks.bin";
        });
    require(
        first_payload != result.payload_paths.end(),
        "fixture payload for one.ply is missing");
    const std::vector<std::byte> bytes = read_bytes(*first_payload);
    require(
        bytes.size() == 2U * compact_record_bytes,
        "two-point fixture payload has an unexpected size");

    constexpr std::array<float, 16> expected_first_record{
        -5.0F,
        -5.0F,
        -5.0F,
        0.0F,
        1.0F,
        0.0F,
        0.0F,
        1.2214027581601699F,
        0.0F,
        0.8187307530779818F,
        0.5F,
        0.0F,
        0.1F,
        0.2F,
        0.3F,
        0.0F,
    };
    for (std::size_t field = 0; field < expected_first_record.size(); ++field) {
        require_near(
            read_little_endian_float(bytes, field * sizeof(float)),
            expected_first_record[field],
            2.0e-6F,
            "compact payload activation/layout differs from the locked SH0 record");
    }
    for (std::size_t field : {3U, 5U, 6U, 8U, 11U, 15U}) {
        require(
            std::bit_cast<std::uint32_t>(read_little_endian_float(
                bytes,
                field * sizeof(float))) == 0U,
            "compact payload reserved/off-diagonal zero is not canonical");
    }
}

void assert_runtime_sidecar_contract(
    const Fixture& fixture,
    const LegacyLdgChunkBuildResult& result,
    const std::vector<std::byte>& source_tileset_bytes) {
    const std::vector<std::byte> sidecar_bytes = read_bytes(result.sidecar_path);
    const std::string source_hash = sha256(source_tileset_bytes);
    const std::string source_relative_uri =
        fixture.tileset.filename().generic_string();
    const gdspatial::gaussian::HierarchicalGaussianSidecarSourceBinding
        binding{
            source_relative_uri,
            source_tileset_bytes.size(),
            source_hash,
        };
    const auto parsed =
        gdspatial::gaussian::parse_hierarchical_gaussian_sidecar(
            sidecar_bytes,
            binding);
    require(
        parsed.accepted(),
        "production builder sidecar was rejected by the runtime parser");
    require(
        parsed.sidecar.contents.size() == result.content_count &&
            parsed.sidecar.total_chunks == result.chunk_count &&
            parsed.sidecar.total_points == result.point_count &&
            parsed.sidecar.total_payload_bytes == result.payload_bytes,
        "runtime sidecar aggregate disagrees with builder result");

    auto stale_binding = binding;
    const std::string stale_hash(64, '0');
    stale_binding.sha256 = stale_hash;
    require(
        gdspatial::gaussian::parse_hierarchical_gaussian_sidecar(
            sidecar_bytes,
            stale_binding).result ==
            HierarchicalGaussianSidecarResult::stale_source_tileset,
        "runtime parser accepted a stale source tileset binding");

    std::string non_canonical(
        reinterpret_cast<const char*>(sidecar_bytes.data()),
        sidecar_bytes.size());
    non_canonical.insert(1, " ");
    require(
        gdspatial::gaussian::parse_hierarchical_gaussian_sidecar(
            bytes_from_string(non_canonical),
            binding).result ==
            HierarchicalGaussianSidecarResult::non_canonical_json,
        "runtime parser accepted non-canonical JSON encoding");

    std::string invalid_range(
        reinterpret_cast<const char*>(sidecar_bytes.data()),
        sidecar_bytes.size());
    const std::size_t offset = invalid_range.find("\"offset\":0");
    require(offset != std::string::npos, "fixture sidecar has no first range");
    invalid_range.replace(offset, std::string_view("\"offset\":0").size(),
                          "\"offset\":64");
    const auto invalid_range_result =
        gdspatial::gaussian::parse_hierarchical_gaussian_sidecar(
            bytes_from_string(invalid_range),
            binding).result;
    require(
        invalid_range_result == HierarchicalGaussianSidecarResult::invalid_lod ||
            invalid_range_result ==
                HierarchicalGaussianSidecarResult::range_overlap,
        "runtime parser accepted a non-contiguous first payload range");
}

void assert_sources_unchanged(
    const Fixture& fixture,
    const std::vector<std::byte>& tileset_before,
    const std::vector<std::byte>& nested_tileset_before,
    const std::vector<std::byte>& first_ply_before,
    const std::vector<std::byte>& second_ply_before) {
    require(
        read_bytes(fixture.tileset) == tileset_before,
        "builder modified the source tileset bytes");
    require(
        read_bytes(fixture.nested_tileset) == nested_tileset_before,
        "builder modified the nested source tileset bytes");
    require(
        read_bytes(fixture.first_ply) == first_ply_before,
        "builder modified the first source PLY bytes");
    require(
        read_bytes(fixture.second_ply) == second_ply_before,
        "builder modified the second source PLY bytes");
}

void test_valid_build_and_no_overwrite(
    const std::filesystem::path& root) {
    const Fixture fixture = make_fixture(root / "valid", FixtureMode::valid);
    const std::filesystem::path output_root = root / "valid-output";
    const std::vector<std::byte> tileset_before = read_bytes(fixture.tileset);
    const std::vector<std::byte> nested_tileset_before =
        read_bytes(fixture.nested_tileset);
    const std::vector<std::byte> first_ply_before = read_bytes(fixture.first_ply);
    const std::vector<std::byte> second_ply_before = read_bytes(fixture.second_ply);
    const std::string first_hash = sha256(first_ply_before);
    const std::string second_hash = sha256(second_ply_before);

    LegacyLdgChunkBuildOptions options;
    require(
        options.maximum_source_splats_per_chunk == 65'536U,
        "chunk builder default source-splat ceiling drifted");
    options.overwrite = false;
    const LegacyLdgChunkBuildResult first =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            fixture.tileset, output_root, options);
    require(
        first.accepted(),
        "valid nested tileset build was rejected: " + first.diagnostic);
    require(
        first.sidecar_path == output_root / "tileSet.gdgs-chunks.json",
        "sidecar name is not derived from tileSet.json");
    require(
        std::filesystem::is_regular_file(first.sidecar_path),
        "successful build did not produce its sidecar");
    require(first.content_count == 2U, "result content count is not two");
    require(first.chunk_count == 2U, "result chunk count is not two");
    require(first.point_count == 4U, "result point count is not four");
    require(first.payload_paths.size() == 2U, "result did not expose two payloads");
    std::uint64_t payload_bytes = 0;
    for (const auto& payload_path : first.payload_paths) {
        require(
            std::filesystem::is_regular_file(payload_path),
            "successful build did not produce a payload");
        payload_bytes += std::filesystem::file_size(payload_path);
    }
    require(
        first.payload_bytes == payload_bytes,
        "result payload byte count disagrees with files");
    require(first_hash != second_hash, "fixture PLY hashes unexpectedly match");

    assert_sidecar_contract(first.sidecar_path, fixture, first);
    assert_compact_payload_semantics(first);
    assert_runtime_sidecar_contract(fixture, first, tileset_before);
    assert_case_fold_duplicate_rejected_before_payload(
        fixture,
        first,
        tileset_before);
    assert_payload_range_hashes(first.sidecar_path);
    assert_tampered_payload_artifact_id_rejected(
        fixture,
        first,
        tileset_before);
    assert_sources_unchanged(
        fixture,
        tileset_before,
        nested_tileset_before,
        first_ply_before,
        second_ply_before);

    const std::vector<std::byte> sidecar_before = read_bytes(first.sidecar_path);
    std::vector<std::vector<std::byte>> payload_before;
    for (const auto& payload_path : first.payload_paths) {
        payload_before.push_back(read_bytes(payload_path));
    }
    const LegacyLdgChunkBuildResult repeat =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            fixture.tileset, output_root, options);
    require(!repeat.accepted(), "repeat build ignored overwrite=false");
    require(!repeat.diagnostic.empty(), "repeat rejection lost its diagnostic");
    require(
        read_bytes(first.sidecar_path) == sidecar_before,
        "repeat rejection changed the existing sidecar");
    for (std::size_t index = 0; index < first.payload_paths.size(); ++index) {
        require(
            read_bytes(first.payload_paths[index]) == payload_before[index],
            "repeat rejection changed an existing payload");
    }
    assert_no_publish_residue(output_root);

    LegacyLdgChunkBuildOptions overwrite_options = options;
    overwrite_options.overwrite = true;
    const LegacyLdgChunkBuildResult overwrite_result =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            fixture.tileset,
            output_root,
            overwrite_options);
    require(
        overwrite_result.accepted(),
        "overwrite build was rejected: " + overwrite_result.diagnostic);
    require(
        read_bytes(overwrite_result.sidecar_path) == sidecar_before,
        "overwrite build changed deterministic sidecar bytes");
    require(
        overwrite_result.payload_paths.size() == payload_before.size(),
        "overwrite build changed payload cardinality");
    for (std::size_t index = 0; index < payload_before.size(); ++index) {
        require(
            read_bytes(overwrite_result.payload_paths[index]) ==
                payload_before[index],
            "overwrite build changed deterministic payload bytes");
    }
    assert_no_publish_residue(output_root);

    const std::filesystem::path deterministic_root =
        root / "valid-output-deterministic-repeat";
    const LegacyLdgChunkBuildResult deterministic_repeat =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            fixture.tileset, deterministic_root, options);
    require(
        deterministic_repeat.accepted(),
        "independent deterministic repeat was rejected: " +
            deterministic_repeat.diagnostic);
    require(
        read_bytes(deterministic_repeat.sidecar_path) == sidecar_before,
        "independent builds produced different sidecar bytes");
    require(
        deterministic_repeat.payload_paths.size() == payload_before.size(),
        "independent build changed payload cardinality");
    for (std::size_t index = 0; index < payload_before.size(); ++index) {
        require(
            read_bytes(deterministic_repeat.payload_paths[index]) ==
                payload_before[index],
            "independent builds produced different payload bytes");
    }
    assert_no_publish_residue(deterministic_root);
    assert_sources_unchanged(
        fixture,
        tileset_before,
        nested_tileset_before,
        first_ply_before,
        second_ply_before);
}

void test_options_above_frozen_ceilings_rejected(
    const std::filesystem::path& root) {
    const Fixture fixture = make_fixture(
        root / "options-invalid-source", FixtureMode::valid);
    struct InvalidOptionCase final {
        std::string_view label;
        void (*set)(LegacyLdgChunkBuildOptions&);
    };
    const std::array<InvalidOptionCase, 9> cases{
        InvalidOptionCase{
            "maximum-source-splats-per-chunk",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_source_splats_per_chunk =
                    gdspatial::gaussian::hierarchical_chunk_maximum_splats +
                    1U;
            },
        },
        InvalidOptionCase{
            "maximum-tileset-json-bytes",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_tileset_json_bytes =
                    gdspatial::gaussian::hierarchical_chunk_maximum_sidecar_bytes +
                    1ULL;
            },
        },
        InvalidOptionCase{
            "maximum-source-bytes-per-content",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_source_bytes_per_content =
                    gdspatial::gaussian::hierarchical_chunk_maximum_source_bytes_per_content +
                    1ULL;
            },
        },
        InvalidOptionCase{
            "maximum-source-points-per-content",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_source_points_per_content =
                    gdspatial::gaussian::hierarchical_chunk_maximum_source_points_per_content +
                    1ULL;
            },
        },
        InvalidOptionCase{
            "maximum-content-entries",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_content_entries =
                    gdspatial::gaussian::hierarchical_chunk_maximum_content_entries +
                    1U;
            },
        },
        InvalidOptionCase{
            "maximum-chunks-per-content",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_chunks_per_content =
                    gdspatial::gaussian::hierarchical_chunk_maximum_chunks_per_content +
                    1U;
            },
        },
        InvalidOptionCase{
            "maximum-total-chunks",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_total_chunks =
                    gdspatial::gaussian::hierarchical_chunk_maximum_total_chunks +
                    1U;
            },
        },
        InvalidOptionCase{
            "maximum-payload-bytes-per-content",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_payload_bytes_per_content =
                    gdspatial::gaussian::hierarchical_chunk_maximum_payload_bytes_per_content +
                    1ULL;
            },
        },
        InvalidOptionCase{
            "maximum-total-payload-bytes",
            [](LegacyLdgChunkBuildOptions& options) {
                options.maximum_total_payload_bytes =
                    gdspatial::gaussian::hierarchical_chunk_maximum_total_payload_bytes +
                    1ULL;
            },
        },
    };

    for (const InvalidOptionCase& test_case : cases) {
        LegacyLdgChunkBuildOptions options;
        test_case.set(options);
        const std::filesystem::path output_root =
            root / "options-invalid-output" / std::string(test_case.label);
        require(
            !std::filesystem::exists(output_root),
            "invalid-options fixture output unexpectedly exists before build");
        const LegacyLdgChunkBuildResult result =
            gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
                fixture.tileset, output_root, options);
        require(
            !result.accepted(),
            "one-over ceiling option was accepted: " +
                std::string(test_case.label));
        require(
            result.diagnostic == "GDGS_V4_BUILD_OPTIONS_INVALID",
            "one-over ceiling option returned the wrong diagnostic: " +
                std::string(test_case.label));
        require(
            !std::filesystem::exists(output_root),
            "invalid options created an output root before rejection: " +
                std::string(test_case.label));
    }
}

void test_artifact_verifier_detects_stale_inputs(
    const std::filesystem::path& root) {
    const Fixture fixture = make_fixture(
        root / "artifact-verifier-source", FixtureMode::valid);
    const std::filesystem::path output_root =
        root / "artifact-verifier-output";
    const LegacyLdgChunkBuildResult built =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            fixture.tileset,
            output_root,
            LegacyLdgChunkBuildOptions{});
    require(
        built.accepted(),
        "artifact verifier fixture build was rejected: " + built.diagnostic);

    const LegacyLdgChunkVerifyResult verified =
        gdspatial::gaussian::verify_legacy_ldg_chunk_artifacts(
            fixture.tileset,
            output_root);
    require(
        verified.accepted(),
        "artifact verifier rejected a fresh artifact set: " +
            verified.diagnostic);

    const std::vector<std::byte> source_before = read_bytes(fixture.first_ply);
    require(!source_before.empty(), "artifact verifier source fixture is empty");
    std::vector<std::byte> stale_source = source_before;
    stale_source.front() = static_cast<std::byte>(
        std::to_integer<std::uint8_t>(stale_source.front()) ^ 0x01U);
    write_bytes(fixture.first_ply, stale_source);
    const LegacyLdgChunkVerifyResult source_stale =
        gdspatial::gaussian::verify_legacy_ldg_chunk_artifacts(
            fixture.tileset,
            output_root);
    require(
        source_stale.diagnostic == "GDGS_V4_VERIFY_SOURCE_STALE",
        "artifact verifier returned the wrong source-stale diagnostic");
    write_bytes(fixture.first_ply, source_before);

    require(
        !built.payload_paths.empty(),
        "artifact verifier fixture has no payloads");
    const std::filesystem::path payload_path = built.payload_paths.front();
    const std::vector<std::byte> payload_before = read_bytes(payload_path);
    require(!payload_before.empty(), "artifact verifier payload fixture is empty");
    std::vector<std::byte> stale_payload = payload_before;
    stale_payload.front() = static_cast<std::byte>(
        std::to_integer<std::uint8_t>(stale_payload.front()) ^ 0x01U);
    write_bytes(payload_path, stale_payload);
    const LegacyLdgChunkVerifyResult payload_stale =
        gdspatial::gaussian::verify_legacy_ldg_chunk_artifacts(
            fixture.tileset,
            output_root);
    require(
        payload_stale.diagnostic == "GDGS_V4_VERIFY_PAYLOAD_STALE",
        "artifact verifier returned the wrong payload-stale diagnostic");
    write_bytes(payload_path, payload_before);

    const LegacyLdgChunkVerifyResult restored =
        gdspatial::gaussian::verify_legacy_ldg_chunk_artifacts(
            fixture.tileset,
            output_root);
    require(
        restored.accepted(),
        "artifact verifier fixture was not restored after stale checks: " +
            restored.diagnostic);
    assert_no_publish_residue(output_root);
}

void test_single_point_runtime_sidecar_acceptance(
    const std::filesystem::path& root) {
    const Fixture fixture = make_single_point_fixture(root / "single-point");
    const std::filesystem::path output_root = root / "single-point-output";
    const LegacyLdgChunkBuildResult result =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            fixture.tileset, output_root, LegacyLdgChunkBuildOptions{});
    require(
        result.accepted(),
        "single-point PLY build was rejected: " + result.diagnostic);
    require(result.content_count == 1U, "single-point sidecar has wrong content count");
    require(result.chunk_count == 1U, "single-point sidecar has wrong chunk count");
    require(result.point_count == 1U, "single-point sidecar has wrong point count");
    require(result.payload_paths.size() == 1U, "single-point sidecar has wrong payload count");

    const std::vector<std::byte> source_tileset_bytes =
        read_bytes(fixture.tileset);
    const std::vector<std::byte> sidecar_bytes = read_bytes(result.sidecar_path);
    const std::string source_relative_uri =
        fixture.tileset.filename().generic_string();
    const std::string source_hash = sha256(source_tileset_bytes);
    const gdspatial::gaussian::HierarchicalGaussianSidecarSourceBinding binding{
        source_relative_uri,
        source_tileset_bytes.size(),
        source_hash,
    };
    const auto parsed =
        gdspatial::gaussian::parse_hierarchical_gaussian_sidecar(
            sidecar_bytes,
            binding);
    require(
        parsed.accepted(),
        "runtime parser rejected single-point sidecar: " + parsed.diagnostic);
    require(parsed.sidecar.contents.size() == 1U, "runtime sidecar lost single content");
    require(
        parsed.sidecar.contents.front().chunks.size() == 1U,
        "runtime sidecar lost single chunk");
    const auto& lods = parsed.sidecar.contents.front().chunks.front().lods;
    for (std::size_t index = 0; index < 4U; ++index) {
        require(
            lods[index].object_error == 0.0,
            "single-point degenerate LOD0-3 object_error must be zero");
    }
    require(
        lods[4].object_error == 0.0,
        "single-point LOD4 object_error must be exactly zero");
}

void test_chunk_boundary_counts(
    const std::filesystem::path& root) {
    for (const std::size_t point_count : {65'536U, 65'537U}) {
        const Fixture fixture = make_chunk_boundary_fixture(
            root / (point_count == 65'536U ? "chunk-boundary-65536"
                                           : "chunk-boundary-65537"),
            point_count);
        const std::filesystem::path output_root =
            root / (point_count == 65'536U ? "chunk-boundary-65536-output"
                                           : "chunk-boundary-65537-output");
        const LegacyLdgChunkBuildResult result =
            gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
                fixture.tileset, output_root, LegacyLdgChunkBuildOptions{});
        require(
            result.accepted(),
            "chunk-boundary build was rejected: " + result.diagnostic);
        const std::uint64_t expected_chunks = point_count == 65'536U ? 1U : 2U;
        require(
            result.chunk_count == expected_chunks,
            "chunk-boundary build produced the wrong chunk count");
        require(result.point_count == point_count, "chunk-boundary point count drifted");
        require(result.payload_paths.size() == 1U, "chunk-boundary payload count drifted");
        require(
            std::filesystem::file_size(result.payload_paths.front()) ==
                point_count * compact_record_bytes,
            "chunk-boundary payload byte count drifted");
    }
}

void test_rejection_has_no_artifacts(
    const std::filesystem::path& root,
    FixtureMode mode,
    std::string_view label,
    std::string_view expected_diagnostic = {}) {
    const Fixture fixture = make_fixture(root / std::string(label), mode);
    const std::filesystem::path output_root =
        root / (std::string(label) + "-output");
    const LegacyLdgChunkBuildResult result =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            fixture.tileset,
            output_root,
            LegacyLdgChunkBuildOptions{});
    require(!result.accepted(), label);
    require(!result.diagnostic.empty(), "rejection lost its diagnostic");
    if (!expected_diagnostic.empty()) {
        require(
            result.diagnostic == expected_diagnostic,
            "rejection returned the wrong diagnostic: " +
                std::string(label));
    }
    require(
        result.payload_paths.empty() && result.sidecar_path.empty(),
        "rejected build returned artifact paths");
    assert_no_regular_files(output_root);
}

} // namespace

int main() {
    try {
        TemporaryDirectory temporary;
        test_options_above_frozen_ceilings_rejected(temporary.path);
        test_valid_build_and_no_overwrite(temporary.path);
        test_artifact_verifier_detects_stale_inputs(temporary.path);
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::fourteen_properties,
            "fourteen-properties");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::reordered_properties,
            "reordered-properties",
            "GDGS_V4_PLY_PROPERTY_ORDER_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::non_float_property,
            "non-float-property",
            "GDGS_V4_PLY_PROPERTY_TYPE_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::f_rest_property,
            "f-rest-property",
            "GDGS_V4_PLY_SCHEMA_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::comment_fake_end_header,
            "comment-fake-end-header",
            "GDGS_V4_PLY_HEADER_MISSING");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::element_trailing_token,
            "element-trailing-token",
            "GDGS_V4_PLY_ELEMENT_SYNTAX_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::nan_value,
            "nan-value",
            "GDGS_V4_PLY_NON_FINITE");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::inf_value,
            "inf-value",
            "GDGS_V4_PLY_NON_FINITE");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::scale_overflow,
            "scale-overflow",
            "GDGS_V4_SCALE_ACTIVATION_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::zero_quaternion,
            "zero-quaternion",
            "GDGS_V4_PLY_ROTATION_ZERO");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::truncated_body,
            "truncated-body",
            "GDGS_V4_PLY_SIZE_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::trailing_body,
            "trailing-body",
            "GDGS_V4_PLY_SIZE_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::traversal_uri,
            "uri-traversal",
            "GDGS_V4_URI_TRAVERSAL");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::absolute_uri,
            "uri-absolute",
            "GDGS_V4_URI_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::scheme_uri,
            "uri-scheme",
            "GDGS_V4_URI_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::backslash_uri,
            "uri-backslash",
            "GDGS_V4_URI_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::long_uri,
            "uri-length",
            "GDGS_V4_URI_INVALID");
        test_rejection_has_no_artifacts(
            temporary.path,
            FixtureMode::duplicate_uri,
            "duplicate-uri",
            "GDGS_V4_URI_DUPLICATE");
        test_single_point_runtime_sidecar_acceptance(temporary.path);
        test_chunk_boundary_counts(temporary.path);
        std::cout << "PASS legacy_ldg_chunk_builder\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL legacy_ldg_chunk_builder: " << error.what() << '\n';
        return 1;
    }
}
