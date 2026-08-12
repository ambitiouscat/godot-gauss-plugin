#include <gdspatial/core/spatial_cache_identity.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <limits>

#ifndef GDSPATIAL_CACHE_IDENTITY_CONTRACT_ID
#error "GDSPATIAL_CACHE_IDENTITY_CONTRACT_ID must come from the checked manifest"
#endif

#ifndef GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES
#error "GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES must come from the checked manifest"
#endif

#ifndef GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES
#error "GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES must come from the checked manifest"
#endif

#ifndef GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION
#error "GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION must come from the checked manifest"
#endif

#ifndef GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT
#error "GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT must come from the checked manifest"
#endif

namespace gdspatial {
namespace {

constexpr std::string_view decoded_fields =
    "raw_identity_key,content_profile_id,feature_adapter_contract_id,"
    "decoder_owner_id,decoder_version,reader_options_id,decode_options_id,"
    "coordinate_policy_id";
constexpr std::string_view gpu_fields =
    "decoded_identity_key,rendering_device_owner_id,feature_arena_contract_id,"
    "attribute_layout_id,shader_contract_id";
constexpr std::string_view view_fields =
    "view_owner_id,rendering_device_owner_id,viewport_width,viewport_height,"
    "subview_count,workspace_layout_id,pipeline_contract_id,view_generation,"
    "frame_generation";

[[nodiscard]] bool contains_control(std::string_view value) noexcept {
    for (const unsigned char character : value) {
        if (character < 0x20U || character == 0x7fU) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] SpatialCacheIdentityResult append_component(
    std::string& key,
    std::string_view value) {
    if (value.empty()) {
        return SpatialCacheIdentityResult::empty_component;
    }
    if (contains_control(value)) {
        return SpatialCacheIdentityResult::invalid_component;
    }
    if (value.size() > GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES) {
        return SpatialCacheIdentityResult::component_too_large;
    }

    std::array<char, std::numeric_limits<std::size_t>::digits10 + 2> length{};
    const auto encoded = std::to_chars(
        length.data(),
        length.data() + length.size(),
        value.size());
    if (encoded.ec != std::errc()) {
        return SpatialCacheIdentityResult::key_too_large;
    }
    const std::size_t prefix_size =
        static_cast<std::size_t>(encoded.ptr - length.data()) + 1U;
    if (prefix_size > GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES ||
        value.size() > GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES - prefix_size ||
        key.size() >
            GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES - prefix_size - value.size()) {
        return SpatialCacheIdentityResult::key_too_large;
    }
    key.append(length.data(), encoded.ptr);
    key.push_back(':');
    key.append(value);
    return SpatialCacheIdentityResult::accepted;
}

[[nodiscard]] SpatialCacheIdentityResult append_numeric(
    std::string& key,
    std::uint64_t value) {
    if (value == 0) {
        return SpatialCacheIdentityResult::invalid_numeric;
    }
    std::array<char, std::numeric_limits<std::uint64_t>::digits10 + 1> encoded{};
    const auto result = std::to_chars(
        encoded.data(),
        encoded.data() + encoded.size(),
        value);
    if (result.ec != std::errc()) {
        return SpatialCacheIdentityResult::invalid_numeric;
    }
    return append_component(
        key,
        std::string_view(encoded.data(), static_cast<std::size_t>(result.ptr - encoded.data())));
}

template <typename Append>
[[nodiscard]] SpatialCacheIdentityBuildResult build_identity(Append&& append) {
    SpatialCacheIdentityBuildResult result;
    result.result = append(result.key);
    if (result.result != SpatialCacheIdentityResult::accepted) {
        result.key.clear();
    }
    return result;
}

} // namespace

const SpatialCacheIdentityContract& spatial_cache_identity_contract() noexcept {
    static constexpr SpatialCacheIdentityContract contract{
        GDSPATIAL_CACHE_IDENTITY_CONTRACT_ID,
        "exact_length_prefixed_components",
        GDSPATIAL_CACHE_IDENTITY_MAX_COMPONENT_BYTES,
        GDSPATIAL_CACHE_IDENTITY_MAX_KEY_BYTES,
        GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION,
        GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT,
        decoded_fields,
        gpu_fields,
        view_fields,
        true,
        false,
        true,
        false,
        false,
        true,
    };
    return contract;
}

SpatialCacheIdentityBuildResult make_spatial_decoded_identity(
    const SpatialDecodedIdentityInput& input) {
    return build_identity([&](std::string& key) {
        for (const std::string_view component : std::array{
                 std::string_view("decoded-v1"),
                 input.raw_identity_key,
                 input.content_profile_id,
                 input.feature_adapter_contract_id,
                 input.decoder_owner_id,
                 input.decoder_version,
                 input.reader_options_id,
                 input.decode_options_id,
                 input.coordinate_policy_id,
             }) {
            const SpatialCacheIdentityResult result = append_component(key, component);
            if (result != SpatialCacheIdentityResult::accepted) {
                return result;
            }
        }
        return SpatialCacheIdentityResult::accepted;
    });
}

SpatialCacheIdentityBuildResult make_spatial_gpu_accounting_identity(
    const SpatialGpuAccountingIdentityInput& input) {
    return build_identity([&](std::string& key) {
        for (const std::string_view component : std::array{
                 std::string_view("gpu-accounting-v1"),
                 input.decoded_identity_key,
             }) {
            const SpatialCacheIdentityResult result = append_component(key, component);
            if (result != SpatialCacheIdentityResult::accepted) {
                return result;
            }
        }
        if (const SpatialCacheIdentityResult result =
                append_numeric(key, input.rendering_device_owner_id);
            result != SpatialCacheIdentityResult::accepted) {
            return result;
        }
        for (const std::string_view component : std::array{
                 input.feature_arena_contract_id,
                 input.attribute_layout_id,
                 input.shader_contract_id,
             }) {
            const SpatialCacheIdentityResult result = append_component(key, component);
            if (result != SpatialCacheIdentityResult::accepted) {
                return result;
            }
        }
        return SpatialCacheIdentityResult::accepted;
    });
}

SpatialCacheIdentityBuildResult make_spatial_view_workspace_identity(
    const SpatialViewWorkspaceIdentityInput& input) {
    if (input.viewport_width == 0 || input.viewport_height == 0 ||
        input.viewport_width > GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION ||
        input.viewport_height > GDSPATIAL_CACHE_IDENTITY_MAX_VIEWPORT_DIMENSION ||
        input.subview_count == 0 ||
        input.subview_count > GDSPATIAL_CACHE_IDENTITY_MAX_SUBVIEW_COUNT) {
        return {SpatialCacheIdentityResult::invalid_numeric, {}};
    }
    return build_identity([&](std::string& key) {
        if (const SpatialCacheIdentityResult result =
                append_component(key, "view-workspace-v1");
            result != SpatialCacheIdentityResult::accepted) {
            return result;
        }
        for (const std::uint64_t value : std::array{
                 input.view_owner_id,
                 input.rendering_device_owner_id,
                 static_cast<std::uint64_t>(input.viewport_width),
                 static_cast<std::uint64_t>(input.viewport_height),
                 static_cast<std::uint64_t>(input.subview_count),
             }) {
            const SpatialCacheIdentityResult result = append_numeric(key, value);
            if (result != SpatialCacheIdentityResult::accepted) {
                return result;
            }
        }
        for (const std::string_view component : std::array{
                 input.workspace_layout_id,
                 input.pipeline_contract_id,
             }) {
            const SpatialCacheIdentityResult result = append_component(key, component);
            if (result != SpatialCacheIdentityResult::accepted) {
                return result;
            }
        }
        for (const std::uint64_t value :
             std::array{input.view_generation, input.frame_generation}) {
            const SpatialCacheIdentityResult result = append_numeric(key, value);
            if (result != SpatialCacheIdentityResult::accepted) {
                return result;
            }
        }
        return SpatialCacheIdentityResult::accepted;
    });
}

std::string_view spatial_cache_identity_result_name(
    SpatialCacheIdentityResult result) noexcept {
    switch (result) {
        case SpatialCacheIdentityResult::accepted:
            return "accepted";
        case SpatialCacheIdentityResult::empty_component:
            return "empty_component";
        case SpatialCacheIdentityResult::invalid_component:
            return "invalid_component";
        case SpatialCacheIdentityResult::component_too_large:
            return "component_too_large";
        case SpatialCacheIdentityResult::key_too_large:
            return "key_too_large";
        case SpatialCacheIdentityResult::invalid_numeric:
            return "invalid_numeric";
    }
    return "unknown";
}

} // namespace gdspatial
