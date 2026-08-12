#include "gdgs_bridge_smoke.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/rid.hpp>

namespace godot {

void GdgsBridgeSmoke::_bind_methods() {
    ClassDB::bind_method(D_METHOD("probe_host"), &GdgsBridgeSmoke::probe_host);
}

Dictionary GdgsBridgeSmoke::probe_host() const {
    Dictionary result;
    RenderingServer *rendering_server = RenderingServer::get_singleton();
    RenderingDevice *rendering_device = rendering_server == nullptr ? nullptr : rendering_server->get_rendering_device();

    result["rendering_server_available"] = rendering_server != nullptr;
    result["rendering_device_available"] = rendering_device != nullptr;
    result["called_from_render_thread"] = rendering_server != nullptr && rendering_server->is_on_render_thread();

    Dictionary version = Engine::get_singleton()->get_version_info();
    result["godot_version"] = version.get("string", "unknown");
    return result;
}

void GdgsBridgeSmokeEffect::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_callback_count"), &GdgsBridgeSmokeEffect::get_callback_count);
    ClassDB::bind_method(
        D_METHOD("get_rendering_device_available"),
        &GdgsBridgeSmokeEffect::get_rendering_device_available
    );
    ClassDB::bind_method(
        D_METHOD("get_storage_buffer_round_trip"),
        &GdgsBridgeSmokeEffect::get_storage_buffer_round_trip
    );
}

GdgsBridgeSmokeEffect::GdgsBridgeSmokeEffect() {
    set_effect_callback_type(EFFECT_CALLBACK_TYPE_POST_OPAQUE);
    set_enabled(true);
}

void GdgsBridgeSmokeEffect::_render_callback(int32_t p_effect_callback_type, RenderData *p_render_data) {
    (void)p_effect_callback_type;
    (void)p_render_data;

    callback_count.fetch_add(1, std::memory_order_relaxed);
    if (storage_buffer_round_trip.load(std::memory_order_acquire)) {
        return;
    }

    RenderingServer *rendering_server = RenderingServer::get_singleton();
    RenderingDevice *rendering_device = rendering_server == nullptr ? nullptr : rendering_server->get_rendering_device();
    rendering_device_available.store(rendering_device != nullptr, std::memory_order_release);
    if (rendering_device == nullptr) {
        return;
    }

    PackedByteArray initial_data;
    initial_data.resize(16);
    RID buffer = rendering_device->storage_buffer_create(16, initial_data);
    if (!buffer.is_valid()) {
        return;
    }

    rendering_device->free_rid(buffer);
    storage_buffer_round_trip.store(true, std::memory_order_release);
}

int64_t GdgsBridgeSmokeEffect::get_callback_count() const {
    return callback_count.load(std::memory_order_acquire);
}

bool GdgsBridgeSmokeEffect::get_rendering_device_available() const {
    return rendering_device_available.load(std::memory_order_acquire);
}

bool GdgsBridgeSmokeEffect::get_storage_buffer_round_trip() const {
    return storage_buffer_round_trip.load(std::memory_order_acquire);
}

} // namespace godot
