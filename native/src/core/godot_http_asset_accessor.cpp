#include <gdspatial/core/godot_http_asset_accessor.h>

#include <gdspatial/core/spatial_raw_byte_budget.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/HttpHeaders.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>

#include <godot_cpp/classes/ip.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if !defined(GDSPATIAL_ACCESSOR_THREAT_MODEL_ID) ||                             \
    !defined(GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES) ||                          \
    !defined(GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES) ||               \
    !defined(GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES) ||         \
    !defined(GDSPATIAL_HTTP_MAX_RESPONSE_HEADER_BYTES) ||                      \
    !defined(GDSPATIAL_HTTP_CONNECT_TIMEOUT_MS) ||                             \
    !defined(GDSPATIAL_HTTP_IDLE_TIMEOUT_MS) ||                                \
    !defined(GDSPATIAL_HTTP_TOTAL_TIMEOUT_MS) ||                               \
    !defined(GDSPATIAL_HTTP_MAX_RETRIES) || !defined(GDSPATIAL_HTTP_MAX_REDIRECTS)
#error "Godot HTTP accessor limits must come from the approved threat model"
#endif

namespace gdspatial {
namespace {

constexpr std::uint64_t max_uri_bytes = GDSPATIAL_RES_ACCESSOR_MAX_URI_BYTES;
constexpr std::uint64_t max_response_header_bytes =
    GDSPATIAL_HTTP_MAX_RESPONSE_HEADER_BYTES;
constexpr std::uint64_t max_single_content_bytes =
    GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES;
constexpr std::uint64_t max_process_inflight_raw_bytes =
    GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES;
constexpr std::uint32_t connect_timeout_ms = GDSPATIAL_HTTP_CONNECT_TIMEOUT_MS;
constexpr std::uint32_t idle_timeout_ms = GDSPATIAL_HTTP_IDLE_TIMEOUT_MS;
constexpr std::uint32_t total_timeout_ms = GDSPATIAL_HTTP_TOTAL_TIMEOUT_MS;
constexpr std::uint32_t max_retries = GDSPATIAL_HTTP_MAX_RETRIES;
constexpr std::uint32_t max_redirects = GDSPATIAL_HTTP_MAX_REDIRECTS;
constexpr std::uint64_t max_in_memory_raw_cache_bytes =
    max_process_inflight_raw_bytes / 4;
constexpr std::uint32_t max_in_memory_raw_cache_entries = 256;
constexpr std::uint32_t max_in_memory_freshness_seconds = 300;
constexpr std::string_view cache_identity_fields =
    "canonical_final_uri_redacted,method,representation,credential_partition,"
    "content_encoding,relevant_vary_values,etag";

constexpr std::string_view error_none = "NONE";
constexpr std::string_view error_invalid_options =
    "GDSPATIAL_HTTP_INVALID_OPTIONS";
constexpr std::string_view error_scheme = "GDSPATIAL_HTTP_SCHEME_NOT_ALLOWED";
constexpr std::string_view error_origin = "GDSPATIAL_HTTP_ORIGIN_NOT_ALLOWED";
constexpr std::string_view error_private_address =
    "GDSPATIAL_HTTP_PRIVATE_ADDRESS_DENIED";
constexpr std::string_view error_dns = "GDSPATIAL_HTTP_DNS_FAILURE";
constexpr std::string_view error_invalid_header =
    "GDSPATIAL_HTTP_INVALID_REQUEST_HEADER";
constexpr std::string_view error_header_limit =
    "GDSPATIAL_HTTP_RESPONSE_HEADER_LIMIT";
constexpr std::string_view error_content_limit =
    "GDSPATIAL_HTTP_SINGLE_CONTENT_LIMIT";
constexpr std::string_view error_process_budget =
    "GDSPATIAL_HTTP_PROCESS_RAW_BUDGET";
constexpr std::string_view error_content_encoding =
    "GDSPATIAL_HTTP_CONTENT_ENCODING_UNSUPPORTED";
constexpr std::string_view error_truncated =
    "GDSPATIAL_HTTP_TRUNCATED_RESPONSE";
constexpr std::string_view error_redirect_limit =
    "GDSPATIAL_HTTP_REDIRECT_LIMIT";
constexpr std::string_view error_redirect_location =
    "GDSPATIAL_HTTP_REDIRECT_LOCATION_INVALID";
constexpr std::string_view error_tls = "GDSPATIAL_HTTP_TLS_FAILURE";
constexpr std::string_view error_timeout = "GDSPATIAL_HTTP_TIMEOUT";
constexpr std::string_view error_https_downgrade =
    "GDSPATIAL_HTTP_HTTPS_DOWNGRADE";
constexpr std::string_view error_connect = "GDSPATIAL_HTTP_CONNECT_FAILURE";
constexpr std::string_view error_transport = "GDSPATIAL_HTTP_TRANSPORT_FAILURE";
constexpr std::string_view error_method = "GDSPATIAL_HTTP_METHOD_NOT_ALLOWED";
constexpr std::string_view redacted_value = "REDACTED";

struct HttpProcessState final {
    std::atomic<std::uint64_t> requests{0};
    std::atomic<std::uint64_t> successful_requests{0};
    std::atomic<std::uint64_t> rejected_requests{0};
    std::atomic<std::uint64_t> retries{0};
    std::atomic<std::uint64_t> redirects{0};
    std::atomic<std::uint64_t> cross_origin_sensitive_headers_stripped{0};
    std::atomic<std::uint64_t> bytes_served{0};
    std::atomic<std::uint64_t> tls_failures{0};
    std::atomic<std::uint64_t> timeout_failures{0};
    std::atomic<std::uint64_t> raw_cache_hits{0};
    std::atomic<std::uint64_t> raw_cache_misses{0};
    std::atomic<std::uint64_t> coalesced_requests{0};
    std::atomic<std::uint64_t> raw_cache_stores{0};
    std::atomic<std::uint64_t> raw_cache_evictions{0};
};

HttpProcessState& http_process_state() noexcept {
    static HttpProcessState state;
    return state;
}

[[nodiscard]] std::string ascii_lower(std::string_view value) {
    std::string result(value);
    std::transform(
        result.begin(),
        result.end(),
        result.begin(),
        [](unsigned char character) {
            return static_cast<char>(std::tolower(character));
        });
    return result;
}

[[nodiscard]] bool contains_control(std::string_view value) noexcept {
    return std::any_of(value.begin(), value.end(), [](unsigned char character) {
        return character < 0x20 || character == 0x7f;
    });
}

[[nodiscard]] bool valid_header_name(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    constexpr std::string_view separators = "()<>@,;:\\\"/[]?={} \t";
    return std::all_of(name.begin(), name.end(), [&](unsigned char character) {
        return character > 0x20 && character < 0x7f &&
               separators.find(static_cast<char>(character)) ==
                   std::string_view::npos;
    });
}

[[nodiscard]] bool sensitive_header(std::string_view lower_name) noexcept {
    return lower_name == "authorization" || lower_name == "proxy-authorization" ||
           lower_name == "cookie" || lower_name == "set-cookie" ||
           lower_name == "x-api-key";
}

[[nodiscard]] bool sensitive_query_key(std::string_view key) {
    std::string decoded;
    decoded.reserve(key.size());
    auto hex_value = [](unsigned char character) -> int {
        if (character >= '0' && character <= '9') {
            return character - '0';
        }
        character = static_cast<unsigned char>(std::tolower(character));
        return character >= 'a' && character <= 'f' ? character - 'a' + 10 : -1;
    };
    for (std::size_t index = 0; index < key.size(); ++index) {
        if (key[index] == '%' && index + 2 < key.size()) {
            const int high = hex_value(static_cast<unsigned char>(key[index + 1]));
            const int low = hex_value(static_cast<unsigned char>(key[index + 2]));
            if (high >= 0 && low >= 0) {
                decoded.push_back(static_cast<char>((high << 4) | low));
                index += 2;
                continue;
            }
        }
        decoded.push_back(key[index]);
    }
    const std::string lower = ascii_lower(decoded);
    return lower == "token" || lower == "access_token" || lower == "api_key" ||
           lower == "apikey" || lower == "key" || lower == "signature" ||
           lower == "sig" || lower == "expires";
}

struct CurlUrlDeleter final {
    void operator()(CURLU* value) const noexcept {
        if (value != nullptr) {
            curl_url_cleanup(value);
        }
    }
};

using CurlUrl = std::unique_ptr<CURLU, CurlUrlDeleter>;

[[nodiscard]] std::optional<std::string>
url_part(CURLU* url, CURLUPart part, unsigned int flags = 0) {
    char* value = nullptr;
    const CURLUcode result = curl_url_get(url, part, &value, flags);
    if (result != CURLUE_OK || value == nullptr) {
        return std::nullopt;
    }
    std::string copied(value);
    curl_free(value);
    return copied;
}

struct RemoteUri final {
    std::string canonical;
    std::string redacted;
    std::string origin;
    std::string scheme;
    std::string host;
    std::string request_target;
    std::uint16_t port = 0;
    bool loopback_address_allowed_for_test = false;
};

[[nodiscard]] std::string redact_query(std::string_view query) {
    std::string result;
    std::size_t cursor = 0;
    while (cursor <= query.size()) {
        const std::size_t end = query.find('&', cursor);
        const std::string_view pair = query.substr(
            cursor,
            end == std::string_view::npos ? query.size() - cursor : end - cursor);
        const std::size_t equals = pair.find('=');
        const std::string_view key = pair.substr(0, equals);
        if (!result.empty()) {
            result.push_back('&');
        }
        result.append(key);
        if (equals != std::string_view::npos) {
            result.push_back('=');
            if (sensitive_query_key(key)) {
                result.append(redacted_value);
            } else {
                result.append(pair.substr(equals + 1));
            }
        }
        if (end == std::string_view::npos) {
            break;
        }
        cursor = end + 1;
    }
    return result;
}

[[nodiscard]] bool loopback_host(std::string_view host) {
    const std::string lower = ascii_lower(host);
    return lower == "localhost" || lower == "127.0.0.1" || lower == "::1";
}

[[nodiscard]] std::optional<RemoteUri> parse_remote_uri(
    std::string_view input,
    bool allow_loopback_http,
    bool allow_loopback_https) {
    if (input.empty() || input.size() > max_uri_bytes || contains_control(input) ||
        input.find('\\') != std::string_view::npos) {
        return std::nullopt;
    }

    CurlUrl url(curl_url());
    if (!url || curl_url_set(url.get(), CURLUPART_URL, std::string(input).c_str(), 0) !=
                    CURLUE_OK) {
        return std::nullopt;
    }
    if (url_part(url.get(), CURLUPART_USER).has_value() ||
        url_part(url.get(), CURLUPART_PASSWORD).has_value() ||
        url_part(url.get(), CURLUPART_FRAGMENT).has_value()) {
        return std::nullopt;
    }

    std::optional<std::string> scheme_part = url_part(url.get(), CURLUPART_SCHEME);
    std::optional<std::string> host_part = url_part(url.get(), CURLUPART_HOST);
    std::optional<std::string> port_part =
        url_part(url.get(), CURLUPART_PORT, CURLU_DEFAULT_PORT);
    std::optional<std::string> path_part = url_part(url.get(), CURLUPART_PATH);
    if (!scheme_part || !host_part || !port_part || host_part->empty()) {
        return std::nullopt;
    }

    RemoteUri parsed;
    parsed.scheme = ascii_lower(*scheme_part);
    parsed.host = ascii_lower(*host_part);
    if (!parsed.host.empty() && parsed.host.back() == '.') {
        parsed.host.pop_back();
    }
    if (parsed.scheme != "https" &&
        !(parsed.scheme == "http" && allow_loopback_http && loopback_host(parsed.host))) {
        return std::nullopt;
    }
    parsed.loopback_address_allowed_for_test =
        loopback_host(parsed.host) &&
        ((parsed.scheme == "http" && allow_loopback_http) ||
         (parsed.scheme == "https" && allow_loopback_https));

    unsigned long port = 0;
    const auto port_result = std::from_chars(
        port_part->data(),
        port_part->data() + port_part->size(),
        port);
    if (port_result.ec != std::errc() ||
        port_result.ptr != port_part->data() + port_part->size() || port == 0 ||
        port > std::numeric_limits<std::uint16_t>::max()) {
        return std::nullopt;
    }
    parsed.port = static_cast<std::uint16_t>(port);

    const bool ipv6 = parsed.host.find(':') != std::string::npos;
    const std::string authority_host =
        ipv6 ? "[" + parsed.host + "]" : parsed.host;
    const bool default_port =
        (parsed.scheme == "https" && parsed.port == 443) ||
        (parsed.scheme == "http" && parsed.port == 80);
    parsed.origin = parsed.scheme + "://" + authority_host;
    if (!default_port) {
        parsed.origin += ":" + std::to_string(parsed.port);
    }

    std::string path = path_part.value_or("/");
    if (path.empty()) {
        path = "/";
    }
    if (path.front() != '/') {
        return std::nullopt;
    }
    parsed.request_target = path;
    parsed.canonical = parsed.origin + path;
    parsed.redacted = parsed.canonical;
    if (const std::optional<std::string> query =
            url_part(url.get(), CURLUPART_QUERY);
        query.has_value()) {
        parsed.request_target += "?" + *query;
        parsed.canonical += "?" + *query;
        parsed.redacted += "?" + redact_query(*query);
    }
    return parsed;
}

[[nodiscard]] std::optional<std::string>
resolve_redirect_uri(std::string_view base, std::string_view location) {
    if (location.empty() || location.size() > max_uri_bytes ||
        contains_control(location) || location.find('\\') != std::string_view::npos) {
        return std::nullopt;
    }
    CurlUrl url(curl_url());
    if (!url || curl_url_set(url.get(), CURLUPART_URL, std::string(base).c_str(), 0) !=
                    CURLUE_OK ||
        curl_url_set(url.get(), CURLUPART_URL, std::string(location).c_str(), 0) !=
            CURLUE_OK) {
        return std::nullopt;
    }
    return url_part(url.get(), CURLUPART_URL, CURLU_NO_DEFAULT_PORT);
}

[[nodiscard]] bool parse_ipv4(
    std::string_view address,
    std::array<std::uint8_t, 4>& octets) noexcept {
    std::size_t cursor = 0;
    for (std::size_t index = 0; index < octets.size(); ++index) {
        const std::size_t end = address.find('.', cursor);
        if ((index + 1 < octets.size() && end == std::string_view::npos) ||
            (index + 1 == octets.size() && end != std::string_view::npos)) {
            return false;
        }
        const std::string_view part = address.substr(
            cursor,
            end == std::string_view::npos ? address.size() - cursor : end - cursor);
        unsigned int value = 0;
        const auto result =
            std::from_chars(part.data(), part.data() + part.size(), value);
        if (part.empty() || result.ec != std::errc() ||
            result.ptr != part.data() + part.size() || value > 255) {
            return false;
        }
        octets[index] = static_cast<std::uint8_t>(value);
        cursor = end == std::string_view::npos ? address.size() : end + 1;
    }
    return cursor == address.size();
}

[[nodiscard]] bool ipv4_non_public(const std::array<std::uint8_t, 4>& value) {
    const std::uint8_t a = value[0];
    const std::uint8_t b = value[1];
    return a == 0 || a == 10 || a == 127 ||
           (a == 100 && b >= 64 && b <= 127) ||
           (a == 169 && b == 254) || (a == 172 && b >= 16 && b <= 31) ||
           (a == 192 && b == 168) || (a == 198 && (b == 18 || b == 19)) ||
           a >= 224;
}

[[nodiscard]] bool parse_ipv6_word(
    std::string_view part,
    std::uint16_t& word) noexcept {
    unsigned int value = 0;
    const auto result =
        std::from_chars(part.data(), part.data() + part.size(), value, 16);
    if (part.empty() || part.size() > 4 || result.ec != std::errc() ||
        result.ptr != part.data() + part.size() || value > 0xffffU) {
        return false;
    }
    word = static_cast<std::uint16_t>(value);
    return true;
}

[[nodiscard]] bool append_ipv6_words(
    std::string_view part,
    std::vector<std::uint16_t>& words) {
    if (part.empty()) {
        return true;
    }
    std::size_t cursor = 0;
    while (cursor < part.size()) {
        const std::size_t end = part.find(':', cursor);
        const std::string_view token = part.substr(
            cursor,
            end == std::string_view::npos ? part.size() - cursor : end - cursor);
        if (token.find('.') != std::string_view::npos) {
            if (end != std::string_view::npos) {
                return false;
            }
            std::array<std::uint8_t, 4> octets{};
            if (!parse_ipv4(token, octets)) {
                return false;
            }
            words.push_back(static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(octets[0]) << 8U) | octets[1]));
            words.push_back(static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(octets[2]) << 8U) | octets[3]));
        } else {
            std::uint16_t word = 0;
            if (!parse_ipv6_word(token, word)) {
                return false;
            }
            words.push_back(word);
        }
        cursor = end == std::string_view::npos ? part.size() : end + 1;
    }
    return true;
}

