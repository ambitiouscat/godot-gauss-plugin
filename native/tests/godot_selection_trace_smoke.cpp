#include <gdspatial/core/core_tileset_profile_admission.h>
#include <gdspatial/core/godot_http_asset_accessor.h>
#include <gdspatial/core/godot_res_asset_accessor.h>
#include <gdspatial/core/spatial_asset_accessor_router.h>

#include <Cesium3DTilesSelection/IPrepareRendererResources.h>
#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/Tileset.h>
#include <Cesium3DTilesSelection/TilesetExternals.h>
#include <Cesium3DTilesSelection/TilesetOptions.h>
#include <Cesium3DTilesSelection/ViewState.h>
#include <Cesium3DTilesSelection/ViewUpdateResult.h>
#include <Cesium3DTilesContent/registerAllTileContentTypes.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGeospatial/Ellipsoid.h>
#include <CesiumUtility/CreditSystem.h>

#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/pck_packer.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace gdspatial::test {
namespace {

constexpr std::string_view source_root = "res://selection_source";
constexpr std::string_view pck_root = "res://gdspatial_selection_fixture";

constexpr std::string_view positive_add = "positive-explicit-add.json";
constexpr std::string_view positive_replace = "positive-explicit-replace.json";
constexpr std::string_view positive_external = "positive-external-root.json";
constexpr std::string_view positive_external_leaf =
    "nested/positive-external-leaf.json";
constexpr std::string_view deferred_implicit = "deferred-implicit-tiling.json";
constexpr std::string_view deferred_multiple = "deferred-multiple-contents.json";
constexpr std::string_view deferred_metadata =
    "deferred-structural-metadata.json";
constexpr std::string_view deferred_magics = "deferred-content-magics.json";
constexpr std::string_view deferred_runtime = "deferred-runtime-features.json";

const std::vector<std::string_view> fixture_paths{
    positive_add,
    positive_replace,
    positive_external,
    positive_external_leaf,
    deferred_implicit,
    deferred_multiple,
    deferred_metadata,
    deferred_magics,
    deferred_runtime,
    "parent.b3dm",
    "detail.glb",
    "parent.glb",
    "left.glb",
    "right.glb",
    "nested/leaf.glb",
};

const std::vector<std::string_view> transported_json_paths{
    positive_add,
    positive_replace,
    positive_external,
    positive_external_leaf,
    deferred_implicit,
    deferred_multiple,
    deferred_metadata,
    deferred_magics,
    deferred_runtime,
};

class ThreadTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        std::thread(std::move(task)).detach();
    }
};

class SelectionTracePrepareRendererResources final
    : public Cesium3DTilesSelection::IPrepareRendererResources {
public:
    struct Allocation final {
        explicit Allocation(std::atomic<std::size_t>& count_) : count(count_) {
            count.fetch_add(1, std::memory_order_relaxed);
        }
        ~Allocation() {
            count.fetch_sub(1, std::memory_order_relaxed);
        }
        std::atomic<std::size_t>& count;
    };

    CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    prepareInLoadThread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
        const glm::dmat4&,
        const std::any&) override {
        load_thread_calls.fetch_add(1, std::memory_order_relaxed);
        return async_system.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                std::move(tile_load_result),
                new Allocation(allocations),
            });
    }

    void* prepareInMainThread(
        Cesium3DTilesSelection::Tile&,
        void* load_thread_result) override {
        main_thread_calls.fetch_add(1, std::memory_order_relaxed);
        delete static_cast<Allocation*>(load_thread_result);
        return new Allocation(allocations);
    }

    void free(
        Cesium3DTilesSelection::Tile&,
        void* load_thread_result,
        void* main_thread_result) noexcept override {
        free_calls.fetch_add(1, std::memory_order_relaxed);
        delete static_cast<Allocation*>(load_thread_result);
        delete static_cast<Allocation*>(main_thread_result);
    }

    void* prepareRasterInLoadThread(CesiumImage::ImageAsset&, const std::any&) override {
        raster_calls.fetch_add(1, std::memory_order_relaxed);
        return new Allocation(allocations);
    }

    void* prepareRasterInMainThread(
        CesiumRasterOverlays::RasterOverlayTile&,
        void* load_thread_result) override {
        delete static_cast<Allocation*>(load_thread_result);
        return new Allocation(allocations);
    }

    void freeRaster(
        const CesiumRasterOverlays::RasterOverlayTile&,
        void* load_thread_result,
        void* main_thread_result) noexcept override {
        delete static_cast<Allocation*>(load_thread_result);
        delete static_cast<Allocation*>(main_thread_result);
    }

    void attachRasterInMainThread(
        const Cesium3DTilesSelection::Tile&,
        std::int32_t,
        const CesiumRasterOverlays::RasterOverlayTile&,
        void*,
        const glm::dvec2&,
        const glm::dvec2&) override {}

    void detachRasterInMainThread(
        const Cesium3DTilesSelection::Tile&,
        std::int32_t,
        const CesiumRasterOverlays::RasterOverlayTile&,
        void*) noexcept override {}

    std::atomic<std::size_t> allocations{0};
    std::atomic<std::uint64_t> load_thread_calls{0};
    std::atomic<std::uint64_t> main_thread_calls{0};
    std::atomic<std::uint64_t> free_calls{0};
    std::atomic<std::uint64_t> raster_calls{0};
};

