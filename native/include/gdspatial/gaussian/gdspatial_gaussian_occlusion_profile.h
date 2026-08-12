#pragma once

#include <gdspatial/gaussian/gaussian_occlusion_policy.h>

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/string_name.hpp>

#include <cstdint>
#include <string_view>

namespace gdspatial::api {

struct GDSpatialGaussianResolvedOcclusionProfile final {
    gaussian::GaussianOcclusionPolicyConfig policy;
    godot::Dictionary snapshot;
};

class GDSpatialGaussianOcclusionProfile final : public godot::Resource {
    GDCLASS(GDSpatialGaussianOcclusionProfile, godot::Resource)

public:
    [[nodiscard]] godot::Error set_macro_cell_size_pixels(
        std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_macro_cell_size_pixels() const noexcept;

    [[nodiscard]] godot::Error set_opaque_threshold(double value) noexcept;
    [[nodiscard]] double get_opaque_threshold() const noexcept;
    [[nodiscard]] godot::Error set_depth_bias_view_units(
        double value) noexcept;
    [[nodiscard]] double get_depth_bias_view_units() const noexcept;
    [[nodiscard]] godot::Error set_depth_epsilon_view_units(
        double value) noexcept;
    [[nodiscard]] double get_depth_epsilon_view_units() const noexcept;

    [[nodiscard]] godot::Error set_maximum_result_age_presented_frames(
        std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_maximum_result_age_presented_frames() const noexcept;
    [[nodiscard]] godot::Error set_maximum_live_proxies(
        std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_maximum_live_proxies() const noexcept;
    [[nodiscard]] godot::Error set_maximum_queries_per_frame(
        std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_maximum_queries_per_frame() const noexcept;
    [[nodiscard]] godot::Error set_maximum_pending_result_batches(
        std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_maximum_pending_result_batches() const noexcept;
    [[nodiscard]] godot::Error set_maximum_main_thread_results_per_frame(
        std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_maximum_main_thread_results_per_frame() const noexcept;
    [[nodiscard]] godot::Error set_maximum_internal_render_dimension(
        std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_maximum_internal_render_dimension() const noexcept;

    [[nodiscard]] godot::Dictionary get_resolved_snapshot() const;

    [[nodiscard]] bool resolve(
        std::string_view streaming_profile_identity,
        std::string_view streaming_profile_candidate_sha256,
        GDSpatialGaussianResolvedOcclusionProfile& resolved,
        godot::StringName& failure_code,
        godot::String& failure_message);

    [[nodiscard]] bool begin_runtime_use() noexcept;
    void end_runtime_use() noexcept;

protected:
    static void _bind_methods();

private:
    void invalidate_resolution() noexcept;

    gaussian::GaussianOcclusionPolicyInput input_;
    godot::Dictionary resolved_snapshot_;
    std::uint32_t active_runtime_users_ = 0;
};

} // namespace gdspatial::api
