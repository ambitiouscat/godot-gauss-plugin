#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace gdspatial::mesh {

struct MeshCpuPayload;

// Builds a non-secret, collision-resistant identity for immutable decoded
// content. The security partition prevents sharing across accessor trust
// boundaries, while the source URL and SHA-256 prevent stale same-URL reuse.
[[nodiscard]] std::string make_mesh_content_identity(
    std::string_view security_partition,
    std::string_view source_url,
    std::span<const std::byte> source_bytes);

// Extends the raw identity with every immutable GPU-resource input. This is
// required for GLBs whose relative buffers or images are resolved separately
// from the top-level response: same URL and same GLB bytes must not alias when
// an external dependency changed.
[[nodiscard]] std::string make_mesh_immutable_content_identity(
    std::string_view security_partition,
    std::string_view source_url,
    std::span<const std::byte> source_bytes,
    const MeshCpuPayload& payload);

} // namespace gdspatial::mesh