[[nodiscard]] std::string join_uri(
    std::string_view root,
    std::string_view relative) {
    std::string result(root);
    result.push_back('/');
    result.append(relative);
    return result;
}

[[nodiscard]] godot::String godot_string(std::string_view value) {
    return godot::String::utf8(value.data(), static_cast<std::int64_t>(value.size()));
}

[[nodiscard]] std::vector<std::byte> unpack(
    const godot::PackedByteArray& packed) {
    std::vector<std::byte> result(static_cast<std::size_t>(packed.size()));
    if (!result.empty()) {
        std::memcpy(result.data(), packed.ptr(), result.size());
    }
    return result;
}

[[nodiscard]] std::vector<std::byte> response_bytes(
    const CesiumAsync::IAssetResponse& response) {
    const std::span<const std::byte> bytes = response.data();
    return {bytes.begin(), bytes.end()};
}

[[nodiscard]] std::string error_category(
    const CesiumAsync::IAssetResponse& response) {
    const auto found = response.headers().find("x-gdspatial-error-category");
    return found == response.headers().end() ? std::string() : found->second;
}

[[nodiscard]] std::string basename(std::string value) {
    const std::size_t query = value.find_first_of("?#");
    if (query != std::string::npos) {
        value.resize(query);
    }
    const std::size_t slash = value.find_last_of("/\\");
    return slash == std::string::npos ? value : value.substr(slash + 1);
}

