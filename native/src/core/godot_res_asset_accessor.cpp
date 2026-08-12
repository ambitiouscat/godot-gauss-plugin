#include <gdspatial/core/godot_res_asset_accessor.h>

#include <gdspatial/core/spatial_asset_range_accessor.h>
#include <gdspatial/core/spatial_raw_byte_budget.h>
#include <gdspatial/core/spatial_resource_uri.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>

#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(GDSPATIAL_ACCESSOR_THREAT_MODEL_ID) ||                                      \
    !defined(GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES) ||                                   \
    !defined(GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES) ||                        \
    !defined(GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES)
#error "Godot res accessor limits must come from the approved threat model"
#endif

namespace gdspatial {
namespace {

constexpr std::uint64_t max_uri_bytes = GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES;
constexpr std::uint64_t max_single_content_bytes =
    GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES;
constexpr std::uint64_t max_process_inflight_raw_bytes =
    GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES;

static_assert(max_uri_bytes == spatial_resource_uri_max_bytes);

#ifdef GDSPATIAL_RES_TEST_HOOKS
constexpr std::uint32_t max_test_content_delay_ms = 5000;

[[nodiscard]] std::uint32_t test_content_delay_ms_from_environment() noexcept {
    const char* raw =
        std::getenv("GDSPATIAL_RES_TEST_CONTENT_DELAY_MS");
    if (raw == nullptr || *raw == '\0') {
        return 0;
    }
    std::uint32_t value = 0;
    const char* end = raw;
    while (*end != '\0') {
        ++end;
    }
    const std::from_chars_result parsed =
        std::from_chars(raw, end, value);
    return parsed.ec == std::errc{} &&
            parsed.ptr == end &&
            value <= max_test_content_delay_ms
        ? value
        : 0;
}

[[nodiscard]] std::string test_uri_from_environment(
    const char* name) {
    const char* raw = std::getenv(name);
    return raw == nullptr ? std::string{} : std::string(raw);
}

[[nodiscard]] bool test_uri_matches(
    std::string_view configured,
    std::string_view canonical_uri) noexcept {
    if (configured.empty() || canonical_uri.empty()) {
        return false;
    }
    if (configured == canonical_uri) {
        return true;
    }
    const std::size_t slash = canonical_uri.rfind('/');
    return slash != std::string_view::npos &&
        canonical_uri.substr(slash + 1) == configured;
}
#endif

struct ProcessAccessorState final {
    std::atomic<std::uint64_t> requests{0};
    std::atomic<std::uint64_t> successful_requests{0};
    std::atomic<std::uint64_t> rejected_requests{0};
    std::atomic<std::uint64_t> bytes_served{0};
    std::atomic<std::uint64_t> stripped_request_headers{0};
    std::atomic<std::uint64_t> range_requests{0};
    std::atomic<std::uint64_t> successful_range_requests{0};
    std::atomic<std::uint64_t> rejected_range_requests{0};
    std::atomic<std::uint64_t> range_bytes_served{0};
};

ProcessAccessorState& process_state() noexcept {
    static ProcessAccessorState state;
    return state;
}

class GodotResAssetResponse final : public CesiumAsync::IAssetResponse {
public:
    GodotResAssetResponse(
        std::uint16_t status_code,
        std::string content_type,
        std::string error_category,
        godot::PackedByteArray bytes,
        std::uint64_t budget_bytes) noexcept
        : status_code_(status_code),
          content_type_(std::move(content_type)),
          bytes_(std::move(bytes)),
          budget_bytes_(budget_bytes) {
        headers_.emplace("content-type", content_type_);
        headers_.emplace("x-gdspatial-error-category", std::move(error_category));
    }

    ~GodotResAssetResponse() override {
        if (budget_bytes_ != 0) {
            spatial_raw_byte_budget_release(budget_bytes_);
        }
    }

    [[nodiscard]] std::uint16_t statusCode() const override {
        return status_code_;
    }

    [[nodiscard]] std::string contentType() const override {
        return content_type_;
    }

    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }

