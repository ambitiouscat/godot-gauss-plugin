#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>
#include <gdspatial/gaussian/legacy_ldg_content_identity.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE
#error "GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE must be configured"
#endif

namespace {

constexpr std::uint64_t expected_bytes_per_splat = 240;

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

    std::uint16_t statusCode() const override {
        return status_;
    }
    std::string contentType() const override {
        return content_type_;
    }
    const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }
    std::span<const std::byte> data() const override {
        return body_;
    }

private:
    std::uint16_t status_;
    std::string content_type_;
    CesiumAsync::HttpHeaders headers_;
    std::vector<std::byte> body_;
};

class MemoryRequest final : public CesiumAsync::IAssetRequest {
public:
    MemoryRequest(
        std::string url,
        std::vector<std::byte> body,
        std::string content_type)
        : url_(std::move(url)),
          response_(
              200,
              std::move(content_type),
              std::move(body)) {}

    const std::string& method() const override {
        return method_;
    }
    const std::string& url() const override {
        return url_;
    }
    const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }
    const CesiumAsync::IAssetResponse* response() const override {
        return &response_;
    }

private:
    std::string method_ = "GET";
    std::string url_;
    CesiumAsync::HttpHeaders headers_;
    MemoryResponse response_;
};

class RecordingAccessor final : public CesiumAsync::IAssetAccessor {
public:
    RecordingAccessor(
        std::string root_uri,
        std::vector<std::byte> root_bytes,
        bool throw_content = false,
        std::vector<std::byte> content_bytes = {
            std::byte{'p'},
            std::byte{'l'},
            std::byte{'y'},
            std::byte{'\n'}})
        : root_uri_(std::move(root_uri)),
          root_bytes_(std::move(root_bytes)),
          throw_content_(throw_content),
          content_bytes_(std::move(content_bytes)) {}

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>&) override {
        ++requests;
        const bool root = url == root_uri_;
        if (root) {
            ++root_reads;
        } else {
            ++content_reads;
            if (throw_content_) {
                throw std::runtime_error(
                    "private backend detail");
            }
        }
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            std::make_shared<MemoryRequest>(
                url,
                root
                    ? root_bytes_
                    : content_bytes_,
                root ? "application/json"
                     : "application/octet-stream");
        return async_system.createResolvedFuture(
            std::move(request));
    }

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string&,
        const std::string& url,
        const std::vector<THeader>& headers,
        const std::span<const std::byte>&) override {
        return get(async_system, url, headers);
    }

    void tick() noexcept override {
        ++ticks;
    }

    std::uint64_t requests = 0;
    std::uint64_t root_reads = 0;
    std::uint64_t content_reads = 0;
    std::uint64_t ticks = 0;

private:
    std::string root_uri_;
    std::vector<std::byte> root_bytes_;
    bool throw_content_ = false;
    std::vector<std::byte> content_bytes_;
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

void append_float(
    std::vector<std::byte>& output,
    float value) {
    const std::uint32_t bits =
        std::bit_cast<std::uint32_t>(value);
    for (std::uint32_t shift = 0; shift < 32; shift += 8) {
        output.push_back(
            static_cast<std::byte>(
                (bits >> shift) & 0xffU));
    }
}

[[nodiscard]] std::vector<std::byte>
make_minimal_legacy_ply() {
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
    for (const std::string_view property : properties) {
        header.append("property float ");
        header.append(property);
        header.push_back('\n');
    }
    header.append("end_header\n");
    std::vector<std::byte> result;
    for (const char character : header) {
        result.push_back(
            static_cast<std::byte>(
                static_cast<unsigned char>(character)));
    }
    constexpr std::array<float, 17> values{
        1.0F, 2.0F, 3.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 0.25F, -0.25F, 0.0F,
        0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F,
    };
    for (const float value : values) {
        append_float(result, value);
    }
    return result;
}

std::vector<std::byte> read_bytes(
    const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    const std::string text{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    std::vector<std::byte> result;
    result.reserve(text.size());
    for (char character : text) {
        result.push_back(
            static_cast<std::byte>(
                static_cast<unsigned char>(character)));
    }
    return result;
}

} // namespace

