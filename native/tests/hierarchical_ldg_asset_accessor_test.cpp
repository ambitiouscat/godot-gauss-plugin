#include <gdspatial/gaussian/hierarchical_gaussian_chunk_contract.h>
#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>
#include <gdspatial/gaussian/legacy_ldg_chunk_builder.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#ifndef GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE
#error "GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE must be configured"
#endif

namespace {

using gdspatial::gaussian::HierarchicalGaussianContent;

constexpr std::string_view root_uri =
    "res://fixtures/legacy/tileSet.json";
constexpr std::string_view sidecar_uri =
    "res://fixtures/legacy/tileSet.gdgs-chunks.json";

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
        std::vector<std::byte> body,
        CesiumAsync::HttpHeaders headers = {})
        : status_(status),
          content_type_(std::move(content_type)),
          headers_(std::move(headers)),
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
        std::vector<std::byte> body,
        CesiumAsync::HttpHeaders response_headers = {})
        : method_(std::move(method)),
          url_(std::move(url)),
          response_(
              status,
              std::move(content_type),
              std::move(body),
              std::move(response_headers)) {}

    [[nodiscard]] const std::string& method() const override {
        return method_;
    }

    [[nodiscard]] const std::string& url() const override {
        return url_;
    }

    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return request_headers_;
    }

    [[nodiscard]] const CesiumAsync::IAssetResponse* response() const override {
        return &response_;
    }

private:
    std::string method_;
    std::string url_;
    CesiumAsync::HttpHeaders request_headers_;
    MemoryResponse response_;
};

[[nodiscard]] std::vector<std::byte> bytes_from_string(
    std::string_view value) {
    std::vector<std::byte> bytes;
    bytes.reserve(value.size());
    for (const char character : value) {
        bytes.push_back(static_cast<std::byte>(
            static_cast<unsigned char>(character)));
    }
    return bytes;
}

[[nodiscard]] std::vector<std::byte> read_bytes(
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
        throw std::runtime_error("cannot create fixture file");
    }
    stream.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    if (!stream) {
        throw std::runtime_error("cannot write fixture file");
    }
}

void append_little_endian_float(
    std::vector<std::byte>& bytes,
    float value) {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    for (std::size_t index = 0; index < sizeof(bits); ++index) {
        bytes.push_back(static_cast<std::byte>(
            (bits >> (index * 8U)) & 0xffU));
    }
}

[[nodiscard]] std::vector<std::byte> make_one_point_ply(
    std::size_t source_index) {
    constexpr std::array<std::string_view, 17> properties{
        "x", "y", "z", "nx", "ny", "nz", "f_dc_0", "f_dc_1",
        "f_dc_2", "opacity", "scale_0", "scale_1", "scale_2", "rot_0",
        "rot_1", "rot_2", "rot_3",
    };
    std::string header = "ply\nformat binary_little_endian 1.0\n";
    header.append("element vertex 1\n");
    for (const std::string_view property : properties) {
        header.append("property float ");
        header.append(property);
        header.push_back('\n');
    }
    header.append("end_header\n");

    const float base = static_cast<float>(100U * source_index);
    constexpr std::array<float, 17> tail{
        0.0F, 0.0F, 1.0F, 0.1F, 0.2F, 0.3F, 0.0F, 0.0F, 0.1F, -0.1F,
        1.0F, 0.0F, 0.0F, 0.0F,
    };
    const std::array<float, 17> values{
        base + 1.0F,
        base + 2.0F,
        base + 3.0F,
        tail[0],
        tail[1],
        tail[2],
        tail[3],
        tail[4],
        tail[5],
        tail[6],
        tail[7],
        tail[8],
        tail[9],
        tail[10],
        tail[11],
        tail[12],
        tail[13],
    };
    std::vector<std::byte> bytes = bytes_from_string(header);
    for (const float value : values) {
        append_little_endian_float(bytes, value);
    }
    return bytes;
}

