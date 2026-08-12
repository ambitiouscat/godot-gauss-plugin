#include <gdspatial/mesh/mesh_profile_v1.h>

#include <CesiumGltfReader/GltfReader.h>

#include <rapidjson/document.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace {

struct Check final {
    int failures = 0;

    void expect(bool condition, const std::string& message) {
        if (!condition) {
            ++failures;
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

std::vector<std::byte> read_bytes(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        return {};
    }
    const std::streamsize size = stream.tellg();
    if (size < 0) {
        return {};
    }
    stream.seekg(0);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    stream.read(
        reinterpret_cast<char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    return stream ? bytes : std::vector<std::byte>{};
}

rapidjson::Document read_json(const std::filesystem::path& path) {
    const std::vector<std::byte> bytes = read_bytes(path);
    rapidjson::Document document;
    document.Parse(
        reinterpret_cast<const char*>(bytes.data()),
        bytes.size());
    return document;
}

gdspatial::mesh::MeshProfileFailure failure_from_name(
    std::string_view name) {
    using gdspatial::mesh::MeshProfileFailure;
    for (MeshProfileFailure value :
         {MeshProfileFailure::unsupported_profile,
          MeshProfileFailure::invalid_content,
          MeshProfileFailure::malformed_container,
          MeshProfileFailure::accessor_out_of_range,
          MeshProfileFailure::dependency_unresolved,
          MeshProfileFailure::dependency_escaped_root,
          MeshProfileFailure::resource_limit_exceeded,
          MeshProfileFailure::budget_exceeded,
          MeshProfileFailure::decode_failed,
          MeshProfileFailure::device_upload_failed,
          MeshProfileFailure::cancelled}) {
        if (gdspatial::mesh::mesh_profile_failure_name(value) == name) {
            return value;
        }
    }
    return MeshProfileFailure::invalid_content;
}

CesiumGltfReader::GltfReaderOptions strict_reader_options() {
    CesiumGltfReader::GltfReaderOptions options;
    options.decodeDataUrls = true;
    options.clearDecodedDataUrls = false;
    options.decodeEmbeddedImages = true;
    options.resolveExternalImages = false;
    options.decodeDraco = false;
    options.decodeMeshOptData = false;
    options.decodeSpz = false;
    options.dequantizeMeshData = false;
    options.applyTextureTransform = false;
    return options;
}

gdspatial::mesh::MeshProfileBuildResult build_fixture(
    std::span<const std::byte> bytes,
    gdspatial::SpatialAdapterOwnerId owner = 7,
    gdspatial::SpatialGeneration generation = 11) {
    using namespace gdspatial::mesh;
    const MeshContainerValidation container =
        validate_mesh_profile_v1_container(bytes);
    if (!container.accepted()) {
        MeshProfileBuildResult result;
        result.failure = container.failure;
        result.detail = container.detail;
        return result;
    }

    CesiumGltfReader::GltfReader reader;
    const std::span<const std::byte> glb =
        bytes.subspan(container.glb_offset, container.glb_size);
    CesiumGltfReader::GltfReaderResult read =
        reader.readGltf(glb, strict_reader_options());
    if (!read.model) {
        MeshProfileBuildResult result;
        result.failure = MeshProfileFailure::decode_failed;
        result.detail =
            read.errors.empty() ? "Cesium reader produced no model"
                                : read.errors.front();
        return result;
    }
    return build_mesh_profile_v1_payload(
        bytes,
        *read.model,
        owner,
        generation,
        glm::dmat4{1.0},
        CesiumGeometry::Axis::Y);
}

bool near(double left, double right, double tolerance = 1.0e-6) {
    return std::abs(left - right) <= tolerance;
}

glm::dvec3 read_vec3(const rapidjson::Value& value) {
    return {
        value[0].GetDouble(),
        value[1].GetDouble(),
        value[2].GetDouble(),
    };
}

glm::dvec4 read_vec4(const rapidjson::Value& value) {
    return {
        value[0].GetDouble(),
        value[1].GetDouble(),
        value[2].GetDouble(),
        value[3].GetDouble(),
    };
}

bool near(const glm::dvec3& left, const glm::dvec3& right) {
    return near(left.x, right.x) && near(left.y, right.y) &&
           near(left.z, right.z);
}

bool near(const glm::dvec4& left, const glm::dvec4& right) {
    return near(left.x, right.x) && near(left.y, right.y) &&
           near(left.z, right.z) && near(left.w, right.w);
}

std::pair<glm::dvec3, glm::dvec3> transformed_bounds(
    const gdspatial::mesh::MeshCpuPrimitive& primitive,
    const glm::dmat4& transform) {
    glm::dvec3 minimum{std::numeric_limits<double>::max()};
    glm::dvec3 maximum{std::numeric_limits<double>::lowest()};
    for (const glm::vec3& source : primitive.positions) {
        const glm::dvec4 transformed =
            transform * glm::dvec4{glm::dvec3{source}, 1.0};
        const glm::dvec3 point{transformed};
        minimum = glm::min(minimum, point);
        maximum = glm::max(maximum, point);
    }
    return {minimum, maximum};
}

void verify_manifest_expectations(
    Check& check,
    const rapidjson::Value& record,
    const gdspatial::mesh::MeshCpuPayload& payload,
    const std::string& name) {
    check.expect(
        !payload.primitives.empty() && !payload.instances.empty(),
        name + " must publish geometry and an instance");
    if (payload.primitives.empty() || payload.instances.empty()) {
        return;
    }
    const auto& primitive = payload.primitives.front();
    const auto& instance = payload.instances.front();
    if (record.HasMember("expected_bounds_local")) {
        const auto& expected = record["expected_bounds_local"];
        check.expect(
            near(primitive.minimum, read_vec3(expected["min"])) &&
                near(primitive.maximum, read_vec3(expected["max"])),
            name + " local bounds must match the approved manifest");
    }

    if (record.HasMember("expected_transform") &&
        record["expected_transform"].IsObject()) {
        const auto& expected = record["expected_transform"];
        if (expected.HasMember("translation") &&
            expected.HasMember("rotation") &&
            expected.HasMember("scale")) {
            const glm::dvec3 translation =
                read_vec3(expected["translation"]);
            const glm::dvec4 rotation_xyzw =
                read_vec4(expected["rotation"]);
            const glm::dvec3 scale = read_vec3(expected["scale"]);
            const glm::dquat rotation{
                rotation_xyzw.w,
                rotation_xyzw.x,
                rotation_xyzw.y,
                rotation_xyzw.z,
            };
            const glm::dmat4 expected_transform =
                glm::translate(glm::dmat4{1.0}, translation) *
                glm::mat4_cast(rotation) *
                glm::scale(glm::dmat4{1.0}, scale);
            bool matches = true;
            for (glm::length_t column = 0; column < 4; ++column) {
                for (glm::length_t row = 0; row < 4; ++row) {
                    matches =
                        matches &&
                        near(
                            instance.node_transform[column][row],
                            expected_transform[column][row]);
                }
            }
            check.expect(
                matches,
                name + " node transform must match the approved manifest");
        }
    }

    if (record.HasMember("expected_bounds_after_node_transform")) {
        const auto actual =
            transformed_bounds(primitive, instance.node_transform);
        const auto& expected =
            record["expected_bounds_after_node_transform"];
        check.expect(
            near(actual.first, read_vec3(expected["min"])) &&
                near(actual.second, read_vec3(expected["max"])),
            name + " transformed bounds must match the approved manifest");
    }
    if (record.HasMember("expected_bounds_after_rtc")) {
        const auto actual =
            transformed_bounds(primitive, instance.content_transform);
        const auto& expected = record["expected_bounds_after_rtc"];
        check.expect(
            near(actual.first, read_vec3(expected["min"])) &&
                near(actual.second, read_vec3(expected["max"])),
            name + " RTC/content bounds must match the approved manifest");
    }

    if (record.HasMember("expected_material") &&
        record["expected_material"].IsObject()) {
        check.expect(
            payload.materials.size() == 1,
            name + " must publish the expected material");
        if (payload.materials.size() == 1) {
            const auto& actual = payload.materials.front();
            const auto& expected = record["expected_material"];
            const std::string_view alpha =
                expected["alphaMode"].GetString();
            const std::uint8_t expected_alpha =
                alpha == "MASK" ? 1U : alpha == "BLEND" ? 2U : 0U;
            check.expect(
                near(
                    actual.base_color_factor,
                    read_vec4(expected["baseColorFactor"])) &&
                    near(
                        actual.metallic_factor,
                        expected["metallicFactor"].GetDouble()) &&
                    near(
                        actual.roughness_factor,
                        expected["roughnessFactor"].GetDouble()) &&
                    actual.alpha_mode == expected_alpha &&
                    actual.double_sided ==
                        expected["doubleSided"].GetBool(),
                name + " material values must match the approved manifest");
        }
    }

    if (record.HasMember("expected_texture")) {
        check.expect(
            payload.textures.size() == 1,
            name + " must publish the expected texture");
        if (payload.textures.size() == 1) {
            const auto& actual = payload.textures.front();
            const auto& expected = record["expected_texture"];
            const auto& expected_rgb = expected["rgb"];
            bool pixels_match =
                actual.channels >= 3 && actual.bytes_per_channel == 1 &&
                actual.pixels.size() >=
                    static_cast<std::size_t>(
                        actual.width * actual.height * actual.channels);
            for (std::size_t offset = 0;
                 pixels_match && offset < actual.pixels.size();
                 offset += static_cast<std::size_t>(actual.channels)) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    pixels_match =
                        pixels_match &&
                        std::to_integer<std::uint8_t>(
                            actual.pixels[offset + channel]) ==
                            expected_rgb[
                                static_cast<rapidjson::SizeType>(channel)]
                                .GetUint();
                }
            }
            check.expect(
                actual.width == expected["width"].GetInt() &&
                    actual.height == expected["height"].GetInt() &&
                    pixels_match,
                name + " decoded texture must match the approved manifest");
        }
    }
}

void verify_positive(
    Check& check,
    const rapidjson::Value& record,
    const gdspatial::mesh::MeshProfileBuildResult& result,
    const std::string& name) {
    check.expect(result.accepted(), name + " must be accepted: " + result.detail);
    if (!result.accepted()) {
        return;
    }
    const auto& payload = *result.payload;
    const auto& counts = record["expected_counts"];
    std::uint64_t vertices = 0;
    std::uint64_t triangles = 0;
    for (const auto& primitive : payload.primitives) {
        vertices += primitive.positions.size();
        triangles += primitive.indices.size() / 3;
    }
    check.expect(
        payload.owner_id == 7 && payload.generation == 11,
        name + " must preserve owner/generation tags");
    check.expect(
        payload.profile_id == gdspatial::mesh::mesh_profile_v1_id,
        name + " must preserve the approved profile ID");
    check.expect(
        payload.primitives.size() ==
            counts["primitives"].GetUint64(),
        name + " primitive count");
    check.expect(
        vertices == counts["vertices"].GetUint64(),
        name + " vertex count");
    check.expect(
        triangles == counts["triangles"].GetUint64(),
        name + " triangle count");
    check.expect(
        payload.materials.size() == counts["materials"].GetUint64(),
        name + " material count");
    check.expect(
        payload.textures.size() == counts["textures"].GetUint64(),
        name + " texture count");
    check.expect(
        payload.transform_trace.node_applications == 1 &&
            payload.transform_trace.axis_applications == 1 &&
            payload.transform_trace.tile_applications == 1,
        name + " transform stages must be tagged exactly once");
    check.expect(
        payload.bytes.decoded_total_bytes() > 0 &&
            payload.bytes.temporary_peak_bytes >=
                payload.bytes.decoded_total_bytes(),
        name + " byte accounting");
    verify_manifest_expectations(check, record, payload, name);

    if (name.ends_with("minimal.b3dm")) {
        check.expect(
            payload.transform_trace.rtc_applications == 1,
            name + " RTC must be applied exactly once");
        const glm::dvec4 origin =
            payload.instances[0].content_transform *
            glm::dvec4{0.0, 0.0, 0.0, 1.0};
        check.expect(
            glm::length(
                glm::dvec3{origin} -
                glm::dvec3{100.0, 200.0, 300.0}) < 1.0e-9,
            name + " RTC transform");
    }
}

void verify_synthetic_security_cases(
    Check& check,
    const std::filesystem::path& root) {
    using namespace gdspatial::mesh;
    const std::vector<std::byte> bytes =
        read_bytes(root / "positive/minimal_triangle.glb");
    const MeshContainerValidation container =
        validate_mesh_profile_v1_container(bytes);
    check.expect(container.accepted(), "synthetic baseline container");
    if (!container.accepted()) {
        return;
    }
    CesiumGltfReader::GltfReader reader;
    CesiumGltfReader::GltfReaderResult baseline = reader.readGltf(
        std::span<const std::byte>{bytes}.subspan(
            container.glb_offset,
            container.glb_size),
        strict_reader_options());
    check.expect(baseline.model.has_value(), "synthetic baseline model");
    if (!baseline.model) {
        return;
    }

    {
        std::vector<std::byte> malformed = bytes;
        malformed[16] = std::byte{0};
        const MeshContainerValidation result =
            validate_mesh_profile_v1_container(malformed);
        check.expect(
            result.failure == MeshProfileFailure::malformed_container,
            "malformed GLB chunk type must fail");
    }
    {
        std::vector<std::byte> malformed =
            read_bytes(root / "positive/minimal.b3dm");
        malformed[8] ^= std::byte{1};
        const MeshContainerValidation result =
            validate_mesh_profile_v1_container(malformed);
        check.expect(
            result.failure == MeshProfileFailure::malformed_container,
            "malformed B3DM header length must fail");
    }
    {
        CesiumGltf::Model model = *baseline.model;
        model.nodes[0].children.push_back(0);
        const MeshProfileBuildResult result =
            build_mesh_profile_v1_payload(
                bytes,
                model,
                1,
                1,
                glm::dmat4{1.0},
                CesiumGeometry::Axis::Y);
        check.expect(
            result.failure == MeshProfileFailure::invalid_content,
            "cyclic node must fail");
    }
    {
        CesiumGltf::Model model = *baseline.model;
        model.accessors[0].count =
            std::numeric_limits<std::int64_t>::max();
        const MeshProfileBuildResult result =
            build_mesh_profile_v1_payload(
                bytes,
                model,
                1,
                1,
                glm::dmat4{1.0},
                CesiumGeometry::Axis::Y);
        check.expect(
            result.failure == MeshProfileFailure::accessor_out_of_range ||
                result.failure == MeshProfileFailure::resource_limit_exceeded,
            "accessor count overflow must fail before allocation");
    }
    {
        CesiumGltf::Model model = *baseline.model;
        model.bufferViews[0].byteStride = 253;
        const MeshProfileBuildResult result =
            build_mesh_profile_v1_payload(
                bytes,
                model,
                1,
                1,
                glm::dmat4{1.0},
                CesiumGeometry::Axis::Y);
        check.expect(
            result.failure == MeshProfileFailure::accessor_out_of_range,
            "invalid accessor stride must fail before allocation");
    }
    {
        CesiumGltf::Model model = *baseline.model;
        float invalid = std::numeric_limits<float>::infinity();
        std::memcpy(model.buffers[0].cesium.data.data(), &invalid, sizeof(float));
        const MeshProfileBuildResult result =
            build_mesh_profile_v1_payload(
                bytes,
                model,
                1,
                1,
                glm::dmat4{1.0},
                CesiumGeometry::Axis::Y);
        check.expect(
            result.failure == MeshProfileFailure::invalid_content,
            "binary infinity must fail");
    }
    {
        glm::dmat4 invalid{1.0};
        invalid[0][0] = std::numeric_limits<double>::quiet_NaN();
        const MeshProfileBuildResult result =
            build_mesh_profile_v1_payload(
                bytes,
                *baseline.model,
                1,
                1,
                invalid,
                CesiumGeometry::Axis::Y);
        check.expect(
            result.failure == MeshProfileFailure::invalid_content,
            "non-finite tile transform must fail");
    }
    {
        const MeshProfileBuildResult result =
            build_mesh_profile_v1_payload(
                bytes,
                *baseline.model,
                0,
                1,
                glm::dmat4{1.0},
                CesiumGeometry::Axis::Y);
        check.expect(
            result.failure == MeshProfileFailure::invalid_content,
            "zero owner tag must fail");
    }
    {
        CesiumGltf::Model model = *baseline.model;
        model.buffers[0].uri = "%2e%2e/escape.bin";
        const MeshProfileBuildResult result =
            build_mesh_profile_v1_payload(
                bytes,
                model,
                1,
                1,
                glm::dmat4{1.0},
                CesiumGeometry::Axis::Y);
        check.expect(
            result.failure ==
                MeshProfileFailure::dependency_escaped_root,
            "percent-decoded parent traversal must fail");
    }

    const std::vector<std::byte> textured_bytes =
        read_bytes(root / "positive/textured_quad.glb");
    const MeshContainerValidation textured_container =
        validate_mesh_profile_v1_container(textured_bytes);
    CesiumGltfReader::GltfReaderResult textured = reader.readGltf(
        std::span<const std::byte>{textured_bytes}.subspan(
            textured_container.glb_offset,
            textured_container.glb_size),
        strict_reader_options());
    check.expect(
        textured.model.has_value(),
        "textured synthetic baseline model");
    if (textured.model) {
        {
            CesiumGltf::Model model = *textured.model;
            model.images[0].pAsset->width = 4097;
            const MeshProfileBuildResult result =
                build_mesh_profile_v1_payload(
                    textured_bytes,
                    model,
                    1,
                    1,
                    glm::dmat4{1.0},
                    CesiumGeometry::Axis::Y);
            check.expect(
                result.failure ==
                    MeshProfileFailure::resource_limit_exceeded,
                "oversized decoded image dimension must fail");
        }
        {
            CesiumGltf::Model model = *textured.model;
            model.images[0].pAsset->width = 4096;
            model.images[0].pAsset->height = 4096;
            model.images[0].pAsset->channels = 4;
            model.images[0].pAsset->pixelData.resize(
                64ULL * 1024ULL * 1024ULL + 1ULL);
            const MeshProfileBuildResult result =
                build_mesh_profile_v1_payload(
                    textured_bytes,
                    model,
                    1,
                    1,
                    glm::dmat4{1.0},
                    CesiumGeometry::Axis::Y);
            check.expect(
                result.failure == MeshProfileFailure::decode_failed ||
                    result.failure ==
                        MeshProfileFailure::resource_limit_exceeded,
                "decoded image decompression byte limit must fail");
        }
    }
}

} // namespace

