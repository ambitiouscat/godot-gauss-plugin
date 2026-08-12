#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <rapidjson/document.h>
#include <rapidjson/pointer.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef GDSPATIAL_LEGACY_LDG_PROFILE_FIXTURE_ROOT
#error "GDSPATIAL_LEGACY_LDG_PROFILE_FIXTURE_ROOT is required"
#endif

namespace {

using JsonAllocator = rapidjson::Document::AllocatorType;
using JsonValue = rapidjson::Value;
using gdspatial::gaussian::LegacyLdgCoordinatePolicy;
using gdspatial::gaussian::LegacyLdgMode;
using gdspatial::gaussian::LegacyLdgNormalizationResult;
using gdspatial::gaussian::LegacyLdgTilesetNormalizer;

const std::filesystem::path fixture_root =
    GDSPATIAL_LEGACY_LDG_PROFILE_FIXTURE_ROOT;

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "[legacy-ldg-profile-abuse] FAIL " << message << '\n';
    std::exit(1);
}

void require(bool condition, std::string_view message) {
    if (!condition) {
        fail(message);
    }
}

[[nodiscard]] std::string read_text(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    require(stream.good(), "cannot open profile fixture");
    return {
        std::istreambuf_iterator<char>(stream),
        std::istreambuf_iterator<char>(),
    };
}

[[nodiscard]] rapidjson::Document parse(std::string_view json) {
    rapidjson::Document document;
    document.Parse(json.data(), json.size());
    require(!document.HasParseError(), "fixture JSON does not parse");
    return document;
}

[[nodiscard]] std::string serialize(const rapidjson::Document& document) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    document.Accept(writer);
    return {buffer.GetString(), buffer.GetSize()};
}

[[nodiscard]] std::span<const std::byte> bytes(std::string_view value) {
    return {
        reinterpret_cast<const std::byte*>(value.data()),
        value.size(),
    };
}

[[nodiscard]] bool contains(
    const std::vector<std::string>& values,
    std::string_view expected) {
    return std::find(values.begin(), values.end(), expected) != values.end();
}

void require_rejected(
    const LegacyLdgNormalizationResult& result,
    std::string_view expected,
    std::string_view label) {
    require(!result.accepted, std::string(label) + " was accepted");
    require(
        contains(result.diagnostics, expected),
        std::string(label) + " emitted the wrong diagnostic");
    require(
        result.stats.content_body_reads == 0 &&
            result.stats.converter_invocations == 0,
        std::string(label) + " touched content before rejection");
    require(
        result.provenance.source_format == "legacy_ldg" &&
            result.provenance.source_profile ==
                "legacy-ldg-manifest-v1" &&
            result.provenance.normalizer_profile ==
                "legacy-ldg-normalizer-v1" &&
            result.provenance.bridge_profile ==
                "legacy-ldg-ply-bridge-v1" &&
            result.provenance.source_hash_status == "computed",
        std::string(label) + " lost rejection provenance");
}

JsonValue json_string(std::string_view text, JsonAllocator& allocator) {
    JsonValue result;
    result.SetString(
        text.data(),
        static_cast<rapidjson::SizeType>(text.size()),
        allocator);
    return result;
}

