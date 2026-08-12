#include <gdspatial/core/spatial_cache_identity.h>
#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>
#include <gdspatial/gaussian/legacy_ldg_chunk_builder.h>
#include <gdspatial/gaussian/legacy_ldg_feature_route.h>
#include <gdspatial/gaussian/legacy_ldg_ply_converter.h>
#include <gdspatial/gaussian/legacy_ldg_content_identity.h>
#include <gdspatial/gaussian/legacy_ldg_gaussian_payload.h>

#include "features/gaussian/graphdeco_ply_decode_base.h"

#include <Cesium3DTilesContent/GltfConverters.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGeometry/Axis.h>
#include <CesiumGltf/ExtensionKhrGaussianSplatting.h>
#include <CesiumGltf/Model.h>
#include <CesiumGltfReader/GltfReader.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        task();
    }
};

class MemoryResponse final : public CesiumAsync::IAssetResponse {
public:
    MemoryResponse(
        std::uint16_t status,
        std::string content_type,
        std::vector<std::byte> body)
        : status_(status),
          content_type_(std::move(content_type)),
          body_(std::move(body)) {}

    [[nodiscard]] std::uint16_t statusCode() const override {
        return status_;
    }

    [[nodiscard]] std::string contentType() const override {
        return content_type_;
    }

    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }

    [[nodiscard]] std::span<const std::byte> data() const override {
        return body_;
    }

private:
    std::uint16_t status_ = 0;
    std::string content_type_;
    CesiumAsync::HttpHeaders headers_;
    std::vector<std::byte> body_;
};

class MemoryRequest final : public CesiumAsync::IAssetRequest {
public:
    MemoryRequest(
        std::string method,
        std::string url,
        std::uint16_t status,
        std::string content_type,
        std::vector<std::byte> body)
        : method_(std::move(method)),
          url_(std::move(url)),
          response_(
              status,
              std::move(content_type),
              std::move(body)) {}

    [[nodiscard]] const std::string& method() const override {
        return method_;
    }

    [[nodiscard]] const std::string& url() const override {
        return url_;
    }

    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }

    [[nodiscard]] const CesiumAsync::IAssetResponse* response() const override {
        return &response_;
    }

private:
    std::string method_;
    std::string url_;
    CesiumAsync::HttpHeaders headers_;
    MemoryResponse response_;
};

class ConverterMemoryDelegate final : public CesiumAsync::IAssetAccessor {
public:
    ConverterMemoryDelegate(
        std::string root_uri,
        std::string sidecar_uri,
        std::vector<std::byte> root_bytes,
        std::vector<std::byte> sidecar_bytes,
        std::vector<std::byte> source_bytes)
        : root_uri_(std::move(root_uri)),
          sidecar_uri_(std::move(sidecar_uri)),
          root_bytes_(std::move(root_bytes)),
          sidecar_bytes_(std::move(sidecar_bytes)),
          source_bytes_(std::move(source_bytes)) {}

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>&) override {
        ++get_count;
        std::uint16_t status = 404;
        std::string content_type = "text/plain";
        std::vector<std::byte> body;
        if (url == root_uri_) {
            ++root_gets;
            status = 200;
            content_type = "application/json";
            body = root_bytes_;
        } else if (url == sidecar_uri_) {
            ++sidecar_gets;
            status = 200;
            content_type = "application/json";
            body = sidecar_bytes_;
        } else if (url.ends_with(".ply")) {
            ++source_gets;
            status = 200;
            content_type = "application/octet-stream";
            body = source_bytes_;
        }
        return async_system.createResolvedFuture<
            std::shared_ptr<CesiumAsync::IAssetRequest>>(
                std::make_shared<MemoryRequest>(
                    "GET",
                    url,
                    status,
                    std::move(content_type),
                    std::move(body)));
    }

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers,
        const std::span<const std::byte>& content_payload) override {
        if (verb == "GET" && content_payload.empty()) {
            return get(async_system, url, headers);
        }
        return async_system.createResolvedFuture<
            std::shared_ptr<CesiumAsync::IAssetRequest>>(
                std::make_shared<MemoryRequest>(
                    verb,
                    url,
                    405,
                    "text/plain",
                    bytes_from_string("method not allowed")));
    }

    void tick() noexcept override { ++ticks; }

    std::uint64_t get_count = 0;
    std::uint64_t root_gets = 0;
    std::uint64_t sidecar_gets = 0;
    std::uint64_t source_gets = 0;
    std::uint64_t ticks = 0;

