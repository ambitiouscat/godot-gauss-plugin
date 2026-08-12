#include <gdspatial/core/spatial_decompression_guard.h>

#include <algorithm>

#ifndef GDSPATIAL_DECOMPRESSION_GUARD_ID
#error "GDSPATIAL_DECOMPRESSION_GUARD_ID must come from the checked Core graph"
#endif

#ifndef GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES
#error "GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES must come from the threat model"
#endif

#ifndef GDSPATIAL_MAX_DECOMPRESSED_BYTES_PER_CONTENT
#error "GDSPATIAL_MAX_DECOMPRESSED_BYTES_PER_CONTENT must come from the threat model"
#endif

#ifndef GDSPATIAL_MAX_COMPRESSION_RATIO
#error "GDSPATIAL_MAX_COMPRESSION_RATIO must come from the threat model"
#endif

namespace gdspatial {
namespace {

constexpr std::uint64_t max_compressed_bytes =
    GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES;
constexpr std::uint64_t max_decompressed_bytes =
    GDSPATIAL_MAX_DECOMPRESSED_BYTES_PER_CONTENT;
constexpr std::uint64_t max_compression_ratio = GDSPATIAL_MAX_COMPRESSION_RATIO;

} // namespace

SpatialDecompressionGuard::SpatialDecompressionGuard(
    std::uint64_t compressed_bytes) noexcept
    : compressed_bytes_(compressed_bytes) {
    if (compressed_bytes == 0 || compressed_bytes > max_compressed_bytes) {
        return;
    }
    maximum_output_for_input_ =
        compressed_bytes > max_decompressed_bytes / max_compression_ratio
            ? max_decompressed_bytes
            : std::min(
                  max_decompressed_bytes,
                  compressed_bytes * max_compression_ratio);
    result_ = SpatialDecompressionResult::accepted;
}

SpatialDecompressionResult SpatialDecompressionGuard::admit_output_chunk(
    std::uint64_t output_bytes) noexcept {
    if (result_ != SpatialDecompressionResult::accepted || output_bytes == 0) {
        return result_;
    }
    if (output_bytes > max_decompressed_bytes - admitted_output_bytes_) {
        result_ = SpatialDecompressionResult::decompressed_byte_limit;
        return result_;
    }
    const std::uint64_t candidate = admitted_output_bytes_ + output_bytes;
    if (candidate > maximum_output_for_input_) {
        result_ = maximum_output_for_input_ == max_decompressed_bytes
                      ? SpatialDecompressionResult::decompressed_byte_limit
                      : SpatialDecompressionResult::compression_ratio_limit;
        return result_;
    }
    admitted_output_bytes_ = candidate;
    return result_;
}

SpatialDecompressionSnapshot SpatialDecompressionGuard::snapshot() const noexcept {
    return {
        compressed_bytes_,
        admitted_output_bytes_,
        maximum_output_for_input_,
        result_,
    };
}

const SpatialDecompressionContract& spatial_decompression_contract() noexcept {
    static constexpr SpatialDecompressionContract contract{
        GDSPATIAL_DECOMPRESSION_GUARD_ID,
        max_compressed_bytes,
        max_decompressed_bytes,
        max_compression_ratio,
        true,
        false,
    };
    return contract;
}

std::string_view spatial_decompression_result_name(
    SpatialDecompressionResult result) noexcept {
    switch (result) {
        case SpatialDecompressionResult::accepted:
            return "ACCEPTED";
        case SpatialDecompressionResult::invalid_compressed_size:
            return "INVALID_COMPRESSED_SIZE";
        case SpatialDecompressionResult::decompressed_byte_limit:
            return "DECOMPRESSED_BYTE_LIMIT";
        case SpatialDecompressionResult::compression_ratio_limit:
            return "COMPRESSION_RATIO_LIMIT";
    }
    return "UNKNOWN";
}

} // namespace gdspatial
