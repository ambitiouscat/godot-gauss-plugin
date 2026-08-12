#pragma once

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/dictionary.hpp>

#include <cstdint>

namespace gdspatial::core {

// Experimental public-API draft; it is intentionally excluded from the
// production target and ClassDB until task 1.4 freezes the product ABI.
// The eventual process-services facade delegates calls to the
// process-owned SpatialProcessServices singleton managed by the Edition
// bootstrap. No internal ownership is held; the node is a thin public API
// surface only.
class SpatialProcessServices3D final : public godot::Node {
    GDCLASS(SpatialProcessServices3D, godot::Node)

public:
    SpatialProcessServices3D();
    ~SpatialProcessServices3D() override;

    void _exit_tree() override;

    // World runtime registration
    [[nodiscard]] bool register_world(
        std::int64_t world_id,
        std::int64_t rendering_device_owner_id);
    [[nodiscard]] bool unregister_world(std::int64_t world_id);
    [[nodiscard]] bool has_world(std::int64_t world_id) const noexcept;
    [[nodiscard]] godot::Array get_world_ids() const;

    // Process state
    [[nodiscard]] bool is_running() const noexcept;
    [[nodiscard]] bool is_stopping() const noexcept;
    [[nodiscard]] bool is_stopped() const noexcept;

    // Snapshot and diagnostics
    [[nodiscard]] godot::Dictionary get_snapshot() const;
    [[nodiscard]] godot::Dictionary get_world_snapshot(std::int64_t world_id) const;

    // Shutdown
    [[nodiscard]] bool begin_shutdown();
    [[nodiscard]] bool finish_shutdown();

protected:
    static void _bind_methods();
};

} // namespace gdspatial::core