[[nodiscard]] bool parse_ipv6(
    std::string_view address,
    std::array<std::uint16_t, 8>& words) {
    if (const std::size_t zone = address.find('%'); zone != std::string_view::npos) {
        address = address.substr(0, zone);
    }
    const std::size_t compression = address.find("::");
    if (compression != std::string_view::npos &&
        address.find("::", compression + 2) != std::string_view::npos) {
        return false;
    }

    std::vector<std::uint16_t> left;
    std::vector<std::uint16_t> right;
    if (compression == std::string_view::npos) {
        if (!append_ipv6_words(address, left) || left.size() != words.size()) {
            return false;
        }
        std::copy(left.begin(), left.end(), words.begin());
        return true;
    }
    if (!append_ipv6_words(address.substr(0, compression), left) ||
        !append_ipv6_words(address.substr(compression + 2), right) ||
        left.size() + right.size() >= words.size()) {
        return false;
    }
    words.fill(0);
    std::copy(left.begin(), left.end(), words.begin());
    std::copy(right.rbegin(), right.rend(), words.rbegin());
    return true;
}

[[nodiscard]] bool ipv6_is_loopback(
    const std::array<std::uint16_t, 8>& words) noexcept {
    return std::all_of(words.begin(), words.end() - 1, [](std::uint16_t word) {
               return word == 0;
           }) &&
           words.back() == 1;
}