int main() {
    using namespace gdspatial::mesh;
    Check check;
    const std::filesystem::path root{GDSPATIAL_MESH_FIXTURE_ROOT};
    rapidjson::Document manifest = read_json(root / "manifest.json");
    check.expect(
        !manifest.HasParseError() && manifest.IsObject() &&
            manifest.HasMember("fixtures") &&
            manifest["fixtures"].IsArray(),
        "fixture manifest parses");
    if (check.failures != 0) {
        return check.failures;
    }

    std::size_t positives = 0;
    std::size_t negatives = 0;
    for (const auto& record : manifest["fixtures"].GetArray()) {
        const std::string name = record["name"].GetString();
        const std::vector<std::byte> bytes = read_bytes(root / name);
        check.expect(!bytes.empty(), name + " bytes are readable");
        if (bytes.empty()) {
            continue;
        }
        const MeshProfileBuildResult result = build_fixture(bytes);
        const std::string_view category = record["category"].GetString();
        if (category == "positive") {
            ++positives;
            verify_positive(check, record, result, name);
        } else {
            ++negatives;
            const MeshProfileFailure expected = failure_from_name(
                record["expected_failure_category"].GetString());
            check.expect(
                !result.accepted(),
                name + " must be rejected");
            check.expect(
                result.failure == expected,
                name + " expected " +
                    std::string(mesh_profile_failure_name(expected)) +
                    " but got " +
                    std::string(mesh_profile_failure_name(result.failure)) +
                    ": " + result.detail);
        }
    }
    check.expect(positives == 3, "three positive fixtures executed");
    check.expect(negatives == 48, "48 negative fixtures executed");
    verify_synthetic_security_cases(check, root);
    return check.failures;
}
