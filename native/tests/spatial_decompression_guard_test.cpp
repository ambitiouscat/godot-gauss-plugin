#include <gdspatial/core/spatial_decompression_guard.h>

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-decompression] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-decompression] PASS (" << checks_
                  << " checks; byte and ratio ceilings; zero partial publication)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

} // namespace

int main() {
    using namespace gdspatial;
    CheckContext check;
    const SpatialDecompressionContract& contract = spatial_decompression_contract();
    check.expect(
        contract.id == "gdspatial.core.decompression_guard.internal.v1",
        "guard identity");
    check.expect(contract.max_compressed_bytes == 536870912, "compressed ceiling");
    check.expect(contract.max_decompressed_bytes == 2147483648, "output ceiling");
    check.expect(contract.max_compression_ratio == 200, "ratio ceiling");
    check.expect(contract.streaming_output_admission_required, "streaming admission required");
    check.expect(!contract.partial_output_publish_allowed, "partial output publication forbidden");

    SpatialDecompressionGuard ratio_guard(10);
    check.expect(
        ratio_guard.admit_output_chunk(1'000) == SpatialDecompressionResult::accepted &&
            ratio_guard.admit_output_chunk(1'000) == SpatialDecompressionResult::accepted,
        "exact 200x ratio accepted across chunks");
    check.expect(
        ratio_guard.admit_output_chunk(1) ==
            SpatialDecompressionResult::compression_ratio_limit,
        "one byte over ratio rejected");
    const SpatialDecompressionSnapshot ratio_rejected = ratio_guard.snapshot();
    check.expect(
        ratio_rejected.admitted_output_bytes == 2'000 &&
            ratio_rejected.maximum_output_for_input == 2'000,
        "rejected ratio byte is not admitted");
    check.expect(
        ratio_guard.admit_output_chunk(1) ==
            SpatialDecompressionResult::compression_ratio_limit,
        "terminal ratio rejection is stable");

    SpatialDecompressionGuard output_guard(contract.max_compressed_bytes);
    check.expect(
        output_guard.admit_output_chunk(contract.max_decompressed_bytes) ==
            SpatialDecompressionResult::accepted,
        "exact decompressed ceiling accepted without allocation");
    check.expect(
        output_guard.admit_output_chunk(1) ==
            SpatialDecompressionResult::decompressed_byte_limit,
        "one byte over decompressed ceiling rejected");
    check.expect(
        output_guard.snapshot().admitted_output_bytes ==
            contract.max_decompressed_bytes,
        "over-limit output is not admitted");

    SpatialDecompressionGuard overflow_guard(contract.max_compressed_bytes);
    check.expect(
        overflow_guard.admit_output_chunk(std::numeric_limits<std::uint64_t>::max()) ==
            SpatialDecompressionResult::decompressed_byte_limit,
        "integer-overflow-sized chunk rejected before addition");
    check.expect(
        overflow_guard.snapshot().admitted_output_bytes == 0,
        "overflow rejection preserves zero admitted output");

    SpatialDecompressionGuard empty_guard(0);
    check.expect(
        empty_guard.snapshot().result ==
            SpatialDecompressionResult::invalid_compressed_size,
        "zero compressed size rejected");
    SpatialDecompressionGuard oversized_input(contract.max_compressed_bytes + 1);
    check.expect(
        oversized_input.snapshot().result ==
            SpatialDecompressionResult::invalid_compressed_size,
        "oversized compressed input rejected");

    check.expect(
        spatial_decompression_result_name(
            SpatialDecompressionResult::decompressed_byte_limit) ==
            "DECOMPRESSED_BYTE_LIMIT" &&
            spatial_decompression_result_name(
                SpatialDecompressionResult::compression_ratio_limit) ==
                "COMPRESSION_RATIO_LIMIT",
        "stable rejection categories");
    return check.finish();
}
