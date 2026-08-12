#include <gdspatial/gaussian/godot_gaussian_page_source_resource.h>

#include <godot_cpp/core/class_db.hpp>

#include <cstring>
#include <limits>
#include <utility>

namespace gdspatial::gaussian {
namespace {

[[nodiscard]] godot::String godot_string(
    std::string_view value) {
    return godot::String::utf8(
        value.data(),
        static_cast<std::int64_t>(value.size()));
}

} // namespace

bool GodotGaussianPageSourceResource::initialize_page_source(
    std::shared_ptr<const GaussianPageDescriptor> descriptor,
    std::shared_ptr<const GaussianPageDescriptor>
        enhancement_descriptor) {
    if (descriptor_ || !descriptor ||
        descriptor->point_count() == 0 ||
        descriptor->point_count() >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max()) ||
        descriptor->unaligned_bytes() == 0 ||
        descriptor->unaligned_bytes() >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max()) ||
        descriptor->payload_bytes().size() !=
            descriptor->unaligned_bytes()) {
        return false;
    }
    const GaussianArenaPageIdentity& base_identity =
        descriptor->identity();
    const bool compact_base =
        base_identity.layout_version ==
            gaussian_page_layout_compact_base_v1 &&
        base_identity.shader_version ==
            gaussian_page_shader_compact_v1;
    if (enhancement_descriptor) {
        const GaussianArenaPageIdentity& enhancement_identity =
            enhancement_descriptor->identity();
        if (!compact_base || descriptor->sh_degree() == 0 ||
            enhancement_descriptor->point_count() !=
                descriptor->point_count() ||
            enhancement_descriptor->sh_degree() !=
                descriptor->sh_degree() ||
            enhancement_identity.content_hash !=
                base_identity.content_hash ||
            enhancement_identity.layout_version !=
                gaussian_page_layout_compact_enhancement_v1 ||
            enhancement_identity.shader_version !=
                gaussian_page_shader_compact_v1 ||
            enhancement_descriptor->aabb_min() !=
                descriptor->aabb_min() ||
            enhancement_descriptor->aabb_max() !=
                descriptor->aabb_max() ||
            enhancement_descriptor->coordinate_space() !=
                descriptor->coordinate_space() ||
            enhancement_descriptor->unaligned_bytes() == 0 ||
            enhancement_descriptor->payload_bytes().size() !=
                enhancement_descriptor->unaligned_bytes()) {
            return false;
        }
    } else if (compact_base && descriptor->sh_degree() != 0) {
        return false;
    }
    descriptor_ = std::move(descriptor);
    enhancement_descriptor_ = std::move(enhancement_descriptor);
    return true;
}

bool GodotGaussianPageSourceResource::
    is_page_source_initialized() const noexcept {
    return static_cast<bool>(descriptor_);
}

std::int64_t
GodotGaussianPageSourceResource::get_point_count() const noexcept {
    return descriptor_
        ? static_cast<std::int64_t>(descriptor_->point_count())
        : 0;
}

std::int64_t GodotGaussianPageSourceResource::
    get_payload_byte_count() const noexcept {
    return descriptor_
        ? static_cast<std::int64_t>(
              descriptor_->unaligned_bytes())
        : 0;
}

godot::AABB
GodotGaussianPageSourceResource::get_aabb() const noexcept {
    if (!descriptor_) {
        return {};
    }
    const std::array<double, 3>& minimum =
        descriptor_->aabb_min();
    const std::array<double, 3>& maximum =
        descriptor_->aabb_max();
    const godot::Vector3 godot_minimum{
        static_cast<godot::real_t>(minimum[0]),
        static_cast<godot::real_t>(minimum[1]),
        static_cast<godot::real_t>(minimum[2]),
    };
    const godot::Vector3 godot_maximum{
        static_cast<godot::real_t>(maximum[0]),
        static_cast<godot::real_t>(maximum[1]),
        static_cast<godot::real_t>(maximum[2]),
    };
    return {godot_minimum, godot_maximum - godot_minimum};
}

godot::String
GodotGaussianPageSourceResource::get_content_identity() const {
    return descriptor_
        ? godot_string(
              descriptor_->identity().content_identity)
        : godot::String{};
}

godot::String
GodotGaussianPageSourceResource::get_content_hash() const {
    return descriptor_
        ? godot_string(descriptor_->identity().content_hash)
        : godot::String{};
}

std::int64_t GodotGaussianPageSourceResource::
    get_schema_version() const noexcept {
    return descriptor_
        ? static_cast<std::int64_t>(
              descriptor_->schema_version())
        : 0;
}

std::int64_t GodotGaussianPageSourceResource::
    get_layout_version() const noexcept {
    return descriptor_
        ? static_cast<std::int64_t>(
              descriptor_->identity().layout_version)
        : 0;
}

std::int64_t GodotGaussianPageSourceResource::
    get_shader_version() const noexcept {
    return descriptor_
        ? static_cast<std::int64_t>(
              descriptor_->identity().shader_version)
        : 0;
}

godot::String
GodotGaussianPageSourceResource::get_coordinate_space() const {
    return descriptor_
        ? godot_string(gaussian_page_coordinate_space_name(
              descriptor_->coordinate_space()))
        : godot::String{};
}

std::shared_ptr<const GaussianPageDescriptor>
GodotGaussianPageSourceResource::page_descriptor() const noexcept {
    return descriptor_;
}

std::shared_ptr<const GaussianPageDescriptor>
GodotGaussianPageSourceResource::enhancement_page_descriptor()
    const noexcept {
    return enhancement_descriptor_;
}

godot::PackedByteArray
GodotGaussianPageSourceResource::copy_payload_slice(
    std::uint64_t source_offset_bytes,
    std::uint64_t slice_bytes) const {
    godot::PackedByteArray result;
    if (!descriptor_ || slice_bytes == 0 ||
        slice_bytes >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max())) {
        return result;
    }
    const std::span<const std::byte> payload =
        descriptor_->payload_bytes();
    if (source_offset_bytes > payload.size() ||
        slice_bytes >
            payload.size() - source_offset_bytes) {
        return result;
    }
    result.resize(static_cast<std::int64_t>(slice_bytes));
    if (result.size() !=
        static_cast<std::int64_t>(slice_bytes)) {
        result.clear();
        return result;
    }
    std::memcpy(
        result.ptrw(),
        payload.data() + source_offset_bytes,
        static_cast<std::size_t>(slice_bytes));
    return result;
}

void GodotGaussianPageSourceResource::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_page_source_initialized"),
        &GodotGaussianPageSourceResource::
            is_page_source_initialized);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_point_count"),
        &GodotGaussianPageSourceResource::get_point_count);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_payload_byte_count"),
        &GodotGaussianPageSourceResource::
            get_payload_byte_count);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_aabb"),
        &GodotGaussianPageSourceResource::get_aabb);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_content_identity"),
        &GodotGaussianPageSourceResource::
            get_content_identity);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_content_hash"),
        &GodotGaussianPageSourceResource::get_content_hash);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_schema_version"),
        &GodotGaussianPageSourceResource::
            get_schema_version);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_layout_version"),
        &GodotGaussianPageSourceResource::
            get_layout_version);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_shader_version"),
        &GodotGaussianPageSourceResource::
            get_shader_version);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_coordinate_space"),
        &GodotGaussianPageSourceResource::
            get_coordinate_space);
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "point_count"),
        "",
        "get_point_count");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::AABB,
            "aabb"),
        "",
        "get_aabb");
}

} // namespace gdspatial::gaussian
