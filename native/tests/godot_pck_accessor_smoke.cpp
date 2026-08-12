#include <gdspatial/core/core_tileset_profile_admission.h>
#include <gdspatial/core/godot_res_asset_accessor.h>
#include <gdspatial/core/spatial_asset_accessor_router.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumAsync/ITaskProcessor.h>

#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/pck_packer.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace gdspatial::test {
namespace {

constexpr std::string_view fixture_root = "res://gdspatial_pck_fixture";
constexpr std::string_view root_uri =
    "res://gdspatial_pck_fixture/root/tileset.json";
constexpr std::string_view nested_uri =
    "res://gdspatial_pck_fixture/nested/tileset.json";
constexpr std::string_view ply_uri =
    "res://gdspatial_pck_fixture/content/splat.ply";
constexpr std::string_view glb_uri =
    "res://gdspatial_pck_fixture/content/triangle.glb";

class ThreadTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
    void startTask(std::function<void()> task) override {
        std::thread(std::move(task)).detach();
    }
};

[[nodiscard]] godot::PackedByteArray packed_bytes(std::span<const std::byte> bytes) {
    godot::PackedByteArray result;
    result.resize(static_cast<std::int64_t>(bytes.size()));
    if (!bytes.empty()) {
        std::memcpy(result.ptrw(), bytes.data(), bytes.size());
    }
    return result;
}

[[nodiscard]] godot::PackedByteArray packed_string(std::string_view text) {
    return packed_bytes({
        reinterpret_cast<const std::byte*>(text.data()),
        text.size(),
    });
}

void append_u32(std::vector<std::byte>& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::byte>(value & 0xffU));
    bytes.push_back(static_cast<std::byte>((value >> 8U) & 0xffU));
    bytes.push_back(static_cast<std::byte>((value >> 16U) & 0xffU));
    bytes.push_back(static_cast<std::byte>((value >> 24U) & 0xffU));
}

[[nodiscard]] std::vector<std::byte> make_triangle_glb() {
    std::string json =
        R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":36}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"mode":4}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
    while (json.size() % 4 != 0) {
        json.push_back(' ');
    }

    const std::vector<float> positions{
        0.0F, 0.0F, 0.0F,
        1.0F, 0.0F, 0.0F,
        0.0F, 1.0F, 0.0F,
    };
    const std::uint32_t total_length =
        12U + 8U + static_cast<std::uint32_t>(json.size()) + 8U + 36U;
    std::vector<std::byte> bytes;
    bytes.reserve(total_length);
    append_u32(bytes, 0x46546c67U);
    append_u32(bytes, 2U);
    append_u32(bytes, total_length);
    append_u32(bytes, static_cast<std::uint32_t>(json.size()));
    append_u32(bytes, 0x4e4f534aU);
    bytes.insert(
        bytes.end(),
        reinterpret_cast<const std::byte*>(json.data()),
        reinterpret_cast<const std::byte*>(json.data() + json.size()));
    append_u32(bytes, 36U);
    append_u32(bytes, 0x004e4942U);
    for (float value : positions) {
        append_u32(bytes, std::bit_cast<std::uint32_t>(value));
    }
    return bytes;
}

[[nodiscard]] std::vector<std::byte> copy_response_bytes(
    const CesiumAsync::IAssetResponse& response) {
    const std::span<const std::byte> data = response.data();
    return {data.begin(), data.end()};
}

[[nodiscard]] bool starts_with(
    const CesiumAsync::IAssetResponse& response,
    std::string_view magic) {
    const std::span<const std::byte> data = response.data();
    return data.size() >= magic.size() &&
           std::memcmp(data.data(), magic.data(), magic.size()) == 0;
}

[[nodiscard]] std::string error_category(const CesiumAsync::IAssetResponse& response) {
    const auto it = response.headers().find("x-gdspatial-error-category");
    return it == response.headers().end() ? std::string() : it->second;
}

} // namespace

