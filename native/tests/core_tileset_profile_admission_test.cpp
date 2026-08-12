#include <gdspatial/core/core_tileset_profile_admission.h>
#include <gdspatial/core/spatial_resource_uri.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef GDSPATIAL_PROFILE_FIXTURE_ROOT
#error "GDSPATIAL_PROFILE_FIXTURE_ROOT must identify the frozen fixture directory"
#endif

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
            std::cerr << "[gdspatial-profile-admission] FAIL (" << failures_ << "/" << checks_
                      << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-profile-admission] PASS (" << checks_
                  << " checks; real Cesium reader, deterministic graph rejection)\n";
        return EXIT_SUCCESS;
    }

  private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] std::vector<std::byte> bytes_from_string(std::string_view text) {
    const auto *begin = reinterpret_cast<const std::byte *>(text.data());
    return std::vector<std::byte>(begin, begin + text.size());
}

[[nodiscard]] std::vector<std::byte> read_fixture(std::string_view relative) {
    std::filesystem::path path(GDSPATIAL_PROFILE_FIXTURE_ROOT);
    path /= std::filesystem::path(relative);
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return {};
    }
    std::vector<char> chars((std::istreambuf_iterator<char>(stream)),
                            std::istreambuf_iterator<char>());
    const auto *begin = reinterpret_cast<const std::byte *>(chars.data());
    return std::vector<std::byte>(begin, begin + chars.size());
}

[[nodiscard]] gdspatial::CoreTilesetProfileDocument
fixture_document(std::string uri, std::string_view relative_path) {
    return {std::move(uri), read_fixture(relative_path)};
}

[[nodiscard]] std::string minimal_tileset_json(std::string_view content_uri = "leaf.glb",
                                               bool add_child = false,
                                               std::string_view extra_root_property = {}) {
    std::string json =
        R"({"asset":{"version":"1.1"},"geometricError":100,"root":{"boundingVolume":{"sphere":[0,0,0,10]},"geometricError":10,"refine":"REPLACE")";
    if (!content_uri.empty()) {
        json += R"(,"content":{"uri":")";
        json += content_uri;
        json += R"("})";
    }
    if (!extra_root_property.empty()) {
        json += ',';
        json += extra_root_property;
    }
    if (add_child) {
        json +=
            R"(,"children":[{"boundingVolume":{"sphere":[0,0,0,5]},"geometricError":0,"content":{"uri":"child.glb"}}])";
    }
    json += "}}";
    return json;
}

