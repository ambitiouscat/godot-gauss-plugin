#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <vector>

namespace gdspatial {

using SpatialTilesetOwnerId = std::uint64_t;
using SpatialAdapterOwnerId = std::uint64_t;
using SpatialContentId = std::uint64_t;
using SpatialGeneration = std::uint64_t;
using SpatialSelectionGroupId = std::uint64_t;

enum class SpatialTilesetState : std::uint8_t {
    unloaded,
    loading_root,
    streaming,
    stopping,
    failed,
};

enum class SpatialTilesetLifecycleResult : std::uint8_t {
    accepted,
    already_in_state,
    invalid_state,
    stale_generation,
    drain_pending,
};

enum class SpatialTilesetEventKind : std::uint8_t {
    root_ready,
    first_content_ready,
    view_quiescent,
    streaming_stats_changed,
    failure,
    unloaded,
};

struct SpatialTilesetEvent final {
    SpatialTilesetEventKind kind = SpatialTilesetEventKind::streaming_stats_changed;
    SpatialGeneration generation = 0;
    std::uint64_t sequence = 0;
};

struct SpatialLoadRequest final {
    SpatialTilesetLifecycleResult result = SpatialTilesetLifecycleResult::invalid_state;
    SpatialGeneration generation = 0;
};

struct SpatialTilesetLifecycleSnapshot final {
    SpatialTilesetOwnerId owner_id = 0;
    SpatialTilesetState state = SpatialTilesetState::unloaded;
    SpatialGeneration generation_epoch = 0;
    SpatialGeneration active_generation = 0;
    bool paused = false;
    bool accepting_callbacks = false;
    bool accepting_view_requests = false;
    bool first_content_ready_emitted = false;
    std::size_t pending_events = 0;
};

class SpatialTilesetLifecycle final {
public:
    explicit SpatialTilesetLifecycle(SpatialTilesetOwnerId owner_id);

    SpatialTilesetLifecycle(const SpatialTilesetLifecycle&) = delete;
    SpatialTilesetLifecycle& operator=(const SpatialTilesetLifecycle&) = delete;

    [[nodiscard]] SpatialLoadRequest request_load();
    [[nodiscard]] SpatialTilesetLifecycleResult mark_root_ready(SpatialGeneration generation);
    [[nodiscard]] SpatialTilesetLifecycleResult pause_streaming();
    [[nodiscard]] SpatialTilesetLifecycleResult resume_streaming();
    [[nodiscard]] SpatialTilesetLifecycleResult mark_first_content_ready(
        SpatialGeneration generation);
    [[nodiscard]] SpatialTilesetLifecycleResult mark_view_quiescent(
        SpatialGeneration generation);
    [[nodiscard]] SpatialTilesetLifecycleResult mark_streaming_stats_changed(
        SpatialGeneration generation);
    [[nodiscard]] SpatialTilesetLifecycleResult fail(SpatialGeneration generation);
    [[nodiscard]] SpatialTilesetLifecycleResult begin_unload();
    [[nodiscard]] SpatialTilesetLifecycleResult finish_unload(bool owned_work_drained);
    [[nodiscard]] bool accepts_callback(SpatialGeneration generation) const;
    [[nodiscard]] SpatialTilesetLifecycleSnapshot snapshot() const;
    [[nodiscard]] std::vector<SpatialTilesetEvent> consume_events();

private:
    [[nodiscard]] bool is_current_locked(SpatialGeneration generation) const noexcept;
    void push_event_locked(SpatialTilesetEventKind kind, SpatialGeneration generation);

    mutable std::mutex mutex_;
    SpatialTilesetOwnerId owner_id_ = 0;
    SpatialTilesetState state_ = SpatialTilesetState::unloaded;
    SpatialGeneration generation_epoch_ = 0;
    SpatialGeneration active_generation_ = 0;
    std::uint64_t next_event_sequence_ = 1;
    bool paused_ = false;
    bool first_content_ready_emitted_ = false;
    std::vector<SpatialTilesetEvent> events_;
};

enum class SpatialRefinementMode : std::uint8_t {
    add,
    replace,
};

enum class SpatialReadinessResult : std::uint8_t {
    accepted,
    committed,
    already_applied,
    incomplete,
    invalid_identity,
    invalid_selection,
    stale_generation,
    owner_mismatch,
    invalid_order,
    completion_proof_rejected,
};

struct SpatialContentOwnerTag final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialAdapterOwnerId adapter_owner_id = 0;
    SpatialContentId content_id = 0;
    SpatialGeneration tileset_generation = 0;
    SpatialGeneration content_generation = 0;

    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const SpatialContentOwnerTag&) const = default;
};

struct SpatialSelectionGroup final {
    SpatialSelectionGroupId group_id = 0;
    SpatialRefinementMode refinement = SpatialRefinementMode::replace;
    bool ancestor_available = false;
    SpatialContentOwnerTag ancestor_content;
    std::vector<SpatialContentOwnerTag> selected_content;
};