    [[nodiscard]] std::span<const std::byte> data() const override {
        return {
            reinterpret_cast<const std::byte*>(bytes_.ptr()),
            static_cast<std::size_t>(bytes_.size()),
        };
    }

private:
    std::uint16_t status_code_;
    std::string content_type_;
    CesiumAsync::HttpHeaders headers_;
    godot::PackedByteArray bytes_;
    std::uint64_t budget_bytes_;
};

class GodotResAssetRequest final : public CesiumAsync::IAssetRequest {
public:
    GodotResAssetRequest(
        std::string method,
        std::string url,
        std::unique_ptr<CesiumAsync::IAssetResponse> response) noexcept
        : method_(std::move(method)),
          url_(std::move(url)),
          response_(std::move(response)) {}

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
        return response_.get();
    }

private:
    std::string method_;
    std::string url_;
    CesiumAsync::HttpHeaders headers_;
    std::unique_ptr<CesiumAsync::IAssetResponse> response_;
};

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest> make_response(
    std::string method,
    std::string url,
    std::uint16_t status_code,
    std::string content_type,
    std::string error_category,
    godot::PackedByteArray bytes = {},
    std::uint64_t budget_bytes = 0) {
    return std::make_shared<GodotResAssetRequest>(
        std::move(method),
        std::move(url),
        std::make_unique<GodotResAssetResponse>(
            status_code,
            std::move(content_type),
            std::move(error_category),
            std::move(bytes),
            budget_bytes));
}

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest> reject_request(
    std::string method,
    std::string url,
    std::uint16_t status_code,
    std::string category) {
    process_state().rejected_requests.fetch_add(1, std::memory_order_relaxed);
    return make_response(
        std::move(method),
        std::move(url),
        status_code,
        "text/plain",
        std::move(category));
}

