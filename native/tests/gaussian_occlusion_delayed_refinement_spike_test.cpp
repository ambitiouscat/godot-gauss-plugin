#include <Cesium3DTilesSelection/IPrepareRendererResources.h>
#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileContent.h>
#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <Cesium3DTilesSelection/TileOcclusionRendererProxy.h>
#include <Cesium3DTilesSelection/TileRefine.h>
#include <Cesium3DTilesSelection/Tileset.h>
#include <Cesium3DTilesSelection/TilesetContentLoader.h>
#include <Cesium3DTilesSelection/TilesetExternals.h>
#include <Cesium3DTilesSelection/TilesetOptions.h>
#include <Cesium3DTilesSelection/ViewState.h>
#include <Cesium3DTilesSelection/ViewUpdateResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGeometry/Axis.h>
#include <CesiumGeometry/BoundingSphere.h>
#include <CesiumGeospatial/Ellipsoid.h>
#include <CesiumUtility/CreditSystem.h>

#include <glm/ext/matrix_double4x4.hpp>
#include <glm/ext/vector_double2.hpp>
#include <glm/ext/vector_double3.hpp>

#include <any>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Cesium3DTilesSelection::Tile;
using Cesium3DTilesSelection::TileOcclusionRendererProxy;
using Cesium3DTilesSelection::TileOcclusionRendererProxyPool;
using Cesium3DTilesSelection::TileOcclusionState;
using Cesium3DTilesSelection::Tileset;
using Cesium3DTilesSelection::ViewUpdateResult;

constexpr double pi = 3.141592653589793238462643383279502884;
constexpr std::size_t unavailable_frames = 120;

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
            std::cerr << "[gdspatial-gaussian-occlusion-delayed-refinement] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-occlusion-delayed-refinement] PASS ("
            << checks_
            << " checks; unavailable waits 120 frames only when delay is enabled)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override { task(); }
};

class MemoryResponse final : public CesiumAsync::IAssetResponse {
public:
    [[nodiscard]] std::uint16_t statusCode() const override { return 404; }
    [[nodiscard]] std::string contentType() const override { return "text/plain"; }
    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }
    [[nodiscard]] std::span<const std::byte> data() const override {
        return bytes_;
    }

private:
    CesiumAsync::HttpHeaders headers_;
    std::vector<std::byte> bytes_;
};

class MemoryRequest final : public CesiumAsync::IAssetRequest {
public:
    explicit MemoryRequest(std::string url) : url_(std::move(url)) {}

    [[nodiscard]] const std::string& method() const override { return method_; }
    [[nodiscard]] const std::string& url() const override { return url_; }
    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }
    [[nodiscard]] const CesiumAsync::IAssetResponse* response() const override {
        return &response_;
    }

private:
    std::string method_ = "GET";
    std::string url_;
    CesiumAsync::HttpHeaders headers_;
    MemoryResponse response_;
};

class DenyAssetAccessor final : public CesiumAsync::IAssetAccessor {
public:
    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers) override {
        (void)headers;
        requests_.fetch_add(1, std::memory_order_relaxed);
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            std::make_shared<MemoryRequest>(url);
        return async_system.createResolvedFuture(std::move(request));
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers,
        const std::span<const std::byte>& content_payload) override {
        (void)verb;
        (void)content_payload;
        return get(async_system, url, headers);
    }

    void tick() noexcept override {}

    [[nodiscard]] std::uint64_t requests() const noexcept {
        return requests_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<std::uint64_t> requests_{0};
};

