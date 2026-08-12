#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>

#include <gdspatial/core/spatial_resource_uri.h>
#include <gdspatial/gaussian/legacy_ldg_content_identity.h>
#include <gdspatial/gaussian/legacy_ldg_gaussian_payload.h>

#include "features/gaussian/graphdeco_ply_decode_base.h"

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumUtility/Uri.h>
#include <picosha2.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gdspatial::gaussian {
namespace {

class LoadAdmissionGuard final {
public:
    LoadAdmissionGuard(
        SpatialBudgetCoordinator* coordinator,
        std::uint64_t token) noexcept
        : coordinator_(coordinator), token_(token) {}

    ~LoadAdmissionGuard() {
        release();
    }

    void release() noexcept {
        const std::uint64_t token =
            token_.exchange(0, std::memory_order_acq_rel);
        if (coordinator_ != nullptr && token != 0) {
            (void)coordinator_->finish_load(token);
        }
    }

private:
    SpatialBudgetCoordinator* coordinator_ = nullptr;
    std::atomic<std::uint64_t> token_{0};
};

void release_budget_leases(
    SpatialBudgetCoordinator* coordinator,
    std::vector<LegacyLdgBudgetLease>& leases) noexcept {
    if (coordinator == nullptr) {
        leases.clear();
        return;
    }
    for (LegacyLdgBudgetLease& lease : leases) {
        if (!lease.retirement_started &&
            coordinator->begin_retire(lease.ticket_id) ==
                SpatialBudgetResult::retirement_started) {
            lease.retirement_started = true;
        }
    }
    for (const LegacyLdgBudgetLease& lease : leases) {
        if (lease.retirement_started) {
            (void)coordinator->finish_retire(lease.ticket_id);
        }
    }
    leases.clear();
}

[[nodiscard]] bool reserve_decoded_budget(
    SpatialBudgetCoordinator& coordinator,
    std::uint64_t world_owner_id,
    std::uint64_t bytes,
    std::vector<LegacyLdgBudgetLease>& leases) {
    if (world_owner_id == 0 || bytes == 0) {
        return false;
    }
    const SpatialBudgetTicket ticket = coordinator.reserve({
        SpatialBudgetCategory::decoded_cpu,
        world_owner_id,
        bytes,
        SpatialBudgetFailureMode::fail_root,
        {},
    });
    if ((ticket.result != SpatialBudgetResult::accepted &&
         ticket.result != SpatialBudgetResult::shared) ||
        ticket.ticket_id == 0) {
        return false;
    }
    if (ticket.result == SpatialBudgetResult::accepted &&
        coordinator.commit(ticket.ticket_id) !=
            SpatialBudgetResult::committed) {
        (void)coordinator.cancel(ticket.ticket_id);
        return false;
    }
    try {
        leases.push_back({
            ticket.ticket_id,
            SpatialBudgetCategory::decoded_cpu,
            bytes,
            false,
        });
    } catch (...) {
        if (coordinator.begin_retire(ticket.ticket_id) ==
            SpatialBudgetResult::retirement_started) {
            (void)coordinator.finish_retire(ticket.ticket_id);
        }
        return false;
    }
    return true;
}

[[nodiscard]] bool successful_status(
    std::uint16_t status) noexcept {
    return status >= 200 && status < 300;
}

[[nodiscard]] std::string redacted_url(
    std::string_view url) {
    return std::string(url.substr(0, url.find_first_of("?#")));
}

[[nodiscard]] std::string sha256(
    std::span<const std::byte> bytes) {
    const char* first =
        reinterpret_cast<const char*>(bytes.data());
    return picosha2::hash256_hex_string(
        first,
        first + bytes.size());
}

[[nodiscard]] std::string hierarchical_sidecar_uri(
    std::string_view root_uri) {
    const std::string redacted = redacted_url(root_uri);
    constexpr std::string_view suffix = ".json";
    if (!redacted.starts_with("res://") ||
        !redacted.ends_with(suffix) ||
        redacted.size() <= suffix.size()) {
        return {};
    }
    std::string result = redacted;
    result.resize(result.size() - suffix.size());
    result.append(".gdgs-chunks.json");
    return result;
}

[[nodiscard]] std::string root_filename(
    std::string_view root_uri) {
    const std::string redacted = redacted_url(root_uri);
    const std::size_t slash = redacted.rfind('/');
    if (slash == std::string::npos || slash + 1 >= redacted.size()) {
        return {};
    }
    return redacted.substr(slash + 1);
}

class OwnedResponse final : public CesiumAsync::IAssetResponse {
public:
    OwnedResponse(
        std::uint16_t status,
        std::string content_type,
        CesiumAsync::HttpHeaders headers,
        std::vector<std::byte> body)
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

