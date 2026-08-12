#include <gdspatial/core/spatial_composite_prepare_renderer_resources.h>
#include <gdspatial/core/spatial_asset_accessor_router.h>
#include <gdspatial/core/spatial_cesium_credit_bridge.h>
#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/core/spatial_tileset_instance.h>
#include <gdspatial/gaussian/gaussian_occlusion_policy.h>

#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <Cesium3DTilesSelection/TileOcclusionRendererProxy.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGltf/Model.h>
#include <CesiumUtility/CreditSystem.h>

#include <glm/mat4x4.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-tileset-instance] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-tileset-instance] PASS (" << checks_
                  << " checks; real Cesium owner, explicit load, 100-cycle drain)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        task();
    }
};

class MemoryResponse final : public CesiumAsync::IAssetResponse {
public:
    MemoryResponse(std::uint16_t status_code, std::string content_type, std::string body)
        : status_code_(status_code),
          content_type_(std::move(content_type)) {
        data_.reserve(body.size());
        for (const char character : body) {
            data_.push_back(static_cast<std::byte>(character));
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
        return data_;
    }

private:
    std::uint16_t status_code_ = 0;
    std::string content_type_;
    CesiumAsync::HttpHeaders headers_;
    std::vector<std::byte> data_;
};

class MemoryRequest final : public CesiumAsync::IAssetRequest {
public:
    MemoryRequest(
        std::string method,
        std::string url,
        std::unique_ptr<MemoryResponse> response)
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
    std::unique_ptr<MemoryResponse> response_;
};

class MemoryAssetAccessor final : public CesiumAsync::IAssetAccessor {
public:
    MemoryAssetAccessor(std::string root_uri, std::string root_json)
        : root_uri_(std::move(root_uri)),
          root_json_(std::move(root_json)) {}

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers) override {
        (void)headers;
        requests_.fetch_add(1, std::memory_order_relaxed);
        const bool found = url == root_uri_;
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            std::make_shared<MemoryRequest>(
                "GET",
                url,
                std::make_unique<MemoryResponse>(
                    found ? 200 : 404,
                    found ? "application/json" : "text/plain",
                    found ? root_json_ : "not found"));
        return async_system.createResolvedFuture(std::move(request));
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers,
        const std::span<const std::byte>& content_payload) override {
        (void)content_payload;
        if (verb == "GET") {
            return get(async_system, url, headers);
        }
        requests_.fetch_add(1, std::memory_order_relaxed);
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            std::make_shared<MemoryRequest>(
                verb,
                url,
                std::make_unique<MemoryResponse>(405, "text/plain", "method denied"));
        return async_system.createResolvedFuture(std::move(request));
    }

    void tick() noexcept override {}

    [[nodiscard]] std::uint64_t requests() const noexcept {
        return requests_.load(std::memory_order_relaxed);
    }

private:
    std::string root_uri_;
    std::string root_json_;
    std::atomic<std::uint64_t> requests_{0};
};

class FakeTileOcclusionRendererProxy final
    : public Cesium3DTilesSelection::TileOcclusionRendererProxy {
public:
    [[nodiscard]] Cesium3DTilesSelection::TileOcclusionState
    getOcclusionState() const override {
        return Cesium3DTilesSelection::TileOcclusionState::NotOccluded;
    }

protected:
    void reset(const Cesium3DTilesSelection::Tile*) override {}
};

class FakeTileOcclusionRendererProxyPool final
    : public Cesium3DTilesSelection::TileOcclusionRendererProxyPool {
public:
    explicit FakeTileOcclusionRendererProxyPool(std::int32_t maximum_pool_size)
        : Cesium3DTilesSelection::TileOcclusionRendererProxyPool(
              maximum_pool_size) {}

    ~FakeTileOcclusionRendererProxyPool() override {
        this->destroyPool();
        alive_ = false;
    }

    [[nodiscard]] bool alive() const noexcept {
        return alive_;
    }

protected:
    [[nodiscard]] Cesium3DTilesSelection::TileOcclusionRendererProxy*
    createProxy() override {
        return new FakeTileOcclusionRendererProxy();
    }

    void destroyProxy(
        Cesium3DTilesSelection::TileOcclusionRendererProxy* proxy) override {
        delete static_cast<FakeTileOcclusionRendererProxy*>(proxy);
    }

private:
    bool alive_ = true;
};