class FixturePrepareRendererResources final
    : public Cesium3DTilesSelection::IPrepareRendererResources {
public:
    CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    prepareInLoadThread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
        const glm::dmat4& transform,
        const std::any& renderer_options) override {
        (void)transform;
        (void)renderer_options;
        return async_system.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                std::move(tile_load_result),
                nullptr,
            });
    }

    void* prepareInMainThread(Tile& tile, void* p_load_thread_result) override {
        (void)tile;
        (void)p_load_thread_result;
        return nullptr;
    }

    void free(
        Tile& tile,
        void* p_load_thread_result,
        void* p_main_thread_result) noexcept override {
        (void)tile;
        (void)p_load_thread_result;
        (void)p_main_thread_result;
    }

    void* prepareRasterInLoadThread(
        CesiumImage::ImageAsset& image,
        const std::any& renderer_options) override {
        (void)image;
        (void)renderer_options;
        return nullptr;
    }

    void* prepareRasterInMainThread(
        CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* p_load_thread_result) override {
        (void)raster_tile;
        (void)p_load_thread_result;
        return nullptr;
    }

    void freeRaster(
        const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* p_load_thread_result,
        void* p_main_thread_result) noexcept override {
        (void)raster_tile;
        (void)p_load_thread_result;
        (void)p_main_thread_result;
    }

    void attachRasterInMainThread(
        const Tile& tile,
        std::int32_t overlay_texture_coordinate_id,
        const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* p_main_thread_renderer_resources,
        const glm::dvec2& translation,
        const glm::dvec2& scale) override {
        (void)tile;
        (void)overlay_texture_coordinate_id;
        (void)raster_tile;
        (void)p_main_thread_renderer_resources;
        (void)translation;
        (void)scale;
    }

    void detachRasterInMainThread(
        const Tile& tile,
        std::int32_t overlay_texture_coordinate_id,
        const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* p_main_thread_renderer_resources) noexcept override {
        (void)tile;
        (void)overlay_texture_coordinate_id;
        (void)raster_tile;
        (void)p_main_thread_renderer_resources;
    }
};