int main() {
    Check check;
    const std::string root_uri =
        "res://fixtures/legacy/tileSet.json";
    const std::vector<std::byte> root_bytes =
        read_bytes(GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE);
    check.expect(!root_bytes.empty(), "fixture bytes available");

    const auto processor =
        std::make_shared<InlineTaskProcessor>();
    const CesiumAsync::AsyncSystem async_system(processor);
    const auto backend =
        std::make_shared<RecordingAccessor>(
            root_uri,
            root_bytes);
    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor
        accessor(backend, root_uri);

    const auto root = accessor.get(
        async_system,
        root_uri)
                          .wait();
    check.expect(
        root && root->response() &&
            root->response()->statusCode() == 200,
        "compat root response accepted");
    const auto after_root = accessor.snapshot();
    check.expect(
        after_root.root_normalized &&
            after_root.approved_content_uris.size() == 39 &&
            backend->root_reads == 1 &&
            backend->content_reads == 0 &&
            after_root.successful_ply_body_reads == 0,
        "root metadata normalization reads no PLY body");

    const std::string selected =
        after_root.approved_content_uris.front();
    const auto content =
        accessor.get(async_system, selected).wait();
    check.expect(
        content && content->response() &&
            content->response()->statusCode() == 200 &&
            backend->content_reads == 1,
        "one selected URI delegates one source I/O");
    const auto duplicate =
        accessor.get(async_system, selected).wait();
    check.expect(
        duplicate && duplicate->response() &&
            duplicate->response()->statusCode() == 409 &&
            backend->content_reads == 1,
        "duplicate selected URI cannot trigger second I/O");
    const auto unauthorized = accessor.get(
        async_system,
        "res://fixtures/legacy/not-approved.ply")
                                  .wait();
    check.expect(
        unauthorized && unauthorized->response() &&
            unauthorized->response()->statusCode() == 403 &&
            backend->content_reads == 1,
        "URI outside normalized closure rejects before I/O");
    accessor.tick();
    const auto final_snapshot = accessor.snapshot();
    check.expect(
        final_snapshot.content_io_started == 1 &&
            final_snapshot.successful_ply_body_reads == 1 &&
            final_snapshot.peak_in_flight_content_requests == 1 &&
            final_snapshot.duplicate_content_requests == 1 &&
            final_snapshot.rejected_before_io == 2 &&
            final_snapshot.delegated_content_uris ==
                std::vector<std::string>{selected} &&
            final_snapshot.in_flight_content_uris.empty() &&
            final_snapshot.successful_content_uris ==
                std::vector<std::string>{selected} &&
            backend->ticks == 1,
        "accessor telemetry accounts for each delegated and successful URI");

    const auto throwing_backend =
        std::make_shared<RecordingAccessor>(
            root_uri,
            root_bytes,
            true);
    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor
        throwing_accessor(throwing_backend, root_uri);
    const auto throwing_root =
        throwing_accessor.get(async_system, root_uri).wait();
    const auto failed_content = throwing_accessor
        .get(async_system, selected)
        .wait();
    const auto after_failure =
        throwing_accessor.snapshot();
    check.expect(
        throwing_root && throwing_root->response() &&
            failed_content && failed_content->response() &&
            failed_content->response()->statusCode() == 503 &&
            after_failure.content_io_started == 1 &&
            after_failure.successful_ply_body_reads == 0 &&
            after_failure.in_flight_content_uris.empty(),
        "delegate exception becomes a bounded failure and drains requested_g");

    const std::vector<std::byte> valid_ply =
        make_minimal_legacy_ply();
    constexpr std::uint64_t budget_world = 401;
    gdspatial::SpatialBudgetCoordinator successful_budget(
        400,
        {
            1024,
            1024,
            1024,
            1024,
            1024,
            1024,
            2,
        });
    check.expect(
        successful_budget.register_world(budget_world) ==
            gdspatial::SpatialBudgetResult::accepted,
        "pre-decode budget fixture registered its world");
    const auto budget_backend =
        std::make_shared<RecordingAccessor>(
            root_uri,
            root_bytes,
            false,
            valid_ply);
    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor
        budget_accessor(
            budget_backend,
            root_uri,
            gdspatial::gaussian::LegacyLdgMode::compatibility,
            gdspatial::gaussian::LegacyLdgCoordinatePolicy::wgs84,
            nullptr,
            &successful_budget,
            budget_world,
            "budget-partition");
    const auto budget_root =
        budget_accessor.get(async_system, root_uri).wait();
    const auto budget_content =
        budget_accessor.get(async_system, selected).wait();
    const auto pending_budget =
        budget_accessor.snapshot();
    check.expect(
        budget_root && budget_root->response() &&
            budget_content && budget_content->response() &&
            budget_content->response()->statusCode() == 200 &&
            pending_budget.predecode_budget_claims == 0 &&
            pending_budget.pending_predecode_budget_leases == 1 &&
            pending_budget.pending_predecode_decoded_bytes ==
                expected_bytes_per_splat &&
            pending_budget.pending_predecode_transition_bytes ==
                0 &&
            pending_budget.pending_predecode_staging_bytes ==
                0 &&
            pending_budget.pending_predecode_gpu_bytes ==
                0 &&
            successful_budget.snapshot().active_tickets == 1,
        "valid PLY reserves only decoded CPU before converter decode");
    const std::string converter_identity =
        gdspatial::gaussian::
            make_legacy_ldg_converter_content_identity(
                selected,
                valid_ply);
    const std::string partitioned_identity =
        gdspatial::gaussian::
            make_legacy_ldg_partitioned_content_identity(
                "budget-partition",
                converter_identity);
    std::vector<gdspatial::gaussian::LegacyLdgBudgetLease>
        claimed;
    check.expect(
        budget_accessor.claim_predecode_budget(
            converter_identity,
            partitioned_identity,
            claimed) &&
            claimed.size() == 1 &&
            claimed.front().category ==
                gdspatial::SpatialBudgetCategory::decoded_cpu &&
            budget_accessor.snapshot()
                    .pending_predecode_budget_leases == 0,
        "prepare owner claims the accessor's decoded lease once");
    for (auto& lease : claimed) {
        if (successful_budget.begin_retire(lease.ticket_id) ==
            gdspatial::SpatialBudgetResult::retirement_started) {
            lease.retirement_started = true;
            (void)successful_budget.finish_retire(
                lease.ticket_id);
        }
    }
    check.expect(
        successful_budget.snapshot().active_tickets == 0 &&
            successful_budget.remove_world(budget_world) ==
                gdspatial::SpatialBudgetResult::released,
        "claimed pre-decode leases retire to the exact baseline");

    constexpr std::uint64_t decode_denial_world = 411;
    gdspatial::SpatialBudgetCoordinator decode_denial_budget(
        410,
        {
            1024,
            1024,
            expected_bytes_per_splat - 1,
            1024,
            1024,
            1024,
            2,
        });
    (void)decode_denial_budget.register_world(
        decode_denial_world);
    const auto decode_denial_backend =
        std::make_shared<RecordingAccessor>(
            root_uri,
            root_bytes,
            false,
            valid_ply);
    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor
        decode_denial_accessor(
            decode_denial_backend,
            root_uri,
            gdspatial::gaussian::LegacyLdgMode::compatibility,
            gdspatial::gaussian::LegacyLdgCoordinatePolicy::wgs84,
            nullptr,
            &decode_denial_budget,
            decode_denial_world,
            "decode-denial");
    (void)decode_denial_accessor
        .get(async_system, root_uri)
        .wait();
    const auto decode_denial =
        decode_denial_accessor
            .get(async_system, selected)
            .wait();
    const auto after_decode_denial =
        decode_denial_accessor.snapshot();
    check.expect(
        decode_denial && decode_denial->response() &&
            decode_denial->response()->statusCode() == 429 &&
            after_decode_denial.decode_budget_denials == 1 &&
            after_decode_denial.successful_ply_body_reads == 1 &&
            after_decode_denial.pending_predecode_budget_leases == 0 &&
            decode_denial_budget.snapshot().active_tickets == 0,
        "decode budget rejects before converter decode and rolls back all leases");
    check.expect(
        decode_denial_budget.remove_world(
            decode_denial_world) ==
            gdspatial::SpatialBudgetResult::released,
        "decode denial world returns to baseline");

    constexpr std::uint64_t request_denial_world = 421;
    gdspatial::SpatialBudgetCoordinator request_denial_budget(
        420,
        {
            1024,
            1024,
            1024,
            1024,
            1024,
            1024,
            1,
        });
    (void)request_denial_budget.register_world(
        request_denial_world);
    const auto occupied =
        request_denial_budget.begin_load();
    const auto request_denial_backend =
        std::make_shared<RecordingAccessor>(
            root_uri,
            root_bytes,
            false,
            valid_ply);
    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor
        request_denial_accessor(
            request_denial_backend,
            root_uri,
            gdspatial::gaussian::LegacyLdgMode::compatibility,
            gdspatial::gaussian::LegacyLdgCoordinatePolicy::wgs84,
            nullptr,
            &request_denial_budget,
            request_denial_world,
            "request-denial");
    (void)request_denial_accessor
        .get(async_system, root_uri)
        .wait();
    const auto request_denial =
        request_denial_accessor
            .get(async_system, selected)
            .wait();
    const auto after_request_denial =
        request_denial_accessor.snapshot();
    check.expect(
        occupied.result ==
                gdspatial::SpatialBudgetResult::accepted &&
            request_denial && request_denial->response() &&
            request_denial->response()->statusCode() == 429 &&
            after_request_denial.request_budget_denials == 1 &&
            after_request_denial.content_io_started == 0 &&
            request_denial_backend->content_reads == 0,
        "request concurrency rejects before source I/O");
    (void)request_denial_budget.finish_load(occupied.token);
    check.expect(
        request_denial_budget.remove_world(
            request_denial_world) ==
            gdspatial::SpatialBudgetResult::released,
        "request denial admission returns to baseline");

    const auto strict_backend =
        std::make_shared<RecordingAccessor>(
            root_uri,
            root_bytes);
    gdspatial::gaussian::LegacyLdgNormalizingAssetAccessor
        strict_accessor(
            strict_backend,
            root_uri,
            gdspatial::gaussian::LegacyLdgMode::strict);
    const auto strict_root =
        strict_accessor.get(async_system, root_uri).wait();
    check.expect(
        strict_root && strict_root->response() &&
            strict_root->response()->statusCode() == 422 &&
            !strict_accessor.snapshot().root_normalized &&
            strict_backend->content_reads == 0,
        "strict mode rejects Legacy shape with zero PLY reads");

    std::cout
        << "{\"schema\":\"gdspatial-legacy-ldg-accessor-test-v1\","
        << "\"checks\":" << check.total << ','
        << "\"passed\":" << check.passed << "}\n";
    return check.total == check.passed ? 0 : 1;
}