[[nodiscard]] std::optional<std::array<std::uint8_t, 4>>
ipv6_embedded_ipv4(const std::array<std::uint16_t, 8>& words) {
    const bool compatible =
        std::all_of(words.begin(), words.begin() + 6, [](std::uint16_t word) {
            return word == 0;
        });
    const bool mapped =
        std::all_of(words.begin(), words.begin() + 5, [](std::uint16_t word) {
            return word == 0;
        }) &&
        words[5] == 0xffffU;
    if (!compatible && !mapped) {
        return std::nullopt;
    }
    return std::array<std::uint8_t, 4>{
        static_cast<std::uint8_t>(words[6] >> 8U),
        static_cast<std::uint8_t>(words[6] & 0xffU),
        static_cast<std::uint8_t>(words[7] >> 8U),
        static_cast<std::uint8_t>(words[7] & 0xffU),
    };
}

[[nodiscard]] bool address_is_loopback(std::string_view address) {
    const std::string lower = ascii_lower(address);
    std::array<std::uint8_t, 4> octets{};
    if (parse_ipv4(lower, octets)) {
        return octets[0] == 127;
    }
    std::array<std::uint16_t, 8> words{};
    if (!parse_ipv6(lower, words)) {
        return false;
    }
    if (ipv6_is_loopback(words)) {
        return true;
    }
    const std::optional<std::array<std::uint8_t, 4>> embedded =
        ipv6_embedded_ipv4(words);
    return embedded.has_value() && (*embedded)[0] == 127;
}

[[nodiscard]] bool address_is_non_public(std::string_view address) {
    const std::string lower = ascii_lower(address);
    std::array<std::uint8_t, 4> octets{};
    if (parse_ipv4(lower, octets)) {
        return ipv4_non_public(octets);
    }
    std::array<std::uint16_t, 8> words{};
    if (!parse_ipv6(lower, words)) {
        return true;
    }
    const bool unspecified =
        std::all_of(words.begin(), words.end(), [](std::uint16_t word) {
            return word == 0;
        });
    if (unspecified || ipv6_is_loopback(words) ||
        (words[0] & 0xfe00U) == 0xfc00U ||
        (words[0] & 0xffc0U) == 0xfe80U ||
        (words[0] & 0xff00U) == 0xff00U) {
        return true;
    }
    const std::optional<std::array<std::uint8_t, 4>> embedded =
        ipv6_embedded_ipv4(words);
    return embedded.has_value() && ipv4_non_public(*embedded);
}

struct ResolvedAddress final {
    std::string value;
};

[[nodiscard]] std::optional<ResolvedAddress>
resolve_effective_address(const RemoteUri& uri, std::string& error_category) {
    godot::IP* ip = godot::IP::get_singleton();
    if (ip == nullptr) {
        error_category = std::string(error_dns);
        return std::nullopt;
    }
    const godot::PackedStringArray resolved = ip->resolve_hostname_addresses(
        godot::String::utf8(uri.host.c_str()),
        godot::IP::TYPE_ANY);
    if (resolved.is_empty()) {
        error_category = std::string(error_dns);
        return std::nullopt;
    }

    std::optional<std::string> chosen;
    for (std::int64_t index = 0; index < resolved.size(); ++index) {
        const std::string address = resolved[index].utf8().get_data();
        const bool allowed = uri.loopback_address_allowed_for_test
                                 ? address_is_loopback(address)
                                 : !address_is_non_public(address);
        if (!allowed) {
            error_category = std::string(error_private_address);
            return std::nullopt;
        }
        if (!chosen.has_value()) {
            chosen = address;
        }
    }
    if (!chosen.has_value()) {
        error_category = std::string(error_dns);
        return std::nullopt;
    }
    return ResolvedAddress{std::move(*chosen)};
}

struct RequestHeader final {
    std::string name;
    std::string value;
    bool sensitive = false;
};

[[nodiscard]] std::optional<std::vector<RequestHeader>> normalize_headers(
    const std::vector<CesiumAsync::IAssetAccessor::THeader>& input) {
    std::vector<RequestHeader> result;
    std::uint64_t bytes = 0;
    result.reserve(input.size() + 2);
    for (const auto& [name, value] : input) {
        const std::string lower_name = ascii_lower(name);
        if (!valid_header_name(name) || contains_control(value) ||
            lower_name == "host" || lower_name == "content-length" ||
            lower_name == "transfer-encoding" || lower_name == "connection" ||
            lower_name == "proxy-authorization") {
            return std::nullopt;
        }
        if (lower_name == "accept-encoding" || lower_name == "expect") {
            continue;
        }
        bytes += name.size() + value.size() + 4;
        if (bytes > max_response_header_bytes) {
            return std::nullopt;
        }
        result.push_back({name, value, sensitive_header(lower_name)});
    }
    result.push_back({"Accept-Encoding", "identity", false});
    result.push_back({"Expect", "", false});
    bytes += 42;
    if (bytes > max_response_header_bytes) {
        return std::nullopt;
    }
    return result;
}

[[nodiscard]] std::uint64_t strip_sensitive_headers(
    std::vector<RequestHeader>& headers) {
    const std::size_t before = headers.size();
    std::erase_if(headers, [](const RequestHeader& header) {
        return header.sensitive;
    });
    return before - headers.size();
}

struct CurlSlistDeleter final {
    void operator()(curl_slist* value) const noexcept {
        if (value != nullptr) {
            curl_slist_free_all(value);
        }
    }
};

using CurlSlist = std::unique_ptr<curl_slist, CurlSlistDeleter>;

struct CurlEasyDeleter final {
    void operator()(CURL* value) const noexcept {
        if (value != nullptr) {
            curl_easy_cleanup(value);
        }
    }
};

using CurlEasy = std::unique_ptr<CURL, CurlEasyDeleter>;

std::once_flag curl_global_once;
std::atomic<bool> curl_global_ready{false};

[[nodiscard]] bool ensure_curl_global() noexcept {
    std::call_once(curl_global_once, [] {
        curl_global_ready.store(
            curl_global_init(CURL_GLOBAL_ALL) == CURLE_OK,
            std::memory_order_release);
    });
    return curl_global_ready.load(std::memory_order_acquire);
}

struct AttemptResult final {
    std::uint16_t status_code = 0;
    CesiumAsync::HttpHeaders headers;
    std::vector<std::byte> bytes;
    std::string content_type;
    std::string error_category;
    CURLcode curl_code = CURLE_OK;
    std::uint64_t reserved_bytes = 0;

    AttemptResult() = default;
    AttemptResult(const AttemptResult&) = delete;
    AttemptResult& operator=(const AttemptResult&) = delete;
    AttemptResult(AttemptResult&& other) noexcept
        : status_code(other.status_code),
          headers(std::move(other.headers)),
          bytes(std::move(other.bytes)),
          content_type(std::move(other.content_type)),
          error_category(std::move(other.error_category)),
          curl_code(other.curl_code),
          reserved_bytes(std::exchange(other.reserved_bytes, 0)) {}
    AttemptResult& operator=(AttemptResult&& other) noexcept {
        if (this != &other) {
            spatial_raw_byte_budget_release(reserved_bytes);
            status_code = other.status_code;
            headers = std::move(other.headers);
            bytes = std::move(other.bytes);
            content_type = std::move(other.content_type);
            error_category = std::move(other.error_category);
            curl_code = other.curl_code;
            reserved_bytes = std::exchange(other.reserved_bytes, 0);
        }
        return *this;
    }
    ~AttemptResult() {
        spatial_raw_byte_budget_release(reserved_bytes);
    }
};

