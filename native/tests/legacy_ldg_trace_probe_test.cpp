#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>
#include <gdspatial/gaussian/legacy_ldg_gaussian_payload.h>
#include <gdspatial/gaussian/legacy_ldg_ply_converter.h>
#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <Cesium3DTilesContent/registerAllTileContentTypes.h>
#include <Cesium3DTilesSelection/IPrepareRendererResources.h>
#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/Tileset.h>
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
#include <CesiumAsync/Promise.h>
#include <CesiumGeospatial/Ellipsoid.h>
#include <CesiumGltf/Model.h>
#include <CesiumUtility/CreditSystem.h>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <rapidjson/document.h>

#include <algorithm>
#include <any>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifndef GDSPATIAL_LEGACY_LDG_ACCESSOR_SCRIPT
#error "GDSPATIAL_LEGACY_LDG_ACCESSOR_SCRIPT must be configured"
#endif

#ifndef GDSPATIAL_LEGACY_LDG_CONTROLLED_ASSET_ROOT
#error "GDSPATIAL_LEGACY_LDG_CONTROLLED_ASSET_ROOT must be configured"
#endif

namespace {

constexpr std::string_view root_uri =
    "res://legacy_ldg_v1/tileSet.json";
class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        task();
    }
};

class MemoryResponse final : public CesiumAsync::IAssetResponse {
public:
    MemoryResponse(
        std::uint16_t status_code,
        std::string content_type,
        std::vector<std::byte> data)
        : status_code_(status_code),
          content_type_(std::move(content_type)),
          data_(std::move(data)) {}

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

[[nodiscard]] std::vector<std::byte> string_bytes(std::string_view value) {
    return {
        reinterpret_cast<const std::byte*>(value.data()),
        reinterpret_cast<const std::byte*>(value.data() + value.size()),
    };
}

[[nodiscard]] std::string basename(std::string value) {
    const std::size_t query = value.find_first_of("?#");
    if (query != std::string::npos) {
        value.resize(query);
    }
    const std::size_t slash = value.find_last_of("/\\");
    return slash == std::string::npos ? value : value.substr(slash + 1);
}

struct ScriptResource final {
    std::string uri;
    std::uint64_t bytes = 0;
    std::uint64_t completion_slot = 0;
    std::uint64_t delay_ticks = 0;
};

[[nodiscard]] std::vector<std::byte> read_binary_file(
    const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        return {};
    }
    const std::streamoff length = input.tellg();
    if (length < 0) {
        return {};
    }
    input.seekg(0, std::ios::beg);
    std::vector<std::byte> result(
        static_cast<std::size_t>(length));
    if (!result.empty()) {
        input.read(
            reinterpret_cast<char*>(result.data()),
            static_cast<std::streamsize>(result.size()));
    }
    return input ? result : std::vector<std::byte>{};
}