class FixtureLoader final : public Cesium3DTilesSelection::TilesetContentLoader {
public:
    CesiumAsync::Future<Cesium3DTilesSelection::TileLoadResult>
    loadTileContent(
        const Cesium3DTilesSelection::TileLoadInput& input) override {
        load_calls_.fetch_add(1, std::memory_order_relaxed);
        return input.asyncSystem.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResult{
                .contentKind = Cesium3DTilesSelection::TileEmptyContent{},
                .glTFUpAxis = CesiumGeometry::Axis::Z,
                .updatedBoundingVolume = std::nullopt,
                .updatedContentBoundingVolume = std::nullopt,
                .rasterOverlayDetails = std::nullopt,
                .pAssetAccessor = input.pAssetAccessor,
                .pCompletedRequest = nullptr,
                .tileInitializer = {},
                .state = Cesium3DTilesSelection::TileLoadResultState::Success,
                .ellipsoid = CesiumGeospatial::Ellipsoid::UNIT_SPHERE,
            });
    }

    Cesium3DTilesSelection::TileChildrenResult createTileChildren(
        const Tile& tile,
        const CesiumGeospatial::Ellipsoid& ellipsoid) override {
        (void)tile;
        (void)ellipsoid;
        child_creation_calls_.fetch_add(1, std::memory_order_relaxed);
        return {
            {},
            Cesium3DTilesSelection::TileLoadResultState::Success,
        };
    }

    [[nodiscard]] std::uint64_t load_calls() const noexcept {
        return load_calls_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t child_creation_calls() const noexcept {
        return child_creation_calls_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<std::uint64_t> load_calls_{0};
    std::atomic<std::uint64_t> child_creation_calls_{0};
};

class DiagnosticStatePool;

class DiagnosticStateProxy final : public TileOcclusionRendererProxy {
public:
    explicit DiagnosticStateProxy(DiagnosticStatePool& owner) noexcept
        : owner_(owner) {}

    [[nodiscard]] TileOcclusionState getOcclusionState() const override;

private:
    void reset(const Tile* p_tile) override { assigned_ = p_tile != nullptr; }

    DiagnosticStatePool& owner_;
    bool assigned_ = false;
};

class DiagnosticStatePool final : public TileOcclusionRendererProxyPool {
public:
    explicit DiagnosticStatePool(std::int32_t capacity)
        : TileOcclusionRendererProxyPool(capacity) {}

    ~DiagnosticStatePool() override { this->destroyPool(); }

    void set_state(TileOcclusionState state) noexcept { state_ = state; }

    [[nodiscard]] TileOcclusionState state() const noexcept { return state_; }

    void observed_query(bool assigned) noexcept {
        if (assigned) {
            ++query_calls_;
        }
    }

    [[nodiscard]] std::uint64_t query_calls() const noexcept { return query_calls_; }

private:
    TileOcclusionRendererProxy* createProxy() override {
        auto* p_proxy = new DiagnosticStateProxy(*this);
        proxies_.push_back(p_proxy);
        return p_proxy;
    }

    void destroyProxy(TileOcclusionRendererProxy* p_proxy) override {
        auto* p_diagnostic = static_cast<DiagnosticStateProxy*>(p_proxy);
        const auto iterator = std::find(proxies_.begin(), proxies_.end(), p_diagnostic);
        if (iterator != proxies_.end()) {
            proxies_.erase(iterator);
        }
        delete p_diagnostic;
    }

    TileOcclusionState state_ = TileOcclusionState::NotOccluded;
    std::uint64_t query_calls_ = 0;
    std::vector<DiagnosticStateProxy*> proxies_;
};

TileOcclusionState DiagnosticStateProxy::getOcclusionState() const {
    owner_.observed_query(assigned_);
    return assigned_ ? owner_.state() : TileOcclusionState::NotOccluded;
}

struct Scenario final {
    std::shared_ptr<InlineTaskProcessor> task_processor;
    CesiumAsync::AsyncSystem async_system;
    std::shared_ptr<DenyAssetAccessor> accessor;
    std::shared_ptr<FixturePrepareRendererResources> renderer;
    std::shared_ptr<CesiumUtility::CreditSystem> credits;
    std::shared_ptr<DiagnosticStatePool> pool;
    FixtureLoader* p_loader = nullptr;
    std::unique_ptr<Tileset> tileset;

    explicit Scenario(bool delay_refinement)
        : task_processor(std::make_shared<InlineTaskProcessor>()),
          async_system(task_processor),
          accessor(std::make_shared<DenyAssetAccessor>()),
          renderer(std::make_shared<FixturePrepareRendererResources>()),
          credits(std::make_shared<CesiumUtility::CreditSystem>()),
          pool(std::make_shared<DiagnosticStatePool>(8)) {
        auto loader = std::make_unique<FixtureLoader>();
        p_loader = loader.get();
        auto root = std::make_unique<Tile>(
            loader.get(),
            "root",
            Cesium3DTilesSelection::TileEmptyContent{});
        root->setRefine(Cesium3DTilesSelection::TileRefine::Replace);
        root->setGeometricError(1000.0);
        root->setBoundingVolume(CesiumGeometry::BoundingSphere(
            glm::dvec3(0.0, 0.0, 0.0),
            10.0));

        std::vector<Tile> children;
        children.reserve(1);
        Tile& child = children.emplace_back(
            loader.get(),
            "child",
            Cesium3DTilesSelection::TileEmptyContent{});
        child.setRefine(Cesium3DTilesSelection::TileRefine::Replace);
        child.setGeometricError(0.0);
        child.setBoundingVolume(CesiumGeometry::BoundingSphere(
            glm::dvec3(0.0, 0.0, 0.0),
            10.0));
        root->createChildTiles(std::move(children));

        Cesium3DTilesSelection::TilesetOptions options;
        options.maximumScreenSpaceError = 1.0;
        options.enableFrustumCulling = true;
        options.enableFogCulling = false;
        options.enableOcclusionCulling = false;
        options.delayRefinementForOcclusion = delay_refinement;
        options.preloadAncestors = false;
        options.preloadSiblings = false;
        options.forbidHoles = false;
        options.enableLodTransitionPeriod = false;
        options.ellipsoid = CesiumGeospatial::Ellipsoid::UNIT_SPHERE;

        Cesium3DTilesSelection::TilesetExternals externals{
            .pAssetAccessor = accessor,
            .pPrepareRendererResources = renderer,
            .asyncSystem = async_system,
            .pCreditSystem = credits,
            .pTileOcclusionProxyPool = pool,
        };
        tileset = std::make_unique<Tileset>(
            externals,
            std::move(loader),
            std::move(root),
            options);
    }

    [[nodiscard]] Cesium3DTilesSelection::ViewState view() const {
        return Cesium3DTilesSelection::ViewState(
            glm::dvec3(0.0, 0.0, 500.0),
            glm::dvec3(0.0, 0.0, -1.0),
            glm::dvec3(0.0, 1.0, 0.0),
            glm::dvec2(1280.0, 720.0),
            pi / 3.0,
            pi / 3.0,
            CesiumGeospatial::Ellipsoid::UNIT_SPHERE);
    }

    [[nodiscard]] ViewUpdateResult update() {
        return tileset->updateViewGroup(
            tileset->getDefaultViewGroup(),
            {view()});
    }

    void warm_coarse_cover() {
        tileset->getOptions().enableOcclusionCulling = false;
        tileset->getOptions().maximumScreenSpaceError = 1.0e12;
        for (int frame = 0; frame < 3; ++frame) {
            static_cast<void>(update());
            tileset->loadTiles();
            async_system.dispatchMainThreadTasks();
        }
        tileset->getOptions().maximumScreenSpaceError = 1.0;
        tileset->getOptions().enableOcclusionCulling = true;
    }
};

struct UnavailableRun final {
    std::uint64_t waiting_frames = 0;
    std::uint64_t child_visited_frames = 0;
    std::uint64_t total_waiting_tiles = 0;
    std::uint64_t total_tiles_visited = 0;
    std::uint64_t proxy_queries = 0;
    std::uint64_t asset_requests = 0;
    std::uint64_t loader_load_calls = 0;
    std::uint64_t loader_child_creation_calls = 0;
};

[[nodiscard]] UnavailableRun run_unavailable(bool delay_refinement) {
    Scenario scenario(delay_refinement);
    scenario.warm_coarse_cover();
    scenario.pool->set_state(TileOcclusionState::OcclusionUnavailable);
    UnavailableRun result;
    for (std::size_t frame = 0; frame < unavailable_frames; ++frame) {
        const ViewUpdateResult update = scenario.update();
        result.waiting_frames +=
            update.tilesWaitingForOcclusionResults > 0 ? 1U : 0U;
        result.child_visited_frames += update.maxDepthVisited > 0 ? 1U : 0U;
        result.total_waiting_tiles += update.tilesWaitingForOcclusionResults;
        result.total_tiles_visited += update.tilesVisited;
    }
    result.proxy_queries = scenario.pool->query_calls();
    result.asset_requests = scenario.accessor->requests();
    result.loader_load_calls = scenario.p_loader->load_calls();
    result.loader_child_creation_calls = scenario.p_loader->child_creation_calls();
    return result;
}

struct DisocclusionRun final {
    ViewUpdateResult occluded;
    ViewUpdateResult revealed;
    std::uint64_t proxy_queries = 0;
};

[[nodiscard]] DisocclusionRun run_disocclusion(bool delay_refinement) {
    Scenario scenario(delay_refinement);
    scenario.warm_coarse_cover();
    scenario.pool->set_state(TileOcclusionState::Occluded);
    ViewUpdateResult occluded = scenario.update();
    scenario.pool->set_state(TileOcclusionState::OcclusionUnavailable);
    ViewUpdateResult revealed = scenario.update();
    return {
        std::move(occluded),
        std::move(revealed),
        scenario.pool->query_calls(),
    };
}

} // namespace