struct CallbackContext final {
    AttemptResult* result = nullptr;
    std::uint64_t header_bytes = 0;
    std::optional<std::uint64_t> content_length;
};

[[nodiscard]] std::string_view trim_ascii(std::string_view value) noexcept {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
    }
    while (!value.empty() &&
           (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' ||
            value.back() == '\n')) {
        value.remove_suffix(1);
    }
    return value;
}

[[nodiscard]] bool checked_callback_size(
    std::size_t size,
    std::size_t count,
    std::size_t& bytes) noexcept {
    if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
        return false;
    }
    bytes = size * count;
    return true;
}

size_t header_callback(char* buffer, size_t size, size_t count, void* user_data) {
    std::size_t bytes = 0;
    auto* context = static_cast<CallbackContext*>(user_data);
    if (!checked_callback_size(size, count, bytes) || context == nullptr ||
        context->result == nullptr ||
        bytes > max_response_header_bytes - context->header_bytes) {
        if (context != nullptr && context->result != nullptr) {
            context->result->error_category = std::string(error_header_limit);
        }
        return 0;
    }
    context->header_bytes += bytes;
    const std::string_view line(buffer, bytes);
    if (line.starts_with("HTTP/")) {
        spatial_raw_byte_budget_release(context->result->reserved_bytes);
        context->result->reserved_bytes = 0;
        context->result->bytes.clear();
        context->result->headers.clear();
        context->result->content_type.clear();
        context->content_length.reset();
        return bytes;
    }
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
        return bytes;
    }
    const std::string name = std::string(trim_ascii(line.substr(0, colon)));
    const std::string lower_name = ascii_lower(name);
    const std::string value = std::string(trim_ascii(line.substr(colon + 1)));
    if (!valid_header_name(name) || contains_control(value)) {
        context->result->error_category = std::string(error_invalid_header);
        return 0;
    }
    if (lower_name == "content-length") {
        std::uint64_t length = 0;
        const auto parsed =
            std::from_chars(value.data(), value.data() + value.size(), length);
        if (value.empty() || parsed.ec != std::errc() ||
            parsed.ptr != value.data() + value.size()) {
            context->result->error_category = std::string(error_truncated);
            return 0;
        }
        if (length > max_single_content_bytes) {
            context->result->error_category = std::string(error_content_limit);
            return 0;
        }
        if (context->content_length.has_value()) {
            if (*context->content_length != length) {
                context->result->error_category = std::string(error_truncated);
                return 0;
            }
        } else {
            if (length != 0 && !spatial_raw_byte_budget_try_reserve(length)) {
                context->result->error_category = std::string(error_process_budget);
                return 0;
            }
            context->result->reserved_bytes += length;
            context->content_length = length;
            try {
                context->result->bytes.reserve(static_cast<std::size_t>(length));
            } catch (...) {
                context->result->error_category = std::string(error_process_budget);
                return 0;
            }
        }
    }
    if (lower_name == "content-encoding" && !value.empty() &&
        ascii_lower(value) != "identity") {
        context->result->error_category = std::string(error_content_encoding);
        return 0;
    }
    if (!sensitive_header(lower_name)) {
        context->result->headers.insert_or_assign(name, value);
    }
    if (lower_name == "content-type") {
        context->result->content_type = value;
    }
    return bytes;
}

size_t body_callback(char* buffer, size_t size, size_t count, void* user_data) {
    std::size_t bytes = 0;
    auto* context = static_cast<CallbackContext*>(user_data);
    if (!checked_callback_size(size, count, bytes) || context == nullptr ||
        context->result == nullptr ||
        bytes > max_single_content_bytes - context->result->bytes.size()) {
        if (context != nullptr && context->result != nullptr) {
            context->result->error_category = std::string(error_content_limit);
        }
        return 0;
    }
    const std::uint64_t required = context->result->bytes.size() + bytes;
    if (required > context->result->reserved_bytes) {
        const std::uint64_t additional = required - context->result->reserved_bytes;
        if (!spatial_raw_byte_budget_try_reserve(additional)) {
            context->result->error_category = std::string(error_process_budget);
            return 0;
        }
        context->result->reserved_bytes += additional;
    }
    try {
        const auto* begin = reinterpret_cast<const std::byte*>(buffer);
        context->result->bytes.insert(
            context->result->bytes.end(), begin, begin + bytes);
    } catch (...) {
        context->result->error_category = std::string(error_process_budget);
        return 0;
    }
    return bytes;
}

[[nodiscard]] bool retryable_status(std::uint16_t status) noexcept {
    return status == 408 || status == 429 || status == 500 || status == 502 ||
           status == 503 || status == 504;
}

[[nodiscard]] bool retryable_curl(CURLcode code) noexcept {
    return code == CURLE_COULDNT_RESOLVE_HOST || code == CURLE_COULDNT_CONNECT ||
           code == CURLE_OPERATION_TIMEDOUT || code == CURLE_RECV_ERROR ||
           code == CURLE_PARTIAL_FILE;
}

[[nodiscard]] bool redirect_status(std::uint16_t status) noexcept {
    return status == 301 || status == 302 || status == 303 || status == 307 ||
           status == 308;
}

[[nodiscard]] std::string curl_error_category(CURLcode code) {
    HttpProcessState& state = http_process_state();
    if (code == CURLE_OPERATION_TIMEDOUT) {
        state.timeout_failures.fetch_add(1, std::memory_order_relaxed);
        return std::string(error_timeout);
    }
    if (code == CURLE_PEER_FAILED_VERIFICATION || code == CURLE_SSL_CONNECT_ERROR ||
#ifdef CURLE_SSL_CACERT_BADFILE
        code == CURLE_SSL_CACERT_BADFILE ||
#endif
        code == CURLE_SSL_ISSUER_ERROR) {
        state.tls_failures.fetch_add(1, std::memory_order_relaxed);
        return std::string(error_tls);
    }
    if (code == CURLE_COULDNT_RESOLVE_HOST) {
        return std::string(error_dns);
    }
    if (code == CURLE_COULDNT_CONNECT) {
        return std::string(error_connect);
    }
    if (code == CURLE_PARTIAL_FILE) {
        return std::string(error_truncated);
    }
    return std::string(error_transport);
}

