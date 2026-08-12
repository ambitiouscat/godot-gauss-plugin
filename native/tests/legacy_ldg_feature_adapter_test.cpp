#include "features/feature_factories.h"

#include <gdspatial/core/cesium_selected_set_adapter.h>
#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_feature_prepare_adapter.h>
#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/core/spatial_tileset_work_ledger.h>
#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>
#include <gdspatial/gaussian/legacy_ldg_content_identity.h>
#include <gdspatial/gaussian/legacy_ldg_feature_route.h>
#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <Cesium3DTilesSelection/TilesetOptions.h>
#include <Cesium3DTilesSelection/ViewUpdateResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGltf/Accessor.h>
#include <CesiumGltf/Buffer.h>
#include <CesiumGltf/BufferView.h>
#include <CesiumGltf/Mesh.h>
#include <CesiumGltf/MeshPrimitive.h>
#include <CesiumGltf/Model.h>

#include <any>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

class InlineTaskProcessor final
    : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        task();
    }
};

class NeverReadAccessor final
    : public CesiumAsync::IAssetAccessor {
public:
    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string&,
        const std::vector<THeader>&) override {
        ++reads;
        return async_system.createResolvedFuture(
            std::shared_ptr<CesiumAsync::IAssetRequest>{});
    }

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string&,
        const std::string&,
        const std::vector<THeader>&,
        const std::span<const std::byte>&) override {
        ++reads;
        return async_system.createResolvedFuture(
            std::shared_ptr<CesiumAsync::IAssetRequest>{});
    }

    void tick() noexcept override {
        ++ticks;
    }

    std::uint64_t reads = 0;
    std::uint64_t ticks = 0;
};

class MemoryResponse final : public CesiumAsync::IAssetResponse {
public:
    MemoryResponse(
        std::string content_type,
        std::vector<std::byte> body)
        : content_type_(std::move(content_type)),
          body_(std::move(body)) {}