[[nodiscard]] std::vector<std::string> selected_names(
    const Cesium3DTilesSelection::ViewUpdateResult& result) {
    std::vector<std::string> names;
    names.reserve(result.tilesToRenderThisFrame.size());
    for (const Cesium3DTilesSelection::Tile::ConstPointer& tile :
         result.tilesToRenderThisFrame) {
        if (!tile) {
            continue;
        }
        if (const auto* id = std::get_if<std::string>(&tile->getTileID())) {
            if (!id->empty()) {
                names.push_back(basename(*id));
            }
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

[[nodiscard]] std::vector<std::byte> ascii_bytes(std::string_view text) {
    return {
        reinterpret_cast<const std::byte*>(text.data()),
        reinterpret_cast<const std::byte*>(text.data() + text.size()),
    };
}

} // namespace

class GodotSelectionTraceSmoke final : public godot::Node {
    GDCLASS(GodotSelectionTraceSmoke, godot::Node)

public:
    void _ready() override {
#ifndef GDSPATIAL_HTTP_TEST_HOOKS
        fail("selection trace requires compile-time HTTPS test hooks");
        return;
#else
        godot::OS* os = godot::OS::get_singleton();
        const std::string https_origin =
            os->get_environment("GDSPATIAL_SELECTION_TRACE_ORIGIN_TLS")
                .utf8()
                .get_data();
        const std::string ca_bundle =
            os->get_environment("GDSPATIAL_SELECTION_TRACE_CA_BUNDLE")
                .utf8()
                .get_data();
        if (!https_origin.starts_with("https://127.0.0.1:") ||
            ca_bundle.empty()) {
            fail("loopback HTTPS fixture origin or CA bundle is missing");
            return;
        }
        if (!create_and_mount_pack()) {
            return;
        }
        Cesium3DTilesContent::registerAllTileContentTypes();

        auto processor = std::make_shared<ThreadTaskProcessor>();
        CesiumAsync::AsyncSystem async_system(processor);
        auto router = std::make_shared<SpatialAssetAccessorRouter>(
            make_godot_res_asset_accessor(pck_root),
            make_godot_http_asset_accessor({
                {https_origin},
                "selection-trace",
                false,
                true,
                ca_bundle,
                5000,
                5000,
                15000,
            }));

        if (!verify_transport_and_profile(
                *router,
                async_system,
                std::string(pck_root),
                "pck") ||
            !verify_transport_and_profile(
                *router,
                async_system,
                https_origin + "/selection",
                "https") ||
            !verify_transport_parity(
                *router,
                async_system,
                std::string(pck_root),
                https_origin + "/selection")) {
            return;
        }

        const std::vector<std::string> add_expected{"detail.glb", "parent.b3dm"};
        const std::vector<std::string> replace_expected{"left.glb", "right.glb"};
        const std::vector<std::string> external_expected{"leaf.glb"};
        for (const std::string& root :
             {std::string(pck_root), https_origin + "/selection"}) {
            if (!run_selection(
                    router,
                    async_system,
                    join_uri(root, positive_add),
                    add_expected,
                    "ADD") ||
                !run_selection(
                    router,
                    async_system,
                    join_uri(root, positive_replace),
                    replace_expected,
                    "REPLACE") ||
                !run_selection(
                    router,
                    async_system,
                    join_uri(root, positive_external),
                    external_expected,
                    "EXTERNAL")) {
                return;
            }
        }

        godot::UtilityFunctions::print(
            "[gdspatial-selection-trace] JSON "
            "{\"schema\":\"gdspatial-selection-trace-v1\","
            "\"transports\":[\"res\",\"https\"],"
            "\"positive_traces\":6,\"deferred_rejections\":16,"
            "\"add\":[\"detail.glb\",\"parent.b3dm\"],"
            "\"replace\":[\"left.glb\",\"right.glb\"],"
            "\"external\":[\"leaf.glb\"],"
            "\"adapter\":\"test_only_renderer_neutral\","
            "\"allocations_after_destroy\":0,\"raster_calls\":0}");
        godot::UtilityFunctions::print(
            "[gdspatial-selection-trace] PASS transports=res,https "
            "positive=6 deferred=16 authority=cesium_native api=test_only");
        get_tree()->quit(0);
#endif
    }

protected:
    static void _bind_methods() {}

private:
    [[nodiscard]] bool create_and_mount_pack() {
        godot::Ref<godot::PCKPacker> packer;
        packer.instantiate();
        const godot::String pack_path = "res://selection-trace-fixture.pck";
        if (packer.is_null() || packer->pck_start(pack_path) != godot::OK) {
            fail("PCKPacker could not start the selection fixture pack");
            return false;
        }
        for (std::string_view relative : fixture_paths) {
            const std::string source = join_uri(source_root, relative);
            const godot::PackedByteArray bytes =
                godot::FileAccess::get_file_as_bytes(godot_string(source));
            if (bytes.is_empty() ||
                packer->add_file_from_buffer(
                    godot_string(join_uri(pck_root, relative)),
                    bytes) != godot::OK) {
                fail("source fixture missing or PCK insertion failed: " +
                     std::string(relative));
                return false;
            }
        }
        if (packer->flush() != godot::OK) {
            fail("PCKPacker could not flush the selection fixture pack");
            return false;
        }
        packer.unref();
        godot::ProjectSettings* settings = godot::ProjectSettings::get_singleton();
        if (settings == nullptr || !settings->load_resource_pack(pack_path, true)) {
            fail("ProjectSettings could not mount the selection fixture PCK");
            return false;
        }
        for (std::string_view relative : fixture_paths) {
            if (!godot::FileAccess::file_exists(
                    godot_string(join_uri(pck_root, relative)))) {
                fail("mounted selection PCK omitted: " + std::string(relative));
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] std::optional<std::vector<std::byte>> fetch(
        CesiumAsync::IAssetAccessor& accessor,
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& uri) {
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            accessor.get(async_system, uri, {}).wait();
        if (!request || request->response() == nullptr ||
            request->response()->statusCode() != 200 ||
            error_category(*request->response()) != "NONE") {
            fail("transport fetch failed: " + uri);
            return std::nullopt;
        }
        return response_bytes(*request->response());
    }

    [[nodiscard]] bool verify_transport_and_profile(
        CesiumAsync::IAssetAccessor& accessor,
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& root,
        std::string_view transport) {
        std::vector<std::vector<std::byte>> documents;
        documents.reserve(transported_json_paths.size());
        for (std::string_view relative : transported_json_paths) {
            std::optional<std::vector<std::byte>> bytes =
                fetch(accessor, async_system, join_uri(root, relative));
            if (!bytes) {
                return false;
            }
            documents.push_back(std::move(*bytes));
        }

        CoreTilesetProfileAdmission admission;
        for (std::size_t index = 0; index < 4; ++index) {
            if (admission.admit_document(documents[index]).result !=
                CoreTilesetProfileResult::profile_accepted) {
                fail(std::string(transport) + " positive profile admission failed");
                return false;
            }
        }
        const CoreTilesetProfileGraphReport external_graph = admission.admit_graph(
            "res://profile",
            "res://profile/positive-external-root.json",
            {
                {"res://profile/positive-external-root.json", documents[2]},
                {"res://profile/nested/positive-external-leaf.json", documents[3]},
            });
        if (external_graph.result != CoreTilesetProfileResult::profile_accepted ||
            external_graph.documents != 2 || external_graph.external_tilesets != 1 ||
            external_graph.maximum_external_depth != 1) {
            fail(std::string(transport) + " external graph admission failed");
            return false;
        }

        std::uint32_t deferred = 0;
        for (std::size_t index = 4; index < 7; ++index) {
            if (admission.admit_document(documents[index]).result ==
                CoreTilesetProfileResult::unsupported_profile) {
                ++deferred;
            }
        }
        for (std::string_view magic : {"i3dm", "pnts", "cmpt"}) {
            if (admission.classify_content_magic(ascii_bytes(magic)) ==
                CoreTilesetProfileResult::unsupported_profile) {
                ++deferred;
            }
        }
        if (admission.admit_runtime_features(true, 0) ==
            CoreTilesetProfileResult::unsupported_profile) {
            ++deferred;
        }
        if (admission.admit_runtime_features(false, 1) ==
            CoreTilesetProfileResult::unsupported_profile) {
            ++deferred;
        }
        if (deferred != 8 || documents[7].empty() || documents[8].empty()) {
            fail(std::string(transport) + " Deferred rejection trace drifted");
            return false;
        }
        return true;
    }

    [[nodiscard]] bool verify_transport_parity(
        CesiumAsync::IAssetAccessor& accessor,
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& pck,
        const std::string& https) {
        for (std::string_view relative : transported_json_paths) {
            const auto local = fetch(accessor, async_system, join_uri(pck, relative));
            const auto remote = fetch(accessor, async_system, join_uri(https, relative));
            if (!local || !remote || *local != *remote) {
                fail("PCK and HTTPS fixture bytes differ: " + std::string(relative));
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool run_selection(
        const std::shared_ptr<CesiumAsync::IAssetAccessor>& accessor,
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& root_uri,
        const std::vector<std::string>& expected,
        std::string_view scenario) {
        auto renderer =
            std::make_shared<SelectionTracePrepareRendererResources>();
        auto credit_system = std::make_shared<CesiumUtility::CreditSystem>();
        std::atomic<std::uint64_t> load_failures{0};

        Cesium3DTilesSelection::TilesetOptions options;
        options.ellipsoid = CesiumGeospatial::Ellipsoid::UNIT_SPHERE;
        options.maximumScreenSpaceError = 0.1;
        options.maximumSimultaneousTileLoads = 32;
        options.preloadAncestors = false;
        options.preloadSiblings = false;
        options.enableFrustumCulling = false;
        options.enableOcclusionCulling = false;
        options.enableFogCulling = false;
        options.enforceCulledScreenSpaceError = false;
        options.renderTilesUnderCamera = false;
        options.enableLodTransitionPeriod = false;
        options.loadErrorCallback = [&](const auto&) {
            load_failures.fetch_add(1, std::memory_order_relaxed);
        };

        Cesium3DTilesSelection::TilesetExternals externals{
            .pAssetAccessor = accessor,
            .pPrepareRendererResources = renderer,
            .asyncSystem = async_system,
            .pCreditSystem = credit_system,
        };
        auto tileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
            externals,
            root_uri,
            options);
        tileset->getRootTileAvailableEvent().waitInMainThread();
        if (tileset->getRootTile() == nullptr ||
            load_failures.load(std::memory_order_relaxed) != 0) {
            fail(std::string(scenario) + " root tileset failed to load");
            return false;
        }

        constexpr double pi = 3.14159265358979323846;
        const Cesium3DTilesSelection::ViewState view(
            glm::dvec3(0.0, 0.0, 500.0),
            glm::dvec3(0.0, 0.0, -1.0),
            glm::dvec3(0.0, 1.0, 0.0),
            glm::dvec2(1280.0, 720.0),
            pi / 3.0,
            pi / 3.0,
            CesiumGeospatial::Ellipsoid::UNIT_SPHERE);
        const Cesium3DTilesSelection::ViewUpdateResult& update =
            tileset->updateViewGroupOffline(
                tileset->getDefaultViewGroup(),
                {view});
        const std::vector<std::string> actual = selected_names(update);
        const bool selection_valid =
            actual == expected && update.tilesVisited > 0 &&
            update.workerThreadTileLoadQueueLength == 0 &&
            update.mainThreadTileLoadQueueLength == 0 &&
            update.tilesFadingOut.empty() &&
            load_failures.load(std::memory_order_relaxed) == 0 &&
            renderer->load_thread_calls.load(std::memory_order_relaxed) > 0 &&
            renderer->main_thread_calls.load(std::memory_order_relaxed) > 0 &&
            renderer->raster_calls.load(std::memory_order_relaxed) == 0;

        std::optional<CesiumAsync::SharedFuture<void>> destruction;
        destruction.emplace(tileset->getAsyncDestructionCompleteEvent());
        tileset.reset();
        destruction->waitInMainThread();
        destruction.reset();
        const bool drained =
            renderer->allocations.load(std::memory_order_relaxed) == 0;
        if (!selection_valid || !drained) {
            std::string detail = std::string(scenario) + " selected=";
            for (std::size_t index = 0; index < actual.size(); ++index) {
                if (index != 0) {
                    detail.push_back(',');
                }
                detail += actual[index];
            }
            detail += drained ? " allocations=0" : " allocations=nonzero";
            fail(detail);
            return false;
        }
        return true;
    }

    void fail(std::string message) {
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-selection-trace] FAIL ") +
            godot_string(message));
        get_tree()->quit(1);
    }
};

void initialize_selection_trace_smoke(godot::ModuleInitializationLevel level) {
    if (level == godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        godot::ClassDB::register_class<GodotSelectionTraceSmoke>();
    }
}

void uninitialize_selection_trace_smoke(godot::ModuleInitializationLevel) {}

} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT gdspatial_selection_trace_smoke_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(
        gdspatial::test::initialize_selection_trace_smoke);
    init_object.register_terminator(
        gdspatial::test::uninitialize_selection_trace_smoke);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