[[nodiscard]] AttemptResult perform_attempt(
    const RemoteUri& uri,
    const ResolvedAddress& resolved,
    const std::vector<RequestHeader>& headers,
    std::uint32_t effective_connect_timeout_ms,
    std::uint32_t effective_idle_timeout_ms,
    std::string_view test_ca_bundle_path,
    std::uint32_t remaining_total_ms) {
    AttemptResult result;
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
    const std::string test_ca_bundle(test_ca_bundle_path);
#endif
    if (!ensure_curl_global()) {
        result.curl_code = CURLE_FAILED_INIT;
        result.error_category = std::string(error_transport);
        return result;
    }
    CurlEasy curl(curl_easy_init());
    if (!curl) {
        result.curl_code = CURLE_FAILED_INIT;
        result.error_category = std::string(error_transport);
        return result;
    }

    CurlSlist request_headers(nullptr);
    for (const RequestHeader& header : headers) {
        const std::string line = header.name + ": " + header.value;
        curl_slist* appended = curl_slist_append(request_headers.get(), line.c_str());
        if (appended == nullptr) {
            result.curl_code = CURLE_OUT_OF_MEMORY;
            result.error_category = std::string(error_process_budget);
            return result;
        }
        request_headers.release();
        request_headers.reset(appended);
    }

    std::string resolved_value = resolved.value;
    if (resolved_value.find(':') != std::string::npos &&
        !resolved_value.starts_with('[')) {
        resolved_value = "[" + resolved_value + "]";
    }
    const std::string resolve_entry = uri.host + ":" + std::to_string(uri.port) +
                                      ":" + resolved_value;
    CurlSlist resolve_list(curl_slist_append(nullptr, resolve_entry.c_str()));
    if (!resolve_list) {
        result.curl_code = CURLE_OUT_OF_MEMORY;
        result.error_category = std::string(error_process_budget);
        return result;
    }

    CallbackContext callback{&result};
    char curl_error[CURL_ERROR_SIZE]{};
    curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, curl_error);
    curl_easy_setopt(curl.get(), CURLOPT_URL, uri.canonical.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, request_headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_RESOLVE, resolve_list.get());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, uri.scheme.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl.get(), CURLOPT_PROXY, "");
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(
        std::min(effective_connect_timeout_ms, remaining_total_ms)));
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(remaining_total_ms));
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, static_cast<long>(
        std::max<std::uint32_t>(1, effective_idle_timeout_ms / 1000)));
    curl_easy_setopt(curl.get(), CURLOPT_MAXFILESIZE_LARGE,
                     static_cast<curl_off_t>(max_single_content_bytes));
    curl_easy_setopt(curl.get(), CURLOPT_HTTP_CONTENT_DECODING, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef CURLSSLOPT_NATIVE_CA
    curl_easy_setopt(curl.get(), CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);
#endif
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
    if (!test_ca_bundle.empty()) {
        curl_easy_setopt(
            curl.get(),
            CURLOPT_CAINFO,
            test_ca_bundle.c_str());
    }
#else
    static_cast<void>(test_ca_bundle_path);
#endif
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "GDSpatial/1 internal-core");
    curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, header_callback);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &callback);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, body_callback);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &callback);

    result.curl_code = curl_easy_perform(curl.get());
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status >= 0 && status <= std::numeric_limits<std::uint16_t>::max()) {
        result.status_code = static_cast<std::uint16_t>(status);
    }
    if (result.curl_code != CURLE_OK && result.error_category.empty()) {
        result.error_category = curl_error_category(result.curl_code);
    }
    if (result.curl_code == CURLE_OK && callback.content_length.has_value() &&
        result.bytes.size() != *callback.content_length && result.status_code != 204 &&
        result.status_code != 304) {
        result.curl_code = CURLE_PARTIAL_FILE;
        result.error_category = std::string(error_truncated);
    }
    if (result.reserved_bytes > result.bytes.size()) {
        spatial_raw_byte_budget_release(result.reserved_bytes - result.bytes.size());
        result.reserved_bytes = result.bytes.size();
    }
    return result;
}

class HttpAssetResponse final : public CesiumAsync::IAssetResponse {
public:
    HttpAssetResponse(
        std::uint16_t status_code,
        std::string content_type,
        CesiumAsync::HttpHeaders headers,
        std::vector<std::byte> bytes,
        std::uint64_t reserved_bytes,
        std::string error_category)
        : status_code_(status_code),
          content_type_(std::move(content_type)),
          headers_(std::move(headers)),
          bytes_(std::move(bytes)),
          reserved_bytes_(reserved_bytes) {
        headers_.insert_or_assign("content-type", content_type_);
        headers_.insert_or_assign(
            "x-gdspatial-error-category", std::move(error_category));
    }

    ~HttpAssetResponse() override {
        spatial_raw_byte_budget_release(reserved_bytes_);
    }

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
        return {bytes_.data(), bytes_.size()};
    }

private:
    std::uint16_t status_code_;
    std::string content_type_;
    CesiumAsync::HttpHeaders headers_;
    std::vector<std::byte> bytes_;
    std::uint64_t reserved_bytes_;
};

class HttpAssetRequest final : public CesiumAsync::IAssetRequest {
public:
    HttpAssetRequest(
        std::string method,
        std::string redacted_url,
        std::unique_ptr<CesiumAsync::IAssetResponse> response)
        : method_(std::move(method)),
          redacted_url_(std::move(redacted_url)),
          response_(std::move(response)) {}

    [[nodiscard]] const std::string& method() const override {
        return method_;
    }
    [[nodiscard]] const std::string& url() const override {
        return redacted_url_;
    }
    [[nodiscard]] const CesiumAsync::HttpHeaders& headers() const override {
        return headers_;
    }
    [[nodiscard]] const CesiumAsync::IAssetResponse* response() const override {
        return response_.get();
    }

private:
    std::string method_;
    std::string redacted_url_;
    CesiumAsync::HttpHeaders headers_;
    std::unique_ptr<CesiumAsync::IAssetResponse> response_;
};

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest> make_http_response(
    std::string redacted_url,
    std::uint16_t status,
    std::string error_category,
    AttemptResult attempt = {}) {
    std::string content_type = attempt.content_type.empty()
                                   ? "application/octet-stream"
                                   : std::move(attempt.content_type);
    const std::uint64_t reserved = std::exchange(attempt.reserved_bytes, 0);
    return std::make_shared<HttpAssetRequest>(
        "GET",
        std::move(redacted_url),
        std::make_unique<HttpAssetResponse>(
            status,
            std::move(content_type),
            std::move(attempt.headers),
            std::move(attempt.bytes),
            reserved,
            std::move(error_category)));
}

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest> reject_http(
    std::string redacted_url,
    std::uint16_t status,
    std::string_view category) {
    http_process_state().rejected_requests.fetch_add(1, std::memory_order_relaxed);
    return make_http_response(
        std::move(redacted_url), status, std::string(category));
}

void append_cache_component(std::string& key, std::string_view value) {
    key += std::to_string(value.size());
    key.push_back(':');
    key.append(value);
    key.push_back(';');
}

[[nodiscard]] std::string make_cache_policy_partition(
    const GodotHttpAssetAccessorOptions& options,
    const std::unordered_set<std::string>& allowed_origins,
    bool allow_loopback_https_for_tests) {
    bool test_policy = options.allow_loopback_http_for_tests ||
                       allow_loopback_https_for_tests;
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
    test_policy = test_policy || !options.test_ca_bundle_path.empty() ||
                  options.test_connect_timeout_ms != 0 ||
                  options.test_idle_timeout_ms != 0 ||
                  options.test_total_timeout_ms != 0;
#endif
    std::vector<std::string> sorted_origins(
        allowed_origins.begin(), allowed_origins.end());
    std::sort(sorted_origins.begin(), sorted_origins.end());
    std::string partition =
        test_policy ? "explicit-test-policy-v1;" : "production-policy-v1;";
    append_cache_component(
        partition,
        options.allow_loopback_http_for_tests ? "loopback-http" : "no-http");
    append_cache_component(
        partition,
        allow_loopback_https_for_tests ? "loopback-https" : "no-loopback-https");
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
    if (test_policy) {
        append_cache_component(partition, options.test_ca_bundle_path);
        append_cache_component(
            partition,
            std::to_string(options.test_connect_timeout_ms));
        append_cache_component(
            partition,
            std::to_string(options.test_idle_timeout_ms));
        append_cache_component(
            partition,
            std::to_string(options.test_total_timeout_ms));
    }
#endif
    for (const std::string& origin : sorted_origins) {
        append_cache_component(partition, origin);
    }
    return partition;
}

struct HttpAccessorContext final {
    explicit HttpAccessorContext(GodotHttpAssetAccessorOptions source_options)
        : options(std::move(source_options)) {
        if (options.allowed_origins.empty() || options.credential_partition.empty() ||
            options.credential_partition.size() > 256 ||
            contains_control(options.credential_partition)) {
            return;
        }
#ifdef GDSPATIAL_HTTP_TEST_HOOKS
        allow_loopback_https_for_tests =
            options.allow_loopback_https_for_tests;
        if (!allow_loopback_https_for_tests &&
            (!options.test_ca_bundle_path.empty() ||
             options.test_connect_timeout_ms != 0 ||
             options.test_idle_timeout_ms != 0 ||
             options.test_total_timeout_ms != 0)) {
            return;
        }
        if (options.test_ca_bundle_path.size() > max_uri_bytes ||
            contains_control(options.test_ca_bundle_path)) {
            return;
        }
        test_ca_bundle_path = options.test_ca_bundle_path;
        if (options.test_connect_timeout_ms != 0) {
            if (options.test_connect_timeout_ms > connect_timeout_ms) {
                return;
            }
            effective_connect_timeout_ms = options.test_connect_timeout_ms;
        }
        if (options.test_idle_timeout_ms != 0) {
            if (options.test_idle_timeout_ms > idle_timeout_ms) {
                return;
            }
            effective_idle_timeout_ms = options.test_idle_timeout_ms;
        }
        if (options.test_total_timeout_ms != 0) {
            if (options.test_total_timeout_ms > total_timeout_ms) {
                return;
            }
            effective_total_timeout_ms = options.test_total_timeout_ms;
        }
#endif
        for (const std::string& origin : options.allowed_origins) {
            const std::optional<RemoteUri> parsed =
                parse_remote_uri(
                    origin,
                    options.allow_loopback_http_for_tests,
                    allow_loopback_https_for_tests);
            if (!parsed || parsed->canonical != parsed->origin + "/") {
                return;
            }
            allowed_origins.insert(parsed->origin);
        }
        valid = allowed_origins.size() == options.allowed_origins.size();
        if (valid) {
            cache_policy_partition = make_cache_policy_partition(
                options,
                allowed_origins,
                allow_loopback_https_for_tests);
        }
    }

