#pragma once

#include <gdspatial/gaussian/gaussian_page_descriptor.h>

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <memory>

namespace gdspatial::gaussian {

// Internal immutable bridge between a worker-validated native page
// descriptor and the Godot renderer runtime. Initialization and payload
// access deliberately remain C++-only: scripts can inspect metadata, but
// cannot manufacture a trusted source or materialize an unbounded payload.
class GodotGaussianPageSourceResource : public godot::Resource {
    GDCLASS(GodotGaussianPageSourceResource, godot::Resource)

public:
    [[nodiscard]] bool initialize_page_source(
        std::shared_ptr<const GaussianPageDescriptor> descriptor,
        std::shared_ptr<const GaussianPageDescriptor>
            enhancement_descriptor = {});

    [[nodiscard]] bool is_page_source_initialized() const noexcept;
    [[nodiscard]] std::int64_t get_point_count() const noexcept;
    [[nodiscard]] std::int64_t
    get_payload_byte_count() const noexcept;
    [[nodiscard]] godot::AABB get_aabb() const noexcept;
    [[nodiscard]] godot::String get_content_identity() const;
    [[nodiscard]] godot::String get_content_hash() const;
    [[nodiscard]] std::int64_t
    get_schema_version() const noexcept;
    [[nodiscard]] std::int64_t
    get_layout_version() const noexcept;
    [[nodiscard]] std::int64_t
    get_shader_version() const noexcept;
    [[nodiscard]] godot::String get_coordinate_space() const;

    // C++-only accessors. page_descriptor() extends the immutable native
    // lifetime across an admission call. copy_payload_slice() allocates and
    // copies exactly the requested validated range and never retains a cursor.
    [[nodiscard]] std::shared_ptr<const GaussianPageDescriptor>
    page_descriptor() const noexcept;
    [[nodiscard]] std::shared_ptr<const GaussianPageDescriptor>
    enhancement_page_descriptor() const noexcept;
    [[nodiscard]] godot::PackedByteArray copy_payload_slice(
        std::uint64_t source_offset_bytes,
        std::uint64_t slice_bytes) const;

protected:
    static void _bind_methods();

private:
    // Published once on the main thread before the Resource enters the
    // registry, then read immutably by the render thread.
    std::shared_ptr<const GaussianPageDescriptor> descriptor_;
    std::shared_ptr<const GaussianPageDescriptor>
        enhancement_descriptor_;
};

} // namespace gdspatial::gaussian
