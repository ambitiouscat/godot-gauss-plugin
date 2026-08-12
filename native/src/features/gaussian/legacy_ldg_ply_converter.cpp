#include <gdspatial/gaussian/legacy_ldg_ply_converter.h>

#include <gdspatial/gaussian/legacy_ldg_asset_accessor.h>
#include <gdspatial/gaussian/legacy_ldg_content_identity.h>

#include "features/gaussian/graphdeco_ply_decode_base.h"

#include <CesiumGltf/ExtensionKhrGaussianSplatting.h>
#include <CesiumGltf/Mesh.h>
#include <CesiumGltf/MeshPrimitive.h>
#include <CesiumGltf/Model.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gdspatial::gaussian {
namespace {

constexpr std::string_view khr_gaussian =
    "KHR_gaussian_splatting";
constexpr std::string_view khr_attribute_prefix =
    "KHR_gaussian_splatting:";
constexpr std::string_view internal_attribute_prefix =
    "_GDSPATIAL_LEGACY_LDG_";

thread_local LegacyLdgPlyConversionMetrics last_metrics;
std::mutex registration_mutex;
std::mutex journal_mutex;
std::map<std::string, LegacyLdgPlyConversionRecord>
    conversion_journal;

[[nodiscard]] std::string redacted_uri(
    std::string_view uri) {
    return std::string(uri.substr(0, uri.find_first_of("?#")));
}

#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
[[nodiscard]] std::string test_environment_value(
    const char* name) {
#ifdef _WIN32
    char* raw_value = nullptr;
    std::size_t raw_size = 0;
    if (_dupenv_s(&raw_value, &raw_size, name) != 0 ||
        raw_value == nullptr) {
        std::free(raw_value);
        return {};
    }
    std::string value(raw_value);
    std::free(raw_value);
    return value;
#else
    const char* const raw_value = std::getenv(name);
    return raw_value == nullptr
        ? std::string{}
        : std::string(raw_value);
#endif
}

[[nodiscard]] bool test_uri_matches(
    std::string_view configured,
    std::string_view source_uri) noexcept {
    if (configured.empty() || source_uri.empty()) {
        return false;
    }
    if (configured == source_uri) {
        return true;
    }
    const std::size_t slash = source_uri.rfind('/');
    return slash != std::string_view::npos &&
        source_uri.substr(slash + 1) == configured;
}
#endif

[[nodiscard]] std::array<std::byte, 4>
magic_bytes(char fourth) noexcept {
    return {
        std::byte{'p'},
        std::byte{'l'},
        std::byte{'y'},
        static_cast<std::byte>(
            static_cast<unsigned char>(fourth)),
    };
}

[[nodiscard]] std::string internal_semantic(
    std::string_view semantic) {
    if (!semantic.starts_with(khr_attribute_prefix)) {
        return std::string(semantic);
    }
    std::string result(internal_attribute_prefix);
    result.append(semantic.substr(khr_attribute_prefix.size()));
    return result;
}

void convert_candidate_to_internal_dto(
    CesiumGltf::Model& model) {
    model.asset.generator =
        std::string(legacy_ldg_bridge_profile);
    model.removeExtensionRequired(std::string(khr_gaussian));
    model.removeExtensionUsed(std::string(khr_gaussian));

    for (CesiumGltf::Mesh& mesh : model.meshes) {
        for (CesiumGltf::MeshPrimitive& primitive :
             mesh.primitives) {
            primitive.removeExtension<
                CesiumGltf::ExtensionKhrGaussianSplatting>();
            std::vector<std::pair<std::string, std::int32_t>>
                renamed;
            renamed.reserve(primitive.attributes.size());
            for (const auto& [semantic, accessor] :
                 primitive.attributes) {
                renamed.emplace_back(
                    internal_semantic(semantic),
                    accessor);
            }
            primitive.attributes.clear();
            for (auto& [semantic, accessor] : renamed) {
                primitive.attributes.emplace(
                    std::move(semantic),
                    accessor);
            }
        }
    }
}

} // namespace

