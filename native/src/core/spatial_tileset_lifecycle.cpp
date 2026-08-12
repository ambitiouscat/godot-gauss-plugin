#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <algorithm>
#include <limits>
#include <utility>

#ifndef GDSPATIAL_READINESS_CONTRACT_ID
#error "GDSPATIAL_READINESS_CONTRACT_ID must come from the checked readiness contract"
#endif

#ifndef GDSPATIAL_GPU_COMPLETION_PRIMITIVE
#error "GDSPATIAL_GPU_COMPLETION_PRIMITIVE must come from the checked readiness contract"
#endif

namespace gdspatial {

SpatialTilesetLifecycle::SpatialTilesetLifecycle(SpatialTilesetOwnerId owner_id)
    : owner_id_(owner_id) {}

SpatialLoadRequest SpatialTilesetLifecycle::request_load() {
    std::scoped_lock lock(mutex_);
    if (owner_id_ == 0 || state_ == SpatialTilesetState::stopping ||
        state_ == SpatialTilesetState::loading_root ||
        state_ == SpatialTilesetState::streaming) {
        return {SpatialTilesetLifecycleResult::invalid_state, 0};
    }
    if (generation_epoch_ == std::numeric_limits<SpatialGeneration>::max()) {
        return {SpatialTilesetLifecycleResult::invalid_state, 0};
    }

    ++generation_epoch_;
    active_generation_ = generation_epoch_;
    state_ = SpatialTilesetState::loading_root;
    paused_ = false;
    first_content_ready_emitted_ = false;
    return {SpatialTilesetLifecycleResult::accepted, active_generation_};
}

bool SpatialTilesetLifecycle::is_current_locked(SpatialGeneration generation) const noexcept {
    return active_generation_ != 0 && generation == active_generation_;
}

void SpatialTilesetLifecycle::push_event_locked(
    SpatialTilesetEventKind kind,
    SpatialGeneration generation) {
    events_.push_back(SpatialTilesetEvent{kind, generation, next_event_sequence_++});
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::mark_root_ready(
    SpatialGeneration generation) {
    std::scoped_lock lock(mutex_);
    if (!is_current_locked(generation)) {
        return SpatialTilesetLifecycleResult::stale_generation;
    }
    if (state_ != SpatialTilesetState::loading_root) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    state_ = SpatialTilesetState::streaming;
    push_event_locked(SpatialTilesetEventKind::root_ready, generation);
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::pause_streaming() {
    std::scoped_lock lock(mutex_);
    if (state_ != SpatialTilesetState::streaming || active_generation_ == 0) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    if (paused_) {
        return SpatialTilesetLifecycleResult::already_in_state;
    }
    paused_ = true;
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::resume_streaming() {
    std::scoped_lock lock(mutex_);
    if (state_ != SpatialTilesetState::streaming || active_generation_ == 0) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    if (!paused_) {
        return SpatialTilesetLifecycleResult::already_in_state;
    }
    paused_ = false;
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::mark_first_content_ready(
    SpatialGeneration generation) {
    std::scoped_lock lock(mutex_);
    if (!is_current_locked(generation)) {
        return SpatialTilesetLifecycleResult::stale_generation;
    }
    if (state_ != SpatialTilesetState::streaming) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    if (first_content_ready_emitted_) {
        return SpatialTilesetLifecycleResult::already_in_state;
    }
    first_content_ready_emitted_ = true;
    push_event_locked(SpatialTilesetEventKind::first_content_ready, generation);
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::mark_view_quiescent(
    SpatialGeneration generation) {
    std::scoped_lock lock(mutex_);
    if (!is_current_locked(generation)) {
        return SpatialTilesetLifecycleResult::stale_generation;
    }
    if (state_ != SpatialTilesetState::streaming) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    push_event_locked(SpatialTilesetEventKind::view_quiescent, generation);
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::mark_streaming_stats_changed(
    SpatialGeneration generation) {
    std::scoped_lock lock(mutex_);
    if (!is_current_locked(generation)) {
        return SpatialTilesetLifecycleResult::stale_generation;
    }
    if (state_ != SpatialTilesetState::streaming) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    push_event_locked(SpatialTilesetEventKind::streaming_stats_changed, generation);
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::fail(SpatialGeneration generation) {
    std::scoped_lock lock(mutex_);
    if (!is_current_locked(generation)) {
        return SpatialTilesetLifecycleResult::stale_generation;
    }
    if (state_ != SpatialTilesetState::loading_root &&
        state_ != SpatialTilesetState::streaming) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    state_ = SpatialTilesetState::failed;
    active_generation_ = 0;
    paused_ = false;
    push_event_locked(SpatialTilesetEventKind::failure, generation);
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::begin_unload() {
    std::scoped_lock lock(mutex_);
    if (state_ == SpatialTilesetState::unloaded) {
        return SpatialTilesetLifecycleResult::already_in_state;
    }
    if (state_ == SpatialTilesetState::stopping) {
        return SpatialTilesetLifecycleResult::already_in_state;
    }
    state_ = SpatialTilesetState::stopping;
    active_generation_ = 0;
    paused_ = false;
    return SpatialTilesetLifecycleResult::accepted;
}

SpatialTilesetLifecycleResult SpatialTilesetLifecycle::finish_unload(bool owned_work_drained) {
    std::scoped_lock lock(mutex_);
    if (state_ != SpatialTilesetState::stopping) {
        return SpatialTilesetLifecycleResult::invalid_state;
    }
    if (!owned_work_drained) {
        return SpatialTilesetLifecycleResult::drain_pending;
    }
    state_ = SpatialTilesetState::unloaded;
    active_generation_ = 0;
    first_content_ready_emitted_ = false;
    push_event_locked(SpatialTilesetEventKind::unloaded, generation_epoch_);
    return SpatialTilesetLifecycleResult::accepted;
}

bool SpatialTilesetLifecycle::accepts_callback(SpatialGeneration generation) const {
    std::scoped_lock lock(mutex_);
    return is_current_locked(generation) &&
           (state_ == SpatialTilesetState::loading_root ||
            state_ == SpatialTilesetState::streaming);
}

SpatialTilesetLifecycleSnapshot SpatialTilesetLifecycle::snapshot() const {
    std::scoped_lock lock(mutex_);
    const bool accepts_callbacks = active_generation_ != 0 &&
        (state_ == SpatialTilesetState::loading_root ||
         state_ == SpatialTilesetState::streaming);
    return SpatialTilesetLifecycleSnapshot{
        owner_id_,
        state_,
        generation_epoch_,
        active_generation_,
        paused_,
        accepts_callbacks,
        state_ == SpatialTilesetState::streaming && !paused_ && active_generation_ != 0,
        first_content_ready_emitted_,
        events_.size(),
    };
}

std::vector<SpatialTilesetEvent> SpatialTilesetLifecycle::consume_events() {
    std::scoped_lock lock(mutex_);
    std::vector<SpatialTilesetEvent> result;
    result.swap(events_);
    return result;
}

bool SpatialContentOwnerTag::valid() const noexcept {
    return tileset_owner_id != 0 && adapter_owner_id != 0 && content_id != 0 &&
           tileset_generation != 0 && content_generation != 0;
}

SpatialReadinessOverlay::SpatialReadinessOverlay(SpatialTilesetOwnerId tileset_owner_id)
    : tileset_owner_id_(tileset_owner_id) {}

bool SpatialReadinessOverlay::is_terminal(ContentStage stage) noexcept {
    return stage == ContentStage::failed || stage == ContentStage::cancelled ||
           stage == ContentStage::budget_denied;
}

SpatialReadinessResult SpatialReadinessOverlay::admit_content(
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    if (!tag.valid()) {
        return SpatialReadinessResult::invalid_identity;
    }
    if (tag.tileset_owner_id != tileset_owner_id_) {
        return SpatialReadinessResult::owner_mismatch;
    }
    if (generation_invalidated_) {
        return SpatialReadinessResult::invalid_order;
    }
    if (tileset_generation_ != 0 &&
        tag.tileset_generation != tileset_generation_) {
        return SpatialReadinessResult::stale_generation;
    }
    const auto existing = std::find_if(
        records_.begin(),
        records_.end(),
        [&tag](const ContentRecord& record) { return record.tag == tag; });
    if (existing != records_.end()) {
        return SpatialReadinessResult::already_applied;
    }
    const auto identity_conflict = std::find_if(
        records_.begin(),
        records_.end(),
        [&tag](const ContentRecord& record) {
            return record.tag.content_id == tag.content_id &&
                   record.tag.tileset_generation ==
                       tag.tileset_generation;
        });
    if (identity_conflict != records_.end()) {
        return SpatialReadinessResult::stale_generation;
    }
    tileset_generation_ = tag.tileset_generation;
    records_.push_back(ContentRecord{tag});
    return SpatialReadinessResult::accepted;
}

SpatialReadinessResult SpatialReadinessOverlay::consume_cesium_selection(
    SpatialGeneration tileset_generation,
    SpatialGeneration selection_generation,
    SpatialRefinementMode refinement,
    bool ancestor_available,
    const std::vector<SpatialContentOwnerTag>& selected_content,
    bool forbid_holes) {
    if (selected_content.empty()) {
        return SpatialReadinessResult::invalid_selection;
    }
    return consume_cesium_selection_groups(
        tileset_generation,
        selection_generation,
        {SpatialSelectionGroup{1, refinement, ancestor_available, {}, selected_content}},
        forbid_holes);
}

SpatialReadinessResult SpatialReadinessOverlay::consume_cesium_selection_groups(
    SpatialGeneration tileset_generation,
    SpatialGeneration selection_generation,
    const std::vector<SpatialSelectionGroup>& selection_groups,
    bool forbid_holes) {
    std::scoped_lock lock(mutex_);
    if (tileset_owner_id_ == 0 || tileset_generation == 0 || selection_generation == 0) {
        return SpatialReadinessResult::invalid_selection;
    }
    if (generation_invalidated_) {
        return SpatialReadinessResult::invalid_order;
    }
    if (tileset_generation_ != 0 &&
        tileset_generation != tileset_generation_) {
        return SpatialReadinessResult::stale_generation;
    }
    if (active_selection_ && selection_generation <= selection_generation_) {
        return SpatialReadinessResult::stale_generation;
    }

    std::vector<SpatialContentOwnerTag> all_selected_content;
    for (std::size_t group_index = 0; group_index < selection_groups.size(); ++group_index) {
        const SpatialSelectionGroup& group = selection_groups[group_index];
        if (group.group_id == 0 || group.selected_content.empty() ||
            (group.refinement != SpatialRefinementMode::add &&
             group.refinement != SpatialRefinementMode::replace)) {
            return SpatialReadinessResult::invalid_selection;
        }
        const auto duplicate_group = std::find_if(
            selection_groups.begin(),
            selection_groups.begin() + group_index,
            [&group](const SpatialSelectionGroup& candidate) {
                return candidate.group_id == group.group_id;
            });
        if (duplicate_group != selection_groups.begin() + group_index) {
            return SpatialReadinessResult::invalid_selection;
        }
        if (group.ancestor_content.valid()) {
            if (group.ancestor_content.tileset_owner_id != tileset_owner_id_) {
                return SpatialReadinessResult::owner_mismatch;
            }
            if (group.ancestor_content.tileset_generation != tileset_generation) {
                return SpatialReadinessResult::stale_generation;
            }
        }
        for (const SpatialContentOwnerTag& tag : group.selected_content) {
            if (!tag.valid()) {
                return SpatialReadinessResult::invalid_identity;
            }
            if (tag.tileset_owner_id != tileset_owner_id_) {
                return SpatialReadinessResult::owner_mismatch;
            }
            if (tag.tileset_generation != tileset_generation) {
                return SpatialReadinessResult::stale_generation;
            }
            if (std::find(all_selected_content.begin(), all_selected_content.end(), tag) !=
                all_selected_content.end()) {
                return SpatialReadinessResult::invalid_selection;
            }
            all_selected_content.push_back(tag);
        }
    }

    for (ContentRecord& record : records_) {
        record.selected = false;
        record.displayable = false;
        record.selection_group_id = 0;
    }
    groups_.clear();
    groups_.reserve(selection_groups.size());
    for (const SpatialSelectionGroup& group : selection_groups) {
        groups_.push_back(SelectionGroupRecord{
            group.group_id,
            group.refinement,
            group.ancestor_available,
            group.ancestor_available,
            false,
            !forbid_holes &&
                group.refinement == SpatialRefinementMode::replace &&
                !group.ancestor_available,
            group.ancestor_content,
        });
        for (const SpatialContentOwnerTag& tag : group.selected_content) {
            auto existing = std::find_if(
                records_.begin(),
                records_.end(),
                [&tag](const ContentRecord& record) { return record.tag == tag; });
            if (existing == records_.end()) {
                records_.push_back(
                    ContentRecord{tag, ContentStage::admitted, group.group_id, true, false});
            } else {
                existing->selection_group_id = group.group_id;
                existing->selected = true;
            }
        }
    }

    tileset_generation_ = tileset_generation;
    selection_generation_ = selection_generation;
    active_selection_ = true;
    return SpatialReadinessResult::accepted;
}

SpatialReadinessOverlay::ContentRecord* SpatialReadinessOverlay::find_record_locked(
    const SpatialContentOwnerTag& tag,
    SpatialReadinessResult& failure_result) {
    if (generation_invalidated_ || tileset_generation_ == 0 ||
        tag.tileset_generation != tileset_generation_) {
        ++ignored_callbacks_;
        failure_result = SpatialReadinessResult::stale_generation;
        return nullptr;
    }
    const auto exact = std::find_if(
        records_.begin(),
        records_.end(),
        [&tag](const ContentRecord& record) { return record.tag == tag; });
    if (exact == records_.end()) {
        ++ignored_callbacks_;
        const auto same_generation = std::find_if(
            records_.begin(),
            records_.end(),
            [&tag](const ContentRecord& record) {
                return record.tag.content_id == tag.content_id &&
                       record.tag.tileset_generation == tag.tileset_generation &&
                       record.tag.content_generation == tag.content_generation;
            });
        if (same_generation != records_.end()) {
            failure_result = SpatialReadinessResult::owner_mismatch;
        } else {
            const auto same_content = std::find_if(
                records_.begin(),
                records_.end(),
                [&tag](const ContentRecord& record) {
                    return record.tag.content_id == tag.content_id &&
                           record.tag.tileset_generation == tag.tileset_generation;
                });
            failure_result = same_content != records_.end()
                ? SpatialReadinessResult::stale_generation
                : SpatialReadinessResult::invalid_identity;
        }
        return nullptr;
    }
    failure_result = SpatialReadinessResult::accepted;
    return &*exact;
}

SpatialReadinessResult SpatialReadinessOverlay::transition_locked(
    const SpatialContentOwnerTag& tag,
    ContentStage expected,
    ContentStage next) {
    if (!tag.valid()) {
        return SpatialReadinessResult::invalid_identity;
    }
    if (tag.tileset_owner_id != tileset_owner_id_) {
        ++ignored_callbacks_;
        return SpatialReadinessResult::owner_mismatch;
    }
    SpatialReadinessResult failure = SpatialReadinessResult::invalid_identity;
    ContentRecord* record = find_record_locked(tag, failure);
    if (record == nullptr) {
        return failure;
    }
    if (record->stage == next) {
        return SpatialReadinessResult::already_applied;
    }
    if (is_terminal(record->stage) || record->stage != expected) {
        return SpatialReadinessResult::invalid_order;
    }
    record->stage = next;
    return SpatialReadinessResult::accepted;
}

SpatialReadinessResult SpatialReadinessOverlay::mark_decoded(
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    return transition_locked(tag, ContentStage::admitted, ContentStage::decoded);
}

SpatialReadinessResult SpatialReadinessOverlay::mark_main_prepared(
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    return transition_locked(tag, ContentStage::decoded, ContentStage::main_prepared);
}

SpatialReadinessResult SpatialReadinessOverlay::mark_upload_submitted(
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    return transition_locked(tag, ContentStage::main_prepared, ContentStage::upload_submitted);
}

SpatialReadinessResult SpatialReadinessOverlay::mark_gpu_completion(
    const SpatialContentOwnerTag& tag,
    bool completion_proof_valid) {
    std::scoped_lock lock(mutex_);
    if (!tag.valid()) {
        return SpatialReadinessResult::invalid_identity;
    }
    if (tag.tileset_owner_id != tileset_owner_id_) {
        ++ignored_callbacks_;
        return SpatialReadinessResult::owner_mismatch;
    }
    SpatialReadinessResult failure = SpatialReadinessResult::invalid_identity;
    ContentRecord* record = find_record_locked(tag, failure);
    if (record == nullptr) {
        return failure;
    }
    if (record->stage == ContentStage::gpu_complete) {
        return SpatialReadinessResult::already_applied;
    }
    if (is_terminal(record->stage) || record->stage != ContentStage::upload_submitted) {
        return SpatialReadinessResult::invalid_order;
    }
    if (!completion_proof_valid) {
        record->stage = ContentStage::failed;
        record->displayable = false;
        return SpatialReadinessResult::completion_proof_rejected;
    }
    record->stage = ContentStage::gpu_complete;
    return SpatialReadinessResult::accepted;
}

SpatialReadinessResult SpatialReadinessOverlay::terminate_locked(
    const SpatialContentOwnerTag& tag,
    ContentStage terminal_stage) {
    if (!tag.valid()) {
        return SpatialReadinessResult::invalid_identity;
    }
    if (tag.tileset_owner_id != tileset_owner_id_) {
        ++ignored_callbacks_;
        return SpatialReadinessResult::owner_mismatch;
    }
    SpatialReadinessResult failure = SpatialReadinessResult::invalid_identity;
    ContentRecord* record = find_record_locked(tag, failure);
    if (record == nullptr) {
        return failure;
    }
    if (record->stage == terminal_stage) {
        return SpatialReadinessResult::already_applied;
    }
    if (is_terminal(record->stage)) {
        return SpatialReadinessResult::invalid_order;
    }
    record->stage = terminal_stage;
    const bool affects_current_selection = record->selected;
    auto group = std::find_if(
        groups_.begin(),
        groups_.end(),
        [record](const SelectionGroupRecord& candidate) {
            return candidate.group_id == record->selection_group_id;
        });
    if (affects_current_selection && group != groups_.end() &&
        group->refinement == SpatialRefinementMode::replace) {
        for (ContentRecord& selected_record : records_) {
            if (selected_record.selected &&
                selected_record.selection_group_id == record->selection_group_id) {
                selected_record.displayable = false;
            }
        }
    } else {
        record->displayable = false;
    }
    if (affects_current_selection && group != groups_.end()) {
        group->replacement_committed = false;
        group->ancestor_displayable = group->ancestor_available;
    }
    return SpatialReadinessResult::accepted;
}

SpatialReadinessResult SpatialReadinessOverlay::fail_content(
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    return terminate_locked(tag, ContentStage::failed);
}

SpatialReadinessResult SpatialReadinessOverlay::cancel_content(
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    return terminate_locked(tag, ContentStage::cancelled);
}

SpatialReadinessResult SpatialReadinessOverlay::deny_content_by_budget(
    const SpatialContentOwnerTag& tag) {
    std::scoped_lock lock(mutex_);
    return terminate_locked(tag, ContentStage::budget_denied);
}

SpatialReadinessResult SpatialReadinessOverlay::commit_at_frame_boundary(
    SpatialGeneration tileset_generation,
    SpatialGeneration selection_generation) {
    std::scoped_lock lock(mutex_);
    if (!active_selection_ || tileset_generation != tileset_generation_ ||
        selection_generation != selection_generation_) {
        return SpatialReadinessResult::stale_generation;
    }

    bool changed = false;
    bool incomplete = false;
    for (SelectionGroupRecord& group : groups_) {
        if (group.refinement == SpatialRefinementMode::replace) {
            if (group.replacement_committed) {
                continue;
            }
            const bool all_ready = std::all_of(
                records_.begin(),
                records_.end(),
                [&group](const ContentRecord& record) {
                    return !record.selected || record.selection_group_id != group.group_id ||
                           record.stage == ContentStage::gpu_complete;
                });
            if (group.allow_partial_replacement) {
                bool any_displayable = false;
                for (ContentRecord& record : records_) {
                    if (!record.selected ||
                        record.selection_group_id != group.group_id) {
                        continue;
                    }
                    if (record.stage == ContentStage::gpu_complete &&
                        !record.displayable) {
                        record.displayable = true;
                        changed = true;
                    }
                    any_displayable =
                        any_displayable || record.displayable;
                }
                group.replacement_committed = all_ready;
                group.ancestor_displayable = false;
                incomplete = incomplete || !all_ready;
                if (!any_displayable) {
                    incomplete = true;
                }
                continue;
            }
            if (!all_ready) {
                group.ancestor_displayable = group.ancestor_available;
                incomplete = true;
                continue;
            }
            for (ContentRecord& record : records_) {
                if (record.selected && record.selection_group_id == group.group_id) {
                    record.displayable = true;
                }
            }
            group.replacement_committed = true;
            group.ancestor_displayable = false;
            changed = true;
            continue;
        }

        for (ContentRecord& record : records_) {
            if (record.selected && record.selection_group_id == group.group_id &&
                record.stage == ContentStage::gpu_complete && !record.displayable) {
                record.displayable = true;
                changed = true;
            }
        }
        group.ancestor_displayable = group.ancestor_available;
        const bool any_displayable = std::any_of(
            records_.begin(),
            records_.end(),
            [&group](const ContentRecord& record) {
                return record.selected && record.selection_group_id == group.group_id &&
                       record.displayable;
            });
        incomplete = incomplete || !any_displayable;
    }
    if (changed) {
        return SpatialReadinessResult::committed;
    }
    return incomplete ? SpatialReadinessResult::incomplete
                      : SpatialReadinessResult::already_applied;
}

SpatialReadinessResult SpatialReadinessOverlay::invalidate_tileset_generation(
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    if (tileset_generation == 0 || tileset_generation_ == 0 ||
        tileset_generation != tileset_generation_) {
        return SpatialReadinessResult::stale_generation;
    }
    for (ContentRecord& record : records_) {
        if (!is_terminal(record.stage)) {
            record.stage = ContentStage::cancelled;
        }
        record.selected = false;
        record.displayable = false;
    }
    active_selection_ = false;
    generation_invalidated_ = true;
    for (SelectionGroupRecord& group : groups_) {
        group.replacement_committed = false;
        group.ancestor_displayable = group.ancestor_available;
    }
    return SpatialReadinessResult::accepted;
}

SpatialReadinessResult SpatialReadinessOverlay::retire_all(
    SpatialGeneration tileset_generation) {
    std::scoped_lock lock(mutex_);
    if (tileset_generation == 0 || tileset_generation != tileset_generation_) {
        return SpatialReadinessResult::stale_generation;
    }
    if (active_selection_) {
        return SpatialReadinessResult::invalid_order;
    }
    records_.clear();
    groups_.clear();
    tileset_generation_ = 0;
    selection_generation_ = 0;
    generation_invalidated_ = false;
    return SpatialReadinessResult::accepted;
}

bool SpatialReadinessOverlay::is_displayable(const SpatialContentOwnerTag& tag) const {
    std::scoped_lock lock(mutex_);
    const bool selected_content_displayable = std::any_of(
        records_.begin(),
        records_.end(),
        [&tag](const ContentRecord& record) { return record.tag == tag && record.displayable; });
    if (selected_content_displayable) {
        return true;
    }
    return std::any_of(
        groups_.begin(),
        groups_.end(),
        [&tag](const SelectionGroupRecord& group) {
            return group.ancestor_displayable && group.ancestor_content == tag;
        });
}

bool SpatialReadinessOverlay::is_render_ready(
    const SpatialContentOwnerTag& tag) const {
    std::scoped_lock lock(mutex_);
    return std::any_of(
        records_.begin(),
        records_.end(),
        [&tag](const ContentRecord& record) {
            return record.tag == tag &&
                   record.stage == ContentStage::gpu_complete;
        });
}

std::vector<SpatialContentOwnerTag>
SpatialReadinessOverlay::selected_content() const {
    std::scoped_lock lock(mutex_);
    std::vector<SpatialContentOwnerTag> result;
    for (const ContentRecord& record : records_) {
        if (record.selected) {
            result.push_back(record.tag);
        }
    }
    return result;
}

std::vector<SpatialContentOwnerTag> SpatialReadinessOverlay::displayable_content() const {
    std::scoped_lock lock(mutex_);
    std::vector<SpatialContentOwnerTag> result;
    for (const ContentRecord& record : records_) {
        if (record.displayable) {
            result.push_back(record.tag);
        }
    }
    for (const SelectionGroupRecord& group : groups_) {
        if (group.ancestor_displayable && group.ancestor_content.valid() &&
            std::find(result.begin(), result.end(), group.ancestor_content) == result.end()) {
            result.push_back(group.ancestor_content);
        }
    }
    return result;
}

SpatialReadinessSnapshot SpatialReadinessOverlay::snapshot() const {
    std::scoped_lock lock(mutex_);
    SpatialReadinessSnapshot result;
    result.tileset_owner_id = tileset_owner_id_;
    result.tileset_generation = tileset_generation_;
    result.selection_generation = selection_generation_;
    result.active_selection = active_selection_;
    result.selection_groups = groups_.size();
    result.tracked_content = records_.size();
    result.ignored_callbacks = ignored_callbacks_;
    if (!groups_.empty()) {
        result.refinement = groups_.front().refinement;
    }
    for (const SelectionGroupRecord& group : groups_) {
        result.mixed_refinement = result.mixed_refinement ||
            group.refinement != result.refinement;
        if (group.ancestor_displayable) {
            result.ancestor_displayable = true;
            ++result.displayable_ancestor_groups;
        }
        if (group.refinement == SpatialRefinementMode::replace &&
            group.replacement_committed) {
            ++result.committed_replacement_groups;
        }
    }
    const std::size_t replacement_group_count = static_cast<std::size_t>(std::count_if(
        groups_.begin(),
        groups_.end(),
        [](const SelectionGroupRecord& group) {
            return group.refinement == SpatialRefinementMode::replace;
        }));
    result.replacement_committed = replacement_group_count != 0 &&
        result.committed_replacement_groups == replacement_group_count;
    for (const ContentRecord& record : records_) {
        if (record.selected) {
            ++result.selected_content;
        }
        if (record.stage == ContentStage::gpu_complete) {
            ++result.render_ready_content;
        }
        if (record.displayable) {
            ++result.displayable_content;
        }
        if (is_terminal(record.stage)) {
            ++result.terminal_content;
        }
    }
    return result;
}

const SpatialReadinessContractIdentity& spatial_readiness_contract_identity() noexcept {
    static constexpr SpatialReadinessContractIdentity identity{
        GDSPATIAL_READINESS_CONTRACT_ID,
        GDSPATIAL_GPU_COMPLETION_PRIMITIVE,
    };
    return identity;
}

} // namespace gdspatial