    std::uint16_t statusCode() const override {
        return 200;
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
    std::string content_type_;
    CesiumAsync::HttpHeaders headers_;
    std::vector<std::byte> body_;
};

class MemoryRequest final : public CesiumAsync::IAssetRequest {
public:
    MemoryRequest(
        std::string url,
        std::string content_type,
        std::vector<std::byte> body)
        : url_(std::move(url)),
          response_(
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

class ReplayAccessor final : public CesiumAsync::IAssetAccessor {
public:
    ReplayAccessor(
        std::string root_uri,
        std::vector<std::byte> root_body,
        std::vector<std::byte> content_body)
        : root_uri_(std::move(root_uri)),
          root_body_(std::move(root_body)),
          content_body_(std::move(content_body)) {}

    CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>&) override {
        const bool root = url == root_uri_;
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            std::make_shared<MemoryRequest>(
                url,
                root ? "application/json"
                     : "application/octet-stream",
                root ? root_body_ : content_body_);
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

    void tick() noexcept override {}

private:
    std::string root_uri_;
    std::vector<std::byte> root_body_;
    std::vector<std::byte> content_body_;
};

class CompletedRequest final : public CesiumAsync::IAssetRequest {
public:
    explicit CompletedRequest(std::string url)
        : url_(std::move(url)) {}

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
        return nullptr;
    }

private:
    std::string method_ = "GET";
    std::string url_;
    CesiumAsync::HttpHeaders headers_;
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
    result.reserve(
        header.size() + properties.size() * sizeof(float));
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

[[nodiscard]] std::vector<std::byte> read_bytes(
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
    for (const char character : text) {
        result.push_back(
            static_cast<std::byte>(
                static_cast<unsigned char>(character)));
    }
    return result;
}

[[nodiscard]] CesiumGltf::Model make_minimal_legacy_model(
    bool include_content_identity = true,
    std::string_view identity_uri =
        "res://identity-fixture/selected.ply?token=private",
    std::span<const std::byte> identity_source = {}) {
    CesiumGltf::Model model;
    model.asset.version = "2.0";
    model.asset.generator =
        std::string(gdspatial::gaussian::legacy_ldg_bridge_profile);
    model.buffers.emplace_back();
    CesiumGltf::MeshPrimitive& primitive =
        model.meshes.emplace_back().primitives.emplace_back();
    primitive.mode = CesiumGltf::MeshPrimitive::Mode::POINTS;

    const auto append_attribute =
        [&model, &primitive](
            std::string semantic,
            std::span<const float> values,
            std::int32_t components,
            std::string_view type) {
            const std::size_t byte_offset =
                model.buffers.front().cesium.data.size();
            const std::size_t byte_length =
                values.size() * sizeof(float);
            std::vector<std::byte>& bytes =
                model.buffers.front().cesium.data;
            bytes.resize(byte_offset + byte_length);
            std::memcpy(
                bytes.data() + byte_offset,
                values.data(),
                byte_length);

            CesiumGltf::BufferView& view =
                model.bufferViews.emplace_back();
            view.buffer = 0;
            view.byteOffset = static_cast<std::int64_t>(byte_offset);
            view.byteLength = static_cast<std::int64_t>(byte_length);
            view.target =
                CesiumGltf::BufferView::Target::ARRAY_BUFFER;

            CesiumGltf::Accessor& accessor =
                model.accessors.emplace_back();
            accessor.bufferView =
                static_cast<std::int32_t>(
                    model.bufferViews.size() - 1U);
            accessor.byteOffset = 0;
            accessor.componentType =
                CesiumGltf::Accessor::ComponentType::FLOAT;
            accessor.normalized = false;
            accessor.count = static_cast<std::int64_t>(
                values.size() /
                static_cast<std::size_t>(components));
            accessor.type = std::string(type);
            primitive.attributes.emplace(
                std::move(semantic),
                static_cast<std::int32_t>(
                    model.accessors.size() - 1U));
        };

    constexpr std::array<float, 3> position{1.0F, 2.0F, 3.0F};
    constexpr std::array<float, 3> scale{1.0F, 1.0F, 1.0F};
    constexpr std::array<float, 4> rotation{0.0F, 0.0F, 0.0F, 1.0F};
    constexpr std::array<float, 1> opacity{0.5F};
    constexpr std::array<float, 3> sh0{0.0F, 0.0F, 0.0F};
    append_attribute(
        "POSITION",
        position,
        3,
        CesiumGltf::Accessor::Type::VEC3);
    append_attribute(
        "_GDSPATIAL_LEGACY_LDG_SCALE",
        scale,
        3,
        CesiumGltf::Accessor::Type::VEC3);
    append_attribute(
        "_GDSPATIAL_LEGACY_LDG_ROTATION",
        rotation,
        4,
        CesiumGltf::Accessor::Type::VEC4);
    append_attribute(
        "_GDSPATIAL_LEGACY_LDG_OPACITY",
        opacity,
        1,
        CesiumGltf::Accessor::Type::SCALAR);
    append_attribute(
        "_GDSPATIAL_LEGACY_LDG_SH_DEGREE_0_COEF_0",
        sh0,
        3,
        CesiumGltf::Accessor::Type::VEC3);
    if (include_content_identity) {
        constexpr std::array<std::byte, 1> default_identity_source{
            std::byte{0x5a},
        };
        if (identity_source.empty()) {
            identity_source = default_identity_source;
        }
        const std::string identity =
            gdspatial::gaussian::
                make_legacy_ldg_converter_content_identity(
                    identity_uri,
                    identity_source);
        (void)gdspatial::gaussian::
            set_legacy_ldg_model_content_identity(model, identity);
    }
    return model;
}

[[nodiscard]] Cesium3DTilesSelection::TileLoadResult
make_successful_load_result(
    std::string url,
    bool include_content_identity = true,
    std::span<const std::byte> identity_source = {}) {
    Cesium3DTilesSelection::TileLoadResult result;
    result.contentKind =
        make_minimal_legacy_model(
            include_content_identity,
            url,
            identity_source);
    result.pCompletedRequest =
        std::make_shared<CompletedRequest>(std::move(url));
    result.state =
        Cesium3DTilesSelection::TileLoadResultState::Success;
    return result;
}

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

void exercise_non_owning_replay_cleanup(
    Check& check,
    const CesiumAsync::AsyncSystem& async_system) {
    using namespace gdspatial;

    constexpr SpatialTilesetOwnerId tileset_owner = 101;
    constexpr SpatialGeneration generation = 7;
    constexpr SpatialOwnerId world_owner = 103;
    constexpr SpatialOwnerId device_owner = 107;
    const auto adapter = make_gaussian_feature_adapter();
    check.expect(
        adapter && adapter->adapter_owner_id() != 0,
        "Replay fixture did not create a Gaussian adapter");
    if (!adapter) {
        return;
    }

    SpatialTilesetWorkLedger ledger(tileset_owner);
    SpatialReadinessOverlay readiness(tileset_owner);
    CesiumSelectedSetAdapter selection(
        tileset_owner,
        adapter->adapter_owner_id());
    SpatialBudgetCoordinator budgets(
        device_owner,
        {
            1024 * 1024,
            1024 * 1024,
            1024 * 1024,
            1024 * 1024,
            1024 * 1024,
            256 * 1024,
            8,
        });
    SpatialGeoreference georeference(
        109,
        world_owner,
        "/replay/georeference");
    check.expect(
        ledger.configure_generation(generation) ==
            SpatialTilesetWorkResult::configured,
        "Replay fixture did not configure its work ledger");
    check.expect(
        budgets.register_world(world_owner) ==
            SpatialBudgetResult::accepted,
        "Replay fixture did not register its budget world");
    check.expect(
        georeference.configure_wgs84_origin(
            {116.18418608646236, 40.232498008481, 0.0}) ==
            SpatialGeoreferenceResult::accepted,
        "Replay fixture did not configure WGS84 georeference");

    const SpatialFeaturePrepareContext context{
        tileset_owner,
        world_owner,
        113,
        adapter->adapter_owner_id(),
        generation,
        &ledger,
        &readiness,
        &selection,
        &budgets,
        {
            device_owner,
            127,
            &georeference,
            "replay-partition",
            131,
        },
    };
    check.expect(
        adapter->bind_context(context),
        "Replay fixture Gaussian adapter rejected its context");

    const std::string root_uri =
        "res://replay/tileSet.json";
    const std::vector<std::byte> root_body =
        read_bytes(GDSPATIAL_LEGACY_LDG_POSITIVE_FIXTURE);
    const std::vector<std::byte> content_body =
        make_minimal_legacy_ply();
    auto delegate = std::make_shared<ReplayAccessor>(
        root_uri,
        root_body,
        content_body);
    std::shared_ptr<CesiumAsync::IAssetAccessor> routed = delegate;
    std::any renderer_options;
    check.expect(
        adapter->configure_tileset_source(
            root_uri,
            routed,
            renderer_options),
        "Replay fixture Gaussian source routing failed");
    const auto wrapper = std::dynamic_pointer_cast<
        gaussian::LegacyLdgNormalizingAssetAccessor>(routed);
    const auto* route = std::any_cast<
        gaussian::LegacyLdgRendererRoute>(&renderer_options);
    check.expect(
        route != nullptr && wrapper != nullptr &&
            !root_body.empty(),
        "Replay fixture did not expose its production Legacy route");
    if (route == nullptr || wrapper == nullptr ||
        root_body.empty()) {
        adapter->begin_shutdown(generation);
        (void)adapter->release_context();
        (void)budgets.remove_world(world_owner);
        return;
    }
    const auto root_request =
        routed->get(async_system, root_uri).wait();
    const auto routed_snapshot = wrapper->snapshot();
    check.expect(
        root_request && root_request->response() &&
            root_request->response()->statusCode() == 200 &&
            routed_snapshot.approved_content_uris.size() >= 2,
        "Replay fixture could not normalize the production route");
    if (!root_request || !root_request->response() ||
        root_request->response()->statusCode() != 200 ||
        routed_snapshot.approved_content_uris.size() < 2) {
        adapter->begin_shutdown(generation);
        (void)adapter->release_context();
        (void)budgets.remove_world(world_owner);
        return;
    }
    const std::string owner_uri =
        routed_snapshot.approved_content_uris[0];
    const auto owner_request =
        routed->get(async_system, owner_uri).wait();
    check.expect(
        owner_request && owner_request->response() &&
            owner_request->response()->statusCode() == 200 &&
            wrapper->snapshot()
                    .pending_predecode_budget_leases == 1,
        "Replay fixture did not establish pre-decode budget ownership");

    Cesium3DTilesSelection::Tile owner_tile(nullptr, "replay-owner");
    auto owner_load = adapter->prepareInLoadThread(
        async_system,
        make_successful_load_result(
            owner_uri,
            true,
            content_body),
        glm::dmat4(1.0),
        *route).wait();
    check.expect(
        owner_load.result.state ==
                Cesium3DTilesSelection::TileLoadResultState::Success &&
            owner_load.pRenderResources != nullptr &&
            std::get<CesiumGltf::Model>(
                owner_load.result.contentKind)
                .buffers.empty(),
        "Replay fixture did not prepare the owner resource");
    const SpatialFeaturePrepareSnapshot owner_snapshot =
        adapter->snapshot();
    check.expect(
        owner_snapshot.content_evidence.size() == 1 &&
            owner_snapshot.content_evidence.front().ticket_id == 0 &&
            !owner_snapshot.content_evidence.front().owner.valid() &&
            gdspatial::gaussian::
                is_legacy_ldg_converter_content_identity(
                    owner_snapshot.content_evidence.front()
                        .converter_content_identity) &&
            gdspatial::gaussian::
                is_legacy_ldg_partitioned_content_identity(
                    owner_snapshot.content_evidence.front()
                        .content_identity) &&
            owner_snapshot.content_evidence.front()
                .source_uri ==
                owner_uri &&
            selection.snapshot().reserved_content_tickets == 0 &&
            ledger.snapshot().active_work == 0,
        "Worker-cached payload acquired Core ownership before main prepare");
    if (owner_load.pRenderResources == nullptr ||
        owner_snapshot.content_evidence.size() != 1) {
        adapter->begin_shutdown(generation);
        (void)adapter->release_context();
        (void)budgets.remove_world(world_owner);
        return;
    }

    // Seed one independent owner on the Cesium Tile. The adapter must create
    // its one ticket only when main prepare begins, discover the duplicate
    // Tile binding, and clean only that new attempt. The already-renderable
    // owner remains untouched.
    const SpatialContentRegistration seeded =
        selection.register_content(owner_tile, generation);
    check.expect(
        seeded.result ==
            SpatialCesiumAdapterResult::accepted,
        "Replay fixture could not seed the existing Core owner");
    check.expect(
        readiness.admit_content(seeded.tag) ==
                SpatialReadinessResult::accepted &&
            readiness.mark_decoded(seeded.tag) ==
                SpatialReadinessResult::accepted &&
            readiness.mark_main_prepared(seeded.tag) ==
                SpatialReadinessResult::accepted &&
            readiness.mark_upload_submitted(seeded.tag) ==
                SpatialReadinessResult::accepted &&
            readiness.mark_gpu_completion(seeded.tag, true) ==
                SpatialReadinessResult::accepted &&
            readiness.is_render_ready(seeded.tag),
        "Replay fixture could not make the existing owner ready");

    void* duplicate_result =
        adapter->prepareInMainThread(
            owner_tile,
            owner_load.pRenderResources);
    Cesium3DTilesSelection::ViewUpdateResult
        selected_update;
    selected_update.tilesToRenderThisFrame.emplace_back(
        &owner_tile);
    const bool duplicate_sync =
        adapter->synchronize_selected_set(
            selected_update);
    check.expect(
        duplicate_result != nullptr &&
            duplicate_sync &&
            readiness.is_render_ready(seeded.tag),
        "duplicate Tile replay failed the existing ready owner");
    const SpatialCesiumAdapterSnapshot after_duplicate =
        selection.snapshot();
    const SpatialTilesetWorkSnapshot after_duplicate_work =
        ledger.snapshot();
    const SpatialReadinessSnapshot after_duplicate_readiness =
        readiness.snapshot();
    check.expect(
        after_duplicate.bound_content_tickets == 1 &&
            after_duplicate.terminal_content_tickets == 1,
        "duplicate_tile replay did not retain one owner and terminalize one attempt");
    check.expect(
        after_duplicate_work.active_work == 0 &&
            after_duplicate_work.logical_cancellations == 0,
        "duplicate_tile replay leaked or broadly cancelled work");
    check.expect(
        after_duplicate_readiness.render_ready_content == 1 &&
            after_duplicate_readiness.terminal_content == 1,
        "duplicate_tile replay disturbed existing readiness");
    check.expect(
        budgets.snapshot().active_tickets == 0,
        "duplicate_tile replay leaked its feature budget");
    check.expect(
        adapter->snapshot().live_renderer_resources == 0,
        "duplicate_tile replay leaked its adapter resource");
    adapter->free(owner_tile, nullptr, duplicate_result);

    check.expect(
        selection.retire_content(
            owner_tile,
            generation) ==
            SpatialCesiumAdapterResult::retired,
        "Replay fixture could not retire its seeded Core owner");
    check.expect(
        readiness.retire_all(generation) ==
            SpatialReadinessResult::accepted,
        "Replay fixture could not retire its readiness state");
    adapter->begin_shutdown(generation);
    check.expect(
        adapter->release_context(),
        "Replay fixture adapter did not release after replay cleanup");
    check.expect(
        budgets.remove_world(world_owner) ==
            SpatialBudgetResult::released,
        "Replay fixture budget world did not return to baseline");
}

} // namespace

int main() {
    using namespace gdspatial;
    Check check;

    check.expect(
        initialize_gaussian_content_registry(),
        "Legacy PLY converter registration failed");
    check.expect(
        initialize_gaussian_content_registry(),
        "Legacy PLY converter registration was not idempotent");

    const auto adapter = make_gaussian_feature_adapter();
    const auto second = make_gaussian_feature_adapter();
    check.expect(
        adapter && second &&
            adapter->adapter_owner_id() != 0 &&
            second->adapter_owner_id() != 0 &&
            adapter->adapter_owner_id() !=
                second->adapter_owner_id(),
        "Gaussian adapter owners are not unique");
    if (!adapter) {
        return 1;
    }

    constexpr SpatialTilesetOwnerId tileset_owner = 17;
    constexpr SpatialGeneration generation = 3;
    constexpr SpatialOwnerId world_owner = 19;
    constexpr SpatialOwnerId device_owner = 23;
    SpatialTilesetWorkLedger ledger(tileset_owner);
    SpatialReadinessOverlay readiness(tileset_owner);
    CesiumSelectedSetAdapter selection(
        tileset_owner,
        adapter->adapter_owner_id());
    SpatialBudgetCoordinator budgets(
        device_owner,
        {
            1024 * 1024,
            1024 * 1024,
            1024 * 1024,
            1024 * 1024,
            1024 * 1024,
            256 * 1024,
            8,
        });
    SpatialGeoreference georeference(
        29,
        world_owner,
        "/root/georeference");
    check.expect(
        ledger.configure_generation(generation) ==
            SpatialTilesetWorkResult::configured,
        "Work ledger generation setup failed");
    check.expect(
        budgets.register_world(world_owner) ==
            SpatialBudgetResult::accepted,
        "Budget world setup failed");
    check.expect(
        georeference.configure_wgs84_origin(
            {116.18418608646236, 40.232498008481, 0.0}) ==
            SpatialGeoreferenceResult::accepted,
        "WGS84 georeference setup failed");

    const SpatialFeaturePrepareContext context{
        tileset_owner,
        world_owner,
        31,
        adapter->adapter_owner_id(),
        generation,
        &ledger,
        &readiness,
        &selection,
        &budgets,
        {
            device_owner,
            37,
            &georeference,
            "cold-partition-a",
            41,
        },
    };
    check.expect(
        adapter->bind_context(context),
        "Gaussian adapter rejected a valid context");
    check.expect(
        !adapter->bind_context(context),
        "Gaussian adapter accepted a duplicate context");

    auto delegate = std::make_shared<NeverReadAccessor>();
    std::shared_ptr<CesiumAsync::IAssetAccessor> routed = delegate;
    std::any renderer_options;
    check.expect(
        adapter->configure_tileset_source(
            "res://legacy_ldg_v1/tileSet.json",
            routed,
            renderer_options),
        "Gaussian adapter source routing failed");
    const auto wrapper = std::dynamic_pointer_cast<
        gaussian::LegacyLdgNormalizingAssetAccessor>(routed);
    const auto* route =
        std::any_cast<gaussian::LegacyLdgRendererRoute>(
            &renderer_options);
    check.expect(
        wrapper &&
            static_cast<const void*>(wrapper.get()) !=
                static_cast<const void*>(delegate.get()),
        "Source accessor was not wrapped");
    check.expect(
        route && route->valid() &&
            route->adapter_owner_id ==
                adapter->adapter_owner_id() &&
            route->tileset_generation == generation &&
            route->source_profile ==
                gaussian::legacy_ldg_source_profile &&
            route->normalizer_profile ==
                gaussian::legacy_ldg_normalizer_profile &&
            route->bridge_profile ==
                gaussian::legacy_ldg_bridge_profile,
        "Immutable Legacy route is incomplete");
    if (wrapper) {
        const auto snapshot = wrapper->snapshot();
        check.expect(
            snapshot.root_requests == 0 &&
                snapshot.content_requests == 0 &&
                snapshot.content_io_started == 0 &&
                snapshot.successful_ply_body_reads == 0 &&
                delegate->reads == 0,
            "Source configuration performed eager I/O");
    }
    const auto processor =
        std::make_shared<InlineTaskProcessor>();
    const CesiumAsync::AsyncSystem async_system(processor);
    exercise_non_owning_replay_cleanup(check, async_system);
    const auto rejected_route =
        [&adapter, &async_system](
            gaussian::LegacyLdgRendererRoute rejected) {
            Cesium3DTilesSelection::TileLoadResult result{
                .contentKind = CesiumGltf::Model{},
                .state =
                    Cesium3DTilesSelection::
                        TileLoadResultState::Success,
            };
            return adapter
                ->prepareInLoadThread(
                    async_system,
                    std::move(result),
                    glm::dmat4(1.0),
                    std::any(std::move(rejected)))
                .wait();
        };
    if (route != nullptr) {
        const auto identity_rejected =
            adapter->prepareInLoadThread(
                async_system,
                make_successful_load_result(
                    "res://legacy_ldg_v1/missing-identity.ply",
                    false),
                glm::dmat4(1.0),
                *route)
                .wait();
        check.expect(
            identity_rejected.result.state ==
                    Cesium3DTilesSelection::
                        TileLoadResultState::Failed &&
                identity_rejected.pRenderResources == nullptr &&
                selection.snapshot().reserved_content_tickets == 0,
            "Legacy prepare accepted a model without converter-owned immutable identity");

        gaussian::LegacyLdgRendererRoute foreign_owner =
            *route;
        foreign_owner.adapter_owner_id =
            second ? second->adapter_owner_id()
                   : route->adapter_owner_id + 1;
        const auto rejected =
            rejected_route(std::move(foreign_owner));
        check.expect(
            rejected.result.state ==
                    Cesium3DTilesSelection::
                        TileLoadResultState::Failed &&
                rejected.pRenderResources == nullptr,
            "Foreign adapter-owner token bypassed Legacy routing");

        gaussian::LegacyLdgRendererRoute foreign_profile =
            *route;
        foreign_profile.bridge_profile =
            "KHR_gaussian_splatting";
        const auto profile_rejected =
            rejected_route(std::move(foreign_profile));
        check.expect(
            profile_rejected.result.state ==
                    Cesium3DTilesSelection::
                        TileLoadResultState::Failed &&
                profile_rejected.pRenderResources == nullptr,
            "External KHR profile bypassed the Legacy bridge route");
    }

    Cesium3DTilesSelection::TilesetOptions options;
    options.showCreditsOnScreen = true;
    options.preloadAncestors = true;
    options.preloadSiblings = true;
    options.enableFrustumCulling = true;
    options.enableFogCulling = true;
    options.requestHeaders.emplace_back("authorization", "secret");
    check.expect(
        adapter->configure_tileset_options(options),
        "Frozen selection options were rejected");
    check.expect(
        options.maximumScreenSpaceError == 16.0 &&
            options.maximumSimultaneousTileLoads == 8 &&
            !options.preloadAncestors &&
            !options.preloadSiblings &&
            options.loadingDescendantLimit == 1000 &&
            options.forbidHoles &&
            !options.enableFrustumCulling &&
            !options.enableOcclusionCulling &&
            !options.delayRefinementForOcclusion &&
            !options.enableFogCulling &&
            !options.enforceCulledScreenSpaceError &&
            options.culledScreenSpaceError == 64.0 &&
            options.maximumCachedBytes == 256LL * 1024LL &&
            !options.renderTilesUnderCamera &&
            !options.enableLodTransitionPeriod &&
            options.lodTransitionLength == 0.0F &&
            !options.kickDescendantsWhileFadingIn &&
            options.mainThreadLoadingTimeLimit == 0.0 &&
            options.tileCacheUnloadTimeLimit == 0.0 &&
            !options.showCreditsOnScreen &&
            options.excluders.empty() &&
            options.requestHeaders.empty() &&
            options.fogDensityTable.size() == 2 &&
            options.fogDensityTable[0].cameraHeight == -1000.0 &&
            options.fogDensityTable[0].fogDensity == 0.0 &&
            options.fogDensityTable[1].cameraHeight == 10'000'000.0 &&
            options.fogDensityTable[1].fogDensity == 0.0 &&
            !options.contentOptions.enableWaterMask &&
            !options.contentOptions.generateMissingNormalsSmooth &&
            !options.contentOptions.applyTextureTransform,
        "Tileset options do not match the frozen trace");

    const auto hole_tolerant_adapter = make_gaussian_feature_adapter();
    if (hole_tolerant_adapter) {
        CesiumSelectedSetAdapter hole_tolerant_selection(
            tileset_owner,
            hole_tolerant_adapter->adapter_owner_id());
        SpatialGaussianRuntimeProfile hole_tolerant_profile;
        hole_tolerant_profile.enabled = true;
        hole_tolerant_profile.profile_identity =
            "gdspatial.gaussian.streaming_profile.v2";
        hole_tolerant_profile.maximum_screen_space_error = 16.0;
        hole_tolerant_profile.forbid_holes = false;
        hole_tolerant_profile.enable_frustum_culling = true;
        hole_tolerant_profile.enforce_culled_screen_space_error = true;
        hole_tolerant_profile.culled_screen_space_error = 32.0;
        hole_tolerant_profile.publication_policy =
            SpatialGaussianRuntimeProfile::
                publication_policy_parent_covered_groups;
        const SpatialFeaturePrepareContext hole_tolerant_context{
            tileset_owner,
            world_owner,
            43,
            hole_tolerant_adapter->adapter_owner_id(),
            generation,
            &ledger,
            &readiness,
            &hole_tolerant_selection,
            &budgets,
            {
                device_owner,
                47,
                &georeference,
                "hole-tolerant-partition",
                53,
                hole_tolerant_profile,
            },
        };
        check.expect(
            hole_tolerant_adapter->bind_context(
                hole_tolerant_context),
            "v2 hole-tolerant adapter context was rejected");
        Cesium3DTilesSelection::TilesetOptions
            hole_tolerant_options;
        check.expect(
            hole_tolerant_adapter->configure_tileset_options(
                hole_tolerant_options) &&
                !hole_tolerant_options.forbidHoles &&
                hole_tolerant_options.enableFrustumCulling &&
                hole_tolerant_options.enforceCulledScreenSpaceError &&
                hole_tolerant_options.culledScreenSpaceError == 32.0,
            "v2 PARENT_COVERED_GROUPS did not forward explicit "
            "hole/frustum/SSE options");
        hole_tolerant_adapter->begin_shutdown(generation);
        check.expect(
            hole_tolerant_adapter->release_context(),
            "v2 hole-tolerant adapter did not release");
    } else {
        check.expect(
            false,
            "v2 hole-tolerant adapter could not be created");
    }

    const auto v3_adapter = make_gaussian_feature_adapter();
    if (v3_adapter) {
        CesiumSelectedSetAdapter v3_selection(
            tileset_owner,
            v3_adapter->adapter_owner_id());
        SpatialGaussianRuntimeProfile v3_profile;
        v3_profile.enabled = true;
        v3_profile.profile_identity =
            "gdspatial.gaussian.streaming_profile.v3";
        v3_profile.maximum_screen_space_error = 12.0;
        v3_profile.preload_ancestors = true;
        v3_profile.preload_siblings = false;
        v3_profile.forbid_holes = false;
        v3_profile.upload_bytes_per_frame = 8ULL * 1024ULL * 1024ULL;
        v3_profile.publication_policy =
            SpatialGaussianRuntimeProfile::
                publication_policy_page_ready_frontier;
        v3_profile.enable_frustum_culling = true;
        v3_profile.culled_screen_space_error = 48.0;
        v3_profile.enforce_culled_screen_space_error = true;
        v3_profile.tile_cache_unload_time_limit_seconds = 5.0;
        v3_profile.resident_retire_grace_frames = 120;
        v3_profile.interactive_maximum_screen_space_error = 1024.0;
        v3_profile.quality_settle_delay_seconds = 0.25;
        v3_profile.interactive_render_scale = 0.5;
        v3_profile.page_upload_slice_bytes =
            4ULL * 1024ULL * 1024ULL;
        v3_profile.loading_descendant_limit = 32;
        v3_profile.enable_interactive_enhancement = true;
        const SpatialFeaturePrepareContext v3_context{
            tileset_owner,
            world_owner,
            59,
            v3_adapter->adapter_owner_id(),
            generation,
            &ledger,
            &readiness,
            &v3_selection,
            &budgets,
            {
                device_owner,
                61,
                &georeference,
                "v3-responsive-partition",
                67,
                v3_profile,
            },
        };
        check.expect(
            v3_adapter->bind_context(v3_context),
            "v3 page-ready adapter context was rejected");
        Cesium3DTilesSelection::TilesetOptions v3_options;
        check.expect(
            v3_adapter->configure_tileset_options(v3_options),
            "v3 page-ready adapter options were rejected");
        check.expect(
            v3_options.maximumScreenSpaceError == 12.0 &&
                v3_options.maximumSimultaneousTileLoads == 8 &&
                v3_options.preloadAncestors &&
                !v3_options.preloadSiblings &&
                v3_options.loadingDescendantLimit == 32 &&
                !v3_options.forbidHoles &&
                v3_options.enableFrustumCulling &&
                v3_options.enforceCulledScreenSpaceError &&
                v3_options.culledScreenSpaceError == 48.0 &&
                v3_options.tileCacheUnloadTimeLimit == 5.0,
            "v3 page-ready identity did not forward loading, hole, culling, SSE, and retention options");

        v3_adapter->begin_shutdown(generation);
        check.expect(
            v3_adapter->release_context(),
            "v3 page-ready adapter did not release");
    } else {
        check.expect(
            false,
            "v3 page-ready adapter could not be created");
    }

    const auto v4_adapter = make_gaussian_feature_adapter();
    if (v4_adapter) {
        CesiumSelectedSetAdapter v4_selection(
            tileset_owner,
            v4_adapter->adapter_owner_id());
        SpatialGaussianRuntimeProfile v4_profile;
        v4_profile.enabled = true;
        v4_profile.profile_identity =
            "gdspatial.gaussian.streaming_profile.v4";
        v4_profile.maximum_screen_space_error = 10.0;
        v4_profile.preload_ancestors = true;
        v4_profile.preload_siblings = false;
        v4_profile.forbid_holes = false;
        v4_profile.upload_bytes_per_frame =
            8ULL * 1024ULL * 1024ULL;
        v4_profile.publication_policy =
            SpatialGaussianRuntimeProfile::
                publication_policy_hierarchical_chunk_frontier;
        v4_profile.enable_frustum_culling = true;
        v4_profile.culled_screen_space_error = 40.0;
        v4_profile.enforce_culled_screen_space_error = true;
        v4_profile.tile_cache_unload_time_limit_seconds = 7.0;
        v4_profile.resident_retire_grace_frames = 90;
        v4_profile.interactive_maximum_screen_space_error = 1024.0;
        v4_profile.quality_settle_delay_seconds = 0.2;
        v4_profile.interactive_render_scale = 0.5;
        v4_profile.page_upload_slice_bytes =
            4ULL * 1024ULL * 1024ULL;
        v4_profile.loading_descendant_limit = 32;
        v4_profile.enable_interactive_enhancement = true;
        v4_profile.hierarchical_interactive_error_pixels = 24.0;
        v4_profile.hierarchical_settled_error_pixels = 2.0;
        v4_profile.hierarchical_interactive_maximum_lod_index = 2;
        v4_profile.hierarchical_maximum_active_splats_per_view =
            1'000'000;
        v4_profile.hierarchical_maximum_count_chunks_per_frame = 3;
        v4_profile.hierarchical_maximum_upgrade_chunks_per_frame = 1;
        v4_profile.hierarchical_maximum_presented_camera_age_frames = 5;
        v4_profile.hierarchical_transition_policy = 0;
        const SpatialFeaturePrepareContext v4_context{
            tileset_owner,
            world_owner,
            73,
            v4_adapter->adapter_owner_id(),
            generation,
            &ledger,
            &readiness,
            &v4_selection,
            &budgets,
            {
                device_owner,
                79,
                &georeference,
                "v4-hierarchical-partition",
                83,
                v4_profile,
            },
        };
        check.expect(
            v4_adapter->bind_context(v4_context),
            "v4 hierarchical adapter context was rejected");
        Cesium3DTilesSelection::TilesetOptions v4_options;
        check.expect(
            v4_adapter->configure_tileset_options(v4_options),
            "v4 hierarchical adapter options were rejected");
        check.expect(
            v4_options.maximumScreenSpaceError == 10.0 &&
                v4_options.maximumSimultaneousTileLoads == 8 &&
                v4_options.preloadAncestors &&
                !v4_options.preloadSiblings &&
                v4_options.loadingDescendantLimit == 32 &&
                !v4_options.forbidHoles &&
                v4_options.enableFrustumCulling &&
                v4_options.enforceCulledScreenSpaceError &&
                v4_options.culledScreenSpaceError == 40.0 &&
                v4_options.tileCacheUnloadTimeLimit == 7.0,
            "v4 hierarchical identity did not forward selection options");

        auto v4_delegate = std::make_shared<NeverReadAccessor>();
        std::shared_ptr<CesiumAsync::IAssetAccessor> v4_routed =
            v4_delegate;
        std::any v4_renderer_options;
        check.expect(
            v4_adapter->configure_tileset_source(
                "res://legacy_ldg_v4/tileSet.json",
                v4_routed,
                v4_renderer_options),
            "v4 hierarchical source routing failed");
        const auto v4_wrapper = std::dynamic_pointer_cast<
            gaussian::LegacyLdgNormalizingAssetAccessor>(v4_routed);
        const auto* v4_route = std::any_cast<
            gaussian::LegacyLdgRendererRoute>(
                &v4_renderer_options);
        check.expect(
            v4_wrapper && v4_route && v4_route->valid() &&
                v4_route->adapter_owner_id ==
                    v4_adapter->adapter_owner_id() &&
                v4_route->tileset_generation == generation &&
                v4_route->streaming_profile ==
                    "gdspatial.gaussian.streaming_profile.v4" &&
                v4_wrapper->snapshot().hierarchical_sidecar_required &&
                v4_delegate->reads == 0,
            "v4 hierarchical route did not retain sidecar policy and identity");
        v4_adapter->begin_shutdown(generation);
        check.expect(
            v4_adapter->release_context(),
            "v4 hierarchical adapter did not release");
    } else {
        check.expect(
            false,
            "v4 hierarchical adapter could not be created");
    }

    std::uint64_t invalid_profile_context_id = 71;
    const auto expect_invalid_profile =
        [&check,
         &ledger,
         &readiness,
         &budgets,
         &georeference,
         tileset_owner,
         world_owner,
         device_owner,
         generation,
         &invalid_profile_context_id](
            SpatialGaussianRuntimeProfile profile,
            std::string_view label) {
            const auto invalid_adapter =
                make_gaussian_feature_adapter();
            check.expect(
                invalid_adapter != nullptr,
                std::string(label) +
                    " adapter could not be created");
            if (!invalid_adapter) {
                return;
            }
            CesiumSelectedSetAdapter invalid_selection(
                tileset_owner,
                invalid_adapter->adapter_owner_id());
            const SpatialFeaturePrepareContext invalid_context{
                tileset_owner,
                world_owner,
                static_cast<SpatialAdapterOwnerId>(
                    invalid_profile_context_id++),
                invalid_adapter->adapter_owner_id(),
                generation,
                &ledger,
                &readiness,
                &invalid_selection,
                &budgets,
                {
                    device_owner,
                    static_cast<std::int64_t>(
                        invalid_profile_context_id++),
                    &georeference,
                    "invalid-profile-partition",
                    invalid_profile_context_id++,
                    profile,
                },
            };
            check.expect(
                invalid_adapter->bind_context(invalid_context),
                std::string(label) +
                    " context was rejected before option validation");
            Cesium3DTilesSelection::TilesetOptions invalid_options;
            check.expect(
                !invalid_adapter->configure_tileset_options(
                    invalid_options),
                std::string(label) +
                    " profile did not fail closed");
            invalid_adapter->begin_shutdown(generation);
            check.expect(
                invalid_adapter->release_context(),
                std::string(label) +
                    " adapter did not release");
        };

    SpatialGaussianRuntimeProfile invalid_identity_profile;
    invalid_identity_profile.enabled = true;
    invalid_identity_profile.profile_identity =
        "gdspatial.gaussian.streaming_profile.v9";
    invalid_identity_profile.maximum_screen_space_error = 16.0;
    expect_invalid_profile(
        invalid_identity_profile,
        "unknown profile identity");

    SpatialGaussianRuntimeProfile invalid_policy_profile;
    invalid_policy_profile.enabled = true;
    invalid_policy_profile.profile_identity =
        "gdspatial.gaussian.streaming_profile.v3";
    invalid_policy_profile.maximum_screen_space_error = 16.0;
    invalid_policy_profile.forbid_holes = false;
    invalid_policy_profile.upload_bytes_per_frame =
        8ULL * 1024ULL * 1024ULL;
    invalid_policy_profile.publication_policy =
        SpatialGaussianRuntimeProfile::
            publication_policy_parent_covered_groups;
    invalid_policy_profile.page_upload_slice_bytes =
        4ULL * 1024ULL * 1024ULL;
    expect_invalid_profile(
        invalid_policy_profile,
        "v3 parent-covered publication policy");

    const SpatialFeaturePrepareSnapshot before_shutdown =
        adapter->snapshot();
    check.expect(
        before_shutdown.context_bound &&
            before_shutdown.accepting_work &&
            before_shutdown.live_renderer_resources == 0 &&
            before_shutdown.load_thread_calls ==
                (route != nullptr ? 3U : 0U) &&
            before_shutdown.cpu_bytes == 0 &&
            before_shutdown.gpu_bytes == 0 &&
            before_shutdown.staging_bytes == 0 &&
            before_shutdown.content_evidence.empty(),
        "Pre-selection adapter baseline is not empty");
    adapter->begin_shutdown(generation);
    check.expect(
        adapter->release_context(),
        "Empty adapter did not release on shutdown");
    check.expect(
        budgets.remove_world(world_owner) ==
            SpatialBudgetResult::released,
        "Budget world did not return to baseline");

    std::cout
        << "{\"schema\":\"gdspatial-legacy-ldg-feature-adapter-test-v1\","
        << "\"checks\":" << check.total
        << ",\"passed\":" << check.passed << "}\n";
    return check.total == check.passed ? 0 : 1;
}
