#include <gdspatial/gaussian/legacy_ldg_chunk_builder.h>

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string_view>

namespace {

[[nodiscard]] bool parse_u32(
    std::string_view text,
    std::uint32_t& result) noexcept {
    const char* const first = text.data();
    const char* const last = first + text.size();
    const auto parsed = std::from_chars(first, last, result);
    return parsed.ec == std::errc{} && parsed.ptr == last && result != 0;
}

void usage() {
    std::cerr
        << "Usage: gdspatial_legacy_ldg_chunk_builder <tileSet.json> "
           "<output-root> [--max-chunk-splats N] [--overwrite]\n"
           "       gdspatial_legacy_ldg_chunk_builder --verify "
           "<tileSet.json> <artifact-root>\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        usage();
        return 2;
    }
    if (std::string_view(argv[1]) == "--verify") {
        if (argc != 4) {
            usage();
            return 2;
        }
        const gdspatial::gaussian::LegacyLdgChunkVerifyResult result =
            gdspatial::gaussian::verify_legacy_ldg_chunk_artifacts(
                std::filesystem::path(argv[2]),
                std::filesystem::path(argv[3]));
        if (!result.accepted()) {
            std::cerr << "ERROR " << result.diagnostic << '\n';
            return 1;
        }
        std::cout << "VERIFIED contents=" << result.content_count
                  << " chunks=" << result.chunk_count
                  << " points=" << result.point_count
                  << " payload_bytes=" << result.payload_bytes << '\n';
        return 0;
    }
    gdspatial::gaussian::LegacyLdgChunkBuildOptions options;
    for (int index = 3; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--overwrite") {
            options.overwrite = true;
        } else if (argument == "--max-chunk-splats" && index + 1 < argc) {
            ++index;
            if (!parse_u32(argv[index], options.maximum_source_splats_per_chunk)) {
                usage();
                return 2;
            }
        } else {
            usage();
            return 2;
        }
    }
    const gdspatial::gaussian::LegacyLdgChunkBuildResult result =
        gdspatial::gaussian::build_legacy_ldg_chunk_artifacts(
            std::filesystem::path(argv[1]),
            std::filesystem::path(argv[2]),
            options);
    if (!result.accepted()) {
        std::cerr << "ERROR " << result.diagnostic << '\n';
        return 1;
    }
    std::cout << result.sidecar_path.generic_string() << '\n'
              << "contents=" << result.content_count
              << " chunks=" << result.chunk_count
              << " points=" << result.point_count
              << " payload_bytes=" << result.payload_bytes << '\n';
    return 0;
}
