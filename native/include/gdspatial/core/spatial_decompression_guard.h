#pragma once

#include <cstdint>
#include <string_view>

namespace gdspatial {

enum class SpatialDecompressionResult : std::uint8_t {
    accepted,
    invalid_compressed_size,
    decompressed_byte_limit,
    compression_ratio_limit,
};

struct SpatialDecompressionContract final {
    std::string_view id;
    std::uint64_t max_compressed_bytes;
    std::uint64_t max_decompressed_bytes;
    std::uint64_t max_compression_ratio;
    bool streaming_output_admission_required;
    bool partial_output_publish_allowed;
};

struct SpatialDecompressionSnapshot final {
    std::uint64_t compressed_bytes = 0;
    std::uint64_t admitted_output_bytes = 0;
    std::uint64_t maximum_output_for_input = 0;
    SpatialDecompressionResult result =
        SpatialDecompressionResult::invalid_compressed_size;
};

class SpatialDecompressionGuard final {
public:
    explicit SpatialDecompressionGuard(std::uint64_t compressed_bytes) noexcept;

    [[nodiscard]] SpatialDecompressionResult
    admit_output_chunk(std::uint64_t output_bytes) noexcept;

    [[nodiscard]] SpatialDecompressionSnapshot snapshot() const noexcept;

private:
    std::uint64_t compressed_bytes_ = 0;
    std::uint64_t admitted_output_bytes_ = 0;
    std::uint64_t maximum_output_for_input_ = 0;
    SpatialDecompressionResult result_ =
        SpatialDecompressionResult::invalid_compressed_size;
};

[[nodiscard]] const SpatialDecompressionContract&
spatial_decompression_contract() noexcept;

[[nodiscard]] std::string_view spatial_decompression_result_name(
    SpatialDecompressionResult result) noexcept;

} // namespace gdspatial