    [[nodiscard]] const CesiumAsync::HttpHeaders&
    headers() const override {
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

class OwnedRequest final : public CesiumAsync::IAssetRequest {
public:
    OwnedRequest(
        std::string method,
        std::string url,
        CesiumAsync::HttpHeaders request_headers,
        std::unique_ptr<CesiumAsync::IAssetResponse> response)
        : method_(std::move(method)),
          url_(std::move(url)),
          request_headers_(std::move(request_headers)),
          response_(std::move(response)) {}

    [[nodiscard]] const std::string& method() const override {
        return method_;
    }

    [[nodiscard]] const std::string& url() const override {
        return url_;
    }

    [[nodiscard]] const CesiumAsync::HttpHeaders&
    headers() const override {
        return request_headers_;
    }

    [[nodiscard]] const CesiumAsync::IAssetResponse*
    response() const override {
        return response_.get();
    }

private:
    std::string method_;
    std::string url_;
    CesiumAsync::HttpHeaders request_headers_;
    std::unique_ptr<CesiumAsync::IAssetResponse> response_;
};

[[nodiscard]] std::vector<std::byte> bytes_from_string(
    std::string_view value) {
    std::vector<std::byte> bytes;
    bytes.reserve(value.size());
    for (char character : value) {
        bytes.push_back(
            static_cast<std::byte>(
                static_cast<unsigned char>(character)));
    }
    return bytes;
}

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest>
make_rejection(
    std::string_view method,
    std::string_view url,
    std::uint16_t status,
    std::string_view diagnostic) {
    CesiumAsync::HttpHeaders response_headers{
        {"content-type", "text/plain"},
        {"x-gdspatial-error-category", std::string(diagnostic)},
    };
    return std::make_shared<OwnedRequest>(
        std::string(method),
        redacted_url(url),
        CesiumAsync::HttpHeaders{},
        std::make_unique<OwnedResponse>(
            status,
            "text/plain",
            std::move(response_headers),
            bytes_from_string(diagnostic)));
}

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest>
make_hierarchical_ticket_request(
    std::string_view url) {
    CesiumAsync::HttpHeaders response_headers{
        {"content-type", "application/vnd.gdspatial.gaussian-ticket"},
        {"x-gdspatial-profile", "gdspatial.gaussian.streaming_profile.v4"},
    };
    return std::make_shared<OwnedRequest>(
        "GET",
        redacted_url(url),
        CesiumAsync::HttpHeaders{},
        std::make_unique<OwnedResponse>(
            200,
            "application/vnd.gdspatial.gaussian-ticket",
            std::move(response_headers),
            bytes_from_string(legacy_ldg_hierarchical_ticket_magic)));
}

[[nodiscard]] std::string resolve_content_uri(
    std::string_view root_uri,
    std::string_view relative_uri) {
    if (root_uri.starts_with("res://")) {
        const std::size_t slash = root_uri.rfind('/');
        if (slash == std::string_view::npos || slash <= 5) {
            return {};
        }
        SpatialResourceUriResolver resolver(
            root_uri.substr(0, slash));
        const SpatialResourceUriResolution resolved =
            resolver.resolve_document_relative(
                root_uri,
                relative_uri);
        return resolved.accepted()
            ? resolved.canonical_uri
            : std::string{};
    }
    const CesiumUtility::Uri base{std::string(root_uri)};
    const CesiumUtility::Uri resolved(
        base,
        std::string(relative_uri));
    if (!base || !resolved ||
        resolved.getScheme() != base.getScheme() ||
        resolved.getHost() != base.getHost()) {
        return {};
    }
    return std::string(resolved.toString());
}

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest>
normalize_root_request(
    const std::shared_ptr<CesiumAsync::IAssetRequest>& request,
    const std::shared_ptr<
        LegacyLdgNormalizingAssetAccessor::State>& state) {
    if (!request || !request->response() ||
        !successful_status(request->response()->statusCode())) {
        return request;
    }

    LegacyLdgMode mode;
    LegacyLdgCoordinatePolicy coordinate_policy;
    LegacyLdgCoordinateProvider provider;
    bool has_provider = false;
    std::string root_uri;
    {
        std::scoped_lock lock(state->mutex);
        mode = state->mode;
        coordinate_policy = state->coordinate_policy;
        provider = state->provider;
        has_provider = state->has_provider;
        root_uri = state->root_uri;
    }
    const LegacyLdgTilesetNormalizer normalizer;
    const LegacyLdgNormalizationResult normalized =
        normalizer.normalize(
            request->response()->data(),
            mode,
            coordinate_policy,
            has_provider ? &provider : nullptr);
    if (!normalized.accepted) {
        {
            std::scoped_lock lock(state->mutex);
            ++state->root_normalization_failures;
            ++state->rejected_before_io;
            state->primary_diagnostic =
                normalized.primary_diagnostic;
        }
        return make_rejection(
            request->method(),
            request->url(),
            422,
            normalized.primary_diagnostic);
    }

    std::set<std::string> approved;
    for (const std::string& relative : normalized.content_uris) {
        std::string absolute =
            resolve_content_uri(root_uri, relative);
        if (absolute.empty() || !approved.insert(absolute).second) {
            {
                std::scoped_lock lock(state->mutex);
                ++state->root_normalization_failures;
                ++state->rejected_before_io;
                state->primary_diagnostic =
                    "GDGS_LDG_CONTENT_URI_RESOLUTION";
            }
            return make_rejection(
                request->method(),
                request->url(),
                422,
                "GDGS_LDG_CONTENT_URI_RESOLUTION");
        }
    }
    if (approved.size() !=
        legacy_ldg_locked_content_uri_count) {
        {
            std::scoped_lock lock(state->mutex);
            ++state->root_normalization_failures;
            ++state->rejected_before_io;
            state->primary_diagnostic =
                "GDGS_LDG_CONTENT_URI_COUNT";
        }
        return make_rejection(
            request->method(),
            request->url(),
            422,
            "GDGS_LDG_CONTENT_URI_COUNT");
    }
    {
        std::scoped_lock lock(state->mutex);
        state->approved_content_uris = std::move(approved);
        state->provenance = normalized.provenance;
        state->primary_diagnostic =
            normalized.primary_diagnostic;
        state->root_normalized = true;
    }

    CesiumAsync::HttpHeaders response_headers =
        request->response()->headers();
    response_headers["content-type"] = "application/json";
    response_headers["x-gdspatial-profile"] =
        std::string(legacy_ldg_source_profile);
    return std::make_shared<OwnedRequest>(
        request->method(),
        request->url(),
        request->headers(),
        std::make_unique<OwnedResponse>(
            request->response()->statusCode(),
            "application/json",
            std::move(response_headers),
            bytes_from_string(normalized.normalized_json)));
}

void mark_hierarchical_sidecar_failure(
    const std::shared_ptr<
        LegacyLdgNormalizingAssetAccessor::State>& state,
    std::string_view diagnostic) {
    std::scoped_lock lock(state->mutex);
    state->root_normalized = false;
    state->hierarchical_sidecar_ready = false;
    state->hierarchical_sidecar = {};
    state->hierarchical_payload_indices.clear();
    ++state->hierarchical_sidecar_failures;
    ++state->rejected_before_io;
    state->primary_diagnostic = std::string(diagnostic);
}

[[nodiscard]] CesiumAsync::Future<
    std::shared_ptr<CesiumAsync::IAssetRequest>>
resolve_hierarchical_root_request(
    const CesiumAsync::AsyncSystem& async_system,
    const std::shared_ptr<CesiumAsync::IAssetAccessor>& delegate,
    const std::shared_ptr<CesiumAsync::IAssetRequest>& raw_request,
    const std::shared_ptr<
        LegacyLdgNormalizingAssetAccessor::State>& state,
    const std::vector<CesiumAsync::IAssetAccessor::THeader>& headers) {
    if (!raw_request || !raw_request->response() ||
        !successful_status(raw_request->response()->statusCode())) {
        mark_hierarchical_sidecar_failure(
            state,
            "GDGS_V4_SOURCE_TILESET_UNAVAILABLE");
        return async_system.createResolvedFuture<
            std::shared_ptr<CesiumAsync::IAssetRequest>>(
                std::shared_ptr<CesiumAsync::IAssetRequest>(raw_request));
    }

    const std::shared_ptr<CesiumAsync::IAssetRequest> normalized_request =
        normalize_root_request(raw_request, state);
    if (!normalized_request || !normalized_request->response() ||
        !successful_status(normalized_request->response()->statusCode())) {
        mark_hierarchical_sidecar_failure(
            state,
            "GDGS_V4_SOURCE_TILESET_INVALID");
        return async_system.createResolvedFuture<
            std::shared_ptr<CesiumAsync::IAssetRequest>>(
                std::shared_ptr<CesiumAsync::IAssetRequest>(
                    normalized_request));
    }

    std::string root_uri;
    {
        std::scoped_lock lock(state->mutex);
        root_uri = state->root_uri;
    }
    const std::string sidecar_uri = hierarchical_sidecar_uri(root_uri);
    const std::string tileset_filename = root_filename(root_uri);
    if (sidecar_uri.empty() || tileset_filename.empty()) {
        mark_hierarchical_sidecar_failure(
            state,
            "GDGS_V4_SIDECAR_URI_INVALID");
        return async_system.createResolvedFuture(
            make_rejection(
                raw_request->method(),
                raw_request->url(),
                422,
                "GDGS_V4_SIDECAR_URI_INVALID"));
    }
    {
        std::scoped_lock lock(state->mutex);
        ++state->hierarchical_sidecar_requests;
        state->hierarchical_sidecar_uri = sidecar_uri;
    }

    const std::string root_hash =
        sha256(raw_request->response()->data());
    const std::uint64_t root_bytes =
        raw_request->response()->data().size();
    try {
        return delegate->get(async_system, sidecar_uri, headers)
            .thenImmediately(
                [
                    state,
                    raw_request,
                    normalized_request,
                    root_uri,
                    tileset_filename,
                    root_hash,
                    root_bytes
                ](std::shared_ptr<CesiumAsync::IAssetRequest>&&
                       sidecar_request) {
                    if (!sidecar_request ||
                        !sidecar_request->response() ||
                        !successful_status(
                            sidecar_request->response()->statusCode())) {
                        mark_hierarchical_sidecar_failure(
                            state,
                            "GDGS_V4_SIDECAR_UNAVAILABLE");
                        return make_rejection(
                            raw_request->method(),
                            raw_request->url(),
                            422,
                            "GDGS_V4_SIDECAR_UNAVAILABLE");
                    }
                    const HierarchicalGaussianSidecarSourceBinding binding{
                        tileset_filename,
                        root_bytes,
                        root_hash,
                    };
                    HierarchicalGaussianSidecarParseResult parsed =
                        parse_hierarchical_gaussian_sidecar(
                            sidecar_request->response()->data(),
                            binding);
                    if (!parsed.accepted()) {
                        const std::string diagnostic = parsed.diagnostic;
                        mark_hierarchical_sidecar_failure(
                            state,
                            diagnostic);
                        return make_rejection(
                            raw_request->method(),
                            raw_request->url(),
                            422,
                            diagnostic);
                    }

                    std::set<std::string> resolved_sources;
                    std::map<std::string, std::size_t, std::less<>>
                        resolved_payloads;
                    for (std::size_t index = 0;
                         index < parsed.sidecar.contents.size();
                         ++index) {
                        const HierarchicalGaussianContent& content =
                            parsed.sidecar.contents[index];
                        const std::string source = resolve_content_uri(
                            root_uri,
                            content.source_relative_uri);
                        const std::string payload = resolve_content_uri(
                            root_uri,
                            content.payload_relative_uri);
                        if (source.empty() || payload.empty() ||
                            !resolved_sources.insert(source).second ||
                            !resolved_payloads.emplace(payload, index).second) {
                            mark_hierarchical_sidecar_failure(
                                state,
                                "GDGS_V4_SIDECAR_CONTENT_URI_INVALID");
                            return make_rejection(
                                raw_request->method(),
                                raw_request->url(),
                                422,
                                "GDGS_V4_SIDECAR_CONTENT_URI_INVALID");
                        }
                    }
                    std::set<std::string> approved_sources;
                    {
                        std::scoped_lock lock(state->mutex);
                        approved_sources = state->approved_content_uris;
                    }
                    if (resolved_sources != approved_sources) {
                        mark_hierarchical_sidecar_failure(
                            state,
                            "GDGS_V4_SIDECAR_CONTENT_CLOSURE_MISMATCH");
                        return make_rejection(
                            raw_request->method(),
                            raw_request->url(),
                            422,
                            "GDGS_V4_SIDECAR_CONTENT_CLOSURE_MISMATCH");
                    }
                    {
                        std::scoped_lock lock(state->mutex);
                        state->hierarchical_sidecar =
                            std::move(parsed.sidecar);
                        state->hierarchical_payload_indices =
                            std::move(resolved_payloads);
                        state->hierarchical_sidecar_ready = true;
                        state->primary_diagnostic =
                            "GDGS_V4_SIDECAR_READY";
                    }
                    return normalized_request;
                })
            .catchImmediately(
                [state, raw_request](std::exception&&) {
                    mark_hierarchical_sidecar_failure(
                        state,
                        "GDGS_V4_SIDECAR_DELEGATE_EXCEPTION");
                    return make_rejection(
                        raw_request ? raw_request->method() : "GET",
                        raw_request ? raw_request->url() : std::string{},
                        503,
                        "GDGS_V4_SIDECAR_DELEGATE_EXCEPTION");
                });
    } catch (...) {
        mark_hierarchical_sidecar_failure(
            state,
            "GDGS_V4_SIDECAR_DELEGATE_EXCEPTION");
        return async_system.createResolvedFuture(
            make_rejection(
                raw_request->method(),
                raw_request->url(),
                503,
                "GDGS_V4_SIDECAR_DELEGATE_EXCEPTION"));
    }
}

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest>
prepare_predecode_budget(
    const std::shared_ptr<CesiumAsync::IAssetRequest>& request,
    const std::shared_ptr<
        LegacyLdgNormalizingAssetAccessor::State>& state,
    const std::string& url) {
    if (!request || !request->response() ||
        !successful_status(request->response()->statusCode())) {
        return request;
    }
    SpatialBudgetCoordinator* coordinator = nullptr;
    std::uint64_t world_owner_id = 0;
    std::string security_partition_id;
    {
        std::scoped_lock lock(state->mutex);
        coordinator = state->budget_coordinator;
        world_owner_id = state->world_owner_id;
        security_partition_id =
            state->security_partition_id;
    }
    if (coordinator == nullptr) {
        return request;
    }

    const auto preflight =
        gdgs::bridge_spike::preflightGraphdecoPly(
            request->response()->data());
    if (!preflight.success) {
        std::scoped_lock lock(state->mutex);
        ++state->predecode_profile_rejections;
        state->selected_set_content_failure_latched = true;
        state->terminal_content_uris.insert(url);
        state->primary_diagnostic = preflight.diagnostic;
        return make_rejection(
            request->method(),
            request->url(),
            422,
            preflight.diagnostic);
    }
    if (preflight.pointCount >
        std::numeric_limits<std::uint64_t>::max() /
            legacy_ldg_bytes_per_splat) {
        std::scoped_lock lock(state->mutex);
        ++state->predecode_profile_rejections;
        state->selected_set_content_failure_latched = true;
        state->terminal_content_uris.insert(url);
        state->primary_diagnostic =
            "GDGS_LDG_PLY_CANONICAL_SIZE_OVERFLOW";
        return make_rejection(
            request->method(),
            request->url(),
            422,
            "GDGS_LDG_PLY_CANONICAL_SIZE_OVERFLOW");
    }
    const std::uint64_t bytes =
        preflight.pointCount * legacy_ldg_bytes_per_splat;

    std::string converter_identity;
    std::string partitioned_identity;
    try {
        converter_identity =
            make_legacy_ldg_converter_content_identity(
                url,
                request->response()->data());
        partitioned_identity =
            make_legacy_ldg_partitioned_content_identity(
                security_partition_id,
                converter_identity);
    } catch (...) {
        converter_identity.clear();
        partitioned_identity.clear();
    }
    if (converter_identity.empty() ||
        partitioned_identity.empty()) {
        std::scoped_lock lock(state->mutex);
        ++state->predecode_profile_rejections;
        state->selected_set_content_failure_latched = true;
        state->terminal_content_uris.insert(url);
        state->primary_diagnostic =
            "GDGS_LDG_CONTENT_IDENTITY_FAILURE";
        return make_rejection(
            request->method(),
            request->url(),
            422,
            "GDGS_LDG_CONTENT_IDENTITY_FAILURE");
    }

    std::vector<LegacyLdgBudgetLease> leases;
    if (!reserve_decoded_budget(
            *coordinator,
            world_owner_id,
            bytes,
            leases)) {
        std::scoped_lock lock(state->mutex);
        ++state->decode_budget_denials;
        state->selected_set_content_failure_latched = true;
        state->terminal_content_uris.insert(url);
        state->primary_diagnostic = "BUDGET_EXCEEDED";
        return make_rejection(
            request->method(),
            request->url(),
            429,
            "BUDGET_EXCEEDED");
    }
    bool inserted = false;
    try {
        std::scoped_lock lock(state->mutex);
        inserted =
            state->pending_predecode_budget
                .emplace(
                    converter_identity,
                    std::pair{
                        partitioned_identity,
                        leases})
                .second;
    } catch (...) {
        inserted = false;
    }
    if (!inserted) {
        release_budget_leases(coordinator, leases);
        std::scoped_lock lock(state->mutex);
        ++state->decode_budget_denials;
        state->terminal_content_uris.insert(url);
        state->primary_diagnostic =
            "GDGS_LDG_PREDECODE_BUDGET_IDENTITY_CONFLICT";
        return make_rejection(
            request->method(),
            request->url(),
            409,
            "GDGS_LDG_PREDECODE_BUDGET_IDENTITY_CONFLICT");
    }
    leases.clear();
    return request;
}

} // namespace

LegacyLdgNormalizingAssetAccessor::State::~State() {
    for (const std::uint64_t token :
         test_occupied_load_admissions) {
        if (budget_coordinator != nullptr && token != 0) {
            (void)budget_coordinator->finish_load(token);
        }
    }
    test_occupied_load_admissions.clear();
    for (auto& [identity, entry] :
         pending_predecode_budget) {
        (void)identity;
        release_budget_leases(
            budget_coordinator,
            entry.second);
    }
    pending_predecode_budget.clear();
}

LegacyLdgNormalizingAssetAccessor::
    LegacyLdgNormalizingAssetAccessor(
        std::shared_ptr<CesiumAsync::IAssetAccessor> delegate,
        std::string root_uri,
        LegacyLdgMode mode,
        LegacyLdgCoordinatePolicy coordinate_policy,
        const LegacyLdgCoordinateProvider* provider,
        SpatialBudgetCoordinator* budget_coordinator,
        std::uint64_t world_owner_id,
        std::string security_partition_id,
        bool require_hierarchical_sidecar)
    : delegate_(std::move(delegate)),
      state_(std::make_shared<State>()) {
    state_->root_uri = std::move(root_uri);
    state_->mode = mode;
    state_->coordinate_policy = coordinate_policy;
    if (provider != nullptr) {
        state_->provider = *provider;
        state_->has_provider = true;
    }
    state_->budget_coordinator = budget_coordinator;
    state_->world_owner_id = world_owner_id;
    state_->security_partition_id =
        std::move(security_partition_id);
    state_->hierarchical_sidecar_required =
        require_hierarchical_sidecar;
}

bool LegacyLdgNormalizingAssetAccessor::valid() const noexcept {
    return delegate_ && state_ && !state_->root_uri.empty() &&
        (!state_->hierarchical_sidecar_required ||
         !hierarchical_sidecar_uri(state_->root_uri).empty()) &&
        (state_->budget_coordinator == nullptr ||
         (state_->world_owner_id != 0 &&
          !state_->security_partition_id.empty()));
}

CesiumAsync::Future<
    std::shared_ptr<CesiumAsync::IAssetRequest>>
LegacyLdgNormalizingAssetAccessor::get(
    const CesiumAsync::AsyncSystem& async_system,
    const std::string& url,
    const std::vector<THeader>& headers) {
    if (!valid()) {
        return async_system.createResolvedFuture(
            make_rejection(
                "GET",
                url,
                503,
                "GDGS_LDG_ACCESSOR_UNAVAILABLE"));
    }
    bool root_request = false;
    bool approved_content = false;
    bool duplicate_content = false;
    bool hierarchical_sidecar_required = false;
    {
        std::scoped_lock lock(state_->mutex);
        hierarchical_sidecar_required =
            state_->hierarchical_sidecar_required;
        root_request = url == state_->root_uri;
        if (root_request) {
            ++state_->root_requests;
        } else {
            ++state_->content_requests;
            approved_content =
                state_->root_normalized &&
                (!hierarchical_sidecar_required ||
                 state_->hierarchical_sidecar_ready) &&
                state_->approved_content_uris.contains(url);
            if (approved_content && hierarchical_sidecar_required) {
                ++state_->hierarchical_raw_ply_rejections;
            } else if (approved_content) {
                duplicate_content =
                    state_->delegated_content_uris.contains(url) ||
                    state_->admitting_content_uris.contains(url) ||
                    state_->terminal_content_uris.contains(url);
                if (duplicate_content) {
                    ++state_->duplicate_content_requests;
                    ++state_->rejected_before_io;
                } else {
                    state_->admitting_content_uris.insert(url);
                }
            } else {
                ++state_->rejected_before_io;
            }
        }
    }
    if (!root_request && hierarchical_sidecar_required &&
        approved_content) {
        return async_system.createResolvedFuture(
            make_hierarchical_ticket_request(url));
    }
    if (!root_request && (!approved_content || duplicate_content)) {
        return async_system.createResolvedFuture(
            make_rejection(
                "GET",
                url,
                duplicate_content ? 409 : 403,
                duplicate_content
                    ? "GDGS_LDG_DUPLICATE_CONTENT_IO"
                    : "GDGS_LDG_CONTENT_URI_NOT_APPROVED"));
    }

    const std::shared_ptr<State> state = state_;
    if (root_request) {
        try {
            return delegate_->get(async_system, url, headers)
                .thenImmediately(
                    [
                        state,
                        delegate = delegate_,
                        async_system,
                        headers
                    ](std::shared_ptr<CesiumAsync::IAssetRequest>&&
                           request) mutable {
                        if (!state->hierarchical_sidecar_required) {
                            return async_system.createResolvedFuture(
                                normalize_root_request(request, state));
                        }
                        return resolve_hierarchical_root_request(
                            async_system,
                            delegate,
                            request,
                            state,
                            headers);
                    })
                .catchImmediately(
                    [state, url](std::exception&&) {
                        if (state->hierarchical_sidecar_required) {
                            mark_hierarchical_sidecar_failure(
                                state,
                                "GDGS_V4_ROOT_DELEGATE_EXCEPTION");
                        }
                        return make_rejection(
                            "GET",
                            url,
                            503,
                            "GDGS_LDG_DELEGATE_EXCEPTION");
                    });
        } catch (...) {
            if (hierarchical_sidecar_required) {
                mark_hierarchical_sidecar_failure(
                    state,
                    "GDGS_V4_ROOT_DELEGATE_EXCEPTION");
            }
            return async_system.createResolvedFuture(
                make_rejection(
                    "GET",
                    url,
                    503,
                    "GDGS_LDG_DELEGATE_EXCEPTION"));
        }
    }

    std::shared_ptr<LoadAdmissionGuard> load_admission;
    {
        SpatialBudgetCoordinator* coordinator = nullptr;
        {
            std::scoped_lock lock(state->mutex);
            coordinator = state->budget_coordinator;
        }
        if (coordinator != nullptr) {
            const SpatialLoadAdmission admission =
                coordinator->begin_load();
            if (admission.result !=
                    SpatialBudgetResult::accepted ||
                admission.token == 0) {
                std::scoped_lock lock(state->mutex);
                state->admitting_content_uris.erase(url);
                state->terminal_content_uris.insert(url);
                ++state->request_budget_denials;
                ++state->rejected_before_io;
                state->selected_set_content_failure_latched = true;
                state->primary_diagnostic =
                    "BUDGET_EXCEEDED";
                return async_system.createResolvedFuture(
                    make_rejection(
                        "GET",
                        url,
                        429,
                        "BUDGET_EXCEEDED"));
            }
            try {
                load_admission =
                    std::make_shared<LoadAdmissionGuard>(
                        coordinator,
                        admission.token);
            } catch (...) {
                (void)coordinator->finish_load(
                    admission.token);
                std::scoped_lock lock(state->mutex);
                state->admitting_content_uris.erase(url);
                state->terminal_content_uris.insert(url);
                ++state->request_budget_denials;
                ++state->rejected_before_io;
                state->selected_set_content_failure_latched = true;
                state->primary_diagnostic =
                    "GDGS_LDG_LOAD_ADMISSION_ALLOCATION";
                return async_system.createResolvedFuture(
                    make_rejection(
                        "GET",
                        url,
                        503,
                        "GDGS_LDG_LOAD_ADMISSION_ALLOCATION"));
            }
        }
        {
            std::scoped_lock lock(state->mutex);
            state->admitting_content_uris.erase(url);
            state->delegated_content_uris.insert(url);
            ++state->content_io_started;
            state->in_flight_content_uris.insert(
                redacted_url(url));
            state->peak_in_flight_content_requests =
                std::max<std::uint64_t>(
                    state->peak_in_flight_content_requests,
                    state->in_flight_content_uris.size());
        }
    }
    try {
        return delegate_->get(async_system, url, headers)
            .thenImmediately(
                [state, url, load_admission](
                    std::shared_ptr<CesiumAsync::IAssetRequest>&&
                        request) {
                    if (load_admission) {
                        load_admission->release();
                    }
                    {
                        std::scoped_lock lock(state->mutex);
                        state->in_flight_content_uris.erase(
                            redacted_url(url));
                        if (request && request->response() &&
                            successful_status(
                                request->response()->
                                    statusCode())) {
                            ++state->successful_ply_body_reads;
                            state->successful_content_uris.insert(
                                redacted_url(url));
                        } else {
                            state->
                                selected_set_content_failure_latched =
                                    true;
                        }
                    }
                    return prepare_predecode_budget(
                        request,
                        state,
                        url);
                })
            .catchImmediately(
                [
                    state,
                    url,
                    load_admission
                ](std::exception&&) {
                    if (load_admission) {
                        load_admission->release();
                    }
                    std::scoped_lock lock(state->mutex);
                    state->in_flight_content_uris.erase(
                        redacted_url(url));
                    state->selected_set_content_failure_latched = true;
                    return make_rejection(
                        "GET",
                        url,
                        503,
                        "GDGS_LDG_DELEGATE_EXCEPTION");
                });
    } catch (...) {
        if (load_admission) {
            load_admission->release();
        }
        std::scoped_lock lock(state->mutex);
        state->in_flight_content_uris.erase(
            redacted_url(url));
        state->selected_set_content_failure_latched = true;
        return async_system.createResolvedFuture(
            make_rejection(
                "GET",
                url,
                503,
                "GDGS_LDG_DELEGATE_EXCEPTION"));
    }
}

CesiumAsync::Future<
    std::shared_ptr<CesiumAsync::IAssetRequest>>
LegacyLdgNormalizingAssetAccessor::request(
    const CesiumAsync::AsyncSystem& async_system,
    const std::string& verb,
    const std::string& url,
    const std::vector<THeader>& headers,
    const std::span<const std::byte>& content_payload) {
    if (verb == "GET" && content_payload.empty()) {
        return get(async_system, url, headers);
    }
    {
        std::scoped_lock lock(state_->mutex);
        ++state_->rejected_before_io;
    }
    return async_system.createResolvedFuture(
        make_rejection(
            verb,
            url,
            405,
            "GDGS_LDG_METHOD_NOT_ALLOWED"));
}

CesiumAsync::Future<
    std::shared_ptr<CesiumAsync::IAssetRequest>>
LegacyLdgNormalizingAssetAccessor::get_range(
    const CesiumAsync::AsyncSystem& async_system,
    const std::string& url,
    std::uint64_t offset,
    std::uint64_t length,
    const std::vector<THeader>& headers) {
    const std::shared_ptr<State> state = state_;
    std::string expected_hash;
    {
        std::scoped_lock lock(state->mutex);
        ++state->hierarchical_range_requests;
        if (!state->hierarchical_sidecar_required ||
            !state->hierarchical_sidecar_ready || length == 0 ||
            length > spatial_asset_maximum_range_bytes) {
            ++state->hierarchical_range_failures;
            ++state->rejected_before_io;
            state->primary_diagnostic =
                "GDGS_V4_RANGE_NOT_APPROVED";
        } else {
            const auto payload =
                state->hierarchical_payload_indices.find(url);
            if (payload !=
                    state->hierarchical_payload_indices.end() &&
                payload->second <
                    state->hierarchical_sidecar.contents.size()) {
                const HierarchicalGaussianContent& content =
                    state->hierarchical_sidecar.contents[
                        payload->second];
                for (const HierarchicalGaussianChunk& chunk :
                     content.chunks) {
                    for (const HierarchicalGaussianLodRange& lod :
                         chunk.lods) {
                        if (lod.offset == offset &&
                            lod.length == length && length != 0) {
                            expected_hash = lod.sha256;
                            break;
                        }
                    }
                    if (!expected_hash.empty()) {
                        break;
                    }
                }
            }
            if (expected_hash.empty()) {
                ++state->hierarchical_range_failures;
                ++state->rejected_before_io;
                state->primary_diagnostic =
                    "GDGS_V4_RANGE_NOT_APPROVED";
            }
        }
    }
    if (expected_hash.empty()) {
        return async_system.createResolvedFuture(
            make_rejection(
                "GET",
                url,
                416,
                "GDGS_V4_RANGE_NOT_APPROVED"));
    }

    const std::shared_ptr<SpatialAssetRangeAccessor> range_accessor =
        spatial_asset_range_accessor(delegate_);
    if (!range_accessor) {
        {
            std::scoped_lock lock(state->mutex);
            ++state->hierarchical_range_failures;
            state->primary_diagnostic =
                "GDGS_V4_RANGE_ACCESSOR_UNAVAILABLE";
        }
        return async_system.createResolvedFuture(
            make_rejection(
                "GET",
                url,
                503,
                "GDGS_V4_RANGE_ACCESSOR_UNAVAILABLE"));
    }

    try {
        return range_accessor->get_range(
                async_system,
                url,
                offset,
                length,
                headers)
            .thenImmediately(
                [state, url, expected_hash, length](
                    std::shared_ptr<CesiumAsync::IAssetRequest>&& request) {
                    if (!request || !request->response() ||
                        request->response()->statusCode() != 206 ||
                        request->response()->data().size() != length ||
                        sha256(request->response()->data()) !=
                            expected_hash) {
                        std::scoped_lock lock(state->mutex);
                        ++state->hierarchical_range_failures;
                        state->primary_diagnostic =
                            "GDGS_V4_RANGE_INTEGRITY_FAILED";
                        return make_rejection(
                            "GET",
                            url,
                            422,
                            "GDGS_V4_RANGE_INTEGRITY_FAILED");
                    }
                    {
                        std::scoped_lock lock(state->mutex);
                        ++state->hierarchical_range_verified;
                        state->primary_diagnostic =
                            "GDGS_V4_RANGE_VERIFIED";
                    }
                    return request;
                })
            .catchImmediately(
                [state, url](std::exception&&) {
                    std::scoped_lock lock(state->mutex);
                    ++state->hierarchical_range_failures;
                    state->primary_diagnostic =
                        "GDGS_V4_RANGE_DELEGATE_EXCEPTION";
                    return make_rejection(
                        "GET",
                        url,
                        503,
                        "GDGS_V4_RANGE_DELEGATE_EXCEPTION");
                });
    } catch (...) {
        {
            std::scoped_lock lock(state->mutex);
            ++state->hierarchical_range_failures;
            state->primary_diagnostic =
                "GDGS_V4_RANGE_DELEGATE_EXCEPTION";
        }
        return async_system.createResolvedFuture(
            make_rejection(
                "GET",
                url,
                503,
                "GDGS_V4_RANGE_DELEGATE_EXCEPTION"));
    }
}

void LegacyLdgNormalizingAssetAccessor::tick() noexcept {
    if (!delegate_) {
        return;
    }
    {
        std::scoped_lock lock(state_->mutex);
        ++state_->delegated_ticks;
    }
    delegate_->tick();
}

LegacyLdgAssetAccessorSnapshot
LegacyLdgNormalizingAssetAccessor::snapshot() const {
    LegacyLdgAssetAccessorSnapshot result;
    if (!state_) {
        return result;
    }
    std::scoped_lock lock(state_->mutex);
    result.configured = valid();
    result.root_normalized = state_->root_normalized;
    result.selected_set_content_failure_latched =
        state_->selected_set_content_failure_latched;
    result.root_requests = state_->root_requests;
    result.root_normalization_failures =
        state_->root_normalization_failures;
    result.content_requests = state_->content_requests;
    result.content_io_started = state_->content_io_started;
    result.successful_ply_body_reads =
        state_->successful_ply_body_reads;
    result.rejected_before_io = state_->rejected_before_io;
    result.duplicate_content_requests =
        state_->duplicate_content_requests;
    result.request_budget_denials =
        state_->request_budget_denials;
    result.decode_budget_denials =
        state_->decode_budget_denials;
    result.predecode_profile_rejections =
        state_->predecode_profile_rejections;
    result.predecode_budget_claims =
        state_->predecode_budget_claims;
    result.pending_predecode_budget_leases =
        static_cast<std::uint64_t>(
            state_->pending_predecode_budget.size());
    result.peak_in_flight_content_requests =
        state_->peak_in_flight_content_requests;
    const auto add_saturated =
        [](std::uint64_t& destination,
           std::uint64_t value) {
            destination =
                value >
                    std::numeric_limits<std::uint64_t>::max() -
                        destination
                ? std::numeric_limits<std::uint64_t>::max()
                : destination + value;
        };
    for (const auto& [identity, pending] :
         state_->pending_predecode_budget) {
        (void)identity;
        for (const LegacyLdgBudgetLease& lease :
             pending.second) {
            switch (lease.category) {
                case SpatialBudgetCategory::decoded_cpu:
                    add_saturated(
                        result.pending_predecode_decoded_bytes,
                        lease.bytes);
                    break;
                case SpatialBudgetCategory::transition:
                    add_saturated(
                        result.pending_predecode_transition_bytes,
                        lease.bytes);
                    break;
                case SpatialBudgetCategory::staging_upload:
                    add_saturated(
                        result.pending_predecode_staging_bytes,
                        lease.bytes);
                    break;
                case SpatialBudgetCategory::physical_gpu:
                    add_saturated(
                        result.pending_predecode_gpu_bytes,
                        lease.bytes);
                    break;
                case SpatialBudgetCategory::view_workspace:
                    break;
            }
        }
    }
    result.delegated_ticks = state_->delegated_ticks;
    result.hierarchical_sidecar_required =
        state_->hierarchical_sidecar_required;
    result.hierarchical_sidecar_ready =
        state_->hierarchical_sidecar_ready;
    result.hierarchical_sidecar_requests =
        state_->hierarchical_sidecar_requests;
    result.hierarchical_sidecar_failures =
        state_->hierarchical_sidecar_failures;
    result.hierarchical_raw_ply_rejections =
        state_->hierarchical_raw_ply_rejections;
    result.hierarchical_range_requests =
        state_->hierarchical_range_requests;
    result.hierarchical_range_verified =
        state_->hierarchical_range_verified;
    result.hierarchical_range_failures =
        state_->hierarchical_range_failures;
    result.hierarchical_sidecar_uri =
        state_->hierarchical_sidecar_uri;
    result.root_uri = state_->root_uri;
    result.primary_diagnostic = state_->primary_diagnostic;
    result.approved_content_uris.assign(
        state_->approved_content_uris.begin(),
        state_->approved_content_uris.end());
    result.delegated_content_uris.assign(
        state_->delegated_content_uris.begin(),
        state_->delegated_content_uris.end());
    result.in_flight_content_uris.assign(
        state_->in_flight_content_uris.begin(),
        state_->in_flight_content_uris.end());
    result.successful_content_uris.assign(
        state_->successful_content_uris.begin(),
        state_->successful_content_uris.end());
    result.provenance = state_->provenance;
    return result;
}

bool LegacyLdgNormalizingAssetAccessor::
    hierarchical_sidecar_ready() const noexcept {
    if (!state_) {
        return false;
    }
    std::scoped_lock lock(state_->mutex);
    return state_->hierarchical_sidecar_required &&
        state_->hierarchical_sidecar_ready;
}

std::optional<HierarchicalGaussianContent>
LegacyLdgNormalizingAssetAccessor::hierarchical_content(
    std::string_view absolute_source_uri) const {
    if (!state_ || absolute_source_uri.empty()) {
        return std::nullopt;
    }
    std::scoped_lock lock(state_->mutex);
    if (!state_->hierarchical_sidecar_required ||
        !state_->hierarchical_sidecar_ready) {
        return std::nullopt;
    }
    for (const HierarchicalGaussianContent& content :
         state_->hierarchical_sidecar.contents) {
        if (resolve_content_uri(
                state_->root_uri,
                content.source_relative_uri) ==
            absolute_source_uri) {
            return content;
        }
    }
    return std::nullopt;
}

std::optional<std::string>
LegacyLdgNormalizingAssetAccessor::hierarchical_payload_uri(
    std::string_view absolute_source_uri) const {
    if (!state_ || absolute_source_uri.empty()) {
        return std::nullopt;
    }
    std::scoped_lock lock(state_->mutex);
    if (!state_->hierarchical_sidecar_required ||
        !state_->hierarchical_sidecar_ready) {
        return std::nullopt;
    }
    for (const HierarchicalGaussianContent& content :
         state_->hierarchical_sidecar.contents) {
        if (resolve_content_uri(
                state_->root_uri,
                content.source_relative_uri) ==
            absolute_source_uri) {
            const std::string payload = resolve_content_uri(
                state_->root_uri,
                content.payload_relative_uri);
            if (!payload.empty()) {
                return payload;
            }
            break;
        }
    }
    return std::nullopt;
}

bool LegacyLdgNormalizingAssetAccessor::
    claim_predecode_budget(
        const std::string_view converter_content_identity,
        const std::string_view partitioned_content_identity,
        std::vector<LegacyLdgBudgetLease>& destination) {
    if (!state_ || converter_content_identity.empty() ||
        partitioned_content_identity.empty() ||
        !destination.empty()) {
        return false;
    }
    std::scoped_lock lock(state_->mutex);
    if (state_->budget_coordinator == nullptr) {
        return true;
    }
    const auto pending =
        state_->pending_predecode_budget.find(
            converter_content_identity);
    if (pending ==
            state_->pending_predecode_budget.end() ||
        pending->second.first !=
            partitioned_content_identity) {
        return false;
    }
    destination.swap(pending->second.second);
    state_->pending_predecode_budget.erase(pending);
    ++state_->predecode_budget_claims;
    return !destination.empty();
}

void LegacyLdgNormalizingAssetAccessor::
    release_predecode_budget(
        const std::string_view converter_content_identity) noexcept {
    if (!state_ || converter_content_identity.empty()) {
        return;
    }
    SpatialBudgetCoordinator* coordinator = nullptr;
    std::vector<LegacyLdgBudgetLease> leases;
    {
        std::scoped_lock lock(state_->mutex);
        const auto pending =
            state_->pending_predecode_budget.find(
                converter_content_identity);
        if (pending ==
            state_->pending_predecode_budget.end()) {
            return;
        }
        coordinator = state_->budget_coordinator;
        leases.swap(pending->second.second);
        state_->pending_predecode_budget.erase(pending);
    }
    release_budget_leases(coordinator, leases);
}

void LegacyLdgNormalizingAssetAccessor::
    mark_selected_set_content_failure() noexcept {
    if (!state_) {
        return;
    }
    std::scoped_lock lock(state_->mutex);
    state_->selected_set_content_failure_latched = true;
}

bool LegacyLdgNormalizingAssetAccessor::
    occupy_load_admissions_for_test(
        const std::uint32_t count) noexcept {
#ifdef GDSPATIAL_RES_TEST_HOOKS
    if (!state_ || count == 0) {
        return false;
    }
    std::scoped_lock lock(state_->mutex);
    if (state_->budget_coordinator == nullptr ||
        !state_->test_occupied_load_admissions.empty()) {
        return false;
    }
    try {
        state_->test_occupied_load_admissions.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            const SpatialLoadAdmission admission =
                state_->budget_coordinator->begin_load();
            if (admission.result !=
                    SpatialBudgetResult::accepted ||
                admission.token == 0) {
                for (const std::uint64_t token :
                     state_->test_occupied_load_admissions) {
                    (void)state_->budget_coordinator
                        ->finish_load(token);
                }
                state_->test_occupied_load_admissions.clear();
                return false;
            }
            state_->test_occupied_load_admissions.push_back(
                admission.token);
        }
    } catch (...) {
        for (const std::uint64_t token :
             state_->test_occupied_load_admissions) {
            (void)state_->budget_coordinator->finish_load(token);
        }
        state_->test_occupied_load_admissions.clear();
        return false;
    }
    return true;
#else
    (void)count;
    return false;
#endif
}

} // namespace gdspatial::gaussian