    [[nodiscard]] bool origin_allowed(std::string_view origin) const {
        return allowed_origins.contains(std::string(origin));
    }

    GodotHttpAssetAccessorOptions options;
    std::unordered_set<std::string> allowed_origins;
    std::uint32_t effective_connect_timeout_ms = connect_timeout_ms;
    std::uint32_t effective_idle_timeout_ms = idle_timeout_ms;
    std::uint32_t effective_total_timeout_ms = total_timeout_ms;
    std::string test_ca_bundle_path;
    std::string cache_policy_partition;
    bool allow_loopback_https_for_tests = false;
    bool valid = false;
};

struct CacheSafeHeader final {
    std::string name;
    std::string value;
};

struct CacheRequestDescriptor final {
    std::string seed;
    std::string cache_policy_partition;
    std::string credential_partition;
    std::vector<CacheSafeHeader> headers;
};

[[nodiscard]] std::optional<CacheRequestDescriptor> make_cache_request_descriptor(
    const HttpAccessorContext& context,
    const std::string& input_url,
    const std::vector<CesiumAsync::IAssetAccessor::THeader>& input_headers) {
    if (!context.valid) {
        return std::nullopt;
    }
    const std::optional<RemoteUri> uri = parse_remote_uri(
        input_url,
        context.options.allow_loopback_http_for_tests,
        context.allow_loopback_https_for_tests);
    if (!uri || !context.origin_allowed(uri->origin)) {
        return std::nullopt;
    }
    const std::optional<std::vector<RequestHeader>> normalized =
        normalize_headers(input_headers);
    if (!normalized) {
        return std::nullopt;
    }

    CacheRequestDescriptor descriptor;
    descriptor.cache_policy_partition = context.cache_policy_partition;
    descriptor.credential_partition = context.options.credential_partition;
    descriptor.headers.reserve(normalized->size());
    for (const RequestHeader& header : *normalized) {
        const std::string lower_name = ascii_lower(header.name);
        if (lower_name == "expect") {
            continue;
        }
        descriptor.headers.push_back({
            lower_name,
            header.sensitive ? "@credential-partition" : header.value,
        });
    }
    std::sort(
        descriptor.headers.begin(),
        descriptor.headers.end(),
        [](const CacheSafeHeader& left, const CacheSafeHeader& right) {
            return left.name < right.name ||
                   (left.name == right.name && left.value < right.value);
        });

    append_cache_component(descriptor.seed, descriptor.cache_policy_partition);
    append_cache_component(descriptor.seed, uri->redacted);
    append_cache_component(descriptor.seed, "GET");
    append_cache_component(descriptor.seed, descriptor.credential_partition);
    for (const CacheSafeHeader& header : descriptor.headers) {
        append_cache_component(descriptor.seed, header.name);
        append_cache_component(descriptor.seed, header.value);
    }
    return descriptor;
}