CesiumAsync::Future<Cesium3DTilesContent::GltfConverterResult>
convert_legacy_ldg_ply(
    const std::span<const std::byte>& content,
    const CesiumGltfReader::GltfReaderOptions& options,
    const Cesium3DTilesContent::AssetFetcher& asset_fetcher) {
    const std::string source_uri =
        redacted_uri(asset_fetcher.baseUrl);
    const auto budget_accessor =
        std::dynamic_pointer_cast<
            LegacyLdgNormalizingAssetAccessor>(
                asset_fetcher.pAssetAccessor);
    const bool hierarchical_ticket =
        content.size() == legacy_ldg_hierarchical_ticket_magic.size() &&
        std::equal(
            content.begin(),
            content.end(),
            reinterpret_cast<const std::byte*>(
                legacy_ldg_hierarchical_ticket_magic.data()));
    if (hierarchical_ticket && budget_accessor) {
        const std::optional<HierarchicalGaussianContent> metadata =
            budget_accessor->hierarchical_content(source_uri);
        if (metadata) {
            const auto* identity_bytes =
                reinterpret_cast<const std::byte*>(
                    metadata->payload_artifact_id.data());
            const std::string converter_identity =
                make_legacy_ldg_converter_content_identity(
                    asset_fetcher.baseUrl,
                    std::span<const std::byte>(
                        identity_bytes,
                        metadata->payload_artifact_id.size()));
            const std::string journal_key = converter_identity.empty()
                ? "identity-failure:" + source_uri
                : converter_identity;
            {
                std::scoped_lock lock(journal_mutex);
                LegacyLdgPlyConversionRecord& record =
                    conversion_journal[journal_key];
                record.source_uri = source_uri;
                record.converter_content_identity =
                    converter_identity;
                ++record.invocations;
            }
            Cesium3DTilesContent::GltfConverterResult result;
            CesiumGltf::Model model;
            model.asset.generator =
                std::string(legacy_ldg_bridge_profile);
            if (converter_identity.empty() ||
                !set_legacy_ldg_model_content_identity(
                    model,
                    converter_identity)) {
                result.errors.emplaceError(
                    "GDGS_V4_TICKET_IDENTITY_FAILURE");
            } else {
                result.model = std::move(model);
            }
            last_metrics = {
                result.model.has_value(),
                static_cast<std::uint64_t>(content.size()),
                0,
                0,
                0,
                metadata->source_point_count,
                0,
                0,
                0,
            };
            {
                std::scoped_lock lock(journal_mutex);
                LegacyLdgPlyConversionRecord& record =
                    conversion_journal[journal_key];
                record.last_metrics = last_metrics;
                if (last_metrics.success) {
                    ++record.successes;
                }
            }
            return asset_fetcher.asyncSystem.createResolvedFuture(
                std::move(result));
        }
    }
    std::string converter_content_identity;
    try {
        converter_content_identity =
            make_legacy_ldg_converter_content_identity(
                asset_fetcher.baseUrl,
                content);
    } catch (...) {
        converter_content_identity.clear();
    }
    const std::string journal_key =
        converter_content_identity.empty()
        ? "identity-failure:" + source_uri
        : converter_content_identity;
    const std::string budget_identity =
        converter_content_identity;
    {
        std::scoped_lock lock(journal_mutex);
        LegacyLdgPlyConversionRecord& record =
            conversion_journal[journal_key];
        record.source_uri = source_uri;
        record.converter_content_identity =
            converter_content_identity;
        ++record.invocations;
    }
#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    if (test_uri_matches(
            test_environment_value(
                "GDSPATIAL_PLY_TEST_DECODE_FAILURE_URI"),
            source_uri)) {
        if (budget_accessor) {
            budget_accessor->
                mark_selected_set_content_failure();
            budget_accessor->release_predecode_budget(
                converter_content_identity);
        }
        last_metrics = {
            false,
            static_cast<std::uint64_t>(content.size()),
            0,
            0,
            0,
            0,
            0,
            0,
            0,
        };
        {
            std::scoped_lock lock(journal_mutex);
            conversion_journal[journal_key].last_metrics =
                last_metrics;
        }
        Cesium3DTilesContent::GltfConverterResult result;
        result.errors.emplaceError(
            "GDGS_LDG_PLY_SCRIPTED_DECODE_FAILURE");
        return asset_fetcher.asyncSystem.createResolvedFuture(
            std::move(result));
    }
