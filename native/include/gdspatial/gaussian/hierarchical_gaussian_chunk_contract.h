#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace gdspatial::gaussian {

inline constexpr std::string_view hierarchical_chunk_builder_identity =
    "gdspatial.gaussian.hierarchical_chunk_builder.v1";
inline constexpr std::string_view hierarchical_chunk_sidecar_schema =
    "gdspatial.gaussian.hierarchical_tileset_sidecar.v1";
inline constexpr std::string_view hierarchical_chunk_profile_identity =
    "gdspatial.gaussian.streaming_profile.v4";
inline constexpr std::string_view hierarchical_chunk_layout_identity =
    "gdspatial.gaussian.base.f32x16.v1";
inline constexpr std::string_view hierarchical_chunk_payload_identity =
    "gdgs.gaussian.payload-artifact.v1";
inline constexpr std::string_view hierarchical_chunk_manifest_schema =
    "gdspatial.gaussian.hierarchical_chunk_manifest.v1";
inline constexpr std::string_view hierarchical_chunk_source_schema =
    "gdspatial.gaussian.graphdeco_sh0_f32x17.v1";

inline constexpr std::array<std::string_view, 17>
    hierarchical_chunk_source_properties{
        "x", "y", "z", "nx", "ny", "nz", "f_dc_0", "f_dc_1",
        "f_dc_2", "opacity", "scale_0", "scale_1", "scale_2",
        "rot_0", "rot_1", "rot_2", "rot_3",
    };
inline constexpr std::array<double, 5> hierarchical_chunk_lod_fractions{
    0.01, 0.05, 0.25, 0.50, 1.0,
};
inline constexpr std::array<std::string_view, 5>
    hierarchical_chunk_lod_names{
        "1%", "5%", "25%", "50%", "100%",
    };

inline constexpr std::uint64_t hierarchical_chunk_source_record_bytes = 68;
inline constexpr std::uint64_t hierarchical_chunk_payload_record_bytes = 64;
inline constexpr std::uint64_t hierarchical_chunk_payload_range_alignment = 64;
inline constexpr std::uint64_t hierarchical_chunk_maximum_sidecar_bytes =
    16ULL * 1024ULL * 1024ULL;
inline constexpr std::uint32_t hierarchical_chunk_maximum_content_entries = 64;
inline constexpr std::uint32_t hierarchical_chunk_maximum_chunks_per_content = 64;
inline constexpr std::uint32_t hierarchical_chunk_maximum_total_chunks = 4'096;
inline constexpr std::uint64_t
    hierarchical_chunk_maximum_source_points_per_content = 1'000'000;
inline constexpr std::uint64_t
    hierarchical_chunk_maximum_source_bytes_per_content =
        128ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t
    hierarchical_chunk_maximum_payload_bytes_per_content =
        64ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t
    hierarchical_chunk_maximum_total_payload_bytes =
        1ULL * 1024ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t hierarchical_chunk_maximum_uri_bytes = 1'024;
inline constexpr std::uint32_t hierarchical_chunk_exact_lod_count = 5;
inline constexpr std::uint32_t hierarchical_chunk_maximum_splats = 65'536;

} // namespace gdspatial::gaussian
