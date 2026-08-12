#pragma once

#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial {

enum class SpatialViewSourceKind : std::uint8_t {
    runtime_camera,
    editor_camera,
};

enum class SpatialViewContextState : std::uint8_t {
    no_valid_input,
    ready,
    workspace_denied,
    stopping,
    stopped,
};

enum class SpatialViewContextResult : std::uint8_t {
    accepted,
    unchanged,
    cleared,
    selection_removed,
    shutdown_started,
    shutdown_complete,
    invalid_input,
    stale_generation,
    budget_denied,
    no_valid_view,
    drain_pending,
    stopping,
};

struct SpatialViewInput final {
    SpatialViewSourceKind source = SpatialViewSourceKind::runtime_camera;
    std::uint64_t camera_owner_id = 0;
    std::uint64_t viewport_owner_id = 0;
    std::array<double, 16> view_matrix{};
    std::array<double, 16> projection_matrix{};
    std::uint32_t viewport_width = 0;
    std::uint32_t viewport_height = 0;
    std::uint32_t subview_count = 1;

    bool operator==(const SpatialViewInput&) const = default;
};

struct SpatialViewSelectedSetSnapshot final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialGeneration selection_generation = 0;
    std::vector<SpatialContentOwnerTag> selected_content;
};

struct SpatialViewContextSnapshot final {
    bool valid = false;
    SpatialViewContextState state = SpatialViewContextState::no_valid_input;
    std::uint64_t view_owner_id = 0;
    std::uint64_t world_owner_id = 0;
    std::uint64_t rendering_device_owner_id = 0;
    bool has_valid_input = false;
    SpatialViewInput input;
    std::uint64_t view_generation = 0;
    std::uint64_t frame_generation = 0;
    std::uint64_t workspace_capacity_bytes = 0;
    std::size_t workspace_tickets = 0;
    std::string workspace_identity;
    std::size_t selected_tilesets = 0;
    std::size_t selected_content = 0;
    std::uint64_t no_view_frames = 0;
    std::uint64_t rejected_inputs = 0;
    std::uint64_t denied_workspace_frames = 0;
};

struct SpatialViewContextIdentity final {
    std::string_view id;
    bool explicit_registration_required;
    bool default_camera_fallback_allowed;
    bool workspace_shareable_across_views;
    bool resident_content_owned;
    bool feature_device_allocations_owned;
    std::uint64_t max_selected_content_per_view;
};

// Renderer-neutral, main-thread-only state for exactly one explicit
// camera/viewport registration. It owns camera-dependent selection snapshots
// and logical workspace budget tickets, but no resident content, Cesium tree,
// RenderingDevice resource, or scene node. A context with admitted workspace
// must finish shutdown after the feature fence before it is destroyed; an
// early destruction deliberately leaves the coordinator charged and visible.
class SpatialViewContext final {
public:
    SpatialViewContext(
        std::uint64_t view_owner_id,
        std::uint64_t world_owner_id,
        std::uint64_t rendering_device_owner_id,
        SpatialBudgetCoordinator& budget_coordinator,
        std::string workspace_layout_id,
        std::string pipeline_contract_id);
    ~SpatialViewContext();

    SpatialViewContext(const SpatialViewContext&) = delete;
    SpatialViewContext& operator=(const SpatialViewContext&) = delete;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] SpatialViewContextResult update_input(
        const SpatialViewInput& input);
    [[nodiscard]] SpatialViewContextResult clear_input();
    [[nodiscard]] SpatialViewContextResult begin_frame(
        std::uint64_t required_workspace_bytes);
    [[nodiscard]] SpatialViewContextResult replace_selected_set(
        SpatialTilesetOwnerId tileset_owner_id,
        SpatialGeneration selection_generation,
        const std::vector<SpatialContentOwnerTag>& selected_content);
    [[nodiscard]] SpatialViewContextResult clear_selected_set(
        SpatialTilesetOwnerId tileset_owner_id);
    [[nodiscard]] std::optional<SpatialViewSelectedSetSnapshot> selected_set(
        SpatialTilesetOwnerId tileset_owner_id) const;

    [[nodiscard]] SpatialViewContextResult begin_shutdown();
    // The caller may pass true only after feature-owned workspace resources are
    // fence-safe. The context then retires its logical view-workspace tickets.
    [[nodiscard]] SpatialViewContextResult finish_shutdown(
        bool feature_workspace_drained);
    [[nodiscard]] SpatialViewContextSnapshot snapshot() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const SpatialViewContextIdentity&
spatial_view_context_identity() noexcept;

[[nodiscard]] std::string_view spatial_view_context_result_name(
    SpatialViewContextResult result) noexcept;

} // namespace gdspatial