struct SpatialReadinessSnapshot final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialGeneration tileset_generation = 0;
    SpatialGeneration selection_generation = 0;
    SpatialRefinementMode refinement = SpatialRefinementMode::replace;
    bool active_selection = false;
    bool ancestor_displayable = false;
    bool replacement_committed = false;
    bool mixed_refinement = false;
    std::size_t selection_groups = 0;
    std::size_t displayable_ancestor_groups = 0;
    std::size_t committed_replacement_groups = 0;
    std::size_t tracked_content = 0;
    std::size_t selected_content = 0;
    std::size_t render_ready_content = 0;
    std::size_t displayable_content = 0;
    std::size_t terminal_content = 0;
    std::uint64_t ignored_callbacks = 0;
};

class SpatialReadinessOverlay final {
public:
    explicit SpatialReadinessOverlay(SpatialTilesetOwnerId tileset_owner_id);

    SpatialReadinessOverlay(const SpatialReadinessOverlay&) = delete;
    SpatialReadinessOverlay& operator=(const SpatialReadinessOverlay&) = delete;

    [[nodiscard]] SpatialReadinessResult admit_content(
        const SpatialContentOwnerTag& tag);
    [[nodiscard]] SpatialReadinessResult consume_cesium_selection(
        SpatialGeneration tileset_generation,
        SpatialGeneration selection_generation,
        SpatialRefinementMode refinement,
        bool ancestor_available,
        const std::vector<SpatialContentOwnerTag>& selected_content,
        bool forbid_holes = true);
    [[nodiscard]] SpatialReadinessResult consume_cesium_selection_groups(
        SpatialGeneration tileset_generation,
        SpatialGeneration selection_generation,
        const std::vector<SpatialSelectionGroup>& selection_groups,
        bool forbid_holes = true);
    [[nodiscard]] SpatialReadinessResult mark_decoded(const SpatialContentOwnerTag& tag);
    [[nodiscard]] SpatialReadinessResult mark_main_prepared(const SpatialContentOwnerTag& tag);
    [[nodiscard]] SpatialReadinessResult mark_upload_submitted(const SpatialContentOwnerTag& tag);
    [[nodiscard]] SpatialReadinessResult mark_gpu_completion(
        const SpatialContentOwnerTag& tag,
        bool completion_proof_valid);
    [[nodiscard]] SpatialReadinessResult fail_content(const SpatialContentOwnerTag& tag);
    [[nodiscard]] SpatialReadinessResult cancel_content(const SpatialContentOwnerTag& tag);
    [[nodiscard]] SpatialReadinessResult deny_content_by_budget(
        const SpatialContentOwnerTag& tag);
    [[nodiscard]] SpatialReadinessResult commit_at_frame_boundary(
        SpatialGeneration tileset_generation,
        SpatialGeneration selection_generation);
    [[nodiscard]] SpatialReadinessResult invalidate_tileset_generation(
        SpatialGeneration tileset_generation);
    [[nodiscard]] SpatialReadinessResult retire_all(SpatialGeneration tileset_generation);
    [[nodiscard]] bool is_render_ready(
        const SpatialContentOwnerTag& tag) const;
    [[nodiscard]] bool is_displayable(const SpatialContentOwnerTag& tag) const;
    [[nodiscard]] std::vector<SpatialContentOwnerTag>
    selected_content() const;
    [[nodiscard]] std::vector<SpatialContentOwnerTag> displayable_content() const;
    [[nodiscard]] SpatialReadinessSnapshot snapshot() const;

private:
    enum class ContentStage : std::uint8_t {
        admitted,
        decoded,
        main_prepared,
        upload_submitted,
        gpu_complete,
        failed,
        cancelled,
        budget_denied,
    };

    struct ContentRecord final {
        SpatialContentOwnerTag tag;
        ContentStage stage = ContentStage::admitted;
        SpatialSelectionGroupId selection_group_id = 0;
        bool selected = false;
        bool displayable = false;
    };

    struct SelectionGroupRecord final {
        SpatialSelectionGroupId group_id = 0;
        SpatialRefinementMode refinement = SpatialRefinementMode::replace;
        bool ancestor_available = false;
        bool ancestor_displayable = false;
        bool replacement_committed = false;
        // Explicit v2 mode only: a REPLACE group without a displayed cover
        // may publish each GPU-ready initial page at a frame boundary.
        bool allow_partial_replacement = false;
        SpatialContentOwnerTag ancestor_content;
    };

    [[nodiscard]] static bool is_terminal(ContentStage stage) noexcept;
    [[nodiscard]] ContentRecord* find_record_locked(
        const SpatialContentOwnerTag& tag,
        SpatialReadinessResult& failure_result);
    [[nodiscard]] SpatialReadinessResult transition_locked(
        const SpatialContentOwnerTag& tag,
        ContentStage expected,
        ContentStage next);
    [[nodiscard]] SpatialReadinessResult terminate_locked(
        const SpatialContentOwnerTag& tag,
        ContentStage terminal_stage);

    mutable std::mutex mutex_;
    SpatialTilesetOwnerId tileset_owner_id_ = 0;
    SpatialGeneration tileset_generation_ = 0;
    SpatialGeneration selection_generation_ = 0;
    bool active_selection_ = false;
    bool generation_invalidated_ = false;
    std::uint64_t ignored_callbacks_ = 0;
    std::vector<ContentRecord> records_;
    std::vector<SelectionGroupRecord> groups_;
};

struct SpatialReadinessContractIdentity final {
    std::string_view id;
    std::string_view gpu_completion_primitive;
};

[[nodiscard]] const SpatialReadinessContractIdentity&
spatial_readiness_contract_identity() noexcept;

} // namespace gdspatial