[[nodiscard]] bool result_is(const gdspatial::CoreTilesetProfileDocumentReport &report,
                             gdspatial::CoreTilesetProfileResult expected) {
    return report.result == expected;
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const CoreTilesetProfileAdmission admission;
    const CoreTilesetProfileAdmissionContract &contract = core_tileset_profile_admission_contract();
    check.expect(contract.id == "gdspatial.core.tileset_profile_admission.internal.v1",
                 "admission contract identity is stable");
    check.expect(contract.profile_id == "core-tileset-profile-v1",
                 "admission binds the frozen profile");
    check.expect(contract.parser == "Cesium3DTilesReader::TilesetReader",
                 "the fixed Cesium reader is authoritative");
    check.expect(contract.max_tileset_json_bytes == 16ULL * 1024ULL * 1024ULL &&
                     contract.max_uri_bytes == 8192 && contract.max_json_depth == 64 &&
                     contract.max_json_nodes == 1'000'000 &&
                     contract.max_explicit_tiles == 1'000'000,
                 "JSON, URI, and explicit-tree limits are frozen");
    check.expect(contract.max_external_depth == 8 && contract.max_external_count == 256,
                 "external graph limits are frozen");
    check.expect(!contract.performs_resource_access,
                 "admission remains separate from resource access");

    SpatialResourceUriResolver resolver("res://profile/fixtures/./");
    check.expect(resolver.valid(), "declared res root canonicalizes");
    check.expect(resolver.declared_root_uri() == "res://profile/fixtures",
                 "declared root removes dot and empty segments");
    const auto nested = resolver.resolve_document_relative(
        "res://profile/fixtures/root/nested/tileset.json", "../content/模型.glb");
    check.expect(nested.accepted() &&
                     nested.canonical_uri == "res://profile/fixtures/root/content/模型.glb",
                 "raw UTF-8 relative content resolves canonically");
    const auto encoded_utf8 = resolver.resolve_document_relative(
        "res://profile/fixtures/root/tileset.json", "%E6%A8%A1%E5%9E%8B.glb");
    check.expect(encoded_utf8.accepted() &&
                     encoded_utf8.canonical_uri == "res://profile/fixtures/root/模型.glb",
                 "percent-encoded UTF-8 decodes exactly once");
    const auto encoded_escape = resolver.resolve_document_relative(
        "res://profile/fixtures/tileset.json", "%2e%2e/outside.glb");
    check.expect(encoded_escape.result == SpatialResourceUriResult::path_escape,
                 "percent-encoded parent escape is rejected");
    const auto double_encoded = resolver.resolve_document_relative(
        "res://profile/fixtures/tileset.json", "%252e%252e/literal.glb");
    check.expect(double_encoded.accepted() &&
                     double_encoded.canonical_uri.find("%252e%252e") != std::string::npos,
                 "percent normalization is not applied twice");
    check.expect(resolver.canonicalize_absolute(double_encoded.canonical_uri).canonical_uri ==
                     double_encoded.canonical_uri,
                 "canonical percent representation is idempotent");
    check.expect(
        resolver.resolve_document_relative("res://profile/fixtures/tileset.json", "%2foutside.glb")
                .result == SpatialResourceUriResult::invalid_character,
        "encoded path separator is rejected");
    check.expect(resolver.resolve_document_relative("res://profile/fixtures/tileset.json",
                                                    "file:///outside.glb")
                         .result == SpatialResourceUriResult::unsupported_scheme,
                 "file scheme is rejected");
    check.expect(
        resolver.resolve_document_relative("res://profile/fixtures/tileset.json", "C:/outside.glb")
                .result == SpatialResourceUriResult::absolute_local_path,
        "Windows absolute path is rejected");
    check.expect(
        resolver.resolve_document_relative("res://profile/fixtures/tileset.json", "/outside.glb")
                .result == SpatialResourceUriResult::absolute_local_path,
        "root-relative local path is rejected");
    check.expect(resolver.resolve_document_relative("res://profile/fixtures/tileset.json",
                                                    "nested\\outside.glb")
                         .result == SpatialResourceUriResult::invalid_character,
                 "backslash is rejected");
    check.expect(resolver.resolve_document_relative("res://profile/fixtures/tileset.json",
                                                    "leaf.glb?token=secret")
                         .result == SpatialResourceUriResult::query_or_fragment_not_allowed,
                 "local query is rejected");
    check.expect(
        resolver.resolve_document_relative("res://profile/fixtures/tileset.json", "leaf%zz.glb")
                .result == SpatialResourceUriResult::invalid_percent_encoding,
        "invalid percent encoding is rejected");
    const std::string control_uri("leaf\x01.glb", 9);
    check.expect(
        resolver.resolve_document_relative("res://profile/fixtures/tileset.json", control_uri)
                .result == SpatialResourceUriResult::invalid_character,
        "control character is rejected");
    const std::string oversized_uri(spatial_resource_uri_max_bytes + 1, 'a');
    check.expect(
        resolver.resolve_document_relative("res://profile/fixtures/tileset.json", oversized_uri)
                .result == SpatialResourceUriResult::uri_too_long,
        "URI byte limit is enforced");
    check.expect(resolver.canonicalize_absolute("res://profile/outside.glb").result ==
                     SpatialResourceUriResult::path_escape,
                 "absolute res URI cannot escape the declared root");
    check.expect(!SpatialResourceUriResolver("user://cache").valid(),
                 "non-res declared root is rejected");

    const auto replace_bytes = read_fixture("positive-explicit-replace.json");
    const auto replace = admission.admit_document(replace_bytes);
    check.expect(result_is(replace, CoreTilesetProfileResult::profile_accepted),
                 "explicit REPLACE fixture is admitted");
    check.expect(replace.explicit_tiles == 3 && replace.content_references.size() == 3,
                 "REPLACE fixture exposes three explicit tiles and references");
    check.expect(replace.json_nodes > 0, "REPLACE JSON node count is recorded");

    const auto add = admission.admit_document(read_fixture("positive-explicit-add.json"));
    check.expect(result_is(add, CoreTilesetProfileResult::profile_accepted),
                 "explicit ADD fixture is admitted");
    check.expect(add.explicit_tiles == 2 && add.content_references.size() == 2,
                 "ADD fixture exposes two explicit tiles and references");

    const auto external_root =
        admission.admit_document(read_fixture("positive-external-root.json"));
    const auto external_leaf =
        admission.admit_document(read_fixture("nested/positive-external-leaf.json"));
    check.expect(result_is(external_root, CoreTilesetProfileResult::profile_accepted) &&
                     result_is(external_leaf, CoreTilesetProfileResult::profile_accepted),
                 "both external tileset documents are admitted independently");

    check.expect(result_is(admission.admit_document(read_fixture("deferred-implicit-tiling.json")),
                           CoreTilesetProfileResult::unsupported_profile),
                 "implicit tiling is rejected deterministically");
    check.expect(
        result_is(admission.admit_document(read_fixture("deferred-multiple-contents.json")),
                  CoreTilesetProfileResult::unsupported_profile),
        "multiple contents are rejected deterministically");
    check.expect(
        result_is(admission.admit_document(read_fixture("deferred-structural-metadata.json")),
                  CoreTilesetProfileResult::unsupported_profile),
        "structural metadata is rejected deterministically");
    check.expect(result_is(admission.admit_document(read_fixture("rejected-asset-version.json")),
                           CoreTilesetProfileResult::unsupported_tileset_version),
                 "unsupported asset version has a stable result");

    std::vector<CoreTilesetProfileDocument> positive_external{
        fixture_document("res://profile/positive-external-root.json",
                         "positive-external-root.json"),
        fixture_document("res://profile/nested/positive-external-leaf.json",
                         "nested/positive-external-leaf.json")};
    const auto positive_graph = admission.admit_graph(
        "res://profile", "res://profile/positive-external-root.json", positive_external);
    check.expect(positive_graph.result == CoreTilesetProfileResult::profile_accepted,
                 "nested external tileset graph is admitted");
    check.expect(positive_graph.documents == 2 && positive_graph.external_tilesets == 1 &&
                     positive_graph.maximum_external_depth == 1 &&
                     positive_graph.feature_dispatch_references == 1 &&
                     positive_graph.explicit_tiles == 2,
                 "external graph trace records exact documents, depth, dispatch, and tiles");

    std::vector<CoreTilesetProfileDocument> cycle{
        fixture_document("res://profile/rejected-external-cycle-a.json",
                         "rejected-external-cycle-a.json"),
        fixture_document("res://profile/nested/rejected-external-cycle-b.json",
                         "nested/rejected-external-cycle-b.json")};
    const auto cycle_graph = admission.admit_graph(
        "res://profile", "res://profile/rejected-external-cycle-a.json", cycle);
    check.expect(cycle_graph.result == CoreTilesetProfileResult::invalid_tileset &&
                     cycle_graph.detail.find("cycle") != std::string::npos,
                 "external tileset cycle is rejected deterministically");

    const auto explicit_graph =
        admission.admit_graph("res://profile", "res://profile/replace.json",
                              {{"res://profile/replace.json", replace_bytes}});
    check.expect(explicit_graph.result == CoreTilesetProfileResult::profile_accepted &&
                     explicit_graph.feature_dispatch_references == 3 &&
                     explicit_graph.external_tilesets == 0,
                 "ordinary content remains feature dispatch rather than a second tree");

    const auto external_with_children = admission.admit_graph(
        "res://profile", "res://profile/a.json",
        {
            {"res://profile/a.json", bytes_from_string(minimal_tileset_json("b.json", true))},
            {"res://profile/b.json", bytes_from_string(minimal_tileset_json())},
        });
    check.expect(external_with_children.result == CoreTilesetProfileResult::invalid_tileset &&
                     external_with_children.detail.find("has children") != std::string::npos,
                 "external reference tile with children is rejected");

    const auto escape_graph = admission.admit_graph(
        "res://profile/root", "res://profile/root/a.json",
        {{"res://profile/root/a.json", bytes_from_string(minimal_tileset_json("../outside.glb"))}});
    check.expect(escape_graph.result == CoreTilesetProfileResult::invalid_tileset &&
                     escape_graph.rejected_uri == "../outside.glb",
                 "graph-relative dependency escape is rejected");

    const auto unreachable_graph = admission.admit_graph(
        "res://profile", "res://profile/a.json",
        {
            {"res://profile/a.json", bytes_from_string(minimal_tileset_json())},
            {"res://profile/unreachable.json", bytes_from_string(minimal_tileset_json())},
        });
    check.expect(unreachable_graph.result == CoreTilesetProfileResult::invalid_tileset &&
                     unreachable_graph.detail.find("unreachable") != std::string::npos,
                 "unreachable supplied external document is rejected");

    const auto duplicate_graph = admission.admit_graph(
        "res://profile", "res://profile/a.json",
        {
            {"res://profile/a.json", bytes_from_string(minimal_tileset_json())},
            {"res://profile/nested/../a.json", bytes_from_string(minimal_tileset_json())},
        });
    check.expect(duplicate_graph.result == CoreTilesetProfileResult::invalid_tileset &&
                     duplicate_graph.detail.find("duplicate") != std::string::npos,
                 "duplicate canonical document URI is rejected");

    std::vector<CoreTilesetProfileDocument> too_many_documents;
    too_many_documents.reserve(258);
    for (int index = 0; index < 258; ++index) {
        too_many_documents.push_back({"res://profile/" + std::to_string(index) + ".json", {}});
    }
    check.expect(
        admission.admit_graph("res://profile", "res://profile/0.json", too_many_documents).result ==
            CoreTilesetProfileResult::limit_exceeded,
        "external document count is rejected before parsing inputs");

    std::vector<CoreTilesetProfileDocument> deep_graph;
    for (int index = 0; index < 10; ++index) {
        const std::string next = index == 9 ? "leaf.glb" : std::to_string(index + 1) + ".json";
        deep_graph.push_back({"res://profile/" + std::to_string(index) + ".json",
                              bytes_from_string(minimal_tileset_json(next))});
    }
    const auto deep_graph_report =
        admission.admit_graph("res://profile", "res://profile/0.json", deep_graph);
    check.expect(deep_graph_report.result == CoreTilesetProfileResult::limit_exceeded &&
                     deep_graph_report.detail.find("depth") != std::string::npos,
                 "external depth greater than eight is rejected");

    check.expect(result_is(admission.admit_document({}), CoreTilesetProfileResult::invalid_tileset),
                 "empty JSON is rejected");
    check.expect(result_is(admission.admit_document(bytes_from_string("{not-json")),
                           CoreTilesetProfileResult::invalid_tileset),
                 "invalid JSON syntax is rejected");
    std::string deep_json(65, '[');
    deep_json += "0";
    deep_json.append(65, ']');
    check.expect(result_is(admission.admit_document(bytes_from_string(deep_json)),
                           CoreTilesetProfileResult::limit_exceeded),
                 "JSON depth is rejected before the Cesium object reader");
    std::string excessive_json_nodes;
    excessive_json_nodes.reserve(
        static_cast<std::size_t>(contract.max_json_nodes * 2 + 1));
    excessive_json_nodes.push_back('[');
    for (std::uint64_t node = 0; node < contract.max_json_nodes; ++node) {
        if (node != 0) {
            excessive_json_nodes.push_back(',');
        }
        excessive_json_nodes.push_back('0');
    }
    excessive_json_nodes.push_back(']');
    check.expect(result_is(admission.admit_document(bytes_from_string(excessive_json_nodes)),
                           CoreTilesetProfileResult::limit_exceeded),
                 "JSON node count greater than one million is rejected before materialization");
    std::vector<std::byte> oversized_json(
        static_cast<std::size_t>(contract.max_tileset_json_bytes + 1), std::byte{' '});
    check.expect(result_is(admission.admit_document(oversized_json),
                           CoreTilesetProfileResult::limit_exceeded),
                 "JSON byte limit is rejected before parsing");

    check.expect(result_is(admission.admit_document(bytes_from_string(
                               minimal_tileset_json("leaf.glb", false, R"("futureProperty":1)"))),
                           CoreTilesetProfileResult::unsupported_profile),
                 "unknown future tile property fails closed");
    check.expect(
        result_is(
            admission.admit_document(bytes_from_string(
                R"({"asset":{"version":"1.1"},"geometricError":1,"root":{"boundingVolume":{"sphere":[0,0,0,-1]},"geometricError":0,"refine":"REPLACE"}})")),
            CoreTilesetProfileResult::invalid_tileset),
        "negative bounding sphere radius is invalid");
    check.expect(
        result_is(
            admission.admit_document(bytes_from_string(
                R"({"asset":{"version":"1.1"},"geometricError":1,"root":{"boundingVolume":{"sphere":[0,0,0,1]},"geometricError":0}})")),
            CoreTilesetProfileResult::invalid_tileset),
        "missing root refinement is invalid");
    check.expect(result_is(admission.admit_document(
                               bytes_from_string(minimal_tileset_json("nested\\leaf.glb"))),
                           CoreTilesetProfileResult::invalid_tileset),
                 "backslash content URI is invalid before graph resolution");

    check.expect(admission.classify_content_magic(bytes_from_string("i3dm")) ==
                     CoreTilesetProfileResult::unsupported_profile,
                 "I3DM content magic is Deferred");
    check.expect(admission.classify_content_magic(bytes_from_string("pnts")) ==
                     CoreTilesetProfileResult::unsupported_profile,
                 "PNTS content magic is Deferred");
    check.expect(admission.classify_content_magic(bytes_from_string("cmpt")) ==
                     CoreTilesetProfileResult::unsupported_profile,
                 "CMPT content magic is Deferred");
    check.expect(admission.classify_content_magic(bytes_from_string("b3dm")) ==
                     CoreTilesetProfileResult::feature_dispatch_required,
                 "B3DM content reaches a feature adapter");
    check.expect(admission.classify_content_magic(bytes_from_string("glTF")) ==
                     CoreTilesetProfileResult::feature_dispatch_required,
                 "GLB content reaches a feature adapter");
    check.expect(admission.classify_content_magic(bytes_from_string("ply\n")) ==
                     CoreTilesetProfileResult::feature_dispatch_required,
                 "Gaussian PLY content reaches a feature adapter");
    check.expect(admission.admit_runtime_features(false, 0) ==
                     CoreTilesetProfileResult::profile_accepted,
                 "runtime profile with no Deferred feature is admitted");
    check.expect(admission.admit_runtime_features(true, 0) ==
                     CoreTilesetProfileResult::unsupported_profile,
                 "raster overlays fail closed");
    check.expect(admission.admit_runtime_features(false, 1) ==
                     CoreTilesetProfileResult::unsupported_profile,
                 "temporal LOD fading fails closed");

    check.expect(
        core_tileset_profile_result_name(CoreTilesetProfileResult::profile_accepted) ==
                "PROFILE_ACCEPTED" &&
            core_tileset_profile_result_name(CoreTilesetProfileResult::feature_dispatch_required) ==
                "FEATURE_DISPATCH_REQUIRED" &&
            core_tileset_profile_result_name(CoreTilesetProfileResult::missing_feature) ==
                "MISSING_FEATURE" &&
            core_tileset_profile_result_name(CoreTilesetProfileResult::unsupported_profile) ==
                "UNSUPPORTED_PROFILE" &&
            core_tileset_profile_result_name(
                CoreTilesetProfileResult::unsupported_tileset_version) ==
                "UNSUPPORTED_TILESET_VERSION" &&
            core_tileset_profile_result_name(CoreTilesetProfileResult::invalid_tileset) ==
                "INVALID_TILESET" &&
            core_tileset_profile_result_name(CoreTilesetProfileResult::limit_exceeded) ==
                "LIMIT_EXCEEDED",
        "all frozen profile result names are stable");

    return check.finish();
}