[[nodiscard]] std::string content_type_for_uri(std::string_view uri) {
    const std::size_t dot = uri.find_last_of('.');
    std::string extension = dot == std::string_view::npos
                                ? std::string()
                                : std::string(uri.substr(dot));
    std::transform(
        extension.begin(),
        extension.end(),
        extension.begin(),
        [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    if (extension == ".json") {
        return "application/json";
    }
    if (extension == ".glb") {
        return "model/gltf-binary";
    }
    if (extension == ".gltf") {
        return "model/gltf+json";
    }
    return "application/octet-stream";
}

[[nodiscard]] std::uint16_t status_for_uri_error(SpatialResourceUriResult result) noexcept {
    switch (result) {
    case SpatialResourceUriResult::unsupported_scheme:
    case SpatialResourceUriResult::absolute_local_path:
    case SpatialResourceUriResult::path_escape:
        return 403;
    default:
        return 400;
    }
}

struct AccessorContext final {
    explicit AccessorContext(std::string_view declared_root_uri)
        : resolver(declared_root_uri)
#ifdef GDSPATIAL_RES_TEST_HOOKS
          ,
          test_content_delay_ms(
              test_content_delay_ms_from_environment()),
          test_content_delay_uri(
              test_uri_from_environment(
                  "GDSPATIAL_RES_TEST_CONTENT_DELAY_URI")),
          test_io_failure_uri(
              test_uri_from_environment(
                  "GDSPATIAL_RES_TEST_IO_FAILURE_URI")),
          test_malformed_uri(
              test_uri_from_environment(
                  "GDSPATIAL_RES_TEST_MALFORMED_URI"))
#endif
    {}

    SpatialResourceUriResolver resolver;
#ifdef GDSPATIAL_RES_TEST_HOOKS
    // Deterministic cancellation-window hook. It is absent from production
    // builds, defaults to zero, and applies only to PLY content bodies.
    std::uint32_t test_content_delay_ms = 0;
    std::string test_content_delay_uri;
    std::string test_io_failure_uri;
    std::string test_malformed_uri;
#endif
};

class GodotResAssetAccessor final : public CesiumAsync::IAssetAccessor,
                                    public SpatialAssetRangeAccessor {
public:
    explicit GodotResAssetAccessor(std::string_view declared_root_uri)
        : context_(std::make_shared<AccessorContext>(declared_root_uri)) {}

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers = {}) override {
        const std::shared_ptr<AccessorContext> context = context_;
        const std::uint64_t stripped_headers = headers.size();
        return async_system.runInWorkerThread(
            [context, url, stripped_headers]() -> std::shared_ptr<CesiumAsync::IAssetRequest> {
                ProcessAccessorState& state = process_state();
                state.requests.fetch_add(1, std::memory_order_relaxed);
                state.stripped_request_headers.fetch_add(
                    stripped_headers,
                    std::memory_order_relaxed);

                if (!context->resolver.valid()) {
                    return reject_request(
                        "GET", url, 400, "GDSPATIAL_RES_DECLARED_ROOT_INVALID");
                }
                SpatialResourceUriResolution canonical =
                    context->resolver.canonicalize_absolute(url);
                if (!canonical.accepted()) {
                    return reject_request(
                        "GET",
                        url,
                        status_for_uri_error(canonical.result),
                        std::string("GDSPATIAL_RES_URI_") +
                            std::string(spatial_resource_uri_result_name(canonical.result)));
                }

#ifdef GDSPATIAL_RES_TEST_HOOKS
                if (context->test_content_delay_ms != 0 &&
                    canonical.canonical_uri.ends_with(".ply") &&
                    (context->test_content_delay_uri.empty() ||
                     test_uri_matches(
                         context->test_content_delay_uri,
                         canonical.canonical_uri))) {
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(
                            context->test_content_delay_ms));
                }
                if (test_uri_matches(
                        context->test_io_failure_uri,
                        canonical.canonical_uri)) {
                    return reject_request(
                        "GET",
                        std::move(canonical.canonical_uri),
                        503,
                        "GDGS_LDG_ACCESSOR_SCRIPTED_FAILURE");
                }
#endif

                const godot::String path = godot::String::utf8(canonical.canonical_uri.c_str());
                godot::Ref<godot::FileAccess> file =
                    godot::FileAccess::open(path, godot::FileAccess::READ);
                if (file.is_null()) {
                    const godot::Error error = godot::FileAccess::get_open_error();
                    const std::uint16_t status =
                        error == godot::ERR_FILE_NOT_FOUND || error == godot::ERR_FILE_BAD_PATH
                            ? 404
                            : 500;
                    return reject_request(
                        "GET",
                        std::move(canonical.canonical_uri),
                        status,
                        status == 404 ? "GDSPATIAL_RES_NOT_FOUND"
                                      : "GDSPATIAL_RES_OPEN_FAILED");
                }

                const std::uint64_t length = file->get_length();
                if (length > max_single_content_bytes) {
                    return reject_request(
                        "GET",
                        std::move(canonical.canonical_uri),
                        413,
                        "GDSPATIAL_RES_SINGLE_CONTENT_LIMIT");
                }
                if (!spatial_raw_byte_budget_try_reserve(length)) {
                    return reject_request(
                        "GET",
                        std::move(canonical.canonical_uri),
                        429,
                        "GDSPATIAL_RES_PROCESS_RAW_BUDGET");
                }

                godot::PackedByteArray bytes = file->get_buffer(static_cast<std::int64_t>(length));
                const bool complete = static_cast<std::uint64_t>(bytes.size()) == length &&
                                      file->get_error() == godot::OK;
                file.unref();
                if (!complete) {
                    spatial_raw_byte_budget_release(length);
                    return reject_request(
                        "GET",
                        std::move(canonical.canonical_uri),
                        500,
                        "GDSPATIAL_RES_TRUNCATED_READ");
                }

#ifdef GDSPATIAL_RES_TEST_HOOKS
                if (test_uri_matches(
                        context->test_malformed_uri,
                        canonical.canonical_uri)) {
                    constexpr std::int64_t malformed_prefix_bytes = 32;
                    bytes.resize(
                        std::min<std::int64_t>(
                            bytes.size(),
                            malformed_prefix_bytes));
                }
#endif

                state.successful_requests.fetch_add(1, std::memory_order_relaxed);
                state.bytes_served.fetch_add(
                    static_cast<std::uint64_t>(bytes.size()),
                    std::memory_order_relaxed);
                const std::string content_type = content_type_for_uri(canonical.canonical_uri);
                return make_response(
                    "GET",
                    std::move(canonical.canonical_uri),
                    200,
                    content_type,
                    "NONE",
                    std::move(bytes),
                    length);
            });
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers = {},
        const std::span<const std::byte>& content_payload = {}) override {
        if (verb == "GET" && content_payload.empty()) {
            return get(async_system, url, headers);
        }
        process_state().requests.fetch_add(1, std::memory_order_relaxed);
        process_state().stripped_request_headers.fetch_add(
            headers.size(),
            std::memory_order_relaxed);
        return async_system.createResolvedFuture<std::shared_ptr<CesiumAsync::IAssetRequest>>(
            reject_request(verb, url, 405, "GDSPATIAL_RES_METHOD_NOT_ALLOWED"));
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get_range(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        std::uint64_t offset,
        std::uint64_t length,
        const std::vector<THeader>& headers = {}) override {
        const std::shared_ptr<AccessorContext> context = context_;
        const std::uint64_t stripped_headers = headers.size();
        return async_system.runInWorkerThread(
            [context, url, offset, length, stripped_headers]()
                -> std::shared_ptr<CesiumAsync::IAssetRequest> {
                ProcessAccessorState& state = process_state();
                state.requests.fetch_add(1, std::memory_order_relaxed);
                state.range_requests.fetch_add(1, std::memory_order_relaxed);
                state.stripped_request_headers.fetch_add(
                    stripped_headers,
                    std::memory_order_relaxed);
                const auto reject_range =
                    [&state](std::string request_url,
                             std::uint16_t status,
                             std::string category) {
                        state.rejected_range_requests.fetch_add(
                            1,
                            std::memory_order_relaxed);
                        return reject_request(
                            "GET",
                            std::move(request_url),
                            status,
                            std::move(category));
                    };

                if (length == 0 ||
                    length > spatial_asset_maximum_range_bytes) {
                    return reject_range(
                        url,
                        length == 0 ? 416U : 413U,
                        length == 0 ? "GDSPATIAL_RES_RANGE_EMPTY"
                                    : "GDSPATIAL_RES_RANGE_LIMIT");
                }
                std::uint64_t end = 0;
                if (offset > std::numeric_limits<std::uint64_t>::max() -
                                 length) {
                    return reject_range(
                        url,
                        416,
                        "GDSPATIAL_RES_RANGE_OVERFLOW");
                }
                end = offset + length;
                if (!context->resolver.valid()) {
                    return reject_range(
                        url,
                        400,
                        "GDSPATIAL_RES_DECLARED_ROOT_INVALID");
                }
                SpatialResourceUriResolution canonical =
                    context->resolver.canonicalize_absolute(url);
                if (!canonical.accepted()) {
                    return reject_range(
                        url,
                        status_for_uri_error(canonical.result),
                        std::string("GDSPATIAL_RES_URI_") +
                            std::string(spatial_resource_uri_result_name(
                                canonical.result)));
                }

#ifdef GDSPATIAL_RES_TEST_HOOKS
                if (context->test_content_delay_ms != 0 &&
                    (canonical.canonical_uri.ends_with(".ply") ||
                     canonical.canonical_uri.ends_with(".bin")) &&
                    (context->test_content_delay_uri.empty() ||
                     test_uri_matches(
                         context->test_content_delay_uri,
                         canonical.canonical_uri))) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(
                        context->test_content_delay_ms));
                }
                if (test_uri_matches(
                        context->test_io_failure_uri,
                        canonical.canonical_uri)) {
                    return reject_range(
                        std::move(canonical.canonical_uri),
                        503,
                        "GDGS_LDG_ACCESSOR_SCRIPTED_FAILURE");
                }
#endif

                const godot::String path = godot::String::utf8(
                    canonical.canonical_uri.c_str());
                godot::Ref<godot::FileAccess> file =
                    godot::FileAccess::open(path, godot::FileAccess::READ);
                if (file.is_null()) {
                    const godot::Error error =
                        godot::FileAccess::get_open_error();
                    const std::uint16_t status =
                        error == godot::ERR_FILE_NOT_FOUND ||
                                error == godot::ERR_FILE_BAD_PATH
                            ? 404
                            : 500;
                    return reject_range(
                        std::move(canonical.canonical_uri),
                        status,
                        status == 404 ? "GDSPATIAL_RES_NOT_FOUND"
                                      : "GDSPATIAL_RES_OPEN_FAILED");
                }
                const std::uint64_t total_length = file->get_length();
                if (total_length > max_single_content_bytes) {
                    return reject_range(
                        std::move(canonical.canonical_uri),
                        413,
                        "GDSPATIAL_RES_SINGLE_CONTENT_LIMIT");
                }
                if (offset > total_length || end > total_length) {
                    return reject_range(
                        std::move(canonical.canonical_uri),
                        416,
                        "GDSPATIAL_RES_RANGE_OUT_OF_BOUNDS");
                }
                if (!spatial_raw_byte_budget_try_reserve(length)) {
                    return reject_range(
                        std::move(canonical.canonical_uri),
                        429,
                        "GDSPATIAL_RES_PROCESS_RAW_BUDGET");
                }
                file->seek(offset);
                if (file->get_position() != offset ||
                    file->get_error() != godot::OK) {
                    file.unref();
                    spatial_raw_byte_budget_release(length);
                    return reject_range(
                        std::move(canonical.canonical_uri),
                        500,
                        "GDSPATIAL_RES_RANGE_SEEK_FAILED");
                }
                godot::PackedByteArray bytes =
                    file->get_buffer(static_cast<std::int64_t>(length));
                const bool complete =
                    static_cast<std::uint64_t>(bytes.size()) == length &&
                    file->get_error() == godot::OK;
                file.unref();
                if (!complete) {
                    spatial_raw_byte_budget_release(length);
                    return reject_range(
                        std::move(canonical.canonical_uri),
                        500,
                        "GDSPATIAL_RES_TRUNCATED_READ");
                }

#ifdef GDSPATIAL_RES_TEST_HOOKS
                if (test_uri_matches(
                        context->test_malformed_uri,
                        canonical.canonical_uri)) {
                    constexpr std::int64_t malformed_prefix_bytes = 32;
                    bytes.resize(std::min<std::int64_t>(
                        bytes.size(), malformed_prefix_bytes));
                }
#endif

                state.successful_requests.fetch_add(
                    1,
                    std::memory_order_relaxed);
                state.successful_range_requests.fetch_add(
                    1,
                    std::memory_order_relaxed);
                state.bytes_served.fetch_add(
                    static_cast<std::uint64_t>(bytes.size()),
                    std::memory_order_relaxed);
                state.range_bytes_served.fetch_add(
                    static_cast<std::uint64_t>(bytes.size()),
                    std::memory_order_relaxed);
                const std::string content_type =
                    content_type_for_uri(canonical.canonical_uri);
                return make_response(
                    "GET",
                    std::move(canonical.canonical_uri),
                    206,
                    content_type,
                    "NONE",
                    std::move(bytes),
                    length);
            });
    }

    void tick() noexcept override {}

