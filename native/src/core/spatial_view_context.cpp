#include <gdspatial/core/spatial_view_context.h>

#include <gdspatial/core/spatial_cache_identity.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifndef GDSPATIAL_VIEW_CONTEXT_ID
#error "GDSPATIAL_VIEW_CONTEXT_ID must come from the checked Core contract"
#endif

#ifndef GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT
#error "GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT must come from the checked Core contract"
#endif

namespace gdspatial {
namespace {

[[nodiscard]] bool finite_matrix(const std::array<double, 16>& matrix) noexcept {
    return std::all_of(
        matrix.begin(),
        matrix.end(),
        [](double value) { return std::isfinite(value); });
}

[[nodiscard]] bool source_valid(SpatialViewSourceKind source) noexcept {
    return source == SpatialViewSourceKind::runtime_camera ||
        source == SpatialViewSourceKind::editor_camera;
}

struct ContentKey final {
    SpatialAdapterOwnerId adapter = 0;
    SpatialContentId content = 0;
    SpatialGeneration tileset_generation = 0;
    SpatialGeneration content_generation = 0;

    bool operator==(const ContentKey&) const = default;
};

struct ContentKeyHash final {
    [[nodiscard]] std::size_t operator()(const ContentKey& key) const noexcept {
        std::size_t result = std::hash<std::uint64_t>{}(key.adapter);
        const auto combine = [&result](std::uint64_t value) {
            const std::size_t hashed = std::hash<std::uint64_t>{}(value);
            result ^= hashed + static_cast<std::size_t>(0x9e3779b9U) +
                (result << 6U) + (result >> 2U);
        };
        combine(key.content);
        combine(key.tileset_generation);
        combine(key.content_generation);
        return result;
    }
};

} // namespace

class SpatialViewContext::Impl final {
public:
    struct SelectedSet final {
        SpatialGeneration generation = 0;
        std::vector<SpatialContentOwnerTag> content;
    };

    Impl(
        std::uint64_t view_id,
        std::uint64_t world_id,
        std::uint64_t device_id,
        SpatialBudgetCoordinator& coordinator,
        std::string workspace_layout,
        std::string pipeline_contract)
        : view_owner_id(view_id),
          world_owner_id(world_id),
          rendering_device_owner_id(device_id),
          budget(coordinator),
          workspace_layout_id(std::move(workspace_layout)),
          pipeline_contract_id(std::move(pipeline_contract)) {
        const SpatialBudgetSnapshot budget_snapshot = budget.snapshot();
        const std::optional<SpatialViewBudgetSnapshot> view_budget =
            budget.view_snapshot(view_owner_id);
        valid = view_owner_id != 0 && world_owner_id != 0 &&
            rendering_device_owner_id != 0 && view_owner_id != world_owner_id &&
            view_owner_id != rendering_device_owner_id &&
            world_owner_id != rendering_device_owner_id &&
            !workspace_layout_id.empty() && !pipeline_contract_id.empty() &&
            budget_snapshot.rendering_device_owner_id ==
                rendering_device_owner_id &&
            view_budget.has_value() && view_budget->world_id == world_owner_id;
    }

    ~Impl() = default;

    [[nodiscard]] bool input_valid(const SpatialViewInput& candidate) const {
        const SpatialCacheIdentityContract& identity =
            spatial_cache_identity_contract();
        return valid && source_valid(candidate.source) &&
            candidate.camera_owner_id != 0 &&
            candidate.viewport_owner_id != 0 &&
            candidate.camera_owner_id != candidate.viewport_owner_id &&
            candidate.viewport_width != 0 && candidate.viewport_height != 0 &&
            candidate.viewport_width <= identity.max_viewport_dimension &&
            candidate.viewport_height <= identity.max_viewport_dimension &&
            candidate.subview_count != 0 &&
            candidate.subview_count <= identity.max_subview_count &&
            finite_matrix(candidate.view_matrix) &&
            finite_matrix(candidate.projection_matrix);
    }