#endif
    return gdgs::bridge_spike::convertGraphdecoPly(
               content,
               options,
               asset_fetcher)
        .thenImmediately(
            [
                source_uri,
                journal_key,
                budget_accessor,
                converter_content_identity
            ](
                Cesium3DTilesContent::GltfConverterResult&& result) {
                const gdgs::bridge_spike::PlyConversionMetrics&
                    metrics =
                        gdgs::bridge_spike::
                            getLastPlyConversionMetrics();
                if (result.model) {
                    convert_candidate_to_internal_dto(
                        *result.model);
                    if (!set_legacy_ldg_model_content_identity(
                            *result.model,
                            converter_content_identity)) {
                        result.errors.emplaceError(
                            "GDGS_LDG_CONTENT_IDENTITY_FAILURE: "
                            "converter did not produce an immutable identity");
                        result.model.reset();
                    }
                }
                if (!result.model && budget_accessor) {
                    budget_accessor->
                        mark_selected_set_content_failure();
                    budget_accessor->release_predecode_budget(
                        converter_content_identity);
                }
                last_metrics = {
                    metrics.success && result.model.has_value(),
                    metrics.inputBytes,
                    metrics.headerBytesRead,
                    metrics.payloadBytesRead,
                    metrics.outputPayloadBytes,
                    metrics.pointCount,
                    metrics.propertyCount,
                    metrics.shDegree,
                    metrics.conversionMicroseconds,
                };
                {
                    std::scoped_lock lock(journal_mutex);
                    LegacyLdgPlyConversionRecord& record =
                        conversion_journal[journal_key];
                    record.source_uri = source_uri;
                    record.converter_content_identity =
                        converter_content_identity;
                    record.last_metrics = last_metrics;
                    if (last_metrics.success) {
                        ++record.successes;
                    }
                }
                return std::move(result);
            })
        .catchImmediately(
            [
                budget_accessor,
                budget_identity
            ](std::exception&&) {
                if (budget_accessor) {
                    budget_accessor->
                        mark_selected_set_content_failure();
                    budget_accessor->release_predecode_budget(
                        budget_identity);
                }
                Cesium3DTilesContent::GltfConverterResult result;
                result.errors.emplaceError(
                    "GDGS_LDG_PLY_CONVERTER_EXCEPTION");
                return result;
            });
}

LegacyLdgPlyRegistrationResult
register_legacy_ldg_ply_converter() {
    std::scoped_lock lock(registration_mutex);
    using Cesium3DTilesContent::GltfConverters;
    const auto lf = magic_bytes('\n');
    const auto cr = magic_bytes('\r');
    const GltfConverters::ConverterFunction lf_current =
        GltfConverters::getConverterByMagic(lf);
    const GltfConverters::ConverterFunction cr_current =
        GltfConverters::getConverterByMagic(cr);
    const GltfConverters::ConverterFunction extension_current =
        GltfConverters::getConverterByFileExtension("probe.ply");

    const auto conflicts =
        [](GltfConverters::ConverterFunction current) {
            return current != nullptr &&
                current != &convert_legacy_ldg_ply;
        };
    if (conflicts(lf_current) || conflicts(cr_current) ||
        conflicts(extension_current)) {
        return {
            LegacyLdgPlyRegistrationStatus::conflict,
            "GDGS_LDG_PLY_REGISTRATION_CONFLICT",
        };
    }
    if (lf_current == &convert_legacy_ldg_ply &&
        cr_current == &convert_legacy_ldg_ply &&
        extension_current == &convert_legacy_ldg_ply) {
        return {
            LegacyLdgPlyRegistrationStatus::already_registered,
            "GDGS_LDG_PLY_REGISTRATION_IDEMPOTENT",
        };
    }
    if (lf_current == nullptr) {
        GltfConverters::registerMagic(
            "ply\n",
            &convert_legacy_ldg_ply);
    }
    if (cr_current == nullptr) {
        GltfConverters::registerMagic(
            "ply\r",
            &convert_legacy_ldg_ply);
    }
    if (extension_current == nullptr) {
        GltfConverters::registerFileExtension(
            ".ply",
            &convert_legacy_ldg_ply);
    }
    return {
        LegacyLdgPlyRegistrationStatus::registered,
        "GDGS_LDG_PLY_REGISTRATION_OK",
    };
}

LegacyLdgPlyConversionMetrics
last_legacy_ldg_ply_conversion_metrics() noexcept {
    return last_metrics;
}

std::vector<LegacyLdgPlyConversionRecord>
legacy_ldg_ply_conversion_journal() {
    std::scoped_lock lock(journal_mutex);
    std::vector<LegacyLdgPlyConversionRecord> result;
    result.reserve(conversion_journal.size());
    for (const auto& [uri, record] : conversion_journal) {
        (void)uri;
        result.push_back(record);
    }
    return result;
}

std::string_view legacy_ldg_ply_registration_status_name(
    LegacyLdgPlyRegistrationStatus status) noexcept {
    switch (status) {
    case LegacyLdgPlyRegistrationStatus::registered:
        return "registered";
    case LegacyLdgPlyRegistrationStatus::already_registered:
        return "already_registered";
    case LegacyLdgPlyRegistrationStatus::conflict:
        return "conflict";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
