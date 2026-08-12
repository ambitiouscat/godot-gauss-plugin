#include <gdspatial/gaussian/legacy_ldg_godot_bridge.h>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/string_name.hpp>

#include <algorithm>
#include <string>
#include <utility>

namespace gdspatial::gaussian {

bool LegacyLdgGaussianResource::initialize(
    std::shared_ptr<const GaussianPageDescriptor> descriptor,
    std::string_view content_identity,
    std::shared_ptr<const GaussianPageDescriptor>
        enhancement_descriptor) {
    if (!descriptor || content_identity.empty()) {
        return false;
    }
    std::string expected_identity(content_identity);
    expected_identity.push_back('-');
    expected_identity.append(
        descriptor->identity().content_hash);
    if (descriptor->identity().content_identity != expected_identity) {
        return false;
    }
    if (enhancement_descriptor) {
        std::string expected_enhancement_identity = expected_identity;
        expected_enhancement_identity.append("-e");
        expected_enhancement_identity.append(
            std::to_string(descriptor->sh_degree()));
        if (enhancement_descriptor->identity().content_identity !=
            expected_enhancement_identity) {
            return false;
        }
    }
    if (!initialize_page_source(
            std::move(descriptor),
            std::move(enhancement_descriptor))) {
        return false;
    }
    set_meta(
        godot::StringName("gdgs_content_identity"),
        godot::String::utf8(
            content_identity.data(),
            static_cast<std::int64_t>(
                content_identity.size())));
    return true;
}

void LegacyLdgGaussianResource::_bind_methods() {}

void LegacyLdgGaussianReference3D::configure(
    const godot::Ref<LegacyLdgGaussianResource>& resource,
    const godot::String& owner_identity,
    std::int64_t generation) {
    resource_ = resource;
    owner_identity_ = owner_identity;
    content_generation_ = generation;
}

void LegacyLdgGaussianReference3D::set_selection(
    bool selected,
    std::int64_t generation) {
    selected_ = selected;
    selection_generation_ = std::max<std::int64_t>(
        selection_generation_,
        generation);
    set_visible(selected);
}

godot::Ref<LegacyLdgGaussianResource>
LegacyLdgGaussianReference3D::get_active_gaussian() const {
    return resource_;
}

godot::String
LegacyLdgGaussianReference3D::
    get_gaussian_reference_source() const {
    return "tileset";
}

godot::String
LegacyLdgGaussianReference3D::
    get_gaussian_owner_identity() const {
    return owner_identity_;
}

bool LegacyLdgGaussianReference3D::
    is_gaussian_selected_for_view(
        const godot::String& view_identity) const noexcept {
    (void)view_identity;
    return selected_;
}

std::int64_t LegacyLdgGaussianReference3D::
    get_gaussian_selection_generation(
        const godot::String& view_identity) const noexcept {
    (void)view_identity;
    return selection_generation_;
}

void LegacyLdgGaussianReference3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_active_gaussian"),
        &LegacyLdgGaussianReference3D::
            get_active_gaussian);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "get_gaussian_reference_source"),
        &LegacyLdgGaussianReference3D::
            get_gaussian_reference_source);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_gaussian_owner_identity"),
        &LegacyLdgGaussianReference3D::
            get_gaussian_owner_identity);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "is_gaussian_selected_for_view",
            "view_identity"),
        &LegacyLdgGaussianReference3D::
            is_gaussian_selected_for_view);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "get_gaussian_selection_generation",
            "view_identity"),
        &LegacyLdgGaussianReference3D::
            get_gaussian_selection_generation);
}

} // namespace gdspatial::gaussian