JsonValue identity(JsonAllocator& allocator) {
    JsonValue result(rapidjson::kArrayType);
    constexpr std::array<double, 16> values{
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    for (double value : values) {
        result.PushBack(value, allocator);
    }
    return result;
}

JsonValue minimal_content_node(
    std::size_t index,
    bool include_children,
    JsonAllocator& allocator) {
    JsonValue volume(rapidjson::kObjectType);
    JsonValue sphere(rapidjson::kArrayType);
    sphere.PushBack(0.0, allocator);
    sphere.PushBack(0.0, allocator);
    sphere.PushBack(0.0, allocator);
    sphere.PushBack(1.0, allocator);
    volume.AddMember("sphere", std::move(sphere), allocator);

    JsonValue content(rapidjson::kObjectType);
    content.AddMember(
        "uri",
        json_string("n" + std::to_string(index) + ".ply", allocator),
        allocator);

    JsonValue node(rapidjson::kObjectType);
    node.AddMember("boundingVolume", std::move(volume), allocator);
    if (include_children) {
        node.AddMember(
            "children",
            JsonValue(rapidjson::kArrayType),
            allocator);
    }
    node.AddMember("content", std::move(content), allocator);
    node.AddMember("geometricError", 0.0, allocator);
    node.AddMember(
        "refine",
        json_string("REPLACE", allocator),
        allocator);
    node.AddMember("transform", identity(allocator), allocator);
    return node;
}

void apply_mutation(
    rapidjson::Document& document,
    const JsonValue& mutation) {
    require(
        mutation.IsObject() && mutation.HasMember("op") &&
            mutation["op"].IsString(),
        "malicious mutation descriptor is invalid");
    const std::string_view operation(
        mutation["op"].GetString(),
        mutation["op"].GetStringLength());
    if (operation == "none") {
        return;
    }
    require(
        mutation.HasMember("path") && mutation["path"].IsString(),
        "mutation path is missing");
    const rapidjson::Pointer destination(mutation["path"].GetString());
    JsonAllocator& allocator = document.GetAllocator();
    if (operation == "remove") {
        require(destination.Erase(document), "mutation remove failed");
        return;
    }
    if (operation == "copy") {
        require(
            mutation.HasMember("from") && mutation["from"].IsString(),
            "mutation copy source is missing");
        const rapidjson::Pointer source(mutation["from"].GetString());
        const JsonValue* source_value = source.Get(document);
        require(source_value != nullptr, "mutation copy source was not found");
        JsonValue copy;
        copy.CopyFrom(*source_value, allocator);
        destination.Set(document, std::move(copy), allocator);
        return;
    }
    require(
        (operation == "replace" || operation == "add") &&
            mutation.HasMember("value"),
        "unsupported malicious mutation");
    JsonValue copy;
    copy.CopyFrom(mutation["value"], allocator);
    destination.Set(document, std::move(copy), allocator);
}

void apply_generator(
    rapidjson::Document& document,
    const JsonValue& generator) {
    require(
        generator.IsObject() && generator.HasMember("kind") &&
            generator["kind"].IsString(),
        "malicious generator descriptor is invalid");
    const std::string_view kind(
        generator["kind"].GetString(),
        generator["kind"].GetStringLength());
    JsonAllocator& allocator = document.GetAllocator();
    JsonValue& root = document["root"];

    if (kind == "child_chain") {
        const std::size_t depth =
            static_cast<std::size_t>(generator["depth"].GetUint64());
        JsonValue child = minimal_content_node(depth, false, allocator);
        for (std::size_t current = depth; current-- > 1;) {
            JsonValue parent =
                minimal_content_node(current, true, allocator);
            parent["children"].PushBack(std::move(child), allocator);
            child = std::move(parent);
        }
        root["children"].SetArray();
        root["children"].PushBack(std::move(child), allocator);
        return;
    }

    if (kind == "flat_children") {
        const std::size_t node_count =
            static_cast<std::size_t>(generator["nodes"].GetUint64());
        require(node_count >= 2, "flat node generator count is invalid");
        root["children"].SetArray();
        root["children"].Reserve(
            static_cast<rapidjson::SizeType>(node_count - 1),
            allocator);
        for (std::size_t index = 0; index < node_count - 1; ++index) {
            root["children"].PushBack(
                minimal_content_node(index, false, allocator),
                allocator);
        }
        return;
    }

    if (kind == "uri_ascii_bytes") {
        const std::size_t byte_count =
            static_cast<std::size_t>(generator["bytes"].GetUint64());
        require(byte_count >= 4, "URI byte generator count is invalid");
        std::string uri(byte_count - 4, 'a');
        uri += ".ply";
        root["children"][0]["content"]["uri"].SetString(
            uri.data(),
            static_cast<rapidjson::SizeType>(uri.size()),
            allocator);
        return;
    }

    if (kind == "flat_unique_content_uris") {
        const std::size_t count =
            static_cast<std::size_t>(generator["count"].GetUint64());
        require(count == 40, "URI count fixture drifted");
        root["children"].PushBack(
            minimal_content_node(39, false, allocator),
            allocator);
        return;
    }

    fail("unknown malicious generator kind");
}

[[nodiscard]] std::string build_case_json(
    const JsonValue& test_case,
    std::string_view positive_json) {
    if (test_case.HasMember("raw_document")) {
        return read_text(
            fixture_root / test_case["raw_document"].GetString());
    }
    rapidjson::Document document = parse(positive_json);
    if (test_case.HasMember("mutation")) {
        apply_mutation(document, test_case["mutation"]);
    } else if (test_case.HasMember("generator")) {
        apply_generator(document, test_case["generator"]);
    } else {
        fail("malicious case has no input descriptor");
    }
    return serialize(document);
}

} // namespace

