#include <gdspatial/gaussian/legacy_ldg_content_identity.h>

#include <gdspatial/gaussian/legacy_ldg_tileset_normalizer.h>

#include <CesiumGltf/Model.h>
#include <CesiumUtility/JsonValue.h>

#include <picosha2.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <string>

namespace gdspatial::gaussian {
namespace {

constexpr std::string_view converter_domain =
    "gdspatial.legacy_ldg.converter_content_identity.v1";
constexpr std::string_view partitioned_domain =
    "gdspatial.legacy_ldg.partitioned_content_identity.v1";
constexpr std::size_t sha256_hex_size = 64;
constexpr std::size_t raw_hash_chunk_bytes = 64U * 1024U;

void append_component(
    std::string& output,
    std::string_view value) {
    std::array<
        char,
        std::numeric_limits<std::size_t>::digits10 + 2>
        size{};
    const auto encoded = std::to_chars(
        size.data(),
        size.data() + size.size(),
        value.size());
    output.append(size.data(), encoded.ptr);
    output.push_back(':');
    output.append(value);
}

[[nodiscard]] std::string sha256_hex(
    std::span<const std::byte> bytes) noexcept {
    try {
        picosha2::hash256_one_by_one hasher;
        const auto* first =
            reinterpret_cast<const unsigned char*>(
                bytes.data());
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const std::size_t slice_bytes = std::min(
                raw_hash_chunk_bytes,
                bytes.size() - offset);
            hasher.process(
                first + offset,
                first + offset + slice_bytes);
            offset += slice_bytes;
        }
        hasher.finish();
        return picosha2::get_hash_hex_string(hasher);
    } catch (...) {
        return {};
    }
}

[[nodiscard]] std::string sha256_hex(
    std::string_view bytes) noexcept {
    try {
        return picosha2::hash256_hex_string(
            bytes.begin(),
            bytes.end());
    } catch (...) {
        return {};
    }
}

[[nodiscard]] bool is_lower_sha256(
    std::string_view digest) noexcept {
    if (digest.size() != sha256_hex_size) {
        return false;
    }
    return std::ranges::all_of(
        digest,
        [](char value) {
            return (value >= '0' && value <= '9') ||
                (value >= 'a' && value <= 'f');
        });
}

[[nodiscard]] bool has_valid_digest_suffix(
    std::string_view identity,
    std::string_view prefix) noexcept {
    return identity.starts_with(prefix) &&
        identity.size() == prefix.size() + sha256_hex_size &&
        is_lower_sha256(identity.substr(prefix.size()));
}

} // namespace

std::string make_legacy_ldg_converter_content_identity(
    std::string_view source_url,
    std::span<const std::byte> source_bytes) {
    if (source_url.empty() || source_bytes.empty()) {
        return {};
    }

    const std::string source_digest = sha256_hex(source_bytes);
    if (!is_lower_sha256(source_digest)) {
        return {};
    }
    std::string preimage;
    preimage.reserve(
        converter_domain.size() +
        source_url.size() +
        legacy_ldg_bridge_profile.size() +
        source_digest.size() + 64U);
    append_component(preimage, converter_domain);
    append_component(preimage, source_url);
    append_component(preimage, legacy_ldg_bridge_profile);
    append_component(preimage, source_digest);

    const std::string identity_digest = sha256_hex(preimage);
    if (!is_lower_sha256(identity_digest)) {
        return {};
    }
    return std::string(
               legacy_ldg_converter_content_identity_prefix) +
        identity_digest;
}

std::string make_legacy_ldg_partitioned_content_identity(
    std::string_view security_partition,
    std::string_view converter_content_identity) {
    if (security_partition.empty() ||
        !is_legacy_ldg_converter_content_identity(
            converter_content_identity)) {
        return {};
    }

    std::string preimage;
    preimage.reserve(
        partitioned_domain.size() +
        security_partition.size() +
        converter_content_identity.size() + 48U);
    append_component(preimage, partitioned_domain);
    append_component(preimage, security_partition);
    append_component(preimage, converter_content_identity);
    const std::string identity_digest = sha256_hex(preimage);
    if (!is_lower_sha256(identity_digest)) {
        return {};
    }
    return std::string(
               legacy_ldg_partitioned_content_identity_prefix) +
        identity_digest;
}

bool set_legacy_ldg_model_content_identity(
    CesiumGltf::Model& model,
    std::string_view converter_content_identity) noexcept {
    if (!is_legacy_ldg_converter_content_identity(
            converter_content_identity)) {
        return false;
    }
    try {
        model.extras.insert_or_assign(
            std::string(legacy_ldg_model_content_identity_key),
            CesiumUtility::JsonValue(
                std::string(converter_content_identity)));
        return true;
    } catch (...) {
        return false;
    }
}

std::optional<std::string_view>
legacy_ldg_model_content_identity(
    const CesiumGltf::Model& model) noexcept {
    for (const auto& [key, value] : model.extras) {
        if (key != legacy_ldg_model_content_identity_key) {
            continue;
        }
        if (!value.isString()) {
            return std::nullopt;
        }
        const std::string& identity = value.getString();
        if (!is_legacy_ldg_converter_content_identity(identity)) {
            return std::nullopt;
        }
        return std::string_view(identity);
    }
    return std::nullopt;
}

bool is_legacy_ldg_converter_content_identity(
    std::string_view identity) noexcept {
    return has_valid_digest_suffix(
        identity,
        legacy_ldg_converter_content_identity_prefix);
}

bool is_legacy_ldg_partitioned_content_identity(
    std::string_view identity) noexcept {
    return has_valid_digest_suffix(
        identity,
        legacy_ldg_partitioned_content_identity_prefix);
}

} // namespace gdspatial::gaussian