class TemporaryDirectory final {
public:
    TemporaryDirectory() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        path_ = std::filesystem::temp_directory_path() /
            ("gdspatial-hierarchical-ldg-" + std::to_string(now.count()));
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

struct ArtifactFixture final {
    std::vector<std::byte> root_bytes;
    std::vector<std::byte> sidecar_bytes;
    std::map<std::string, std::vector<std::byte>, std::less<>> payloads;
};

[[nodiscard]] ArtifactFixture make_artifact_fixture(
    TemporaryDirectory& temporary) {
    const std::filesystem::path source_root = temporary.path() / "source";
    const std::filesystem::path tileset = source_root / "tileSet.json";
    const std::filesystem::path artifact_root = temporary.path() / "artifact";
    std::filesystem::create_directories(source_root);
    const std::vector<std::byte> root_bytes = read_bytes(
        GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE);
    if (root_bytes.empty()) {
        throw std::runtime_error("positive root fixture is empty");
    }
    write_bytes(tileset, root_bytes);
    for (std::size_t index = 0; index < 39U; ++index) {
        const std::string name =
            std::string("tile-") + (index < 10U ? "0" : "") +
            std::to_string(index) + ".ply";
        write_bytes(
            source_root / name,
            make_one_point_ply(index));
    }

    const gdspatial::gaussian::LegacyLdgChunkBuildResult built =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            tileset,
            artifact_root);
    if (!built.accepted() || built.content_count != 39U ||
        built.chunk_count != 39U || built.payload_paths.size() != 39U) {
        throw std::runtime_error(
            "production builder did not emit the 39-content fixture");
    }

    ArtifactFixture fixture;
    fixture.root_bytes = root_bytes;
    fixture.sidecar_bytes = read_bytes(built.sidecar_path);
    if (fixture.sidecar_bytes.empty()) {
        throw std::runtime_error("production sidecar is empty");
    }
    for (const std::filesystem::path& payload_path : built.payload_paths) {
        fixture.payloads.emplace(
            payload_path.filename().generic_string(),
            read_bytes(payload_path));
    }
    if (fixture.payloads.size() != 39U) {
        throw std::runtime_error("production payload set is incomplete");
    }
    return fixture;
}

