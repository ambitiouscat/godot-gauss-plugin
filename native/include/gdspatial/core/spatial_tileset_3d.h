#pragma once

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace gdspatial {
class SpatialTilesetInstance;
class SpatialProcessServices;
} // namespace gdspatial

namespace gdspatial::core {

// Experimental public-API draft; it is intentionally excluded from the
// production target and ClassDB until task 1.4 freezes the product ABI.
// The eventual tileset node binds an internal
// SpatialTilesetInstance to the scene through explicit request_load calls.
// No implicit loading is permitted; every state change must be initiated by
// explicit API calls.
class SpatialTileset3D final : public godot::Node3D {
    GDCLASS(SpatialTileset3D, godot::Node3D)

public:
    SpatialTileset3D();
    ~SpatialTileset3D() override;

    void _exit_tree() override;

    // Source URI for the tileset. Required before request_load.
    void set_source_uri(const godot::String& uri);
    [[nodiscard]] godot::String get_source_uri() const;

    // Explicit load entry point. Construction performs no I/O; this is the
    // only way to start streaming.
    [[nodiscard]] bool request_load();
    [[nodiscard]] bool pause_streaming();
    [[nodiscard]] bool resume_streaming();
    [[nodiscard]] bool unload();

    // Streaming state queries
    [[nodiscard]] bool is_loading() const noexcept;
    [[nodiscard]] bool is_streaming() const noexcept;
    [[nodiscard]] bool is_paused() const noexcept;
    [[nodiscard]] bool is_unloaded() const noexcept;
    [[nodiscard]] bool is_root_ready() const noexcept;

    // Frame-driven updates. Called from _process or explicit update calls.
    void update_view(const godot::Dictionary& view_state);
    [[nodiscard]] bool commit_readiness_at_frame_boundary();

    // Event and snapshot access
    [[nodiscard]] godot::Dictionary get_snapshot() const;
    [[nodiscard]] godot::Array consume_events();

    // Error categories (stable strings for script error handling)
    [[nodiscard]] godot::String get_last_error() const;
    [[nodiscard]] godot::String get_error_category() const;

    // Budget configuration
    void set_workspace_bytes(std::int64_t bytes);
    [[nodiscard]] std::int64_t get_workspace_bytes() const noexcept;

    // Georeference binding (optional, for geospatial content)
    void set_georeference_path(const godot::NodePath& path);
    [[nodiscard]] godot::NodePath get_georeference_path() const;

protected:
    static void _bind_methods();

private:
    [[nodiscard]] bool resolve_internal_tileset();
    [[nodiscard]] bool is_bound() const noexcept;
    void clear_internal_state();

    godot::String source_uri_;
    godot::NodePath georeference_path_;
    std::int64_t workspace_bytes_ = 256ULL * 1024ULL * 1024ULL; // 256 MiB

    std::unique_ptr<SpatialTilesetInstance> internal_tileset_;
    std::uint64_t tileset_owner_id_ = 0;
    std::uint64_t world_owner_id_ = 0;
    std::uint64_t composite_owner_id_ = 0;

    bool loading_ = false;
    bool streaming_ = false;
    bool paused_ = false;
    bool unloaded_ = true;
    bool root_ready_ = false;

    godot::String last_error_;
    godot::String error_category_;
};

} // namespace gdspatial::core