int main() {
    CheckContext check;

    const UnavailableRun delay_off = run_unavailable(false);
    const UnavailableRun delay_on = run_unavailable(true);
    std::cout
        << "[gdspatial-gaussian-occlusion-delayed-refinement] METRICS "
        << "off_waiting_frames=" << delay_off.waiting_frames << ' '
        << "on_waiting_frames=" << delay_on.waiting_frames << ' '
        << "off_child_frames=" << delay_off.child_visited_frames << ' '
        << "on_child_frames=" << delay_on.child_visited_frames << ' '
        << "off_proxy_queries=" << delay_off.proxy_queries << ' '
        << "on_proxy_queries=" << delay_on.proxy_queries << ' '
        << "off_child_creation=" << delay_off.loader_child_creation_calls << ' '
        << "on_child_creation=" << delay_on.loader_child_creation_calls << '\n';
    check.expect(delay_off.waiting_frames == 0, "delay-off never waits on unavailable evidence");
    check.expect(
        delay_off.child_visited_frames == unavailable_frames,
        "delay-off refines into the child on every unavailable frame");
    check.expect(
        delay_on.waiting_frames == unavailable_frames,
        "delay-on waits for every frame while evidence remains unavailable");
    check.expect(
        delay_on.child_visited_frames == 0,
        "delay-on never reaches the child while evidence remains unavailable");
    check.expect(
        delay_on.total_tiles_visited == unavailable_frames,
        "delay-on holds traversal at exactly the coarse root");
    check.expect(
        delay_off.total_tiles_visited == unavailable_frames * 2,
        "delay-off visits the root and child without private traversal");
    check.expect(
        delay_on.proxy_queries == unavailable_frames,
        "delay-on has no internal timeout for persistent unavailable state");
    check.expect(
        delay_off.proxy_queries == unavailable_frames,
        "delay-off consumes the same unavailable proxy evidence without waiting");
    check.expect(
        delay_off.asset_requests == 0 && delay_on.asset_requests == 0,
        "the deterministic comparison performs no source requests");
    check.expect(
        delay_off.loader_load_calls == 0 && delay_on.loader_load_calls == 0,
        "preloaded empty content performs no content loads");
    check.expect(
        delay_off.loader_child_creation_calls == 1 &&
            delay_on.loader_child_creation_calls == 0,
        "only Cesium delay-off traversal confirms the terminal child hierarchy");

    const DisocclusionRun disocclusion_off = run_disocclusion(false);
    const DisocclusionRun disocclusion_on = run_disocclusion(true);
    std::cout
        << "[gdspatial-gaussian-occlusion-delayed-refinement] DISOCCLUSION "
        << "off_waiting="
        << disocclusion_off.revealed.tilesWaitingForOcclusionResults << ' '
        << "on_waiting="
        << disocclusion_on.revealed.tilesWaitingForOcclusionResults << ' '
        << "off_visited=" << disocclusion_off.revealed.tilesVisited << ' '
        << "on_visited=" << disocclusion_on.revealed.tilesVisited << ' '
        << "off_depth=" << disocclusion_off.revealed.maxDepthVisited << ' '
        << "on_depth=" << disocclusion_on.revealed.maxDepthVisited << '\n';
    check.expect(
        disocclusion_off.occluded.tilesOccluded == 1 &&
            disocclusion_on.occluded.tilesOccluded == 1,
        "both modes consume the same preceding Occluded decision");
    check.expect(
        disocclusion_off.revealed.tilesWaitingForOcclusionResults == 0 &&
            disocclusion_off.revealed.maxDepthVisited == 1,
        "delay-off resumes child refinement on the first revealed frame");
    check.expect(
        disocclusion_on.revealed.tilesWaitingForOcclusionResults == 1 &&
            disocclusion_on.revealed.maxDepthVisited == 0,
        "delay-on stalls the first revealed frame on unavailable evidence");
    check.expect(
        disocclusion_off.revealed.tilesVisited == 2 &&
            disocclusion_on.revealed.tilesVisited == 1,
        "the actual Cesium traversal exposes the disocclusion latency difference");
    check.expect(
        disocclusion_off.proxy_queries == 2 &&
            disocclusion_on.proxy_queries == 2,
        "both disocclusion modes used the renderer proxy contract exactly twice");

    return check.finish();
}