private:
    std::string root_uri_;
    std::string sidecar_uri_;
    std::vector<std::byte> root_bytes_;
    std::vector<std::byte> sidecar_bytes_;
    std::vector<std::byte> source_bytes_;

    static std::vector<std::byte> bytes_from_string(
        std::string_view value) {
        std::vector<std::byte> bytes;
        bytes.reserve(value.size());
        for (const char character : value) {
            bytes.push_back(static_cast<std::byte>(
                static_cast<unsigned char>(character)));
        }
        return bytes;
    }
};

class TemporaryDirectory final {
public:
    TemporaryDirectory() {
        const auto now =
            std::chrono::steady_clock::now().time_since_epoch();
        path_ = std::filesystem::temp_directory_path() /
            ("gdspatial-legacy-ldg-converter-" +
             std::to_string(now.count()));
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept {
        return path_;
    }

private:
    std::filesystem::path path_;
};

struct Check final {
    std::uint64_t total = 0;
    std::uint64_t passed = 0;

    void expect(bool condition, std::string_view message) {
        ++total;
        if (condition) {
            ++passed;
            return;
        }
        std::cerr << "FAIL: " << message << '\n';
    }
};

void append_float(
    std::vector<std::byte>& output,
    float value) {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    for (std::uint32_t shift = 0; shift < 32; shift += 8) {
        output.push_back(
            static_cast<std::byte>((bits >> shift) & 0xffU));
    }
}

std::vector<std::byte> make_fixture(
    float x_offset = 0.0F) {
    constexpr std::array<std::string_view, 17> properties{
        "x", "y", "z", "nx", "ny", "nz",
        "f_dc_0", "f_dc_1", "f_dc_2", "opacity",
        "scale_0", "scale_1", "scale_2",
        "rot_0", "rot_1", "rot_2", "rot_3",
    };
    std::string header =
        "ply\n"
        "format binary_little_endian 1.0\n"
        "comment self-generated MIT fixture\n"
        "element vertex 1\n";
    for (std::string_view property : properties) {
        header.append("property float ");
        header.append(property);
        header.push_back('\n');
    }
    header.append("end_header\n");

    std::vector<std::byte> result;
    result.reserve(header.size() + properties.size() * sizeof(float));
    for (char character : header) {
        result.push_back(
            static_cast<std::byte>(
                static_cast<unsigned char>(character)));
    }
    const std::array<float, 17> values{
        1.0F + x_offset, 2.0F, 3.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 0.25F, -0.25F, 0.0F,
        0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F,
    };
    for (float value : values) {
        append_float(result, value);
    }
    return result;
}

std::vector<std::byte> bytes_from_string(
    std::string_view value) {
    std::vector<std::byte> bytes;
    bytes.reserve(value.size());
    for (const char character : value) {
        bytes.push_back(static_cast<std::byte>(
            static_cast<unsigned char>(character)));
    }
    return bytes;
}

std::vector<std::byte> read_bytes(
    const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return {};
    }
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

void write_bytes(
    const std::filesystem::path& path,
    std::span<const std::byte> bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        throw std::runtime_error("cannot create converter fixture file");
    }
    stream.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    if (!stream) {
        throw std::runtime_error("cannot write converter fixture file");
    }
}

struct V4ArtifactFixture final {
    std::vector<std::byte> root_bytes;
    std::vector<std::byte> sidecar_bytes;
    std::vector<std::byte> source_bytes;
};