[[nodiscard]] std::optional<std::string_view> response_header(
    const CesiumAsync::HttpHeaders& headers,
    std::string_view lower_name) {
    for (const auto& [name, value] : headers) {
        if (ascii_lower(name) == lower_name) {
            return value;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::chrono::seconds> cache_freshness(
    const CesiumAsync::HttpHeaders& headers) {
    const std::optional<std::string_view> cache_control =
        response_header(headers, "cache-control");
    if (!cache_control) {
        return std::nullopt;
    }

    std::optional<std::uint64_t> max_age;
    std::size_t cursor = 0;
    while (cursor <= cache_control->size()) {
        const std::size_t end = cache_control->find(',', cursor);
        std::string_view directive = trim_ascii(cache_control->substr(
            cursor,
            end == std::string_view::npos ? cache_control->size() - cursor
                                          : end - cursor));
        const std::string lower = ascii_lower(directive);
        if (lower == "no-store" || lower == "no-cache") {
            return std::nullopt;
        }
        constexpr std::string_view prefix = "max-age=";
        if (lower.starts_with(prefix)) {
            std::string_view value = trim_ascii(directive.substr(prefix.size()));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = value.substr(1, value.size() - 2);
            }
            std::uint64_t parsed_value = 0;
            const auto parsed = std::from_chars(
                value.data(), value.data() + value.size(), parsed_value);
            if (value.empty() || parsed.ec != std::errc() ||
                parsed.ptr != value.data() + value.size()) {
                return std::nullopt;
            }
            max_age = max_age ? std::min(*max_age, parsed_value) : parsed_value;
        }
        if (end == std::string_view::npos) {
            break;
        }
        cursor = end + 1;
    }
    if (!max_age || *max_age == 0) {
        return std::nullopt;
    }

    std::uint64_t age = 0;
    if (const std::optional<std::string_view> age_header =
            response_header(headers, "age");
        age_header.has_value()) {
        const auto parsed = std::from_chars(
            age_header->data(), age_header->data() + age_header->size(), age);
        if (age_header->empty() || parsed.ec != std::errc() ||
            parsed.ptr != age_header->data() + age_header->size()) {
            return std::nullopt;
        }
    }
    if (age >= *max_age) {
        return std::nullopt;
    }
    const std::uint64_t remaining = std::min<std::uint64_t>(
        *max_age - age,
        max_in_memory_freshness_seconds);
    return std::chrono::seconds(remaining);
}

[[nodiscard]] std::optional<std::vector<std::string>> cache_vary_names(
    const CesiumAsync::HttpHeaders& headers) {
    const std::optional<std::string_view> vary = response_header(headers, "vary");
    if (!vary) {
        return std::vector<std::string>{};
    }

    std::vector<std::string> names;
    std::size_t cursor = 0;
    while (cursor <= vary->size()) {
        const std::size_t end = vary->find(',', cursor);
        const std::string_view item = trim_ascii(vary->substr(
            cursor,
            end == std::string_view::npos ? vary->size() - cursor : end - cursor));
        const std::string lower = ascii_lower(item);
        if (lower == "*" || !valid_header_name(lower) || names.size() >= 32) {
            return std::nullopt;
        }
        names.push_back(lower);
        if (end == std::string_view::npos) {
            break;
        }
        cursor = end + 1;
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

[[nodiscard]] std::string cache_vary_value(
    const CacheRequestDescriptor& descriptor,
    std::string_view lower_name) {
    std::string value;
    if (sensitive_header(lower_name)) {
        append_cache_component(value, descriptor.credential_partition);
        return value;
    }
    for (const CacheSafeHeader& header : descriptor.headers) {
        if (header.name == lower_name) {
            append_cache_component(value, header.value);
        }
    }
    return value;
}

struct CacheStoreCandidate final {
    std::string raw_key;
    std::string tenant_partition;
    std::chrono::steady_clock::time_point expires_at;
    std::uint64_t bytes = 0;
};

[[nodiscard]] std::optional<CacheStoreCandidate> make_cache_store_candidate(
    const CacheRequestDescriptor& descriptor,
    const std::shared_ptr<CesiumAsync::IAssetRequest>& request) {
    if (!request || request->method() != "GET" || request->response() == nullptr ||
        request->response()->statusCode() != 200 ||
        request->response()->data().size() > max_in_memory_raw_cache_bytes) {
        return std::nullopt;
    }
    const CesiumAsync::HttpHeaders& response_headers =
        request->response()->headers();
    const std::optional<std::string_view> category =
        response_header(response_headers, "x-gdspatial-error-category");
    const std::optional<std::string_view> etag =
        response_header(response_headers, "etag");
    const std::optional<std::chrono::seconds> freshness =
        cache_freshness(response_headers);
    const std::optional<std::vector<std::string>> vary_names =
        cache_vary_names(response_headers);
    if (!category || *category != error_none || !etag || etag->empty() ||
        contains_control(*etag) || !freshness || !vary_names) {
        return std::nullopt;
    }

    CacheStoreCandidate candidate;
    candidate.tenant_partition = descriptor.credential_partition;
    candidate.expires_at = std::chrono::steady_clock::now() + *freshness;
    candidate.bytes = request->response()->data().size();
    append_cache_component(candidate.raw_key, descriptor.cache_policy_partition);
    append_cache_component(candidate.raw_key, request->url());
    append_cache_component(candidate.raw_key, request->method());
    append_cache_component(candidate.raw_key, request->response()->contentType());
    append_cache_component(candidate.raw_key, descriptor.credential_partition);
    append_cache_component(candidate.raw_key, "identity");
    for (const std::string& name : *vary_names) {
        append_cache_component(candidate.raw_key, name);
        append_cache_component(
            candidate.raw_key,
            cache_vary_value(descriptor, name));
    }
    append_cache_component(candidate.raw_key, *etag);
    return candidate;
}

struct HttpRawCacheSnapshot final {
    std::uint64_t entries = 0;
    std::uint64_t bytes = 0;
    std::uint64_t tenant_partitions = 0;
};

class HttpRawCacheCoordinator final {
public:
    struct Inflight final {
        std::condition_variable ready;
        std::shared_ptr<CesiumAsync::IAssetRequest> request;
        std::exception_ptr failure;
        bool complete = false;
    };

private:
    struct Entry final {
        std::shared_ptr<CesiumAsync::IAssetRequest> request;
        std::string tenant_partition;
        std::chrono::steady_clock::time_point expires_at;
        std::uint64_t bytes = 0;
        std::uint64_t last_use = 0;
    };

public:
    struct BeginResult final {
        bool leader = false;
        std::shared_ptr<CesiumAsync::IAssetRequest> request;
        std::shared_ptr<Inflight> inflight;
    };

    [[nodiscard]] BeginResult begin(const CacheRequestDescriptor& descriptor) {
        std::unique_lock lock(mutex_);
        prune_expired_locked(std::chrono::steady_clock::now());
        if (const auto alias = aliases_.find(descriptor.seed);
            alias != aliases_.end()) {
            if (auto entry = entries_.find(alias->second); entry != entries_.end()) {
                entry->second.last_use = ++use_counter_;
                http_process_state().raw_cache_hits.fetch_add(
                    1,
                    std::memory_order_relaxed);
                return {false, entry->second.request, {}};
            }
            aliases_.erase(alias);
        }
        if (const auto active = inflight_.find(descriptor.seed);
            active != inflight_.end()) {
            const std::shared_ptr<Inflight> flight = active->second;
            http_process_state().coalesced_requests.fetch_add(
                1,
                std::memory_order_relaxed);
            flight->ready.wait(lock, [&flight] { return flight->complete; });
            if (flight->failure) {
                std::rethrow_exception(flight->failure);
            }
            return {false, flight->request, {}};
        }

        auto flight = std::make_shared<Inflight>();
        inflight_.insert_or_assign(descriptor.seed, flight);
        http_process_state().raw_cache_misses.fetch_add(
            1,
            std::memory_order_relaxed);
        return {true, {}, std::move(flight)};
    }

    void complete(
        const CacheRequestDescriptor& descriptor,
        const std::shared_ptr<Inflight>& flight,
        const std::shared_ptr<CesiumAsync::IAssetRequest>& request,
        std::exception_ptr failure = {}) noexcept {
        std::optional<CacheStoreCandidate> candidate;
        try {
            candidate = make_cache_store_candidate(descriptor, request);
        } catch (...) {
            candidate.reset();
        }

        std::unique_lock lock(mutex_);
        if (candidate) {
            try {
                store_locked(descriptor.seed, *candidate, request);
            } catch (...) {
                // A cache bookkeeping allocation failure must not discard a
                // valid bounded transport response.
            }
        }
        flight->request = request;
        flight->failure = std::move(failure);
        flight->complete = true;
        if (const auto found = inflight_.find(descriptor.seed);
            found != inflight_.end() && found->second == flight) {
            inflight_.erase(found);
        }
        lock.unlock();
        flight->ready.notify_all();
    }

    void tick() noexcept {
        std::scoped_lock lock(mutex_);
        prune_expired_locked(std::chrono::steady_clock::now());
    }

    [[nodiscard]] HttpRawCacheSnapshot snapshot() const noexcept {
        std::scoped_lock lock(mutex_);
        std::uint64_t tenant_partitions = 0;
        for (const auto& [key, entry] : entries_) {
            bool first_for_tenant = true;
            for (const auto& [other_key, other_entry] : entries_) {
                if (other_entry.tenant_partition == entry.tenant_partition &&
                    other_key < key) {
                    first_for_tenant = false;
                    break;
                }
            }
            if (first_for_tenant) {
                ++tenant_partitions;
            }
        }
        return {
            entries_.size(),
            bytes_,
            tenant_partitions,
        };
    }

#ifdef GDSPATIAL_HTTP_TEST_HOOKS
    void clear_for_tests() noexcept {
        std::scoped_lock lock(mutex_);
        entries_.clear();
        aliases_.clear();
        bytes_ = 0;
    }
#endif

private:
    void erase_aliases_for_key_locked(std::string_view raw_key) {
        std::erase_if(aliases_, [&](const auto& alias) {
            return alias.second == raw_key;
        });
    }

    void erase_entry_locked(
        const std::unordered_map<std::string, Entry>::iterator& found) {
        bytes_ -= found->second.bytes;
        const std::string raw_key = found->first;
        entries_.erase(found);
        erase_aliases_for_key_locked(raw_key);
        http_process_state().raw_cache_evictions.fetch_add(
            1,
            std::memory_order_relaxed);
    }

    void prune_expired_locked(std::chrono::steady_clock::time_point now) {
        for (auto entry = entries_.begin(); entry != entries_.end();) {
            if (entry->second.expires_at <= now) {
                const auto expired = entry++;
                erase_entry_locked(expired);
            } else {
                ++entry;
            }
        }
    }

    void store_locked(
        const std::string& seed,
        const CacheStoreCandidate& candidate,
        const std::shared_ptr<CesiumAsync::IAssetRequest>& request) {
        if (const auto existing = entries_.find(candidate.raw_key);
            existing != entries_.end()) {
            existing->second.last_use = ++use_counter_;
            existing->second.expires_at = candidate.expires_at;
            aliases_.insert_or_assign(seed, candidate.raw_key);
            return;
        }
        while (!entries_.empty() &&
               (entries_.size() >= max_in_memory_raw_cache_entries ||
                candidate.bytes > max_in_memory_raw_cache_bytes - bytes_)) {
            const auto oldest = std::min_element(
                entries_.begin(),
                entries_.end(),
                [](const auto& left, const auto& right) {
                    return left.second.last_use < right.second.last_use;
                });
            erase_entry_locked(oldest);
        }
        if (candidate.bytes > max_in_memory_raw_cache_bytes - bytes_) {
            return;
        }
        entries_.emplace(
            candidate.raw_key,
            Entry{
                request,
                candidate.tenant_partition,
                candidate.expires_at,
                candidate.bytes,
                ++use_counter_,
            });
        bytes_ += candidate.bytes;
        aliases_.insert_or_assign(seed, candidate.raw_key);
        http_process_state().raw_cache_stores.fetch_add(
            1,
            std::memory_order_relaxed);
    }

    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> entries_;
    std::unordered_map<std::string, std::string> aliases_;
    std::unordered_map<std::string, std::shared_ptr<Inflight>> inflight_;
    std::uint64_t bytes_ = 0;
    std::uint64_t use_counter_ = 0;
};

HttpRawCacheCoordinator& http_raw_cache() noexcept {
    static HttpRawCacheCoordinator cache;
    return cache;
}

[[nodiscard]] std::shared_ptr<CesiumAsync::IAssetRequest> execute_http_get(
    const HttpAccessorContext& context,
    const std::string& input_url,
    const std::vector<CesiumAsync::IAssetAccessor::THeader>& input_headers) {
    HttpProcessState& state = http_process_state();
    std::optional<RemoteUri> current = parse_remote_uri(
        input_url,
        context.options.allow_loopback_http_for_tests,
        context.allow_loopback_https_for_tests);
    const std::string initial_redacted = current ? current->redacted : "[REDACTED_URI]";
    if (!context.valid) {
        return reject_http(initial_redacted, 500, error_invalid_options);
    }
    if (!current) {
        return reject_http(initial_redacted, 403, error_scheme);
    }
    if (!context.origin_allowed(current->origin)) {
        return reject_http(current->redacted, 403, error_origin);
    }
    std::optional<std::vector<RequestHeader>> normalized =
        normalize_headers(input_headers);
    if (!normalized) {
        return reject_http(current->redacted, 400, error_invalid_header);
    }
    std::vector<RequestHeader> headers = std::move(*normalized);

    const auto started = std::chrono::steady_clock::now();
    std::uint32_t retry_count = 0;
    std::uint32_t redirect_count = 0;
    auto schedule_retry = [&]() {
        if (retry_count >= max_retries) {
            return false;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        const std::uint32_t delay_ms = 10 * (retry_count + 1);
        if (elapsed.count() < 0 ||
            static_cast<std::uint64_t>(elapsed.count()) + delay_ms >=
                context.effective_total_timeout_ms) {
            return false;
        }
        ++retry_count;
        state.retries.fetch_add(1, std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        return true;
    };
    while (true) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        if (elapsed.count() >= context.effective_total_timeout_ms) {
            state.timeout_failures.fetch_add(1, std::memory_order_relaxed);
            return reject_http(current->redacted, 504, error_timeout);
        }
        const std::uint32_t remaining =
            context.effective_total_timeout_ms -
            static_cast<std::uint32_t>(elapsed.count());
        std::string resolution_error;
        const std::optional<ResolvedAddress> resolved =
            resolve_effective_address(*current, resolution_error);
        if (!resolved) {
            if (resolution_error == error_dns && schedule_retry()) {
                continue;
            }
            return reject_http(
                current->redacted,
                resolution_error == error_private_address ? 403 : 502,
                resolution_error);
        }

        AttemptResult attempt = perform_attempt(
            *current,
            *resolved,
            headers,
            context.effective_connect_timeout_ms,
            context.effective_idle_timeout_ms,
            context.test_ca_bundle_path,
            remaining);
        if (attempt.curl_code != CURLE_OK) {
            const std::string category = attempt.error_category.empty()
                                             ? curl_error_category(attempt.curl_code)
                                             : attempt.error_category;
            if (retryable_curl(attempt.curl_code) && schedule_retry()) {
                continue;
            }
            const std::uint16_t status = category == error_timeout ? 504 :
                                         category == error_content_limit ? 413 :
                                         category == error_process_budget ? 429 : 502;
            return reject_http(current->redacted, status, category);
        }

        if (redirect_status(attempt.status_code)) {
            const auto location = attempt.headers.find("location");
            if (location == attempt.headers.end()) {
                return reject_http(
                    current->redacted, 502, error_redirect_location);
            }
            if (redirect_count >= max_redirects) {
                return reject_http(current->redacted, 508, error_redirect_limit);
            }
            const std::optional<std::string> redirected_url =
                resolve_redirect_uri(current->canonical, location->second);
            const std::optional<RemoteUri> redirected = redirected_url
                ? parse_remote_uri(
                      *redirected_url,
                      context.options.allow_loopback_http_for_tests,
                      context.allow_loopback_https_for_tests)
                : std::nullopt;
            if (!redirected) {
                return reject_http(
                    current->redacted, 403, error_redirect_location);
            }
            if (current->scheme == "https" && redirected->scheme != "https") {
                return reject_http(
                    current->redacted, 403, error_https_downgrade);
            }
            if (!context.origin_allowed(redirected->origin)) {
                return reject_http(redirected->redacted, 403, error_origin);
            }
            if (redirected->origin != current->origin) {
                const std::uint64_t stripped = strip_sensitive_headers(headers);
                state.cross_origin_sensitive_headers_stripped.fetch_add(
                    stripped,
                    std::memory_order_relaxed);
            }
            current = redirected;
            ++redirect_count;
            state.redirects.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        if (retryable_status(attempt.status_code) && schedule_retry()) {
            continue;
        }

        state.successful_requests.fetch_add(1, std::memory_order_relaxed);
        state.bytes_served.fetch_add(attempt.bytes.size(), std::memory_order_relaxed);
        return make_http_response(
            current->redacted,
            attempt.status_code,
            std::string(error_none),
            std::move(attempt));
    }
}

class GodotHttpAssetAccessor final : public CesiumAsync::IAssetAccessor {
public:
    explicit GodotHttpAssetAccessor(GodotHttpAssetAccessorOptions options)
        : context_(std::make_shared<HttpAccessorContext>(std::move(options))) {}

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        const std::vector<THeader>& headers = {}) override {
        const std::shared_ptr<HttpAccessorContext> context = context_;
        return async_system.runInWorkerThread(
            [context, url, headers]() {
                http_process_state().requests.fetch_add(1, std::memory_order_relaxed);
                std::optional<CacheRequestDescriptor> descriptor;
                try {
                    descriptor = make_cache_request_descriptor(*context, url, headers);
                } catch (...) {
                    descriptor.reset();
                }
                if (!descriptor) {
                    return execute_http_get(*context, url, headers);
                }

                HttpRawCacheCoordinator::BeginResult cache_begin;
                try {
                    cache_begin = http_raw_cache().begin(*descriptor);
                } catch (...) {
                    return execute_http_get(*context, url, headers);
                }
                if (!cache_begin.leader) {
                    return cache_begin.request;
                }
                try {
                    std::shared_ptr<CesiumAsync::IAssetRequest> request =
                        execute_http_get(*context, url, headers);
                    http_raw_cache().complete(
                        *descriptor,
                        cache_begin.inflight,
                        request);
                    return request;
                } catch (...) {
                    http_raw_cache().complete(
                        *descriptor,
                        cache_begin.inflight,
                        {},
                        std::current_exception());
                    throw;
                }
            });
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers = {},
        const std::span<const std::byte>& content_payload = {}) override {
        if (verb == "GET" && content_payload.empty()) {
            return get(async_system, url, headers);
        }
        http_process_state().requests.fetch_add(1, std::memory_order_relaxed);
        return async_system.createResolvedFuture<std::shared_ptr<CesiumAsync::IAssetRequest>>(
            reject_http("[REDACTED_URI]", 405, error_method));
    }

    void tick() noexcept override {
        http_raw_cache().tick();
    }

private:
    std::shared_ptr<HttpAccessorContext> context_;
};

} // namespace

const GodotHttpAssetAccessorContract& godot_http_asset_accessor_contract() noexcept {
    static constexpr GodotHttpAssetAccessorContract contract{
        "gdspatial.core.godot_http_asset_accessor.internal.v1",
        GDSPATIAL_ACCESSOR_THREAT_MODEL_ID,
        "libcurl via approved Cesium Native dependency graph",
        max_uri_bytes,
        max_response_header_bytes,
        max_single_content_bytes,
        max_process_inflight_raw_bytes,
        connect_timeout_ms,
        idle_timeout_ms,
        total_timeout_ms,
        max_retries,
        max_redirects,
        true,
        true,
        true,
        false,
        true,
        true,
        false,
        max_in_memory_raw_cache_bytes,
        max_in_memory_raw_cache_entries,
        max_in_memory_freshness_seconds,
        cache_identity_fields,
        true,
        true,
        false,
    };
    return contract;
}

std::shared_ptr<CesiumAsync::IAssetAccessor>
make_godot_http_asset_accessor(GodotHttpAssetAccessorOptions options) {
    return std::make_shared<GodotHttpAssetAccessor>(std::move(options));
}

GodotHttpAssetAccessorSnapshot godot_http_asset_accessor_snapshot() noexcept {
    const HttpProcessState& state = http_process_state();
    const SpatialRawByteBudgetSnapshot budget = spatial_raw_byte_budget_snapshot();
    const HttpRawCacheSnapshot cache = http_raw_cache().snapshot();
    return {
        state.requests.load(std::memory_order_relaxed),
        state.successful_requests.load(std::memory_order_relaxed),
        state.rejected_requests.load(std::memory_order_relaxed),
        state.retries.load(std::memory_order_relaxed),
        state.redirects.load(std::memory_order_relaxed),
        state.cross_origin_sensitive_headers_stripped.load(
            std::memory_order_relaxed),
        state.bytes_served.load(std::memory_order_relaxed),
        budget.inflight_bytes,
        budget.peak_inflight_bytes,
        state.tls_failures.load(std::memory_order_relaxed),
        state.timeout_failures.load(std::memory_order_relaxed),
        state.raw_cache_hits.load(std::memory_order_relaxed),
        state.raw_cache_misses.load(std::memory_order_relaxed),
        state.coalesced_requests.load(std::memory_order_relaxed),
        state.raw_cache_stores.load(std::memory_order_relaxed),
        state.raw_cache_evictions.load(std::memory_order_relaxed),
        cache.entries,
        cache.bytes,
        cache.tenant_partitions,
        false,
    };
}

#ifdef GDSPATIAL_HTTP_TEST_HOOKS
void godot_http_asset_cache_clear_for_tests() noexcept {
    http_raw_cache().clear_for_tests();
}
#endif

} // namespace gdspatial
