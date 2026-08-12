#pragma once

#include <atomic>
#include <cstdint>

#include <godot_cpp/classes/compositor_effect.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/variant/dictionary.hpp>

namespace godot {

class GdgsBridgeSmoke : public RefCounted {
    GDCLASS(GdgsBridgeSmoke, RefCounted)

protected:
    static void _bind_methods();

public:
    Dictionary probe_host() const;
};

class GdgsBridgeSmokeEffect : public CompositorEffect {
    GDCLASS(GdgsBridgeSmokeEffect, CompositorEffect)

    std::atomic<int64_t> callback_count{0};
    std::atomic<bool> rendering_device_available{false};
    std::atomic<bool> storage_buffer_round_trip{false};

protected:
    static void _bind_methods();

public:
    GdgsBridgeSmokeEffect();

    void _render_callback(int32_t p_effect_callback_type, RenderData *p_render_data) override;

    int64_t get_callback_count() const;
    bool get_rendering_device_available() const;
    bool get_storage_buffer_round_trip() const;
};

} // namespace godot