V4ArtifactFixture make_v4_artifact_fixture(
    const std::filesystem::path& temporary_root) {
    const std::filesystem::path source_root =
        temporary_root / "source";
    const std::filesystem::path tileset =
        source_root / "tileSet.json";
    const std::filesystem::path artifact_root =
        temporary_root / "artifact";
    std::filesystem::create_directories(source_root);
    std::string root_json =
        "{\"root\":{"
        "\"enuCenterForWGS84\":[116.18418608646236,40.232498008481,0.0],"
        "\"enuCenterForGCJ02\":[116.19035331311177,40.2337976447043,0.0],"
        "\"geometricError\":40703.66271009213,"
        "\"bounds\":[-16.0,-10.0,0.0,16.0,10.0,4.0],"
        "\"boundingVolume\":{\"sphere\":[0.0,0.0,2.0,24.0]},"
        "\"content\":{\"uri\":\"\"},\"refine\":\"NONE\","
        "\"children\":[";
    std::vector<std::byte> source_bytes;
    for (std::size_t index = 0; index < 39; ++index) {
        if (index != 0) {
            root_json.push_back(',');
        }
        const int x = -14 + static_cast<int>(index % 8) * 4;
        const int y = -8 + static_cast<int>(index / 8) * 4;
        root_json +=
            "{\"boundingVolume\":{\"box\":[" +
            std::to_string(x) + "," + std::to_string(y) +
            ",2.0,2.0,0.0,0.0,0.0,2.0,0.0,0.0,0.0,2.0]},"
            "\"geometricError\":0.0,\"refine\":\"REPLACE\","
            "\"content\":{\"uri\":\"tile-" +
            std::string(index < 10 ? "0" : "") + std::to_string(index) +
            ".ply\"},\"children\":[],"
            "\"transform\":[1.0,0.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,0.0,1.0]}";
        const std::vector<std::byte> source =
            make_fixture(static_cast<float>(index));
        if (index == 0) {
            source_bytes = source;
        }
        write_bytes(
            source_root /
                ("tile-" + std::string(index < 10 ? "0" : "") +
                 std::to_string(index) + ".ply"),
            source);
    }
    root_json +=
        "],\"transform\":[1.0,0.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,0.0,1.0]}}";
    const std::vector<std::byte> root_bytes = bytes_from_string(root_json);
    write_bytes(tileset, root_bytes);

    const gdspatial::gaussian::LegacyLdgChunkBuildResult built =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            tileset,
            artifact_root);
    if (!built.accepted() || built.content_count != 39 ||
        built.chunk_count != 39 || built.point_count != 39 ||
        built.payload_paths.size() != 39) {
        throw std::runtime_error(
            "v4 converter fixture did not produce the locked payload artifacts");
    }
    const std::vector<std::byte> sidecar_bytes =
        read_bytes(built.sidecar_path);
    if (sidecar_bytes.empty()) {
        throw std::runtime_error("v4 converter sidecar is empty");
    }
    return {
        root_bytes,
        sidecar_bytes,
        source_bytes,
    };
}

bool bridge_metrics_zero(
    const gdgs::bridge_spike::PlyConversionMetrics& metrics) {
    return !metrics.success && metrics.inputBytes == 0 &&
        metrics.inputSpanAcquisitions == 0 &&
        metrics.headerBytesRead == 0 && metrics.payloadBytesRead == 0 &&
        metrics.scalarReads == 0 && metrics.scalarCopyBytes == 0 &&
        metrics.wholePayloadCopies == 0 &&
        metrics.outputPayloadBytes == 0 &&
        metrics.outputWriteOperations == 0 &&
        metrics.outputWriteBytes == 0 && metrics.outputAllocations == 0 &&
        metrics.converterLocalModelMoves == 0 &&
        metrics.modelMetadataBytesEstimate == 0 && metrics.modelBytes == 0 &&
        metrics.peakOwnedCpuBytesEstimate == 0 &&
        metrics.peakReferencedCpuBytesEstimate == 0 &&
        metrics.conversionMicroseconds == 0 && metrics.pointCount == 0 &&
        metrics.propertyCount == 0 && metrics.shDegree == 0;
}

bool contains(
    const std::vector<std::string>& values,
    std::string_view value) {
    return std::ranges::find(values, value) != values.end();
}

bool has_error(
    const Cesium3DTilesContent::GltfConverterResult& result,
    std::string_view prefix) {
    return std::ranges::any_of(
        result.errors.errors,
        [prefix](const std::string& error) {
            return error.starts_with(prefix);
        });
}

float read_float(
    const std::vector<std::byte>& bytes,
    std::size_t component) {
    float result = 0.0F;
    std::memcpy(
        &result,
        bytes.data() + component * sizeof(float),
        sizeof(float));
    return result;
}

void set_test_environment(
    const char* name,
    const char* value) {
#ifdef _WIN32
    (void)_putenv_s(name, value);
#else
    if (value[0] == '\0') {
        (void)unsetenv(name);
    } else {
        (void)setenv(name, value, 1);
    }
#endif
}

} // namespace