    void invalidate_input() {
        if (has_valid_input &&
            view_generation != std::numeric_limits<std::uint64_t>::max()) {
            ++view_generation;
        }
        has_valid_input = false;
        input = {};
        selected_sets.clear();
        workspace_identity.clear();
        if (state != SpatialViewContextState::stopping &&
            state != SpatialViewContextState::stopped) {
            state = SpatialViewContextState::no_valid_input;
        }
    }

    [[nodiscard]] bool retire_workspace() noexcept {
        bool released = true;
        for (auto ticket = workspace_tickets.rbegin();
             ticket != workspace_tickets.rend();
             ++ticket) {
            const SpatialBudgetResult retiring = budget.begin_retire(*ticket);
            if (retiring != SpatialBudgetResult::retirement_started ||
                budget.finish_retire(*ticket) != SpatialBudgetResult::released) {
                released = false;
            }
        }
        if (released) {
            workspace_tickets.clear();
            workspace_capacity_bytes = 0;
            workspace_identity.clear();
        }
        return released;
    }

    [[nodiscard]] std::size_t selected_content_count() const noexcept {
        std::size_t result = 0;
        for (const auto& [tileset, selection] : selected_sets) {
            (void)tileset;
            result += selection.content.size();
        }
        return result;
    }

    std::uint64_t view_owner_id = 0;
    std::uint64_t world_owner_id = 0;
    std::uint64_t rendering_device_owner_id = 0;
    SpatialBudgetCoordinator& budget;
    std::string workspace_layout_id;
    std::string pipeline_contract_id;
    bool valid = false;
    SpatialViewContextState state = SpatialViewContextState::no_valid_input;
    bool has_valid_input = false;
    SpatialViewInput input;
    std::uint64_t view_generation = 0;
    std::uint64_t frame_generation = 0;
    std::uint64_t workspace_capacity_bytes = 0;
    std::vector<std::uint64_t> workspace_tickets;
    std::string workspace_identity;
    std::unordered_map<SpatialTilesetOwnerId, SelectedSet> selected_sets;
    std::uint64_t no_view_frames = 0;
    std::uint64_t rejected_inputs = 0;
    std::uint64_t denied_workspace_frames = 0;
};

SpatialViewContext::SpatialViewContext(
    std::uint64_t view_owner_id,
    std::uint64_t world_owner_id,
    std::uint64_t rendering_device_owner_id,
    SpatialBudgetCoordinator& budget_coordinator,
    std::string workspace_layout_id,
    std::string pipeline_contract_id)
    : impl_(std::make_unique<Impl>(
          view_owner_id,
          world_owner_id,
          rendering_device_owner_id,
          budget_coordinator,
          std::move(workspace_layout_id),
          std::move(pipeline_contract_id))) {}

SpatialViewContext::~SpatialViewContext() = default;

bool SpatialViewContext::valid() const noexcept { return impl_->valid; }

SpatialViewContextResult SpatialViewContext::update_input(
    const SpatialViewInput& input) {
    if (impl_->state == SpatialViewContextState::stopping ||
        impl_->state == SpatialViewContextState::stopped) {
        return SpatialViewContextResult::stopping;
    }
    if (!impl_->input_valid(input) ||
        impl_->view_generation == std::numeric_limits<std::uint64_t>::max()) {
        ++impl_->rejected_inputs;
        impl_->invalidate_input();
        return SpatialViewContextResult::invalid_input;
    }
    if (impl_->has_valid_input && impl_->input == input) {
        return SpatialViewContextResult::unchanged;
    }
    impl_->input = input;
    impl_->has_valid_input = true;
    ++impl_->view_generation;
    impl_->selected_sets.clear();
    impl_->workspace_identity.clear();
    impl_->state = SpatialViewContextState::ready;
    return SpatialViewContextResult::accepted;
}

SpatialViewContextResult SpatialViewContext::clear_input() {
    if (impl_->state == SpatialViewContextState::stopping ||
        impl_->state == SpatialViewContextState::stopped) {
        return SpatialViewContextResult::stopping;
    }
    if (!impl_->has_valid_input) {
        return SpatialViewContextResult::unchanged;
    }
    impl_->invalidate_input();
    return SpatialViewContextResult::cleared;
}

SpatialViewContextResult SpatialViewContext::begin_frame(
    std::uint64_t required_workspace_bytes) {
    if (impl_->state == SpatialViewContextState::stopping ||
        impl_->state == SpatialViewContextState::stopped) {
        return SpatialViewContextResult::stopping;
    }
    if (!impl_->has_valid_input) {
        ++impl_->no_view_frames;
        return SpatialViewContextResult::no_valid_view;
    }
    if (required_workspace_bytes == 0 ||
        impl_->frame_generation == std::numeric_limits<std::uint64_t>::max()) {
        return SpatialViewContextResult::invalid_input;
    }

    const std::uint64_t next_frame = impl_->frame_generation + 1;
    const SpatialCacheIdentityBuildResult identity =
        make_spatial_view_workspace_identity({
            impl_->view_owner_id,
            impl_->rendering_device_owner_id,
            impl_->input.viewport_width,
            impl_->input.viewport_height,
            impl_->input.subview_count,
            impl_->workspace_layout_id,
            impl_->pipeline_contract_id,
            impl_->view_generation,
            next_frame,
        });
    if (!identity.accepted()) {
        return SpatialViewContextResult::invalid_input;
    }

    if (required_workspace_bytes > impl_->workspace_capacity_bytes) {
        const std::uint64_t additional =
            required_workspace_bytes - impl_->workspace_capacity_bytes;
        const SpatialBudgetTicket ticket = impl_->budget.reserve({
            SpatialBudgetCategory::view_workspace,
            impl_->view_owner_id,
            additional,
            SpatialBudgetFailureMode::throttle,
            identity.key,
        });
        if (ticket.result != SpatialBudgetResult::accepted) {
            ++impl_->denied_workspace_frames;
            impl_->state = SpatialViewContextState::workspace_denied;
            return SpatialViewContextResult::budget_denied;
        }
        if (impl_->budget.commit(ticket.ticket_id) !=
            SpatialBudgetResult::committed) {
            (void)impl_->budget.cancel(ticket.ticket_id);
            ++impl_->denied_workspace_frames;
            impl_->state = SpatialViewContextState::workspace_denied;
            return SpatialViewContextResult::budget_denied;
        }
        impl_->workspace_tickets.push_back(ticket.ticket_id);
        impl_->workspace_capacity_bytes += additional;
    }

    impl_->frame_generation = next_frame;
    impl_->workspace_identity = identity.key;
    impl_->state = SpatialViewContextState::ready;
    return SpatialViewContextResult::accepted;
}

SpatialViewContextResult SpatialViewContext::replace_selected_set(
    SpatialTilesetOwnerId tileset_owner_id,
    SpatialGeneration selection_generation,
    const std::vector<SpatialContentOwnerTag>& selected_content) {
    if (impl_->state == SpatialViewContextState::stopping ||
        impl_->state == SpatialViewContextState::stopped) {
        return SpatialViewContextResult::stopping;
    }
    if (!impl_->has_valid_input || impl_->frame_generation == 0) {
        return SpatialViewContextResult::no_valid_view;
    }
    if (tileset_owner_id == 0 || selection_generation == 0 ||
        selected_content.size() > GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT) {
        return SpatialViewContextResult::invalid_input;
    }
    const auto previous = impl_->selected_sets.find(tileset_owner_id);
    if (previous != impl_->selected_sets.end() &&
        selection_generation <= previous->second.generation) {
        return SpatialViewContextResult::stale_generation;
    }

    std::unordered_set<ContentKey, ContentKeyHash> unique;
    unique.reserve(selected_content.size());
    for (const SpatialContentOwnerTag& tag : selected_content) {
        if (!tag.valid() || tag.tileset_owner_id != tileset_owner_id ||
            !unique
                 .insert({
                     tag.adapter_owner_id,
                     tag.content_id,
                     tag.tileset_generation,
                     tag.content_generation,
                 })
                 .second) {
            return SpatialViewContextResult::invalid_input;
        }
    }
    impl_->selected_sets[tileset_owner_id] = {
        selection_generation,
        selected_content,
    };
    return SpatialViewContextResult::accepted;
}

SpatialViewContextResult SpatialViewContext::clear_selected_set(
    SpatialTilesetOwnerId tileset_owner_id) {
    if (impl_->state == SpatialViewContextState::stopping ||
        impl_->state == SpatialViewContextState::stopped) {
        return SpatialViewContextResult::stopping;
    }
    return impl_->selected_sets.erase(tileset_owner_id) == 1
        ? SpatialViewContextResult::selection_removed
        : SpatialViewContextResult::unchanged;
}

std::optional<SpatialViewSelectedSetSnapshot> SpatialViewContext::selected_set(
    SpatialTilesetOwnerId tileset_owner_id) const {
    const auto selection = impl_->selected_sets.find(tileset_owner_id);
    if (selection == impl_->selected_sets.end()) {
        return std::nullopt;
    }
    return SpatialViewSelectedSetSnapshot{
        tileset_owner_id,
        selection->second.generation,
        selection->second.content,
    };
}

SpatialViewContextResult SpatialViewContext::begin_shutdown() {
    if (impl_->state == SpatialViewContextState::stopped) {
        return SpatialViewContextResult::shutdown_complete;
    }
    if (impl_->state == SpatialViewContextState::stopping) {
        return SpatialViewContextResult::stopping;
    }
    impl_->invalidate_input();
    impl_->state = SpatialViewContextState::stopping;
    return SpatialViewContextResult::shutdown_started;
}

SpatialViewContextResult SpatialViewContext::finish_shutdown(
    bool feature_workspace_drained) {
    if (impl_->state == SpatialViewContextState::stopped) {
        return SpatialViewContextResult::shutdown_complete;
    }
    if (impl_->state != SpatialViewContextState::stopping ||
        !feature_workspace_drained) {
        return SpatialViewContextResult::drain_pending;
    }
    if (!impl_->retire_workspace()) {
        return SpatialViewContextResult::drain_pending;
    }
    impl_->state = SpatialViewContextState::stopped;
    return SpatialViewContextResult::shutdown_complete;
}

SpatialViewContextSnapshot SpatialViewContext::snapshot() const {
    return {
        impl_->valid,
        impl_->state,
        impl_->view_owner_id,
        impl_->world_owner_id,
        impl_->rendering_device_owner_id,
        impl_->has_valid_input,
        impl_->input,
        impl_->view_generation,
        impl_->frame_generation,
        impl_->workspace_capacity_bytes,
        impl_->workspace_tickets.size(),
        impl_->workspace_identity,
        impl_->selected_sets.size(),
        impl_->selected_content_count(),
        impl_->no_view_frames,
        impl_->rejected_inputs,
        impl_->denied_workspace_frames,
    };
}

const SpatialViewContextIdentity& spatial_view_context_identity() noexcept {
    static constexpr SpatialViewContextIdentity identity{
        GDSPATIAL_VIEW_CONTEXT_ID,
        true,
        false,
        false,
        false,
        false,
        GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT,
    };
    return identity;
}

std::string_view spatial_view_context_result_name(
    SpatialViewContextResult result) noexcept {
    switch (result) {
    case SpatialViewContextResult::accepted:
        return "ACCEPTED";
    case SpatialViewContextResult::unchanged:
        return "UNCHANGED";
    case SpatialViewContextResult::cleared:
        return "CLEARED";
    case SpatialViewContextResult::selection_removed:
        return "SELECTION_REMOVED";
    case SpatialViewContextResult::shutdown_started:
        return "SHUTDOWN_STARTED";
    case SpatialViewContextResult::shutdown_complete:
        return "SHUTDOWN_COMPLETE";
    case SpatialViewContextResult::invalid_input:
        return "INVALID_INPUT";
    case SpatialViewContextResult::stale_generation:
        return "STALE_GENERATION";
    case SpatialViewContextResult::budget_denied:
        return "BUDGET_DENIED";
    case SpatialViewContextResult::no_valid_view:
        return "NO_VALID_VIEW";
    case SpatialViewContextResult::drain_pending:
        return "DRAIN_PENDING";
    case SpatialViewContextResult::stopping:
        return "STOPPING";
    }
    return "INVALID_INPUT";
}

} // namespace gdspatial
