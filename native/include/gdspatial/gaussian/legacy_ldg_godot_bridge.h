#pragma once

#include <godot_cpp/classes/node3d.hpp>
#include <gdspatial/gaussian/godot_gaussian_page_source_resource.h>

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <memory>
#include <string_view>

namespace gdspatial::gaussian {

// Internal Resource understood by GaussianWorldRegistry. It is built only
// from the already-decoded Cesium model and is never serialized, imported, or
// exposed as part of the public ClassDB ABI.
class LegacyLdgGaussianResource final :
    public GodotGaussianPageSourceResource {
    GDCLASS(
        LegacyLdgGaussianResource,
        GodotGaussianPageSourceResource)

public:
    [[nodiscard]] bool initialize(
        std::shared_ptr<const GaussianPageDescriptor> descriptor,
        std::string_view content_identity,
        std::shared_ptr<const GaussianPageDescriptor>
            enhancement_descriptor = {});

protected:
    static void _bind_methods();
};

// Internal per-tile reference consumed by GaussianWorldRegistry. Selection is
// published from CesiumSelectedSetAdapter/readiness only; this node never
// traverses the tileset or decides refinement itself.
class LegacyLdgGaussianReference3D final : public godot::Node3D {
    GDCLASS(LegacyLdgGaussianReference3D, godot::Node3D)

public:
    void configure(
        const godot::Ref<LegacyLdgGaussianResource>& resource,
        const godot::String& owner_identity,
        std::int64_t generation);
    void set_selection(
        bool selected,
        std::int64_t generation);

    [[nodiscard]] godot::Ref<LegacyLdgGaussianResource>
    get_active_gaussian() const;
    [[nodiscard]] godot::String
    get_gaussian_reference_source() const;
    [[nodiscard]] godot::String
    get_gaussian_owner_identity() const;
    [[nodiscard]] bool is_gaussian_selected_for_view(
        const godot::String& view_identity) const noexcept;
    [[nodiscard]] std::int64_t
    get_gaussian_selection_generation(
        const godot::String& view_identity) const noexcept;

protected:
    static void _bind_methods();

private:
    godot::Ref<LegacyLdgGaussianResource> resource_;
    godot::String owner_identity_;
    std::int64_t content_generation_ = 0;
    std::int64_t selection_generation_ = 0;
    bool selected_ = false;
};

} // namespace gdspatial::gaussian
