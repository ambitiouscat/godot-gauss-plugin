#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace CesiumGltf {
struct Model;
}

namespace gdspatial::gaussian {

inline constexpr std::string_view
    legacy_ldg_model_content_identity_key =
        "_gdspatialLegacyLdgConverterContentIdentity";
inline constexpr std::string_view
    legacy_ldg_converter_content_identity_prefix =
        "legacy-ldg-converter-v1:";
inline constexpr std::string_view
    legacy_ldg_partitioned_content_identity_prefix =
        "legacy-ldg-immutable-v1:";

// Produces an opaque identity from the complete (unredacted) source URL, the
// exact PLY body and the locked converter profile. The URL and body digest are
// inputs to SHA-256 only and are never embedded in the returned value.
[[nodiscard]] std::string
make_legacy_ldg_converter_content_identity(
    std::string_view source_url,
    std::span<const std::byte> source_bytes);

// Adds the accessor trust boundary without exposing either input in telemetry.
[[nodiscard]] std::string
make_legacy_ldg_partitioned_content_identity(
    std::string_view security_partition,
    std::string_view converter_content_identity);

// The converter attaches its identity to the synthesized internal model. The
// prepare path reads this metadata only; it must not revisit the raw PLY body.
[[nodiscard]] bool set_legacy_ldg_model_content_identity(
    CesiumGltf::Model& model,
    std::string_view converter_content_identity) noexcept;

[[nodiscard]] std::optional<std::string_view>
legacy_ldg_model_content_identity(
    const CesiumGltf::Model& model) noexcept;

[[nodiscard]] bool is_legacy_ldg_converter_content_identity(
    std::string_view identity) noexcept;

[[nodiscard]] bool is_legacy_ldg_partitioned_content_identity(
    std::string_view identity) noexcept;

} // namespace gdspatial::gaussian