private:
    std::shared_ptr<AccessorContext> context_;
};

} // namespace

const GodotResAssetAccessorContract& godot_res_asset_accessor_contract() noexcept {
    static constexpr GodotResAssetAccessorContract contract{
        "gdspatial.core.godot_res_asset_accessor.internal.v1",
        GDSPATIAL_ACCESSOR_THREAT_MODEL_ID,
        "res",
        "godot::FileAccess virtual filesystem",
        max_uri_bytes,
        max_single_content_bytes,
        spatial_asset_maximum_range_bytes,
        max_process_inflight_raw_bytes,
        false,
    };
    return contract;
}

std::shared_ptr<CesiumAsync::IAssetAccessor>
make_godot_res_asset_accessor(std::string_view declared_root_uri) {
    return std::make_shared<GodotResAssetAccessor>(declared_root_uri);
}

GodotResAssetAccessorSnapshot godot_res_asset_accessor_snapshot() noexcept {
    const ProcessAccessorState& state = process_state();
    const SpatialRawByteBudgetSnapshot budget = spatial_raw_byte_budget_snapshot();
    return {
        state.requests.load(std::memory_order_relaxed),
        state.successful_requests.load(std::memory_order_relaxed),
        state.rejected_requests.load(std::memory_order_relaxed),
        state.bytes_served.load(std::memory_order_relaxed),
        budget.inflight_bytes,
        budget.peak_inflight_bytes,
        state.stripped_request_headers.load(std::memory_order_relaxed),
        state.range_requests.load(std::memory_order_relaxed),
        state.successful_range_requests.load(std::memory_order_relaxed),
        state.rejected_range_requests.load(std::memory_order_relaxed),
        state.range_bytes_served.load(std::memory_order_relaxed),
    };
}

} // namespace gdspatial