class GodotPckAccessorSmoke final : public godot::Node {
    GDCLASS(GodotPckAccessorSmoke, godot::Node)

public:
    void _ready() override {
        if (!create_and_mount_pack()) {
            return;
        }

        const GodotResAssetAccessorContract& contract =
            godot_res_asset_accessor_contract();
        if (contract.id != "gdspatial.core.godot_res_asset_accessor.internal.v1" ||
            contract.threat_model_id != "spatial-core-accessor-threat-model-v1" ||
            contract.scheme != "res" ||
            contract.read_api != "godot::FileAccess virtual filesystem" ||
            contract.max_uri_bytes != 8192 ||
            contract.max_single_content_bytes != 536870912 ||
            contract.max_range_bytes != 4194304 ||
            contract.max_process_inflight_raw_bytes != 1073741824 ||
            contract.os_path_fallback_allowed) {
            fail("res accessor contract drifted");
            return;
        }

        const auto task_processor = std::make_shared<ThreadTaskProcessor>();
        CesiumAsync::AsyncSystem async_system(task_processor);
        std::shared_ptr<CesiumAsync::IAssetAccessor> res_backend =
            make_godot_res_asset_accessor(fixture_root);
        if (!res_backend) {
            fail("res accessor factory returned null");
            return;
        }
        const auto router = std::make_shared<SpatialAssetAccessorRouter>(
            res_backend,
            nullptr);
        std::shared_ptr<CesiumAsync::IAssetAccessor> accessor = router;

        std::vector<std::shared_ptr<CesiumAsync::IAssetRequest>> successful;
        const auto fetch = [&](std::string_view uri,
                               const std::vector<CesiumAsync::IAssetAccessor::THeader>& headers = {})
            -> const CesiumAsync::IAssetResponse* {
            std::shared_ptr<CesiumAsync::IAssetRequest> request =
                accessor->get(async_system, std::string(uri), headers).wait();
            if (!request || request->method() != "GET" ||
                request->url() != uri || !request->headers().empty() ||
                request->response() == nullptr ||
                request->response()->statusCode() != 200 ||
                error_category(*request->response()) != "NONE") {
                return nullptr;
            }
            const CesiumAsync::IAssetResponse* response = request->response();
            successful.push_back(std::move(request));
            return response;
        };

        const CesiumAsync::IAssetResponse* root = fetch(
            root_uri,
            {{"Authorization", "Bearer GDSPATIAL_PCK_SMOKE_SECRET"}});
        const CesiumAsync::IAssetResponse* nested = fetch(nested_uri);
        const CesiumAsync::IAssetResponse* ply = fetch(ply_uri);
        const CesiumAsync::IAssetResponse* glb = fetch(glb_uri);
        if (root == nullptr || nested == nullptr || ply == nullptr || glb == nullptr ||
            root->contentType() != "application/json" ||
            nested->contentType() != "application/json" ||
            ply->contentType() != "application/octet-stream" ||
            glb->contentType() != "model/gltf-binary" ||
            !starts_with(*ply, "ply") || !starts_with(*glb, "glTF")) {
            fail("packed root, nested tileset, PLY, or GLB round trip failed");
            return;
        }

        const std::shared_ptr<SpatialAssetRangeAccessor> range_accessor =
            spatial_asset_range_accessor(accessor);
        if (!range_accessor) {
            fail("PCK router did not expose its bounded range extension");
            return;
        }
        std::shared_ptr<CesiumAsync::IAssetRequest> range_request =
            range_accessor
                ->get_range(
                    async_system,
                    std::string(ply_uri),
                    0,
                    3,
                    {{"X-Range-Test", "must-not-be-retained"}})
                .wait();
        if (!range_request || range_request->response() == nullptr ||
            range_request->response()->statusCode() != 206 ||
            range_request->response()->data().size() != 3 ||
            !starts_with(*range_request->response(), "ply") ||
            error_category(*range_request->response()) != "NONE") {
            fail("packed PLY bounded range did not round trip through FileAccess");
            return;
        }
        successful.push_back(std::move(range_request));

        CoreTilesetProfileAdmission admission;
        const CoreTilesetProfileGraphReport graph = admission.admit_graph(
            fixture_root,
            root_uri,
            {
                {std::string(root_uri), copy_response_bytes(*root)},
                {std::string(nested_uri), copy_response_bytes(*nested)},
            });
        if (graph.result != CoreTilesetProfileResult::profile_accepted ||
            graph.documents != 2 || graph.external_tilesets != 1 ||
            graph.feature_dispatch_references != 2 ||
            graph.maximum_external_depth != 1) {
            fail("packed tileset graph did not pass the frozen profile admission");
            return;
        }

        if (!expect_error(
                *res_backend,
                async_system,
                "res://gdspatial_pck_fixture/missing.glb",
                404,
                "GDSPATIAL_RES_NOT_FOUND") ||
            !expect_error(
                *res_backend,
                async_system,
                "res://gdspatial_pck_fixture/../outside.glb",
                403,
                "GDSPATIAL_RES_URI_PATH_ESCAPE") ||
            !expect_error(
                *res_backend,
                async_system,
                "C:/outside.glb",
                403,
                "GDSPATIAL_RES_URI_ABSOLUTE_LOCAL_PATH") ||
            !expect_error(
                *res_backend,
                async_system,
                "https://example.invalid/outside.glb",
                403,
                "GDSPATIAL_RES_URI_UNSUPPORTED_SCHEME")) {
            fail("unsafe or missing URI rejection changed");
            return;
        }

        std::shared_ptr<CesiumAsync::IAssetRequest> post =
            res_backend
                ->request(
                    async_system,
                    "POST",
                    std::string(root_uri),
                    {{"X-Api-Key", "GDSPATIAL_PCK_SMOKE_SECRET"}},
                    {})
                .wait();
        if (!post || post->response() == nullptr || post->response()->statusCode() != 405 ||
            error_category(*post->response()) != "GDSPATIAL_RES_METHOD_NOT_ALLOWED" ||
            !post->headers().empty()) {
            fail("non-GET local request was not rejected without retaining headers");
            return;
        }

        const GodotResAssetAccessorSnapshot held = godot_res_asset_accessor_snapshot();
        const SpatialAssetAccessorRouterSnapshot routed = router->snapshot();
        if (held.requests != 10 || held.successful_requests != 5 ||
            held.rejected_requests != 5 || held.inflight_raw_bytes == 0 ||
            held.peak_inflight_raw_bytes != held.inflight_raw_bytes ||
            held.stripped_request_headers != 3 ||
            held.range_requests != 1 ||
            held.successful_range_requests != 1 ||
            held.rejected_range_requests != 0 ||
            held.range_bytes_served != 3 || routed.requests != 5 ||
            routed.project_res_requests != 5 ||
            routed.remote_https_requests != 0 ||
            routed.missing_backend_requests != 0 ||
            routed.range_requests != 1 ||
            routed.rejected_range_requests != 0) {
            fail("process byte budget or redaction telemetry drifted");
            return;
        }
        successful.clear();
        const GodotResAssetAccessorSnapshot released =
            godot_res_asset_accessor_snapshot();
        if (released.inflight_raw_bytes != 0 ||
            released.bytes_served != held.bytes_served) {
            fail("response destruction did not release the process raw-byte budget");
            return;
        }

        godot::UtilityFunctions::print(
            "[gdspatial-pck-accessor] PASS pck=mounted documents=2 leaves=2 "
            "feature_dispatch=2 router=res os_fallback=0 secrets=redacted inflight=0");
        get_tree()->quit(0);
    }

protected:
    static void _bind_methods() {}

private:
    [[nodiscard]] bool create_and_mount_pack() {
        for (std::string_view uri : {root_uri, nested_uri, ply_uri, glb_uri}) {
            if (godot::FileAccess::file_exists(godot::String::utf8(uri.data()))) {
                fail("fixture unexpectedly exists outside the generated PCK");
                return false;
            }
        }

        const std::string root_json =
            R"({"asset":{"version":"1.1"},"geometricError":100,"root":{"boundingVolume":{"sphere":[0,0,0,100]},"geometricError":100,"refine":"REPLACE","content":{"uri":"../nested/tileset.json"}}})";
        const std::string nested_json =
            R"({"asset":{"version":"1.1"},"geometricError":10,"root":{"boundingVolume":{"sphere":[0,0,0,10]},"geometricError":10,"refine":"ADD","children":[{"boundingVolume":{"box":[0,0,0,1,0,0,0,1,0,0,0,1]},"geometricError":0,"content":{"uri":"../content/splat.ply"}},{"boundingVolume":{"sphere":[0,0,0,1]},"geometricError":0,"content":{"uri":"../content/triangle.glb"}}]}})";
        const std::string ply =
            "ply\nformat ascii 1.0\nelement vertex 1\nproperty float x\nproperty "
            "float y\nproperty float z\nend_header\n0 0 0\n";
        const std::vector<std::byte> glb = make_triangle_glb();

        godot::Ref<godot::PCKPacker> packer;
        packer.instantiate();
        const godot::String pack_path = "res://pck-fixture.pck";
        if (packer.is_null() || packer->pck_start(pack_path) != godot::OK ||
            packer->add_file_from_buffer(
                godot::String::utf8(root_uri.data()),
                packed_string(root_json)) != godot::OK ||
            packer->add_file_from_buffer(
                godot::String::utf8(nested_uri.data()),
                packed_string(nested_json)) != godot::OK ||
            packer->add_file_from_buffer(
                godot::String::utf8(ply_uri.data()),
                packed_string(ply)) != godot::OK ||
            packer->add_file_from_buffer(
                godot::String::utf8(glb_uri.data()),
                packed_bytes(glb)) != godot::OK ||
            packer->flush() != godot::OK) {
            fail("PCKPacker could not create the exported fixture pack");
            return false;
        }
        packer.unref();

        godot::ProjectSettings* settings = godot::ProjectSettings::get_singleton();
        if (settings == nullptr || !settings->load_resource_pack(pack_path, true)) {
            fail("ProjectSettings could not mount the generated fixture PCK");
            return false;
        }
        for (std::string_view uri : {root_uri, nested_uri, ply_uri, glb_uri}) {
            if (!godot::FileAccess::file_exists(godot::String::utf8(uri.data()))) {
                fail("mounted PCK does not expose every nested fixture dependency");
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool expect_error(
        CesiumAsync::IAssetAccessor& accessor,
        const CesiumAsync::AsyncSystem& async_system,
        std::string_view uri,
        std::uint16_t status,
        std::string_view category) {
        std::shared_ptr<CesiumAsync::IAssetRequest> request =
            accessor.get(async_system, std::string(uri), {}).wait();
        return request && request->response() != nullptr &&
               request->response()->statusCode() == status &&
               error_category(*request->response()) == category &&
               request->response()->data().empty();
    }

    void fail(std::string_view message) {
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-pck-accessor] FAIL ") +
            godot::String::utf8(message.data()));
        get_tree()->quit(1);
    }
};

void initialize_pck_accessor_smoke(godot::ModuleInitializationLevel level) {
    if (level == godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        godot::ClassDB::register_class<GodotPckAccessorSmoke>();
    }
}

void uninitialize_pck_accessor_smoke(godot::ModuleInitializationLevel) {}

} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT gdspatial_pck_accessor_smoke_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(gdspatial::test::initialize_pck_accessor_smoke);
    init_object.register_terminator(gdspatial::test::uninitialize_pck_accessor_smoke);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
