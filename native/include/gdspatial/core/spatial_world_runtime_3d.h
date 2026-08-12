#pragma once

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>

#include <cstdint>
#include <memory>

namespace gdspatial {
class SpatialTilesetInstance;
} // namespace gdspatial

namespace gdspatial::core {

// Experimental public-API draft; it is intentionally excluded from the
// production target and ClassDB until task 1.4 freezes the product ABI.
// The eventual world-runtime node is one per World3D + RenderingDevice and
// owns all tileset instances within a world and their shared budget.
class SpatialWorldRuntime3D final : public godot::Node3D {
    GDCLASS(SpatialWorldRuntime3D, godot::Node3D)

public:
    SpatialWorldRuntime3D();
    ~SpatialWorldRuntime3D() override;

    void _exit_tree() override;

    // World identity
    void set_world_id(std::int64_t id);
    [[nodiscard]] std::int64_t get_world_id() const noexcept;

    // Budget configuration
    void set_budget_bytes(std::int64_t bytes);
    [[nodiscard]] std::int64_t get_budget_bytes() const noexcept;

    // Tileset registration
    [[nodiscard]] bool register_tileset(std::int64_t tileset_id);
    [[nodiscard]] bool unregister_tileset(std::int64_t tileset_id);
    [[nodiscard]] godot::Array get_tileset_ids() const;

    // View registration
    [[nodiscard]] bool register_view(std::int64_t view_id);
    [[nodiscard]] bool unregister_view(std::int64_t view_id);
    [[nodiscard]] godot::Array get_view_ids() const;

    // Snapshot
    [[nodiscard]] godot::Dictionary get_snapshot() const;

protected:
    static void _bind_methods();

private:
    std::int64_t world_id_ = 0;
    std::int64_t budget_bytes_ = 256ULL * 1024ULL * 1024ULL; // 256 MiB
    std::unique_ptr<SpatialTilesetInstance> internal_world_;
};

} // namespace gdspatial::core
