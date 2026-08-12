#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace gdspatial {

inline constexpr std::size_t spatial_resource_uri_max_bytes = 8192;

enum class SpatialResourceUriResult {
    accepted,
    empty_uri,
    uri_too_long,
    invalid_character,
    invalid_percent_encoding,
    unsupported_scheme,
    absolute_local_path,
    query_or_fragment_not_allowed,
    path_escape,
    invalid_base_uri,
    invalid_declared_root,
};

struct SpatialResourceUriResolution final {
    SpatialResourceUriResult result = SpatialResourceUriResult::empty_uri;
    std::string canonical_uri;

    [[nodiscard]] bool accepted() const noexcept {
        return result == SpatialResourceUriResult::accepted;
    }
};

class SpatialResourceUriResolver final {
  public:
    explicit SpatialResourceUriResolver(std::string_view declared_root_uri);

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] SpatialResourceUriResult root_result() const noexcept;
    [[nodiscard]] std::string_view declared_root_uri() const noexcept;

    [[nodiscard]] SpatialResourceUriResolution canonicalize_absolute(std::string_view uri) const;

    [[nodiscard]] SpatialResourceUriResolution
    resolve_document_relative(std::string_view base_document_uri,
                              std::string_view relative_uri) const;

  private:
    SpatialResourceUriResult root_result_ = SpatialResourceUriResult::invalid_declared_root;
    std::string declared_root_uri_;
};

[[nodiscard]] std::string_view
spatial_resource_uri_result_name(SpatialResourceUriResult result) noexcept;

} // namespace gdspatial