int main() {
    const std::string positive_json =
        read_text(fixture_root / "positive-locked-mini.json");
    const std::string cases_json =
        read_text(fixture_root / "malicious-cases.json");
    const rapidjson::Document cases = parse(cases_json);
    require(
        cases.IsObject() && cases.HasMember("cases") &&
            cases["cases"].IsArray(),
        "malicious case manifest is invalid");
    require(cases["cases"].Size() == 20, "malicious case count is not 20");

    LegacyLdgTilesetNormalizer normalizer;
    std::size_t passed = 0;
    for (const JsonValue& test_case : cases["cases"].GetArray()) {
        require(
            test_case.IsObject() && test_case.HasMember("id") &&
                test_case["id"].IsString() &&
                test_case.HasMember("expected") &&
                test_case["expected"].IsArray(),
            "malicious case entry is invalid");
        const std::string id = test_case["id"].GetString();
        const std::string input = build_case_json(test_case, positive_json);
        const LegacyLdgMode mode =
            test_case.HasMember("mode") &&
                std::string_view(test_case["mode"].GetString()) == "strict"
            ? LegacyLdgMode::strict
            : LegacyLdgMode::compatibility;
        const LegacyLdgNormalizationResult result = normalizer.normalize(
            bytes(input),
            mode,
            LegacyLdgCoordinatePolicy::wgs84);
        require(!result.accepted, id + " was unexpectedly accepted");
        require(
            result.stats.content_body_reads == 0 &&
                result.stats.converter_invocations == 0,
            id + " touched content before rejection");
        require(
            result.provenance.source_format == "legacy_ldg" &&
                result.provenance.source_profile ==
                    "legacy-ldg-manifest-v1" &&
                result.provenance.source_hash_status == "computed",
            id + " lost rejection provenance");
        for (const JsonValue& expected : test_case["expected"].GetArray()) {
            require(
                expected.IsString() &&
                    contains(result.diagnostics, expected.GetString()),
                id + " did not emit its frozen diagnostic");
        }
        ++passed;
    }

    rapidjson::Document root_box = parse(positive_json);
    root_box["root"]["boundingVolume"].CopyFrom(
        root_box["root"]["children"][0]["boundingVolume"],
        root_box.GetAllocator());
    const std::string root_box_json = serialize(root_box);
    require_rejected(
        normalizer.normalize(
            bytes(root_box_json),
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::wgs84),
        "GDGS_LDG_INVALID_BOUNDING_VOLUME",
        "non-sphere root");

    rapidjson::Document reversed_bounds = parse(positive_json);
    reversed_bounds["root"]["bounds"][0].SetDouble(17.0);
    const std::string reversed_bounds_json = serialize(reversed_bounds);
    require_rejected(
        normalizer.normalize(
            bytes(reversed_bounds_json),
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::wgs84),
        "GDGS_LDG_INVALID_BOUNDS",
        "reversed private bounds");

    rapidjson::Document nul_uri = parse(positive_json);
    constexpr std::array<char, 8> embedded_nul_uri{
        'b', 'a', 'd', '\0', '.', 'p', 'l', 'y',
    };
    nul_uri["root"]["children"][0]["content"]["uri"].SetString(
        embedded_nul_uri.data(),
        static_cast<rapidjson::SizeType>(embedded_nul_uri.size()),
        nul_uri.GetAllocator());
    const std::string nul_uri_json = serialize(nul_uri);
    require_rejected(
        normalizer.normalize(
            bytes(nul_uri_json),
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::wgs84),
        "GDGS_LDG_UNSAFE_CONTENT_URI",
        "embedded-NUL URI");

    std::string oversized(
        normalizer.limits().maximum_json_bytes + 1,
        ' ');
    const LegacyLdgNormalizationResult oversized_result =
        normalizer.normalize(
            bytes(oversized),
            LegacyLdgMode::compatibility,
            LegacyLdgCoordinatePolicy::wgs84);
    require(
        !oversized_result.accepted &&
            oversized_result.primary_diagnostic ==
                "GDGS_LDG_LIMIT_JSON_BYTES",
        "JSON byte limit did not fail before parsing");

    std::cout << "[legacy-ldg-profile-abuse] PASS frozen_cases=" << passed
              << " hardening_cases=3 json_byte_limit=PASS "
                 "pre_content_io=PASS\n";
    return 0;
}
