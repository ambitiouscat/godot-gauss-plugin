#include <gdspatial/core/spatial_resource_uri.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gdspatial {
namespace {

[[nodiscard]] bool ascii_equal_ignore_case(char left, char right) noexcept {
    const auto lower = [](char value) noexcept {
        if (value >= 'A' && value <= 'Z') {
            return static_cast<char>(value - 'A' + 'a');
        }
        return value;
    };
    return lower(left) == lower(right);
}

[[nodiscard]] bool starts_with_res_scheme(std::string_view value) noexcept {
    constexpr std::string_view prefix = "res://";
    if (value.size() < prefix.size()) {
        return false;
    }
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        if (!ascii_equal_ignore_case(value[index], prefix[index])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] int hex_value(char value) noexcept {
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

[[nodiscard]] bool valid_utf8(std::string_view value) noexcept {
    std::size_t index = 0;
    while (index < value.size()) {
        const auto first = static_cast<std::uint8_t>(value[index]);
        if (first <= 0x7fU) {
            ++index;
            continue;
        }

        std::size_t length = 0;
        std::uint32_t code_point = 0;
        if (first >= 0xc2U && first <= 0xdfU) {
            length = 2;
            code_point = first & 0x1fU;
        } else if (first >= 0xe0U && first <= 0xefU) {
            length = 3;
            code_point = first & 0x0fU;
        } else if (first >= 0xf0U && first <= 0xf4U) {
            length = 4;
            code_point = first & 0x07U;
        } else {
            return false;
        }
        if (index + length > value.size()) {
            return false;
        }
        for (std::size_t offset = 1; offset < length; ++offset) {
            const auto next = static_cast<std::uint8_t>(value[index + offset]);
            if ((next & 0xc0U) != 0x80U) {
                return false;
            }
            code_point = (code_point << 6U) | (next & 0x3fU);
        }
        if ((length == 3 && code_point < 0x800U) || (length == 4 && code_point < 0x10000U) ||
            (code_point >= 0xd800U && code_point <= 0xdfffU) || code_point > 0x10ffffU) {
            return false;
        }
        index += length;
    }
    return true;
}

struct DecodeResult final {
    SpatialResourceUriResult result = SpatialResourceUriResult::accepted;
    std::string value;
};

[[nodiscard]] DecodeResult decode_once(std::string_view input) {
    if (input.empty()) {
        return {SpatialResourceUriResult::empty_uri, {}};
    }
    if (input.size() > spatial_resource_uri_max_bytes) {
        return {SpatialResourceUriResult::uri_too_long, {}};
    }

    std::string decoded;
    decoded.reserve(input.size());
    for (std::size_t index = 0; index < input.size(); ++index) {
        const auto raw = static_cast<std::uint8_t>(input[index]);
        if (raw == static_cast<std::uint8_t>('?') || raw == static_cast<std::uint8_t>('#')) {
            return {SpatialResourceUriResult::query_or_fragment_not_allowed, {}};
        }
        if (raw == 0U || raw < 0x20U || raw == 0x7fU || raw == '\\') {
            return {SpatialResourceUriResult::invalid_character, {}};
        }
        if (raw != static_cast<std::uint8_t>('%')) {
            decoded.push_back(static_cast<char>(raw));
            continue;
        }
        if (index + 2 >= input.size()) {
            return {SpatialResourceUriResult::invalid_percent_encoding, {}};
        }
        const int high = hex_value(input[index + 1]);
        const int low = hex_value(input[index + 2]);
        if (high < 0 || low < 0) {
            return {SpatialResourceUriResult::invalid_percent_encoding, {}};
        }
        const auto value = static_cast<std::uint8_t>((high << 4) | low);
        index += 2;
        if (value == 0U || value < 0x20U || value == 0x7fU || value == '/' || value == '\\' ||
            value == '?' || value == '#') {
            return {SpatialResourceUriResult::invalid_character, {}};
        }
        if (value == '%') {
            decoded.append("%25");
            continue;
        }
        decoded.push_back(static_cast<char>(value));
    }
    if (decoded.size() > spatial_resource_uri_max_bytes) {
        return {SpatialResourceUriResult::uri_too_long, {}};
    }
    if (!valid_utf8(decoded)) {
        return {SpatialResourceUriResult::invalid_character, {}};
    }
    return {SpatialResourceUriResult::accepted, std::move(decoded)};
}

[[nodiscard]] bool looks_like_windows_drive(std::string_view value) noexcept {
    if (value.size() < 2 || value[1] != ':') {
        return false;
    }
    const char first = value[0];
    return (first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z');
}

[[nodiscard]] bool contains_scheme(std::string_view value) noexcept {
    for (char character : value) {
        if (character == '/') {
            return false;
        }
        if (character == ':') {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::vector<std::string> split_segments(std::string_view path) {
    std::vector<std::string> segments;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = path.find('/', start);
        const std::size_t length =
            end == std::string_view::npos ? path.size() - start : end - start;
        if (length != 0) {
            segments.emplace_back(path.substr(start, length));
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return segments;
}

[[nodiscard]] SpatialResourceUriResolution normalize_segments(std::vector<std::string> segments,
                                                              std::string_view appended_path) {
    for (std::string &segment : split_segments(appended_path)) {
        if (segment == ".") {
            continue;
        }
        if (segment == "..") {
            if (segments.empty()) {
                return {SpatialResourceUriResult::path_escape, {}};
            }
            segments.pop_back();
            continue;
        }
        segments.emplace_back(std::move(segment));
    }
    if (segments.empty()) {
        return {SpatialResourceUriResult::path_escape, {}};
    }

    std::string canonical = "res://";
    for (std::size_t index = 0; index < segments.size(); ++index) {
        if (index != 0) {
            canonical.push_back('/');
        }
        canonical.append(segments[index]);
    }
    if (canonical.size() > spatial_resource_uri_max_bytes) {
        return {SpatialResourceUriResult::uri_too_long, {}};
    }
    return {SpatialResourceUriResult::accepted, std::move(canonical)};
}

[[nodiscard]] SpatialResourceUriResolution canonicalize_res_without_root(std::string_view uri) {
    DecodeResult decoded = decode_once(uri);
    if (decoded.result != SpatialResourceUriResult::accepted) {
        return {decoded.result, {}};
    }
    if (looks_like_windows_drive(decoded.value) || decoded.value.starts_with('/')) {
        return {SpatialResourceUriResult::absolute_local_path, {}};
    }
    if (!starts_with_res_scheme(decoded.value)) {
        return {contains_scheme(decoded.value) ? SpatialResourceUriResult::unsupported_scheme
                                               : SpatialResourceUriResult::invalid_base_uri,
                {}};
    }
    std::string_view path(decoded.value);
    path.remove_prefix(6);
    if (path.empty() || path.starts_with('/')) {
        return {SpatialResourceUriResult::absolute_local_path, {}};
    }
    return normalize_segments({}, path);
}

[[nodiscard]] bool is_inside_root(std::string_view candidate,
                                  std::string_view declared_root) noexcept {
    return candidate == declared_root ||
           (candidate.size() > declared_root.size() && candidate.starts_with(declared_root) &&
            candidate[declared_root.size()] == '/');
}

} // namespace

SpatialResourceUriResolver::SpatialResourceUriResolver(std::string_view declared_root_uri) {
    SpatialResourceUriResolution root = canonicalize_res_without_root(declared_root_uri);
    if (!root.accepted()) {
        root_result_ = SpatialResourceUriResult::invalid_declared_root;
        return;
    }
    root_result_ = SpatialResourceUriResult::accepted;
    declared_root_uri_ = std::move(root.canonical_uri);
}

bool SpatialResourceUriResolver::valid() const noexcept {
    return root_result_ == SpatialResourceUriResult::accepted;
}

SpatialResourceUriResult SpatialResourceUriResolver::root_result() const noexcept {
    return root_result_;
}

std::string_view SpatialResourceUriResolver::declared_root_uri() const noexcept {
    return declared_root_uri_;
}

SpatialResourceUriResolution
SpatialResourceUriResolver::canonicalize_absolute(std::string_view uri) const {
    if (!valid()) {
        return {SpatialResourceUriResult::invalid_declared_root, {}};
    }
    SpatialResourceUriResolution result = canonicalize_res_without_root(uri);
    if (!result.accepted()) {
        return result;
    }
    if (!is_inside_root(result.canonical_uri, declared_root_uri_)) {
        return {SpatialResourceUriResult::path_escape, {}};
    }
    return result;
}

SpatialResourceUriResolution
SpatialResourceUriResolver::resolve_document_relative(std::string_view base_document_uri,
                                                      std::string_view relative_uri) const {
    if (!valid()) {
        return {SpatialResourceUriResult::invalid_declared_root, {}};
    }
    SpatialResourceUriResolution base = canonicalize_absolute(base_document_uri);
    if (!base.accepted()) {
        return {SpatialResourceUriResult::invalid_base_uri, {}};
    }

    DecodeResult relative = decode_once(relative_uri);
    if (relative.result != SpatialResourceUriResult::accepted) {
        return {relative.result, {}};
    }
    if (starts_with_res_scheme(relative.value)) {
        return canonicalize_absolute(relative.value);
    }
    if (looks_like_windows_drive(relative.value) || relative.value.starts_with('/') ||
        relative.value.starts_with("//")) {
        return {SpatialResourceUriResult::absolute_local_path, {}};
    }
    if (contains_scheme(relative.value)) {
        return {SpatialResourceUriResult::unsupported_scheme, {}};
    }

    std::string_view base_path(base.canonical_uri);
    base_path.remove_prefix(6);
    std::vector<std::string> base_segments = split_segments(base_path);
    if (base_segments.empty()) {
        return {SpatialResourceUriResult::invalid_base_uri, {}};
    }
    base_segments.pop_back();
    SpatialResourceUriResolution resolved =
        normalize_segments(std::move(base_segments), relative.value);
    if (!resolved.accepted()) {
        return resolved;
    }
    if (!is_inside_root(resolved.canonical_uri, declared_root_uri_)) {
        return {SpatialResourceUriResult::path_escape, {}};
    }
    return resolved;
}

std::string_view spatial_resource_uri_result_name(SpatialResourceUriResult result) noexcept {
    switch (result) {
    case SpatialResourceUriResult::accepted:
        return "ACCEPTED";
    case SpatialResourceUriResult::empty_uri:
        return "EMPTY_URI";
    case SpatialResourceUriResult::uri_too_long:
        return "URI_TOO_LONG";
    case SpatialResourceUriResult::invalid_character:
        return "INVALID_CHARACTER";
    case SpatialResourceUriResult::invalid_percent_encoding:
        return "INVALID_PERCENT_ENCODING";
    case SpatialResourceUriResult::unsupported_scheme:
        return "UNSUPPORTED_SCHEME";
    case SpatialResourceUriResult::absolute_local_path:
        return "ABSOLUTE_LOCAL_PATH";
    case SpatialResourceUriResult::query_or_fragment_not_allowed:
        return "QUERY_OR_FRAGMENT_NOT_ALLOWED";
    case SpatialResourceUriResult::path_escape:
        return "PATH_ESCAPE";
    case SpatialResourceUriResult::invalid_base_uri:
        return "INVALID_BASE_URI";
    case SpatialResourceUriResult::invalid_declared_root:
        return "INVALID_DECLARED_ROOT";
    }
    return "INVALID_RESOURCE_URI_RESULT";
}

} // namespace gdspatial