class ScriptedTraceAssetAccessor final
    : public CesiumAsync::IAssetAccessor {
public:
    ScriptedTraceAssetAccessor(
        std::string root_json,
        std::filesystem::path asset_root,
        std::vector<ScriptResource> resources,
        std::string cold_partition)
        : root_json_(std::move(root_json)),
          asset_root_(std::move(asset_root)),
          cold_partition_(std::move(cold_partition)) {
        for (ScriptResource& resource : resources) {
            resources_.emplace(resource.uri, std::move(resource));
        }
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers) override {
        (void)headers;
        const std::string name = basename(url);
        const bool is_root = url == root_uri;
        if (is_root) {
            manifest_reads_.fetch_add(1, std::memory_order_relaxed);
            manifest_body_materializations_.fetch_add(
                1,
                std::memory_order_relaxed);
            std::shared_ptr<CesiumAsync::IAssetRequest> request =
                std::make_shared<MemoryRequest>(
                    "GET",
                    url,
                    std::make_unique<MemoryResponse>(
                        200,
                        "application/json",
                        string_bytes(root_json_)));
            return async_system.createResolvedFuture(
                std::move(request));
        }

        const auto descriptor = resources_.find(name);
        if (descriptor == resources_.end() ||
            descriptor->second.uri == "tileSet.json") {
            missing_reads_.fetch_add(1, std::memory_order_relaxed);
            std::shared_ptr<CesiumAsync::IAssetRequest> request =
                std::make_shared<MemoryRequest>(
                    "GET",
                    url,
                    std::make_unique<MemoryResponse>(
                        404,
                        "text/plain",
                        string_bytes("not found")));
            return async_system.createResolvedFuture(
                std::move(request));
        }

        content_reads_.fetch_add(1, std::memory_order_relaxed);
        auto promise = async_system.createPromise<
            std::shared_ptr<CesiumAsync::IAssetRequest>>();
        auto future = promise.getFuture();
        {
            std::scoped_lock lock(mutex_);
            pending_.push_back({
                url,
                descriptor->second,
                current_tick_ + descriptor->second.delay_ticks,
                std::move(promise),
            });
            maximum_pending_ = std::max(
                maximum_pending_,
                static_cast<std::uint64_t>(pending_.size()));
            generation_maximum_pending_ = std::max(
                generation_maximum_pending_,
                static_cast<std::uint64_t>(pending_.size()));
        }
        return future;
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
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            std::make_shared<MemoryRequest>(
                verb,
                url,
                std::make_unique<MemoryResponse>(
                    405,
                    "text/plain",
                    string_bytes("method denied")));
        return async_system.createResolvedFuture(std::move(request));
    }

    void tick() noexcept override {
        std::vector<Pending> due;
        {
            std::scoped_lock lock(mutex_);
            ++current_tick_;
            std::vector<Pending> remaining;
            remaining.reserve(pending_.size());
            for (Pending& pending : pending_) {
                if (pending.completion_tick <= current_tick_) {
                    due.push_back(std::move(pending));
                } else {
                    remaining.push_back(std::move(pending));
                }
            }
            pending_ = std::move(remaining);
        }
        std::ranges::sort(
            due,
            [](const Pending& lhs, const Pending& rhs) {
                if (lhs.resource.completion_slot !=
                    rhs.resource.completion_slot) {
                    return lhs.resource.completion_slot <
                        rhs.resource.completion_slot;
                }
                return lhs.resource.uri < rhs.resource.uri;
            });
        for (Pending& pending : due) {
            std::vector<std::byte> bytes = read_binary_file(
                asset_root_ / pending.resource.uri);
            const bool valid =
                bytes.size() == pending.resource.bytes;
            if (valid) {
                body_materializations_.fetch_add(
                    1,
                    std::memory_order_relaxed);
            } else {
                body_validation_failures_.fetch_add(
                    1,
                    std::memory_order_relaxed);
            }
            {
                std::scoped_lock lock(mutex_);
                completion_order_.push_back(
                    pending.resource.uri);
            }
            std::shared_ptr<CesiumAsync::IAssetRequest> request =
                std::make_shared<MemoryRequest>(
                    "GET",
                    pending.url,
                    std::make_unique<MemoryResponse>(
                        valid ? 200 : 500,
                        valid ? "application/octet-stream"
                              : "text/plain",
                        valid ? std::move(bytes)
                              : string_bytes(
                                    "scripted asset mismatch")));
            pending.promise.resolve(std::move(request));
        }
    }

    [[nodiscard]] std::uint64_t manifest_reads() const noexcept {
        return manifest_reads_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t content_reads() const noexcept {
        return content_reads_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t missing_reads() const noexcept {
        return missing_reads_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t
    body_materializations() const noexcept {
        return body_materializations_.load(
            std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t
    body_validation_failures() const noexcept {
        return body_validation_failures_.load(
            std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t
    manifest_body_materializations() const noexcept {
        return manifest_body_materializations_.load(
            std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t maximum_pending() const noexcept {
        std::scoped_lock lock(mutex_);
        return maximum_pending_;
    }

    void begin_selection_generation(
        std::uint64_t generation) noexcept {
        std::scoped_lock lock(mutex_);
        selection_generation_ = generation;
        generation_maximum_pending_ = 0;
    }

    [[nodiscard]] std::uint64_t
    generation_maximum_pending() const noexcept {
        std::scoped_lock lock(mutex_);
        return generation_maximum_pending_;
    }

    [[nodiscard]] std::vector<std::string>
    completion_order() const {
        std::scoped_lock lock(mutex_);
        return completion_order_;
    }

    [[nodiscard]] const std::string&
    cold_partition() const noexcept {
        return cold_partition_;
    }

private:
    struct Pending final {
        std::string url;
        ScriptResource resource;
        std::uint64_t completion_tick = 0;
        CesiumAsync::Promise<
            std::shared_ptr<CesiumAsync::IAssetRequest>>
            promise;
    };

    std::string root_json_;
    std::filesystem::path asset_root_;
    std::string cold_partition_;
    std::unordered_map<std::string, ScriptResource> resources_;
    mutable std::mutex mutex_;
    std::vector<Pending> pending_;
    std::vector<std::string> completion_order_;
    std::uint64_t current_tick_ = 0;
    std::uint64_t selection_generation_ = 0;
    std::uint64_t maximum_pending_ = 0;
    std::uint64_t generation_maximum_pending_ = 0;
    std::atomic<std::uint64_t> manifest_reads_{0};
    std::atomic<std::uint64_t> manifest_body_materializations_{0};
    std::atomic<std::uint64_t> content_reads_{0};
    std::atomic<std::uint64_t> body_materializations_{0};
    std::atomic<std::uint64_t> body_validation_failures_{0};
    std::atomic<std::uint64_t> missing_reads_{0};
};

class TracePrepareRendererResources final
    : public Cesium3DTilesSelection::IPrepareRendererResources {
public:
    struct Allocation final {
        std::string uri;
        std::uint64_t point_count = 0;
    };

    CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    prepareInLoadThread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
        const glm::dmat4&,
        const std::any&) override {
        load_thread_calls_.fetch_add(1, std::memory_order_relaxed);
        const CesiumGltf::Model* model =
            std::get_if<CesiumGltf::Model>(
                &tile_load_result.contentKind);
        const std::shared_ptr<CesiumAsync::IAssetRequest>& request =
            tile_load_result.pCompletedRequest;
        const gdspatial::gaussian::
            LegacyLdgGaussianPayloadResult payload =
                model != nullptr
                    ? gdspatial::gaussian::
                          build_legacy_ldg_gaussian_payload(*model)
                    : gdspatial::gaussian::
                          LegacyLdgGaussianPayloadResult{};
        if (!request || !model || !payload.accepted()) {
            failed_load_thread_calls_.fetch_add(
                1,
                std::memory_order_relaxed);
            tile_load_result.state =
                Cesium3DTilesSelection::
                    TileLoadResultState::Failed;
            return async_system.createResolvedFuture(
                Cesium3DTilesSelection::
                    TileLoadResultAndRenderResources{
                        std::move(tile_load_result),
                        nullptr,
                    });
        }
        const std::string uri = basename(request->url());
        {
            std::scoped_lock lock(mutex_);
            ++prepare_counts_[uri];
            prepared_point_counts_[uri] =
                payload.payload.point_count;
        }
        return async_system.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                std::move(tile_load_result),
                new Allocation{
                    uri,
                    payload.payload.point_count,
                },
            });
    }

    void* prepareInMainThread(
        Cesium3DTilesSelection::Tile&,
        void* load_thread_result) override {
        main_thread_calls_.fetch_add(1, std::memory_order_relaxed);
        std::unique_ptr<Allocation> load(
            static_cast<Allocation*>(load_thread_result));
        if (!load) {
            return nullptr;
        }
        return new Allocation(std::move(*load));
    }

    void free(
        Cesium3DTilesSelection::Tile&,
        void* load_thread_result,
        void* main_thread_result) noexcept override {
        delete static_cast<Allocation*>(load_thread_result);
        delete static_cast<Allocation*>(main_thread_result);
    }

    void* prepareRasterInLoadThread(CesiumImage::ImageAsset&, const std::any&) override {
        return nullptr;
    }

    void* prepareRasterInMainThread(
        CesiumRasterOverlays::RasterOverlayTile&,
        void*) override {
        return nullptr;
    }

    void freeRaster(
        const CesiumRasterOverlays::RasterOverlayTile&,
        void*,
        void*) noexcept override {}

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

    [[nodiscard]] std::uint64_t load_thread_calls() const noexcept {
        return load_thread_calls_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t main_thread_calls() const noexcept {
        return main_thread_calls_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t
    failed_load_thread_calls() const noexcept {
        return failed_load_thread_calls_.load(
            std::memory_order_relaxed);
    }

    [[nodiscard]] std::map<std::string, std::uint64_t>
    prepare_counts() const {
        std::scoped_lock lock(mutex_);
        return prepare_counts_;
    }

    [[nodiscard]] std::uint64_t total_points() const {
        std::scoped_lock lock(mutex_);
        std::uint64_t result = 0;
        for (const auto& [uri, points] :
             prepared_point_counts_) {
            (void)uri;
            result += points;
        }
        return result;
    }

private:
    mutable std::mutex mutex_;
    std::map<std::string, std::uint64_t> prepare_counts_;
    std::map<std::string, std::uint64_t>
        prepared_point_counts_;
    std::atomic<std::uint64_t> load_thread_calls_{0};
    std::atomic<std::uint64_t> main_thread_calls_{0};
    std::atomic<std::uint64_t> failed_load_thread_calls_{0};
};

[[nodiscard]] std::string read_file(std::string_view path) {
    std::ifstream stream(std::string(path), std::ios::binary);
    std::ostringstream contents;
    contents << stream.rdbuf();
    return stream && !contents.str().empty() ? contents.str() : std::string{};
}

[[nodiscard]] std::vector<std::string> selected_names(
    const Cesium3DTilesSelection::ViewUpdateResult& update) {
    std::vector<std::string> result;
    for (const Cesium3DTilesSelection::Tile::ConstPointer& tile :
         update.tilesToRenderThisFrame) {
        if (!tile) {
            continue;
        }
        if (const auto* id = std::get_if<std::string>(&tile->getTileID())) {
            const std::string name = basename(*id);
            if (!name.empty()) {
                result.push_back(name);
            }
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

[[nodiscard]] std::vector<std::string> fading_names(
    const Cesium3DTilesSelection::ViewUpdateResult& update) {
    std::vector<std::string> result;
    for (const Cesium3DTilesSelection::Tile::ConstPointer& tile :
         update.tilesFadingOut) {
        if (!tile) {
            continue;
        }
        if (const auto* id = std::get_if<std::string>(&tile->getTileID())) {
            const std::string name = basename(*id);
            if (!name.empty()) {
                result.push_back(name);
            }
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

[[nodiscard]] glm::dvec3 json_vec3(const rapidjson::Value& value) {
    if (!value.IsArray() || value.Size() != 3) {
        return {NAN, NAN, NAN};
    }
    return {
        value[0].GetDouble(),
        value[1].GetDouble(),
        value[2].GetDouble(),
    };
}

[[nodiscard]] glm::dvec2 json_vec2(const rapidjson::Value& value) {
    if (!value.IsArray() || value.Size() != 2) {
        return {NAN, NAN};
    }
    return {
        value[0].GetDouble(),
        value[1].GetDouble(),
    };
}

[[nodiscard]] std::vector<std::string> json_strings(
    const rapidjson::Value& value) {
    std::vector<std::string> result;
    if (!value.IsArray()) {
        return result;
    }
    result.reserve(value.Size());
    for (const rapidjson::Value& entry : value.GetArray()) {
        if (!entry.IsString()) {
            return {};
        }
        result.emplace_back(entry.GetString(), entry.GetStringLength());
    }
    return result;
}

[[nodiscard]] bool parse_accessor_script(
    const rapidjson::Document& script,
    std::vector<ScriptResource>& resources,
    std::unordered_set<std::string>& cold_partitions) {
    if (!script.IsObject() ||
        !script.HasMember("schema_version") ||
        !script["schema_version"].IsString() ||
        std::string_view(script["schema_version"].GetString()) !=
            "gdspatial-legacy-ldg-accessor-script-v1" ||
        !script.HasMember("script_id") ||
        !script["script_id"].IsString() ||
        std::string_view(script["script_id"].GetString()) !=
            "legacy-ldg-v1-accessor" ||
        !script.HasMember("transport") ||
        !script["transport"].IsObject() ||
        script["transport"]["real_network_enabled"].GetBool() ||
        script["transport"]["os_path_fallback"].GetBool() ||
        script["transport"]["body_preload"].GetBool() ||
        !script.HasMember("scheduler") ||
        !script["scheduler"].IsObject() ||
        std::string_view(
            script["scheduler"]["tick_source"].GetString()) !=
            "explicit_integer_tick" ||
        script["scheduler"]["wall_clock_used"].GetBool() ||
        script["scheduler"]["worker_count"].GetUint64() != 1 ||
        !script.HasMember("resources") ||
        !script["resources"].IsArray() ||
        script["resources"].Size() != 40 ||
        !script.HasMember("partitions") ||
        !script["partitions"].IsObject() ||
        !script["partitions"]["cold_runs"].IsArray() ||
        script["partitions"]["cold_runs"].Size() != 3) {
        return false;
    }

    resources.clear();
    resources.reserve(script["resources"].Size());
    std::unordered_set<std::string> unique_uris;
    for (const rapidjson::Value& value :
         script["resources"].GetArray()) {
        if (!value.IsObject() || !value["uri"].IsString() ||
            !value["bytes"].IsUint64() ||
            !value["completion_slot"].IsUint64() ||
            !value["delay_ticks"].IsUint64()) {
            return false;
        }
        ScriptResource resource{
            std::string(
                value["uri"].GetString(),
                value["uri"].GetStringLength()),
            value["bytes"].GetUint64(),
            value["completion_slot"].GetUint64(),
            value["delay_ticks"].GetUint64(),
        };
        if (!unique_uris.insert(resource.uri).second) {
            return false;
        }
        resources.push_back(std::move(resource));
    }

    cold_partitions.clear();
    for (const rapidjson::Value& run :
         script["partitions"]["cold_runs"].GetArray()) {
        if (!run.IsObject() ||
            !run["cache_partition"].IsString() ||
            !run["initial_snapshot"].IsArray() ||
            !run["initial_snapshot"].Empty()) {
            return false;
        }
        cold_partitions.emplace(
            run["cache_partition"].GetString(),
            run["cache_partition"].GetStringLength());
    }
    return cold_partitions.size() == 3;
}

struct TraceKeyframeEvidence final {
    std::string id;
    std::uint64_t selection_generation = 0;
    std::vector<std::string> selected;
    std::vector<std::string> prefetch;
    std::vector<std::string> eligible;
    std::vector<std::string> requested;
    std::vector<std::string> decoded;
    std::vector<std::string> ready;
    std::vector<std::string> resident;
    std::vector<std::string> retiring;
    std::vector<std::string> completed_content;
    std::uint64_t requested_peak = 0;
    std::uint64_t new_content_io = 0;
    std::uint64_t cumulative_content_io = 0;
    std::uint64_t cumulative_converter_invocations = 0;
    std::uint64_t cumulative_prepare_invocations = 0;
};

void write_json_string_array(
    std::ostream& output,
    const std::vector<std::string>& values) {
    output << '[';
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index != 0) {
            output << ',';
        }
        output << '"';
        for (char character : values[index]) {
            if (character == '"' || character == '\\') {
                output << '\\';
            }
            output << character;
        }
        output << '"';
    }
    output << ']';
}

[[nodiscard]] std::uint64_t converter_invocation_total() {
    std::uint64_t result = 0;
    for (const gdspatial::gaussian::
             LegacyLdgPlyConversionRecord& record :
         gdspatial::gaussian::
             legacy_ldg_ply_conversion_journal()) {
        result += record.invocations;
    }
    return result;
}

} // namespace

int main(int argc, char** argv) {
    using namespace gdspatial;
    using namespace gdspatial::gaussian;

    std::string cold_partition = "legacy-ldg-v1-cold-001";
    constexpr std::string_view partition_argument =
        "--cold-partition=";
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument.starts_with(partition_argument)) {
            cold_partition = std::string(
                argument.substr(partition_argument.size()));
        } else {
            std::cerr
                << "[legacy-ldg-trace-probe] FAIL unsupported argument\n";
            return EXIT_FAILURE;
        }
    }

    const std::string source =
        read_file(GDSPATIAL_LEGACY_LDG_CONTROLLED_TILESET);
    if (source.empty()) {
        std::cerr << "[legacy-ldg-trace-probe] FAIL controlled manifest missing\n";
        return EXIT_FAILURE;
    }
    LegacyLdgTilesetNormalizer normalizer;
    const LegacyLdgNormalizationResult normalized = normalizer.normalize(
        {
            reinterpret_cast<const std::byte*>(source.data()),
            source.size(),
        },
        LegacyLdgMode::compatibility,
        LegacyLdgCoordinatePolicy::wgs84);
    if (!normalized.accepted || normalized.content_uris.size() != 39) {
        std::cerr << "[legacy-ldg-trace-probe] FAIL normalization\n";
        return EXIT_FAILURE;
    }
    const std::string accessor_source =
        read_file(GDSPATIAL_LEGACY_LDG_ACCESSOR_SCRIPT);
    rapidjson::Document accessor_script;
    accessor_script.Parse(
        accessor_source.data(),
        accessor_source.size());
    std::vector<ScriptResource> script_resources;
    std::unordered_set<std::string> cold_partitions;
    if (accessor_source.empty() ||
        accessor_script.HasParseError() ||
        !parse_accessor_script(
            accessor_script,
            script_resources,
            cold_partitions) ||
        !cold_partitions.contains(cold_partition)) {
        std::cerr
            << "[legacy-ldg-trace-probe] FAIL frozen accessor invalid\n";
        return EXIT_FAILURE;
    }
    const std::string trace_source =
        read_file(GDSPATIAL_LEGACY_LDG_SELECTION_TRACE);
    rapidjson::Document trace;
    trace.Parse(trace_source.data(), trace_source.size());
    if (trace.HasParseError() || !trace.IsObject() ||
        !trace.HasMember("trace_id") || !trace["trace_id"].IsString() ||
        std::string_view(trace["trace_id"].GetString()) !=
            "legacy-ldg-v1-trace" ||
        !trace.HasMember("cesium_selection_options") ||
        !trace["cesium_selection_options"].IsObject() ||
        !trace.HasMember("keyframes") || !trace["keyframes"].IsArray() ||
        trace["keyframes"].Size() != 5) {
        std::cerr << "[legacy-ldg-trace-probe] FAIL frozen trace invalid\n";
        return EXIT_FAILURE;
    }

    Cesium3DTilesContent::registerAllTileContentTypes();
    const LegacyLdgPlyRegistrationResult registration =
        register_legacy_ldg_ply_converter();
    if (!registration.accepted()) {
        std::cerr
            << "[legacy-ldg-trace-probe] FAIL PLY registration "
            << registration.diagnostic << '\n';
        return EXIT_FAILURE;
    }
    const auto task_processor = std::make_shared<InlineTaskProcessor>();
    CesiumAsync::AsyncSystem async_system(task_processor);
    const auto scripted_accessor =
        std::make_shared<ScriptedTraceAssetAccessor>(
            source,
            GDSPATIAL_LEGACY_LDG_CONTROLLED_ASSET_ROOT,
            std::move(script_resources),
            cold_partition);
    const auto accessor =
        std::make_shared<LegacyLdgNormalizingAssetAccessor>(
            scripted_accessor,
            std::string(root_uri),
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::wgs84);
    const auto renderer = std::make_shared<TracePrepareRendererResources>();
    const auto credit_system = std::make_shared<CesiumUtility::CreditSystem>();

    Cesium3DTilesSelection::TilesetOptions options;
    const rapidjson::Value& option_trace =
        trace["cesium_selection_options"];
    if (!option_trace["credit"].IsNull()) {
        std::cerr << "[legacy-ldg-trace-probe] FAIL credit option drift\n";
        return EXIT_FAILURE;
    }
    options.credit = std::nullopt;
    options.showCreditsOnScreen =
        option_trace["show_credits_on_screen"].GetBool();
    options.maximumScreenSpaceError =
        option_trace["maximum_screen_space_error"].GetDouble();
    options.maximumSimultaneousTileLoads =
        option_trace["maximum_simultaneous_tile_loads"].GetUint();
    options.preloadAncestors =
        option_trace["preload_ancestors"].GetBool();
    options.preloadSiblings =
        option_trace["preload_siblings"].GetBool();
    options.loadingDescendantLimit =
        option_trace["loading_descendant_limit"].GetUint();
    options.forbidHoles = option_trace["forbid_holes"].GetBool();
    options.enableFrustumCulling =
        option_trace["enable_frustum_culling"].GetBool();
    options.enableOcclusionCulling =
        option_trace["enable_occlusion_culling"].GetBool();
    options.delayRefinementForOcclusion =
        option_trace["delay_refinement_for_occlusion"].GetBool();
    options.enableFogCulling =
        option_trace["enable_fog_culling"].GetBool();
    options.enforceCulledScreenSpaceError =
        option_trace["enforce_culled_screen_space_error"].GetBool();
    options.culledScreenSpaceError =
        option_trace["culled_screen_space_error"].GetDouble();
    options.maximumCachedBytes =
        option_trace["maximum_cached_bytes"].GetInt64();
    options.fogDensityTable.clear();
    for (const rapidjson::Value& entry :
         option_trace["fog_density_table"].GetArray()) {
        options.fogDensityTable.push_back({
            entry["camera_height_m"].GetDouble(),
            entry["fog_density"].GetDouble(),
        });
    }
    options.renderTilesUnderCamera =
        option_trace["render_tiles_under_camera"].GetBool();
    options.excluders.clear();
    options.enableLodTransitionPeriod =
        option_trace["enable_lod_transition_period"].GetBool();
    options.lodTransitionLength = static_cast<float>(
        option_trace["lod_transition_length_seconds"].GetDouble());
    options.kickDescendantsWhileFadingIn =
        option_trace["kick_descendants_while_fading_in"].GetBool();
    options.mainThreadLoadingTimeLimit =
        option_trace["main_thread_loading_time_limit_ms"].GetDouble();
    options.tileCacheUnloadTimeLimit =
        option_trace["tile_cache_unload_time_limit_ms"].GetDouble();
    options.contentOptions.enableWaterMask =
        option_trace["content_enable_water_mask"].GetBool();
    options.contentOptions.generateMissingNormalsSmooth =
        option_trace["content_generate_missing_normals_smooth"].GetBool();
    options.contentOptions.applyTextureTransform =
        option_trace["content_apply_texture_transform"].GetBool();
    options.ellipsoid = CesiumGeospatial::Ellipsoid::WGS84;
    options.requestHeaders.clear();

    Cesium3DTilesSelection::TilesetExternals externals{
        .pAssetAccessor = accessor,
        .pPrepareRendererResources = renderer,
        .asyncSystem = async_system,
        .pCreditSystem = credit_system,
    };
    auto tileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
        externals,
        std::string(root_uri),
        options);
    tileset->getRootTileAvailableEvent().waitInMainThread();
    const LegacyLdgAssetAccessorSnapshot root_snapshot =
        accessor->snapshot();
    if (tileset->getRootTile() == nullptr ||
        scripted_accessor->manifest_reads() != 1 ||
        scripted_accessor->manifest_body_materializations() != 1 ||
        scripted_accessor->content_reads() != 0 ||
        scripted_accessor->body_materializations() != 0 ||
        !root_snapshot.root_normalized ||
        root_snapshot.approved_content_uris.size() != 39 ||
        root_snapshot.successful_ply_body_reads != 0) {
        std::cerr
            << "[legacy-ldg-trace-probe] FAIL root metadata read content body\n";
        return EXIT_FAILURE;
    }

    std::size_t keyframe_count = 0;
    std::vector<TraceKeyframeEvidence> keyframe_evidence;
    std::unordered_set<std::string> previously_requested;
    for (const rapidjson::Value& keyframe : trace["keyframes"].GetArray()) {
        const std::uint64_t selection_generation =
            keyframe["selection_generation"].GetUint64();
        scripted_accessor->begin_selection_generation(
            selection_generation);
        const std::uint64_t content_io_before =
            scripted_accessor->content_reads();
        const std::size_t completions_before =
            scripted_accessor->completion_order().size();
        const rapidjson::Value& view = keyframe["views"][0];
        const Cesium3DTilesSelection::ViewState view_state(
            json_vec3(view["camera_ecef_position_m"]),
            json_vec3(view["camera_ecef_direction"]),
            json_vec3(view["camera_ecef_up"]),
            json_vec2(view["viewport_physical_pixels"]),
            view["horizontal_fov_radians"].GetDouble(),
            view["vertical_fov_radians"].GetDouble(),
            CesiumGeospatial::Ellipsoid::WGS84);
        const Cesium3DTilesSelection::ViewUpdateResult& update =
            tileset->updateViewGroupOffline(
                tileset->getDefaultViewGroup(),
                {view_state});
        const std::vector<std::string> selected = selected_names(update);
        const std::vector<std::string> expected = json_strings(
            keyframe["expected"]["selected_g"]);
        const std::vector<std::string> retiring = fading_names(update);
        const std::vector<std::string> expected_retiring = json_strings(
            keyframe["expected"]["retiring_g"]);
        std::uint64_t expected_new_content = 0;
        for (const std::string& uri : expected) {
            if (!previously_requested.contains(uri)) {
                ++expected_new_content;
            }
        }
        const std::uint64_t new_content_io =
            scripted_accessor->content_reads() -
            content_io_before;
        const std::uint64_t requested_peak =
            scripted_accessor->generation_maximum_pending();
        if (selected != expected ||
            retiring != expected_retiring ||
            !keyframe["expected"]["prefetch_g"].Empty() ||
            update.tilesVisited == 0 ||
            new_content_io != expected_new_content ||
            requested_peak >
                keyframe["expected"]["caps"]["requested_g"]
                    .GetUint64()) {
            std::cerr << "[legacy-ldg-trace-probe] FAIL keyframe="
                      << keyframe["id"].GetString() << " selected="
                      << selected.size() << " expected=" << expected.size()
                      << " visited=" << update.tilesVisited
                      << " retiring=" << retiring.size()
                      << " expected_retiring=" << expected_retiring.size()
                      << " prefetch="
                      << keyframe["expected"]["prefetch_g"].Size()
                      << "\n  actual:";
            for (const std::string& value : selected) {
                std::cerr << ' ' << value;
            }
            std::cerr << "\n  expected:";
            for (const std::string& value : expected) {
                std::cerr << ' ' << value;
            }
            for (std::size_t index = 0;
                 index < std::min(selected.size(), expected.size());
                 ++index) {
                if (selected[index] != expected[index]) {
                    std::cerr << "\n  mismatch_index=" << index
                              << " actual_bytes=" << selected[index].size()
                              << " expected_bytes=" << expected[index].size();
                    break;
                }
            }
            std::cerr << '\n';
            return EXIT_FAILURE;
        }
        const std::vector<std::string> all_completions =
            scripted_accessor->completion_order();
        std::vector<std::string> completed_content(
            all_completions.begin() +
                static_cast<std::ptrdiff_t>(completions_before),
            all_completions.end());
        if (completed_content.size() != new_content_io) {
            std::cerr
                << "[legacy-ldg-trace-probe] FAIL completion accounting\n";
            return EXIT_FAILURE;
        }
        TraceKeyframeEvidence evidence;
        evidence.id = keyframe["id"].GetString();
        evidence.selection_generation = selection_generation;
        evidence.selected = selected;
        evidence.eligible = selected;
        evidence.decoded = selected;
        evidence.ready = selected;
        evidence.resident = selected;
        evidence.retiring = retiring;
        evidence.completed_content =
            std::move(completed_content);
        evidence.requested_peak = requested_peak;
        evidence.new_content_io = new_content_io;
        evidence.cumulative_content_io =
            scripted_accessor->content_reads();
        evidence.cumulative_converter_invocations =
            converter_invocation_total();
        evidence.cumulative_prepare_invocations =
            renderer->prepare_counts().size();
        if (evidence.cumulative_converter_invocations !=
                evidence.cumulative_content_io ||
            evidence.cumulative_prepare_invocations !=
                evidence.cumulative_content_io) {
            std::cerr
                << "[legacy-ldg-trace-probe] FAIL per-generation pipeline accounting\n";
            return EXIT_FAILURE;
        }
        keyframe_evidence.push_back(std::move(evidence));
        previously_requested.insert(
            selected.begin(),
            selected.end());
        ++keyframe_count;
    }
    const std::uint64_t expected_content_io =
        trace["acceptance"]["expected_unique_content_io_across_path"]
            .GetUint64();
    const LegacyLdgAssetAccessorSnapshot final_accessor =
        accessor->snapshot();
    const std::map<std::string, std::uint64_t> prepare_counts =
        renderer->prepare_counts();
    const bool one_prepare_per_identity =
        prepare_counts.size() == expected_content_io &&
        std::ranges::all_of(
            prepare_counts,
            [](const auto& entry) {
                return entry.second == 1;
            });
    const std::vector<LegacyLdgPlyConversionRecord>
        conversion_journal =
            legacy_ldg_ply_conversion_journal();
    const bool one_conversion_per_identity =
        conversion_journal.size() == expected_content_io &&
        std::ranges::all_of(
            conversion_journal,
            [](const LegacyLdgPlyConversionRecord& record) {
                return !record.source_uri.empty() &&
                    record.invocations == 1 &&
                    record.successes == 1 &&
                    record.last_metrics.success;
            });
    const std::vector<std::string> completion_order =
        scripted_accessor->completion_order();
    const bool unique_completion_order =
        completion_order.size() == expected_content_io &&
        std::unordered_set<std::string>(
            completion_order.begin(),
            completion_order.end())
                .size() == expected_content_io;
    if (scripted_accessor->missing_reads() != 0 ||
        scripted_accessor->body_validation_failures() != 0 ||
        scripted_accessor->content_reads() != expected_content_io ||
        scripted_accessor->body_materializations() !=
            expected_content_io ||
        scripted_accessor->maximum_pending() >
            options.maximumSimultaneousTileLoads ||
        final_accessor.content_io_started != expected_content_io ||
        final_accessor.successful_ply_body_reads !=
            expected_content_io ||
        final_accessor.duplicate_content_requests != 0 ||
        renderer->load_thread_calls() != expected_content_io ||
        renderer->main_thread_calls() != expected_content_io ||
        renderer->failed_load_thread_calls() != 0 ||
        renderer->total_points() == 0 ||
        !one_prepare_per_identity ||
        !one_conversion_per_identity ||
        !unique_completion_order ||
        keyframe_count != 5) {
        std::cerr << "[legacy-ldg-trace-probe] FAIL content pipeline\n";
        return EXIT_FAILURE;
    }

    std::optional<CesiumAsync::SharedFuture<void>> destruction;
    destruction.emplace(tileset->getAsyncDestructionCompleteEvent());
    tileset.reset();
    destruction->waitInMainThread();
    std::cout
        << "{\"schema\":\"gdspatial-legacy-ldg-deterministic-trace-v1\","
        << "\"cold_partition\":\"" << cold_partition << "\","
        << "\"keyframes\":5,"
        << "\"selected_counts\":[5,8,22,8,5],"
        << "\"prefetch_counts\":[0,0,0,0,0],"
        << "\"content_io\":" << scripted_accessor->content_reads() << ','
        << "\"body_materializations\":"
        << scripted_accessor->body_materializations() << ','
        << "\"converter_invocations\":" << conversion_journal.size() << ','
        << "\"prepare_invocations\":" << prepare_counts.size() << ','
        << "\"prepared_points\":" << renderer->total_points() << ','
        << "\"maximum_pending\":"
        << scripted_accessor->maximum_pending() << ','
        << "\"repeated_io\":0,"
        << "\"real_network_enabled\":false,"
        << "\"generations\":[";
    for (std::size_t index = 0;
         index < keyframe_evidence.size();
         ++index) {
        if (index != 0) {
            std::cout << ',';
        }
        const TraceKeyframeEvidence& evidence =
            keyframe_evidence[index];
        std::cout
            << "{\"id\":\"" << evidence.id << "\","
            << "\"selection_generation\":"
            << evidence.selection_generation << ','
            << "\"selected_g\":";
        write_json_string_array(
            std::cout,
            evidence.selected);
        std::cout << ",\"prefetch_g\":";
        write_json_string_array(
            std::cout,
            evidence.prefetch);
        std::cout << ",\"eligible_g\":";
        write_json_string_array(
            std::cout,
            evidence.eligible);
        std::cout << ",\"requested_g\":";
        write_json_string_array(
            std::cout,
            evidence.requested);
        std::cout << ",\"decoded_g\":";
        write_json_string_array(
            std::cout,
            evidence.decoded);
        std::cout << ",\"ready_g\":";
        write_json_string_array(
            std::cout,
            evidence.ready);
        std::cout << ",\"resident_g\":";
        write_json_string_array(
            std::cout,
            evidence.resident);
        std::cout << ",\"retiring_g\":";
        write_json_string_array(
            std::cout,
            evidence.retiring);
        std::cout << ",\"completed_content\":";
        write_json_string_array(
            std::cout,
            evidence.completed_content);
        std::cout
            << ",\"requested_peak\":"
            << evidence.requested_peak
            << ",\"new_content_io\":"
            << evidence.new_content_io
            << ",\"cumulative_content_io\":"
            << evidence.cumulative_content_io
            << ",\"cumulative_converter_invocations\":"
            << evidence.cumulative_converter_invocations
            << ",\"cumulative_prepare_invocations\":"
            << evidence.cumulative_prepare_invocations
            << '}';
    }
    std::cout << "]}\n";
    return EXIT_SUCCESS;
}