class MemoryDelegate final : public CesiumAsync::IAssetAccessor,
                             public gdspatial::SpatialAssetRangeAccessor {
public:
    MemoryDelegate(
        std::vector<std::byte> root_bytes,
        std::vector<std::byte> sidecar_bytes,
        std::map<std::string, std::vector<std::byte>, std::less<>> payloads)
        : root_bytes_(std::move(root_bytes)),
          sidecar_bytes_(std::move(sidecar_bytes)),
          payloads_(std::move(payloads)) {}

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>&) override {
        get_order.emplace_back(url);
        std::uint16_t status = 404;
        std::string content_type = "text/plain";
        std::vector<std::byte> body;
        if (url == root_uri) {
            ++root_gets;
            status = 200;
            content_type = "application/json";
            body = root_bytes_;
        } else if (url == sidecar_uri) {
            ++sidecar_gets;
            status = sidecar_status;
            content_type = "application/json";
            body = sidecar_bytes_;
        } else if (url.ends_with(".ply")) {
            ++ply_gets;
            status = 200;
            content_type = "application/octet-stream";
            body = bytes_from_string("raw PLY body");
        } else if (url.ends_with(".gaussian.chunks.bin")) {
            ++payload_gets;
            const auto slash = url.rfind('/');
            const std::string name =
                slash == std::string::npos ? url : url.substr(slash + 1);
            const auto payload = payloads_.find(name);
            if (payload != payloads_.end()) {
                status = 200;
                content_type = "application/octet-stream";
                body = payload->second;
            }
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
        const std::span<const std::byte>& payload) override {
        if (verb == "GET" && payload.empty()) {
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

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get_range(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        std::uint64_t offset,
        std::uint64_t length,
        const std::vector<THeader>&) override {
        ++range_gets;
        last_range_url = url;
        last_range_offset = offset;
        last_range_length = length;
        std::uint16_t status = 404;
        std::vector<std::byte> body;
        const auto slash = url.rfind('/');
        const std::string name =
            slash == std::string::npos ? url : url.substr(slash + 1);
        const auto payload = payloads_.find(name);
        if (payload != payloads_.end() && offset <= payload->second.size() &&
            length <= payload->second.size() - offset) {
            status = 206;
            body.insert(
                body.end(),
                payload->second.begin() + static_cast<std::ptrdiff_t>(offset),
                payload->second.begin() +
                    static_cast<std::ptrdiff_t>(offset + length));
            if (tamper_range && !body.empty()) {
                body.front() = body.front() == std::byte{0}
                    ? std::byte{1}
                    : std::byte{0};
            }
        }
        CesiumAsync::HttpHeaders headers{
            {"content-range",
             "bytes " + std::to_string(offset) + "-" +
                 std::to_string(offset + (length == 0U ? 0U : length - 1U)) +
                 "/*"},
        };
        return async_system.createResolvedFuture<
            std::shared_ptr<CesiumAsync::IAssetRequest>>(
                std::make_shared<MemoryRequest>(
                    "GET",
                    url,
                    status,
                    "application/octet-stream",
                    std::move(body),
                    std::move(headers)));
    }

    void tick() noexcept override {
        ++ticks;
    }

    std::vector<std::string> get_order;
    std::uint64_t root_gets = 0;
    std::uint64_t sidecar_gets = 0;
    std::uint64_t ply_gets = 0;
    std::uint64_t payload_gets = 0;
    std::uint64_t range_gets = 0;
    std::uint64_t ticks = 0;
    std::string last_range_url;
    std::uint64_t last_range_offset = 0;
    std::uint64_t last_range_length = 0;
    std::uint16_t sidecar_status = 200;
    bool tamper_range = false;

private:
    std::vector<std::byte> root_bytes_;
    std::vector<std::byte> sidecar_bytes_;
    std::map<std::string, std::vector<std::byte>, std::less<>> payloads_;
};

struct Check final {
    std::uint64_t total = 0;
    std::uint64_t passed = 0;

    void expect(bool condition, std::string_view message) {
        ++total;
        if (condition) {
            ++passed;
        } else {
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

[[nodiscard]] std::string error_category(
    const CesiumAsync::IAssetRequest& request) {
    const CesiumAsync::IAssetResponse* response = request.response();
    if (response == nullptr) {
        return {};
    }
    const auto entry =
        response->headers().find("x-gdspatial-error-category");
    return entry == response->headers().end() ? std::string{} : entry->second;
}

[[nodiscard]] std::string payload_uri_for(
    std::string_view source_uri) {
    const std::size_t slash = source_uri.rfind('/');
    const std::size_t dot = source_uri.rfind('.');
    if (slash == std::string_view::npos || dot == std::string_view::npos ||
        dot <= slash) {
        return {};
    }
    return std::string(source_uri.substr(0, dot)) +
        ".gaussian.chunks.bin";
}

} // namespace

int main() {
    Check check;
    TemporaryDirectory temporary;
    ArtifactFixture fixture;
    try {
        fixture = make_artifact_fixture(temporary);
    } catch (const std::exception& error) {
        std::cerr << "fixture setup failed: " << error.what() << '\n';
        return 1;
    }

    const auto processor = std::make_shared<InlineTaskProcessor>();
    const CesiumAsync::AsyncSystem async_system(processor);

    const auto delegate = std::make_shared<MemoryDelegate>(
        fixture.root_bytes,
        fixture.sidecar_bytes,
        fixture.payloads);
    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor accessor(
        delegate,
        std::string(root_uri),
        gdspatial::gaussian::LegacyLdgMode::compatibility,
        gdspatial::gaussian::LegacyLdgCoordinatePolicy::wgs84,
        nullptr,
        nullptr,
        0,
        {},
        true);

    const auto root = accessor.get(async_system, std::string(root_uri)).wait();
    const auto root_snapshot = accessor.snapshot();
    check.expect(
        root && root->response() && root->response()->statusCode() == 200 &&
            root_snapshot.root_normalized &&
            root_snapshot.hierarchical_sidecar_ready &&
            root_snapshot.hierarchical_sidecar_requests == 1 &&
            root_snapshot.approved_content_uris.size() == 39U &&
            delegate->get_order ==
                std::vector<std::string>{std::string(root_uri),
                                         std::string(sidecar_uri)},
        "v4 root normalization completes in root-then-sidecar order");

    const std::string source_uri = root_snapshot.approved_content_uris.front();
    const auto source_ticket = accessor.get(async_system, source_uri).wait();
    const auto ticket_snapshot = accessor.snapshot();
    const std::string ticket_body =
        source_ticket && source_ticket->response()
        ? std::string(
              reinterpret_cast<const char*>(
                  source_ticket->response()->data().data()),
              source_ticket->response()->data().size())
        : std::string{};
    check.expect(
        source_ticket && source_ticket->response() &&
            source_ticket->response()->statusCode() >= 200 &&
            source_ticket->response()->statusCode() < 300 &&
            ticket_body ==
                gdspatial::gaussian::legacy_ldg_hierarchical_ticket_magic &&
            delegate->ply_gets == 0 && delegate->root_gets == 1 &&
            delegate->sidecar_gets == 1 &&
            ticket_snapshot.content_io_started == 0 &&
            ticket_snapshot.successful_ply_body_reads == 0 &&
            ticket_snapshot.hierarchical_raw_ply_rejections == 1,
        "approved source GET returns an accessor-owned v4 ticket without raw PLY I/O");

    const auto content = accessor.hierarchical_content(source_uri);
    check.expect(
        content.has_value() && !content->payload_relative_uri.empty() &&
            content->chunks.size() == 1U,
        "sidecar exposes the selected source and one compact payload chunk");
    if (content.has_value() && !content->chunks.empty()) {
        const auto& lod = content->chunks.front().lods.front();
        const std::string payload_uri = payload_uri_for(source_uri);
        const auto range = accessor.get_range(
                                  async_system,
                                  payload_uri,
                                  lod.offset,
                                  lod.length)
                               .wait();
        const auto after_range = accessor.snapshot();
        const auto payload_name = payload_uri.substr(payload_uri.rfind('/') + 1);
        const auto payload = fixture.payloads.find(payload_name);
        const bool exact_payload =
            payload != fixture.payloads.end() &&
            range && range->response() &&
            std::vector<std::byte>(
                range->response()->data().begin(),
                range->response()->data().end()) ==
                std::vector<std::byte>(
                    payload->second.begin() +
                        static_cast<std::ptrdiff_t>(lod.offset),
                    payload->second.begin() +
                        static_cast<std::ptrdiff_t>(lod.offset + lod.length));
        check.expect(
            range && range->response() &&
                range->response()->statusCode() == 206 &&
                exact_payload && delegate->range_gets == 1 &&
                after_range.hierarchical_range_verified == 1 &&
                after_range.hierarchical_range_failures == 0,
            "exact sidecar-declared range returns 206 and verifies its hash");

        const auto undeclared = accessor.get_range(
                                      async_system,
                                      payload_uri,
                                      1,
                                      lod.length)
                                   .wait();
        const auto after_undeclared = accessor.snapshot();
        check.expect(
            undeclared && undeclared->response() &&
                undeclared->response()->statusCode() == 416 &&
                error_category(*undeclared) ==
                    "GDGS_V4_RANGE_NOT_APPROVED" &&
                delegate->range_gets == 1 &&
                after_undeclared.hierarchical_range_failures == 1,
            "undeclared range is rejected before delegate range I/O");

        delegate->tamper_range = true;
        const auto tampered = accessor.get_range(
                                     async_system,
                                     payload_uri,
                                     lod.offset,
                                     lod.length)
                                  .wait();
        const auto after_tampered = accessor.snapshot();
        check.expect(
            tampered && tampered->response() &&
                tampered->response()->statusCode() == 422 &&
                error_category(*tampered) ==
                    "GDGS_V4_RANGE_INTEGRITY_FAILED" &&
                delegate->range_gets == 2 &&
                after_tampered.hierarchical_range_verified == 1 &&
                after_tampered.hierarchical_range_failures == 2,
            "tampered declared range fails closed after delegate I/O");
    } else {
        check.expect(false, "range checks have a valid sidecar content");
    }

    {
        const auto missing_delegate = std::make_shared<MemoryDelegate>(
            fixture.root_bytes,
            fixture.sidecar_bytes,
            fixture.payloads);
        missing_delegate->sidecar_status = 404;
        gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor missing(
            missing_delegate,
            std::string(root_uri),
            gdspatial::gaussian::LegacyLdgMode::compatibility,
            gdspatial::gaussian::LegacyLdgCoordinatePolicy::wgs84,
            nullptr,
            nullptr,
            0,
            {},
            true);
        const auto missing_root =
            missing.get(async_system, std::string(root_uri)).wait();
        const auto missing_source =
            missing.get(async_system, "res://fixtures/legacy/tile-00.ply")
                .wait();
        const auto missing_snapshot = missing.snapshot();
        check.expect(
            missing_root && missing_root->response() &&
                missing_root->response()->statusCode() == 422 &&
                error_category(*missing_root) ==
                    "GDGS_V4_SIDECAR_UNAVAILABLE" &&
                missing_source && missing_source->response() &&
                missing_source->response()->statusCode() == 403 &&
                missing_delegate->ply_gets == 0 &&
                missing_snapshot.root_normalized == false &&
                missing_snapshot.hierarchical_sidecar_ready == false &&
                missing_snapshot.hierarchical_sidecar_failures == 1,
            "missing sidecar leaves v4 accessor fail-closed before source I/O");
    }

    {
        std::vector<std::byte> stale_root = fixture.root_bytes;
        stale_root.push_back(std::byte{' '});
        const auto stale_delegate = std::make_shared<MemoryDelegate>(
            std::move(stale_root),
            fixture.sidecar_bytes,
            fixture.payloads);
        gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor stale(
            stale_delegate,
            std::string(root_uri),
            gdspatial::gaussian::LegacyLdgMode::compatibility,
            gdspatial::gaussian::LegacyLdgCoordinatePolicy::wgs84,
            nullptr,
            nullptr,
            0,
            {},
            true);
        const auto stale_root_response =
            stale.get(async_system, std::string(root_uri)).wait();
        const auto stale_source =
            stale.get(async_system, "res://fixtures/legacy/tile-00.ply")
                .wait();
        const auto stale_snapshot = stale.snapshot();
        check.expect(
            stale_root_response && stale_root_response->response() &&
                stale_root_response->response()->statusCode() == 422 &&
                error_category(*stale_root_response) ==
                    "GDGS_V4_SIDECAR_SOURCE_TILESET_STALE" &&
                stale_source && stale_source->response() &&
                stale_source->response()->statusCode() == 403 &&
                stale_delegate->ply_gets == 0 &&
                stale_snapshot.root_normalized == false &&
                stale_snapshot.hierarchical_sidecar_ready == false &&
                stale_snapshot.hierarchical_sidecar_failures == 1,
            "stale sidecar binding fails closed before source I/O");
    }

    {
        const auto v1_delegate = std::make_shared<MemoryDelegate>(
            fixture.root_bytes,
            fixture.sidecar_bytes,
            fixture.payloads);
        gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor v1(
            v1_delegate,
            std::string(root_uri));
        const auto v1_root = v1.get(async_system, std::string(root_uri)).wait();
        const auto v1_content =
            v1.get(async_system, "res://fixtures/legacy/tile-00.ply").wait();
        const auto v1_snapshot = v1.snapshot();
        check.expect(
            v1_root && v1_root->response() &&
                v1_root->response()->statusCode() == 200 &&
                v1_content && v1_content->response() &&
                v1_content->response()->statusCode() == 200 &&
                v1_snapshot.root_normalized &&
                !v1_snapshot.hierarchical_sidecar_required &&
                !v1_snapshot.hierarchical_sidecar_ready &&
                v1_snapshot.hierarchical_sidecar_requests == 0 &&
                v1_snapshot.content_io_started == 1 &&
                v1_snapshot.successful_ply_body_reads == 1 &&
                v1_delegate->get_order ==
                    std::vector<std::string>{std::string(root_uri),
                                             "res://fixtures/legacy/tile-00.ply"},
            "default v1 construction retains direct raw PLY delegation");
    }

    std::cout << "{\"schema\":\"gdspatial-hierarchical-ldg-accessor-test-v1\","
              << "\"checks\":" << check.total << ','
              << "\"passed\":" << check.passed << "}\n";
    return check.total == check.passed ? 0 : 1;
}