[[nodiscard]] gdspatial::SpatialTilesetInstanceResult pump_until_terminal(
    gdspatial::SpatialTilesetInstance& instance) {
    using gdspatial::SpatialTilesetInstanceResult;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const SpatialTilesetInstanceResult result = instance.pump_main_thread();
        if (result != SpatialTilesetInstanceResult::pending) {
            return result;
        }
    }
    return SpatialTilesetInstanceResult::pending;
}

[[nodiscard]] gdspatial::SpatialGaussianOcclusionRuntimeProfile
make_approved_occlusion_profile() {
    using namespace gdspatial::gaussian;
    gdspatial::SpatialGaussianOcclusionRuntimeProfile profile;
    profile.enabled = true;
    profile.profile_identity =
        std::string(gaussian_occlusion_profile_identity);
    profile.approved_candidate_sha256 =
        std::string(gaussian_occlusion_approved_candidate_sha256);
    profile.policy_identity_token = 1;
    profile.macro_cell_size_pixels = gaussian_occlusion_macro_cell_size;
    profile.opaque_threshold = 0.99F;
    profile.depth_bias_view_units = 0.1F;
    profile.depth_epsilon_view_units = 0.00001F;
    profile.maximum_result_age_presented_frames = 2;
    profile.maximum_live_proxies = gaussian_occlusion_maximum_live_proxies;
    profile.maximum_queries_per_frame = gaussian_occlusion_maximum_queries;
    profile.maximum_pending_result_batches =
        gaussian_occlusion_maximum_pending_result_batches;
    profile.maximum_main_thread_results_per_frame =
        gaussian_occlusion_maximum_main_thread_results;
    profile.maximum_internal_render_dimension =
        gaussian_occlusion_maximum_internal_dimension;
    profile.gpu_transient_bytes_max = gaussian_occlusion_gpu_transient_bytes_max;
    profile.callback_staging_bytes_max =
        gaussian_occlusion_callback_staging_bytes_max;
    profile.combined_transient_bytes_max =
        gaussian_occlusion_combined_transient_bytes_max;
    return profile;
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialTilesetInstanceIdentity& identity =
        spatial_tileset_instance_identity();
    check.expect(
        identity.id == "gdspatial.core.spatial_tileset_instance.internal.v1",
        "instance identity");
    check.expect(!identity.public_classdb_api, "no premature ClassDB ABI");
    check.expect(identity.explicit_load_only, "construction is I/O free");
    check.expect(
        identity.owns_exactly_one_cesium_tileset &&
            identity.owns_exactly_one_composite_prepare_owner,
        "one tileset and one composite owner");
    check.expect(
        !identity.owns_process_services && !identity.owns_refinement_algorithm &&
            !identity.owns_decoded_tile_lru,
        "no duplicate process, selection, or decoded cache authority");
    check.expect(identity.missing_feature_fails_closed, "missing feature is fail closed");

    const auto task_processor = std::make_shared<InlineTaskProcessor>();
    CesiumAsync::AsyncSystem async_system(task_processor);
    const std::string remote_root_uri = "https://fixture.invalid/tileset.json";
    const std::string project_root_uri = "res://fixture/tileset.json";
    const std::string root_json =
        R"({"asset":{"version":"1.1"},"geometricError":0,"root":{"boundingVolume":{"sphere":[0,0,0,1]},"geometricError":0,"refine":"REPLACE"}})";
    const auto project_backend =
        std::make_shared<MemoryAssetAccessor>(project_root_uri, root_json);
    const auto remote_backend =
        std::make_shared<MemoryAssetAccessor>(remote_root_uri, root_json);
    const auto accessor = std::make_shared<SpatialAssetAccessorRouter>(
        project_backend,
        remote_backend);
    const auto credit_system = std::make_shared<CesiumUtility::CreditSystem>();
    SpatialCreditAggregator credit_aggregator;
    const auto credit_bridge = std::make_shared<SpatialCesiumCreditBridge>(
        credit_system,
        credit_aggregator);

    SpatialOwnershipRegistry registry;
    check.expect(
        registry.register_rendering_device(10) == SpatialOwnershipResult::registered,
        "device owner registered");
    check.expect(
        registry.register_world(20, 10) == SpatialOwnershipResult::registered,
        "world owner registered");

    const SpatialBudgetConfig budget{
        1024 * 1024,
        256 * 1024,
        512 * 1024,
        128 * 1024,
        64 * 1024,
        768 * 1024,
        2,
    };
    SpatialTilesetInstance instance(
        registry,
        30,
        20,
        40,
        async_system,
        accessor,
        credit_system,
        credit_bridge,
        budget);

    SpatialTilesetInstanceSnapshot initial = instance.snapshot();
    check.expect(
        accessor->snapshot().requests == 0 && project_backend->requests() == 0 &&
            remote_backend->requests() == 0,
        "construction does not request source bytes");
    check.expect(
        !initial.tile_occlusion_proxy_pool_attached &&
            !initial.cesium_enable_occlusion_culling &&
            !initial.cesium_delay_refinement_for_occlusion,
        "default instance keeps Cesium occlusion disabled");
    check.expect(
        !initial.ownership_registered && !initial.cesium_tileset_live &&
            !initial.composite_prepare_owner_live,
        "construction creates no runtime owner");
    check.expect(
        registry.snapshot().tilesets == 0,
        "construction does not register a tileset");
    check.expect(
        instance.request_load("http://fixture.invalid/tileset.json") ==
            SpatialTilesetInstanceResult::invalid_source,
        "production plaintext HTTP root rejected");
    check.expect(
        accessor->snapshot().requests == 0,
        "invalid source performs no I/O");

    check.expect(
        instance.request_load(remote_root_uri) == SpatialTilesetInstanceResult::accepted,
        "explicit request creates the Cesium owner");
    SpatialTilesetInstanceSnapshot loading = instance.snapshot();
    check.expect(
        loading.ownership_registered && loading.cesium_tileset_live &&
            loading.composite_prepare_owner_live &&
            loading.credit_source_registered &&
            credit_aggregator.snapshot().registered_owner_sets == 1 &&
            credit_bridge->snapshot().registered_tileset_sources == 1,
        "load owns exactly one registered runtime set");
    check.expect(
        loading.source_kind == SpatialTilesetSourceKind::remote_https &&
            loading.cesium_tilesets_created == 1 &&
            registry.snapshot().tilesets == 1,
        "remote source and unique tileset identity recorded");
    check.expect(
        instance.request_load(remote_root_uri) == SpatialTilesetInstanceResult::invalid_state,
        "second live load cannot create a duplicate owner");

    check.expect(
        pump_until_terminal(instance) == SpatialTilesetInstanceResult::root_ready,
        "real Cesium root reaches ready");
    SpatialTilesetInstanceSnapshot ready = instance.snapshot();
    check.expect(
        ready.root_event_observed && ready.root_available &&
            ready.lifecycle.state == SpatialTilesetState::streaming,
        "root readiness enters streaming state");
    check.expect(
        ready.composite_load_thread_calls == 0 &&
            ready.missing_feature_failures == 0,
        "empty root creates no fake feature content");
    check.expect(
        instance.pause_streaming() == SpatialTilesetInstanceResult::accepted &&
            instance.snapshot().lifecycle.paused,
        "pause is explicit");
    check.expect(
        instance.resume_streaming() == SpatialTilesetInstanceResult::accepted &&
            !instance.snapshot().lifecycle.paused,
        "resume is explicit");
    check.expect(
        instance.begin_unload() == SpatialTilesetInstanceResult::unload_started,
        "unload starts Cesium async destruction");
    check.expect(
        pump_until_terminal(instance) == SpatialTilesetInstanceResult::unloaded,
        "async destruction and Core barriers drain");
    SpatialTilesetInstanceSnapshot unloaded = instance.snapshot();
    check.expect(
        !unloaded.ownership_registered && !unloaded.cesium_tileset_live &&
            !unloaded.composite_prepare_owner_live && !unloaded.destruction_pending &&
            !unloaded.credit_source_registered &&
            credit_aggregator.snapshot().registered_owner_sets == 0 &&
            credit_bridge->snapshot().registered_tileset_sources == 0,
        "all per-tileset owners release after destruction completion");
    check.expect(
        unloaded.work.safe_to_release && registry.snapshot().tilesets == 0,
        "work and ownership counts return to zero");

    bool cycles_ok = true;
    for (int cycle = 0; cycle < 100; ++cycle) {
        const std::string& cycle_uri =
            cycle % 2 == 0 ? project_root_uri : remote_root_uri;
        cycles_ok = cycles_ok &&
            instance.request_load(cycle_uri) == SpatialTilesetInstanceResult::accepted &&
            pump_until_terminal(instance) == SpatialTilesetInstanceResult::root_ready &&
            instance.pause_streaming() == SpatialTilesetInstanceResult::accepted &&
            instance.resume_streaming() == SpatialTilesetInstanceResult::accepted &&
            instance.begin_unload() == SpatialTilesetInstanceResult::unload_started &&
            pump_until_terminal(instance) == SpatialTilesetInstanceResult::unloaded;
        if (!cycles_ok) {
            break;
        }
    }
    check.expect(cycles_ok, "100 real Cesium create/pause/resume/destroy cycles pass");
    const SpatialTilesetInstanceSnapshot cycled = instance.snapshot();
    check.expect(
        cycled.cesium_tilesets_created == 101 &&
            cycled.cesium_tilesets_destroyed == 101,
        "every created Cesium tileset is destroyed");
    check.expect(
        registry.snapshot().tilesets == 0 && cycled.work.active_work == 0 &&
            credit_aggregator.snapshot().registered_owner_sets == 0 &&
            credit_bridge->snapshot().registered_tileset_sources == 0,
        "100-cycle teardown leaves zero owned work");
    const SpatialAssetAccessorRouterSnapshot routed = accessor->snapshot();
    check.expect(
        routed.requests == 101 && routed.project_res_requests == 50 &&
            routed.remote_https_requests == 51 &&
            routed.delegated_http_policy_requests == 0 &&
            routed.rejected_scheme_requests == 0 &&
            routed.missing_backend_requests == 0,
        "one router alternates real Cesium res and HTTPS roots exactly");

    SpatialCompositePrepareRendererResources composite(300, 400);
    Cesium3DTilesSelection::TileLoadResult model_result{
        .contentKind = CesiumGltf::Model{},
        .state = Cesium3DTilesSelection::TileLoadResultState::Success,
    };
    auto prepared = composite
                        .prepareInLoadThread(
                            async_system,
                            std::move(model_result),
                            glm::dmat4(1.0),
                            {})
                        .wait();
    check.expect(
        prepared.result.state ==
                Cesium3DTilesSelection::TileLoadResultState::Failed &&
            prepared.pRenderResources == nullptr,
        "unregistered feature model cannot become render-ready");
    check.expect(
        composite.snapshot().missing_feature_failures == 1,
        "missing feature failure is counted");

    const std::vector<SpatialTilesetEvent> events = instance.consume_events();
    std::size_t root_ready_events = 0;
    std::size_t unloaded_events = 0;
    std::size_t first_content_events = 0;
    for (const SpatialTilesetEvent& event : events) {
        root_ready_events += event.kind == SpatialTilesetEventKind::root_ready ? 1U : 0U;
        unloaded_events += event.kind == SpatialTilesetEventKind::unloaded ? 1U : 0U;
        first_content_events +=
            event.kind == SpatialTilesetEventKind::first_content_ready ? 1U : 0U;
    }
    check.expect(
        root_ready_events == 101 && unloaded_events == 101,
        "one root and unload event per generation");
    check.expect(
        first_content_events == 0,
        "no render-ready signal is fabricated without a feature owner");

    SpatialGeoreference occlusion_georeference(
        50,
        20,
        "res://fixture/georeference");
    check.expect(
        occlusion_georeference.configure_wgs84_origin(
            SpatialGeodeticPosition{}) == SpatialGeoreferenceResult::accepted,
        "occlusion scene georeference configured");
    const auto fake_pool =
        std::make_shared<FakeTileOcclusionRendererProxyPool>(4);
    const auto make_occlusion_binding =
        [&](SpatialTileOcclusionBinding tile_occlusion) {
            return SpatialFeatureSceneBinding{
                10,
                1,
                &occlusion_georeference,
                "res://fixture/georeference",
                900,
                {},
                std::move(tile_occlusion),
            };
        };
    const SpatialFeatureSceneBinding valid_occlusion_binding =
        make_occlusion_binding(
            {fake_pool, true, false, make_approved_occlusion_profile()});
    check.expect(
        valid_occlusion_binding.valid(),
        "occlusion scene binding is valid");

    const auto expect_invalid_occlusion_binding =
        [&](SpatialTileOcclusionBinding tile_occlusion,
            SpatialTilesetOwnerId tileset_owner_id,
            SpatialAdapterOwnerId composite_owner_id,
            std::string_view label) {
            const SpatialFeatureSceneBinding invalid_binding =
                make_occlusion_binding(std::move(tile_occlusion));
            const std::uint64_t requests_before = accessor->snapshot().requests;
            SpatialTilesetInstance invalid_instance(
                registry,
                tileset_owner_id,
                20,
                composite_owner_id,
                async_system,
                accessor,
                credit_system,
                credit_bridge,
                budget,
                nullptr,
                {},
                invalid_binding);
            check.expect(
                invalid_instance.request_load(remote_root_uri) ==
                        SpatialTilesetInstanceResult::invalid_configuration &&
                    accessor->snapshot().requests == requests_before,
                label);
        };
    expect_invalid_occlusion_binding(
        {fake_pool, false, false, make_approved_occlusion_profile()},
        32,
        42,
        "pool without enable rejects before source I/O");
    expect_invalid_occlusion_binding(
        {nullptr, true, false, make_approved_occlusion_profile()},
        33,
        43,
        "enable without pool rejects before source I/O");
    expect_invalid_occlusion_binding(
        {fake_pool, true, true, make_approved_occlusion_profile()},
        34,
        44,
        "delayed occlusion rejects before source I/O");

    const std::uint64_t requests_before_occlusion = accessor->snapshot().requests;
    {
        SpatialTilesetInstance occlusion_instance(
            registry,
            31,
            20,
            41,
            async_system,
            accessor,
            credit_system,
            credit_bridge,
            budget,
            nullptr,
            {},
            valid_occlusion_binding);
        check.expect(
            accessor->snapshot().requests == requests_before_occlusion,
            "occlusion construction does not request source bytes");
        check.expect(
            occlusion_instance.request_load(project_root_uri) ==
                SpatialTilesetInstanceResult::accepted,
            "occlusion instance request load accepted");
        const SpatialTilesetInstanceSnapshot occlusion_loading =
            occlusion_instance.snapshot();
        check.expect(
            occlusion_loading.tile_occlusion_proxy_pool_attached &&
                occlusion_loading.cesium_enable_occlusion_culling &&
                !occlusion_loading.cesium_delay_refinement_for_occlusion,
            "occlusion snapshot preserves pool and Cesium flags");
        check.expect(
            pump_until_terminal(occlusion_instance) ==
                SpatialTilesetInstanceResult::root_ready,
            "occlusion instance root reaches ready");
        check.expect(
            occlusion_instance.begin_unload() ==
                SpatialTilesetInstanceResult::unload_started,
            "occlusion instance unload starts");
        check.expect(
            pump_until_terminal(occlusion_instance) ==
                SpatialTilesetInstanceResult::unloaded,
            "occlusion instance unload drains");
    }
    check.expect(
        fake_pool->alive(),
        "external occlusion proxy pool remains valid after instance drain");

    check.expect(
        registry.remove(20) == SpatialOwnershipResult::removed &&
            registry.remove(10) == SpatialOwnershipResult::removed,
        "parent owners release after the instance drains");
    return check.finish();
}