int main() {
    Check check;
    const gdspatial::gaussian::LegacyLdgPlyRegistrationResult first =
        gdspatial::gaussian::register_legacy_ldg_ply_converter();
    const gdspatial::gaussian::LegacyLdgPlyRegistrationResult second =
        gdspatial::gaussian::register_legacy_ldg_ply_converter();
    check.expect(
        first.status ==
            gdspatial::gaussian::LegacyLdgPlyRegistrationStatus::registered,
        "first registration owns LF, CRLF and .ply");
    check.expect(
        second.status ==
            gdspatial::gaussian::LegacyLdgPlyRegistrationStatus::
                already_registered,
        "second registration is idempotent");

    const auto task_processor =
        std::make_shared<InlineTaskProcessor>();
    const CesiumAsync::AsyncSystem async_system(task_processor);
    const Cesium3DTilesContent::AssetFetcher fetcher(
        async_system,
        nullptr,
        "https://example.invalid/selected.ply?signature=secret-a",
        glm::dmat4(1.0),
        {},
        CesiumGeometry::Axis::Y);
    CesiumGltfReader::GltfReaderOptions options;

    const std::vector<std::byte> fixture = make_fixture();
    const gdgs::bridge_spike::PlyPreflightResult preflight =
        gdgs::bridge_spike::preflightGraphdecoPly(fixture);
    check.expect(
        preflight.success &&
            preflight.inputBytes == fixture.size() &&
            preflight.headerBytes + preflight.payloadBytes ==
                fixture.size() &&
            preflight.pointCount == 1 &&
            preflight.propertyCount == 17 &&
            preflight.shDegree == 0 &&
            preflight.diagnostic.empty(),
        "bounded PLY preflight validates exact header and payload shape");
    std::vector<std::byte> trailing_fixture = fixture;
    trailing_fixture.push_back(std::byte{0x00});
    const auto trailing_preflight =
        gdgs::bridge_spike::preflightGraphdecoPly(
            trailing_fixture);
    std::vector<std::byte> truncated_fixture = fixture;
    truncated_fixture.pop_back();
    const auto truncated_preflight =
        gdgs::bridge_spike::preflightGraphdecoPly(
            truncated_fixture);
    check.expect(
        !trailing_preflight.success &&
            trailing_preflight.diagnostic.starts_with(
                "GDGS_PLY_TRAILING_DATA") &&
            !truncated_preflight.success &&
            truncated_preflight.diagnostic.starts_with(
                "GDGS_PLY_TRUNCATED"),
        "preflight rejects non-exact PLY bodies before converter decode");
    const std::string converter_identity =
        gdspatial::gaussian::
            make_legacy_ldg_converter_content_identity(
                "https://example.invalid/selected.ply?signature=secret-a",
                fixture);
    const std::string alternate_query_identity =
        gdspatial::gaussian::
            make_legacy_ldg_converter_content_identity(
                "https://example.invalid/selected.ply?signature=secret-b",
                fixture);
    std::vector<std::byte> alternate_bytes = fixture;
    alternate_bytes.back() ^= std::byte{0x01};
    const std::string alternate_bytes_identity =
        gdspatial::gaussian::
            make_legacy_ldg_converter_content_identity(
                "https://example.invalid/selected.ply?signature=secret-a",
                alternate_bytes);
    check.expect(
        gdspatial::gaussian::
                is_legacy_ldg_converter_content_identity(
                    converter_identity) &&
            converter_identity ==
                gdspatial::gaussian::
                    make_legacy_ldg_converter_content_identity(
                        "https://example.invalid/selected.ply?signature=secret-a",
                        fixture) &&
            converter_identity != alternate_query_identity &&
            converter_identity != alternate_bytes_identity &&
            converter_identity.find("example.invalid") ==
                std::string::npos &&
            converter_identity.find("secret-a") ==
                std::string::npos,
        "converter identity is opaque, deterministic and distinguishes URL or body changes");

    // V4's source GET is an accessor-owned ticket, not a PLY body. The
    // converter may trust that sentinel only after the same accessor has
    // verified the source-bound sidecar and exposed its payload artifact.
    {
        constexpr std::string_view v4_root_uri =
            "res://fixtures/legacy/tileSet.json";
        constexpr std::string_view v4_sidecar_uri =
            "res://fixtures/legacy/tileSet.gdgs-chunks.json";
        TemporaryDirectory temporary;
        try {
            const V4ArtifactFixture artifacts =
                make_v4_artifact_fixture(temporary.path());
            const auto delegate = std::make_shared<
                ConverterMemoryDelegate>(
                    std::string(v4_root_uri),
                    std::string(v4_sidecar_uri),
                    artifacts.root_bytes,
                    artifacts.sidecar_bytes,
                    artifacts.source_bytes);
            const auto sidecar_accessor = std::make_shared<
                gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor>(
                    delegate,
                    std::string(v4_root_uri),
                    gdspatial::gaussian::LegacyLdgMode::compatibility,
                    gdspatial::gaussian::LegacyLdgCoordinatePolicy::wgs84,
                    nullptr,
                    nullptr,
                    0,
                    "v4-converter-test",
                    true);
            const auto v4_root = sidecar_accessor->get(
                async_system,
                std::string(v4_root_uri))
                                      .wait();
            const auto v4_root_snapshot = sidecar_accessor->snapshot();
            check.expect(
                v4_root && v4_root->response() &&
                    v4_root->response()->statusCode() == 200 &&
                    v4_root_snapshot.root_normalized &&
                    v4_root_snapshot.hierarchical_sidecar_ready &&
                    v4_root_snapshot.hierarchical_sidecar_requests == 1 &&
                    delegate->root_gets == 1 &&
                    delegate->sidecar_gets == 1,
                "v4 converter fixture is sidecar-ready before ticket conversion");

            if (v4_root_snapshot.approved_content_uris.empty()) {
                check.expect(
                    false,
                    "v4 sidecar-ready accessor exposes an approved source URI");
            } else {
                const std::string source_uri =
                    v4_root_snapshot.approved_content_uris.front();
                const auto source_ticket = sidecar_accessor->get(
                    async_system,
                    source_uri)
                                                .wait();
                const std::vector<std::byte> ticket_bytes =
                    source_ticket && source_ticket->response()
                    ? std::vector<std::byte>(
                          source_ticket->response()->data().begin(),
                          source_ticket->response()->data().end())
                    : std::vector<std::byte>{};
                const auto metadata = sidecar_accessor->hierarchical_content(
                    source_uri);
                check.expect(
                    source_ticket && source_ticket->response() &&
                        ticket_bytes.size() ==
                            gdspatial::gaussian::
                                legacy_ldg_hierarchical_ticket_magic.size() &&
                        std::equal(
                            ticket_bytes.begin(),
                            ticket_bytes.end(),
                            reinterpret_cast<const std::byte*>(
                                gdspatial::gaussian::
                                    legacy_ldg_hierarchical_ticket_magic.data())) &&
                        metadata.has_value() &&
                        !metadata->payload_artifact_id.empty() &&
                        delegate->source_gets == 0,
                    "v4 source request returns the accessor-owned ticket without PLY I/O");

                const Cesium3DTilesContent::AssetFetcher v4_fetcher(
                    async_system,
                    sidecar_accessor,
                    source_uri,
                    glm::dmat4(1.0),
                    {},
                    CesiumGeometry::Axis::Y);
                const auto ticket_result =
                    gdspatial::gaussian::convert_legacy_ldg_ply(
                        ticket_bytes,
                        options,
                        v4_fetcher)
                        .wait();
                const auto ticket_metrics =
                    gdspatial::gaussian::
                        last_legacy_ldg_ply_conversion_metrics();
                const auto& raw_ticket_metrics =
                    gdgs::bridge_spike::getLastPlyConversionMetrics();
                const std::string expected_ticket_identity =
                    metadata.has_value()
                    ? gdspatial::gaussian::
                          make_legacy_ldg_converter_content_identity(
                              source_uri,
                              bytes_from_string(
                                  metadata->payload_artifact_id))
                    : std::string{};
                const auto ticket_identity = ticket_result.model
                    ? gdspatial::gaussian::
                          legacy_ldg_model_content_identity(
                              *ticket_result.model)
                    : std::nullopt;
                check.expect(
                    ticket_result.model.has_value() &&
                        ticket_result.model->meshes.empty() &&
                        ticket_result.model->buffers.empty() &&
                        ticket_result.model->bufferViews.empty() &&
                        ticket_result.model->accessors.empty() &&
                        ticket_result.model->nodes.empty() &&
                        ticket_result.model->scenes.empty() &&
                        ticket_result.model->asset.generator ==
                            gdspatial::gaussian::legacy_ldg_bridge_profile,
                    "v4 ticket conversion returns a metadata-only Legacy Model");
                check.expect(
                    metadata.has_value() &&
                        expected_ticket_identity.starts_with(
                            gdspatial::gaussian::
                                legacy_ldg_converter_content_identity_prefix) &&
                        gdspatial::gaussian::
                            is_legacy_ldg_converter_content_identity(
                                expected_ticket_identity) &&
                        ticket_identity.has_value() &&
                        *ticket_identity == expected_ticket_identity &&
                        expected_ticket_identity !=
                            gdspatial::gaussian::
                                make_legacy_ldg_converter_content_identity(
                                    source_uri,
                                    ticket_bytes),
                    "v4 converter identity is valid and bound to the payload artifact");
                check.expect(
                    ticket_metrics.success &&
                        ticket_metrics.input_bytes == ticket_bytes.size() &&
                        ticket_metrics.header_bytes == 0 &&
                        ticket_metrics.payload_bytes == 0 &&
                        ticket_metrics.output_bytes == 0 &&
                        ticket_metrics.point_count ==
                            (metadata.has_value()
                                 ? metadata->source_point_count
                                 : 0) &&
                        ticket_metrics.property_count == 0 &&
                        ticket_metrics.sh_degree == 0 &&
                        ticket_metrics.conversion_microseconds == 0 &&
                        bridge_metrics_zero(raw_ticket_metrics),
                    "v4 ticket conversion records zero raw bridge payload/decode metrics");

                const Cesium3DTilesContent::AssetFetcher unbound_fetcher(
                    async_system,
                    nullptr,
                    source_uri,
                    glm::dmat4(1.0),
                    {},
                    CesiumGeometry::Axis::Y);
                const auto unbound_result =
                    gdspatial::gaussian::convert_legacy_ldg_ply(
                        ticket_bytes,
                        options,
                        unbound_fetcher)
                        .wait();
                check.expect(
                    !unbound_result.model &&
                        has_error(unbound_result, "GDGS_PLY_") &&
                        !gdspatial::gaussian::
                            last_legacy_ldg_ply_conversion_metrics()
                                .success,
                    "unbound v4 ticket sentinel is not trusted as a PLY model");

                const auto v1_delegate = std::make_shared<
                    ConverterMemoryDelegate>(
                        std::string(v4_root_uri),
                        std::string(v4_sidecar_uri),
                        artifacts.root_bytes,
                        artifacts.sidecar_bytes,
                        artifacts.source_bytes);
                const auto v1_accessor = std::make_shared<
                    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor>(
                        v1_delegate,
                        std::string(v4_root_uri));
                const auto v1_root = v1_accessor->get(
                    async_system,
                    std::string(v4_root_uri))
                                          .wait();
                const auto v1_snapshot = v1_accessor->snapshot();
                const Cesium3DTilesContent::AssetFetcher v1_fetcher(
                    async_system,
                    v1_accessor,
                    source_uri,
                    glm::dmat4(1.0),
                    {},
                    CesiumGeometry::Axis::Y);
                const auto v1_ticket_result =
                    gdspatial::gaussian::convert_legacy_ldg_ply(
                        ticket_bytes,
                        options,
                        v1_fetcher)
                        .wait();
                check.expect(
                    v1_root && v1_root->response() &&
                        v1_root->response()->statusCode() == 200 &&
                        !v1_snapshot.hierarchical_sidecar_required &&
                        !v1_accessor->hierarchical_sidecar_ready() &&
                        !v1_ticket_result.model &&
                        has_error(v1_ticket_result, "GDGS_PLY_") &&
                        !gdspatial::gaussian::
                            last_legacy_ldg_ply_conversion_metrics()
                                .success,
                    "the same v4 ticket is not trusted by an unbound v1 accessor");

                const auto v1_ply_result =
                    gdspatial::gaussian::convert_legacy_ldg_ply(
                        artifacts.source_bytes,
                        options,
                        v1_fetcher)
                        .wait();
                const auto v1_ply_metrics =
                    gdspatial::gaussian::
                        last_legacy_ldg_ply_conversion_metrics();
                check.expect(
                    v1_ply_result.model.has_value() &&
                        !v1_ply_result.model->meshes.empty() &&
                        v1_ply_metrics.success &&
                        v1_ply_metrics.payload_bytes > 0 &&
                        v1_ply_metrics.output_bytes > 0 &&
                        v1_ply_metrics.point_count == 1,
                    "ordinary v1 PLY conversion retains raw bridge behavior");
            }
        } catch (const std::exception& error) {
            check.expect(
                false,
                std::string("v4 ticket converter fixture failed: ") +
                    error.what());
        }
    }
    const std::string partition_a =
        gdspatial::gaussian::
            make_legacy_ldg_partitioned_content_identity(
                "partition-a",
                converter_identity);
    const std::string partition_b =
        gdspatial::gaussian::
            make_legacy_ldg_partitioned_content_identity(
                "partition-b",
                converter_identity);
    check.expect(
        gdspatial::gaussian::
                is_legacy_ldg_partitioned_content_identity(
                    partition_a) &&
            partition_a != partition_b &&
            partition_a.find("partition-a") ==
                std::string::npos &&
            partition_a.find(converter_identity) ==
                std::string::npos,
        "partitioned identity isolates trust boundaries without exposing inputs");
    const gdspatial::SpatialDecodedIdentityInput legacy_decoded_input{
        partition_a,
        gdspatial::gaussian::legacy_ldg_bridge_profile,
        gdspatial::gaussian::legacy_ldg_feature_adapter_id,
        "legacy-ldg-converter-owner-v1",
        gdspatial::gaussian::legacy_ldg_ply_converter_id,
        "cesium-reader-options-legacy-ldg-v1",
        "legacy-ldg-canonical-page-v1",
        "legacy-ldg-wgs84-enu-v1",
    };
    const gdspatial::SpatialCacheIdentityBuildResult
        legacy_decoded =
            gdspatial::make_spatial_decoded_identity(
                legacy_decoded_input);
    gdspatial::SpatialDecodedIdentityInput
        external_khr_spz_fixture = legacy_decoded_input;
    // This is an isolation fixture only. It does not approve or implement the
    // independently gated KHR/SPZ profile.
    external_khr_spz_fixture.content_profile_id =
        "external-locked-khr-spz-fixture-v1";
    external_khr_spz_fixture.feature_adapter_contract_id =
        "external-khr-spz-adapter-fixture-v1";
    external_khr_spz_fixture.decoder_owner_id =
        "external-raw-preflight-owner-fixture-v1";
    external_khr_spz_fixture.decoder_version =
        "external-spz-decoder-fixture-v1";
    const gdspatial::SpatialCacheIdentityBuildResult
        external_khr_spz_decoded =
            gdspatial::make_spatial_decoded_identity(
                external_khr_spz_fixture);
    const std::string external_raw_fixture_identity =
        "external-khr-spz-raw-fixture-v1:" +
        converter_identity.substr(
            gdspatial::gaussian::
                legacy_ldg_converter_content_identity_prefix
                    .size());
    check.expect(
        legacy_decoded.accepted() &&
            external_khr_spz_decoded.accepted() &&
            partition_a != external_raw_fixture_identity &&
            legacy_decoded.key !=
                external_khr_spz_decoded.key,
        "Legacy and external KHR/SPZ fixture routes cannot share raw or decoded cache identities");
    const Cesium3DTilesContent::GltfConverterResult converted =
        Cesium3DTilesContent::GltfConverters::convert(
            "selected.ply",
            fixture,
            options,
            fetcher)
            .wait();
    check.expect(converted.model.has_value(), "locked PLY converts");
    if (converted.model) {
        const CesiumGltf::Model& model = *converted.model;
        const auto model_identity =
            gdspatial::gaussian::
                legacy_ldg_model_content_identity(model);
        check.expect(
            model_identity &&
                *model_identity == converter_identity,
            "converter carries the opaque immutable identity on the internal model");
        check.expect(
            model.asset.generator ==
                gdspatial::gaussian::legacy_ldg_bridge_profile,
            "internal model carries the locked Legacy bridge profile");
        check.expect(
            !contains(model.extensionsUsed, "KHR_gaussian_splatting") &&
                !contains(
                    model.extensionsRequired,
                    "KHR_gaussian_splatting"),
            "internal model is not advertised as standard KHR");
        check.expect(
            model.meshes.size() == 1 &&
                model.meshes.front().primitives.size() == 1,
            "one Gaussian point primitive produced");
        if (model.meshes.size() == 1 &&
            model.meshes.front().primitives.size() == 1) {
            const CesiumGltf::MeshPrimitive& primitive =
                model.meshes.front().primitives.front();
            check.expect(
                !primitive.hasExtension<
                    CesiumGltf::ExtensionKhrGaussianSplatting>(),
                "typed KHR marker removed");
            check.expect(
                primitive.attributes.contains(
                    "_GDSPATIAL_LEGACY_LDG_SCALE") &&
                    primitive.attributes.contains(
                        "_GDSPATIAL_LEGACY_LDG_ROTATION") &&
                    primitive.attributes.contains(
                        "_GDSPATIAL_LEGACY_LDG_OPACITY") &&
                    primitive.attributes.contains(
                        "_GDSPATIAL_LEGACY_LDG_SH_DEGREE_0_COEF_0"),
                "private Legacy semantics route the synthesized DTO");
        }

        const auto payload =
            gdspatial::gaussian::
                build_legacy_ldg_gaussian_payload(model);
        check.expect(
            payload.accepted() &&
                payload.payload.point_count == 1 &&
                payload.payload.canonical_bytes.size() ==
                    gdspatial::gaussian::
                        legacy_ldg_bytes_per_splat &&
                payload.payload.canonical_sha256 ==
                    "68bbaa3708eba70a668c106dd21a29b850e397fc21bffe4db6b81de7e65a5698",
            "converter DTO builds one bounded canonical DG-5B page");
        if (payload.accepted()) {
            check.expect(
                payload.payload.source_center ==
                    std::array<double, 3>{1.0, 2.0, 3.0} &&
                    read_float(
                        payload.payload.canonical_bytes,
                        0) == 0.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        1) == 0.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        2) == 0.0F,
                "payload recenters positions without losing tile placement");
            check.expect(
                read_float(payload.payload.canonical_bytes, 4) ==
                        1.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        5) == 0.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        6) == 0.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        7) == 1.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        8) == 0.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        9) == 1.0F,
                "identity scale and rotation produce identity covariance");
            check.expect(
                read_float(payload.payload.canonical_bytes, 10) ==
                        0.5F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        12) == 0.0F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        13) == 0.25F &&
                    read_float(
                        payload.payload.canonical_bytes,
                        14) == -0.25F,
                "activated opacity and SH coefficients are preserved");
        }

        CesiumGltf::Model advertised = model;
        advertised.addExtensionUsed(
            "KHR_gaussian_splatting");
        check.expect(
            gdspatial::gaussian::
                    build_legacy_ldg_gaussian_payload(advertised)
                    .status ==
                gdspatial::gaussian::
                    LegacyLdgGaussianPayloadStatus::
                        advertised_external_extension,
            "external KHR advertisement cannot enter Legacy prepare");

        CesiumGltf::Model wrong_profile = model;
        wrong_profile.asset.generator = "unapproved";
        check.expect(
            gdspatial::gaussian::
                    build_legacy_ldg_gaussian_payload(wrong_profile)
                    .status ==
                gdspatial::gaussian::
                    LegacyLdgGaussianPayloadStatus::wrong_profile,
            "unapproved converter DTO fails closed");
    }
    const gdspatial::gaussian::LegacyLdgPlyConversionMetrics metrics =
        gdspatial::gaussian::last_legacy_ldg_ply_conversion_metrics();
    check.expect(
        metrics.success && metrics.point_count == 1 &&
            metrics.input_bytes == fixture.size() &&
            metrics.header_bytes + metrics.payload_bytes ==
                metrics.input_bytes,
        "one conversion accounts for the exact source payload");

    std::vector<std::byte> malformed = fixture;
    malformed.resize(malformed.size() - sizeof(float));
    const Cesium3DTilesContent::GltfConverterResult rejected =
        Cesium3DTilesContent::GltfConverters::convert(
            "malformed.ply",
            malformed,
            options,
            fetcher)
            .wait();
    check.expect(
        !rejected.model &&
            has_error(rejected, "GDGS_PLY_TRUNCATED"),
        "malformed PLY fails closed");
    const auto journal =
        gdspatial::gaussian::
            legacy_ldg_ply_conversion_journal();
    const std::vector<gdspatial::gaussian::LegacyLdgPlyConversionRecord>
        legacy_journal(
            [&journal] {
                std::vector<
                    gdspatial::gaussian::LegacyLdgPlyConversionRecord>
                    filtered;
                for (const auto& record : journal) {
                    if (record.source_uri ==
                        "https://example.invalid/selected.ply") {
                        filtered.push_back(record);
                    }
                }
                return filtered;
            }());
    const std::uint64_t journal_invocations =
        std::accumulate(
            legacy_journal.begin(),
            legacy_journal.end(),
            std::uint64_t{0},
            [](std::uint64_t total, const auto& record) {
                return total + record.invocations;
            });
    const std::uint64_t journal_successes =
        std::accumulate(
            legacy_journal.begin(),
            legacy_journal.end(),
            std::uint64_t{0},
            [](std::uint64_t total, const auto& record) {
                return total + record.successes;
            });
    check.expect(
        legacy_journal.size() == 2 &&
            journal_invocations == 2 &&
            journal_successes == 1 &&
            std::ranges::all_of(
                legacy_journal,
                [](const auto& record) {
                    return record.source_uri ==
                            "https://example.invalid/selected.ply" &&
                        gdspatial::gaussian::
                            is_legacy_ldg_converter_content_identity(
                                record.converter_content_identity) &&
                        record.invocations == 1;
                }),
        "opaque converter journal separates changed bodies while redacting query secrets");

    set_test_environment(
        "GDSPATIAL_PLY_TEST_DECODE_FAILURE_URI",
        "selected.ply");
    const Cesium3DTilesContent::GltfConverterResult
        scripted_decode_failure =
            Cesium3DTilesContent::GltfConverters::convert(
                "selected.ply",
                fixture,
                options,
                fetcher)
                .wait();
    set_test_environment(
        "GDSPATIAL_PLY_TEST_DECODE_FAILURE_URI",
        "");
    const auto scripted_metrics =
        gdspatial::gaussian::
            last_legacy_ldg_ply_conversion_metrics();
    check.expect(
        !scripted_decode_failure.model &&
            has_error(
                scripted_decode_failure,
                "GDGS_LDG_PLY_SCRIPTED_DECODE_FAILURE") &&
            !scripted_metrics.success &&
            scripted_metrics.input_bytes == fixture.size(),
        "test-only targeted converter failure records one bounded failed decode");

    std::cout << "{\"schema\":\"gdspatial-legacy-ldg-ply-converter-test-v1\","
              << "\"checks\":" << check.total << ','
              << "\"passed\":" << check.passed << "}\n";
    return check.total == check.passed ? 0 : 1;
}
