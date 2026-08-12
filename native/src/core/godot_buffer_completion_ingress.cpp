#include <gdspatial/core/godot_buffer_completion_ingress.h>

#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include <algorithm>
#include <limits>

namespace gdspatial {

void GodotBufferCompletionIngress::_bind_methods() {}

GodotCompletionIngressResult GodotBufferCompletionIngress::configure(
    SpatialReadinessOverlay& readiness) {
    const SpatialReadinessSnapshot readiness_snapshot = readiness.snapshot();
    if (readiness_snapshot.tileset_owner_id == 0) {
        return GodotCompletionIngressResult::invalid_owner;
    }

    std::scoped_lock lock(mutex_);
    if (readiness_ != nullptr) {
        return readiness_ == &readiness
            ? GodotCompletionIngressResult::already_configured
            : GodotCompletionIngressResult::invalid_owner;
    }
    if (!queued_.empty() || !pending_.empty() ||
        !retirement_completions_.empty()) {
        return GodotCompletionIngressResult::invalid_owner;
    }
    readiness_ = &readiness;
    tileset_owner_id_ = readiness_snapshot.tileset_owner_id;
    accepting_submissions_ = true;
    render_thread_drain_confirmed_ = true;
    return GodotCompletionIngressResult::configured;
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::submit_buffer_completion(
    godot::RenderingDevice& device,
    const godot::RID& source_buffer,
    const SpatialContentOwnerTag& tag,
    std::uint32_t offset_bytes,
    std::uint32_t size_bytes) {
    return submit_buffer_completion_internal(
        device,
        source_buffer,
        tag,
        offset_bytes,
        size_bytes,
        {},
        ProbeKind::upload,
        true);
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::submit_buffer_completion_internal(
    godot::RenderingDevice& device,
    const godot::RID& source_buffer,
    const SpatialContentOwnerTag& tag,
    std::uint32_t offset_bytes,
    std::uint32_t size_bytes,
    godot::RID owned_buffer,
    ProbeKind kind,
    bool publish_allowed) {
    if (!tag.valid()) {
        return GodotCompletionIngressResult::invalid_tag;
    }
    if (!source_buffer.is_valid()) {
        return GodotCompletionIngressResult::invalid_buffer;
    }
    if (size_bytes == 0 ||
        static_cast<std::uint64_t>(offset_bytes) + size_bytes >
            std::numeric_limits<std::uint32_t>::max()) {
        return GodotCompletionIngressResult::invalid_range;
    }
    godot::RenderingServer* rendering_server =
        godot::RenderingServer::get_singleton();
    if (rendering_server == nullptr ||
        !rendering_server->is_on_render_thread()) {
        return GodotCompletionIngressResult::render_thread_required;
    }

    std::uint64_t submission_id = 0;
    {
        std::scoped_lock lock(mutex_);
        if (readiness_ == nullptr || tileset_owner_id_ == 0) {
            return GodotCompletionIngressResult::invalid_owner;
        }
        if (kind == ProbeKind::upload && !accepting_submissions_) {
            return GodotCompletionIngressResult::admission_closed;
        }
        if (tag.tileset_owner_id != tileset_owner_id_) {
            return GodotCompletionIngressResult::invalid_owner;
        }
        const bool duplicate = std::any_of(
            pending_.begin(),
            pending_.end(),
            [&tag, kind](const auto& entry) {
                return entry.second.tag == tag &&
                       entry.second.kind == kind;
            });
        if (duplicate) {
            return GodotCompletionIngressResult::duplicate_content;
        }
        if (next_submission_id_ == 0 ||
            next_submission_id_ > static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max())) {
            return GodotCompletionIngressResult::submission_id_exhausted;
        }
        submission_id = next_submission_id_++;
        pending_.emplace(
            submission_id,
            PendingCompletion{
                tag,
                size_bytes,
                kind,
                publish_allowed,
                std::move(owned_buffer),
            });
        render_thread_drain_confirmed_ = false;
    }

    const godot::Callable callback =
        callable_mp(this, &GodotBufferCompletionIngress::on_buffer_readback)
            .bind(
                static_cast<std::int64_t>(submission_id),
                godot::Ref<GodotBufferCompletionIngress>(
                    godot::Variant(this)));
    const godot::Error request_result = device.buffer_get_data_async(
        source_buffer,
        callback,
        offset_bytes,
        size_bytes);
    if (request_result == godot::OK) {
        std::scoped_lock lock(mutex_);
        ++scheduled_callbacks_;
        return GodotCompletionIngressResult::scheduled;
    }

    SpatialReadinessOverlay* readiness = nullptr;
    {
        std::scoped_lock lock(mutex_);
        pending_.erase(submission_id);
        ++request_failures_;
        readiness = readiness_;
        mark_probe_drained_locked(true);
    }
    if (kind == ProbeKind::retirement) {
        complete_retirement(tag, false, false);
    } else if (publish_allowed && readiness != nullptr) {
        (void)readiness->mark_gpu_completion(tag, false);
    }
    return GodotCompletionIngressResult::request_failed;
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::queue_owned_completion_probe(
    const SpatialContentOwnerTag& tag,
    std::uint32_t proof_bytes) {
    return queue_owned_probe(tag, proof_bytes, ProbeKind::upload);
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::queue_owned_retirement_probe(
    const SpatialContentOwnerTag& tag,
    std::uint32_t proof_bytes) {
    return queue_owned_probe(tag, proof_bytes, ProbeKind::retirement);
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::queue_owned_probe(
    const SpatialContentOwnerTag& tag,
    std::uint32_t proof_bytes,
    ProbeKind kind) {
    if (!tag.valid() || proof_bytes == 0) {
        return !tag.valid()
            ? GodotCompletionIngressResult::invalid_tag
            : GodotCompletionIngressResult::invalid_range;
    }
    std::uint64_t probe_id = 0;
    bool schedule_now = false;
    {
        std::scoped_lock lock(mutex_);
        if (readiness_ == nullptr || tileset_owner_id_ == 0) {
            return GodotCompletionIngressResult::invalid_owner;
        }
        if (kind == ProbeKind::upload && !accepting_submissions_) {
            return GodotCompletionIngressResult::admission_closed;
        }
        if (tag.tileset_owner_id != tileset_owner_id_) {
            return GodotCompletionIngressResult::invalid_owner;
        }
        const bool queued_duplicate = std::any_of(
            queued_.begin(),
            queued_.end(),
            [&tag, kind](const auto& entry) {
                return entry.second.tag == tag &&
                       entry.second.kind == kind;
            });
        const bool pending_duplicate = std::any_of(
            pending_.begin(),
            pending_.end(),
            [&tag, kind](const auto& entry) {
                return entry.second.tag == tag &&
                       entry.second.kind == kind;
            });
        const bool completed_duplicate =
            kind == ProbeKind::retirement &&
            std::any_of(
                retirement_completions_.begin(),
                retirement_completions_.end(),
                [&tag](const RetirementCompletion& completion) {
                    return completion.tag == tag;
                });
        if (queued_duplicate || pending_duplicate ||
            completed_duplicate) {
            return GodotCompletionIngressResult::duplicate_content;
        }
        if (next_probe_id_ == 0 ||
            next_probe_id_ > static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max())) {
            return GodotCompletionIngressResult::submission_id_exhausted;
        }
        probe_id = next_probe_id_++;
        const std::uint32_t delay =
            kind == ProbeKind::upload ? completion_delay_frames_ : 0U;
        schedule_now = delay == 0;
        try {
            queued_.emplace(
                probe_id,
                QueuedProbe{
                    tag,
                    proof_bytes,
                    delay,
                    kind,
                    schedule_now,
                    kind == ProbeKind::upload,
                });
        } catch (...) {
            ++request_failures_;
            return GodotCompletionIngressResult::request_failed;
        }
        if (kind == ProbeKind::retirement) {
            ++retirement_probes_;
        }
        render_thread_drain_confirmed_ = false;
    }
    if (schedule_now) {
        schedule_render_probe(probe_id);
    }
    return GodotCompletionIngressResult::queued;
}

void GodotBufferCompletionIngress::set_owned_completion_delay_frames(
    std::uint32_t delay_frames) noexcept {
    std::scoped_lock lock(mutex_);
    completion_delay_frames_ = delay_frames;
}

void GodotBufferCompletionIngress::advance_frame(
    std::uint64_t process_frame) {
    if (process_frame == 0) {
        return;
    }
    std::vector<std::uint64_t> ready;
    {
        std::scoped_lock lock(mutex_);
        if (last_advanced_frame_ == process_frame) {
            return;
        }
        last_advanced_frame_ = process_frame;
        for (auto& [probe_id, probe] : queued_) {
            if (probe.render_queued || probe.frames_remaining == 0) {
                continue;
            }
            --probe.frames_remaining;
            if (probe.frames_remaining == 0) {
                probe.render_queued = true;
                ready.push_back(probe_id);
            }
        }
    }
    for (const std::uint64_t probe_id : ready) {
        schedule_render_probe(probe_id);
    }
}

void GodotBufferCompletionIngress::schedule_render_probe(
    std::uint64_t probe_id) {
    godot::RenderingServer* server = nullptr;
    try {
        server = godot::RenderingServer::get_singleton();
        if (server != nullptr) {
            server->call_on_render_thread(
                callable_mp(
                    this,
                    &GodotBufferCompletionIngress::
                        run_owned_completion_probe)
                    .bind(
                        static_cast<std::int64_t>(probe_id),
                        godot::Ref<GodotBufferCompletionIngress>(
                            godot::Variant(this))));
            return;
        }
    } catch (...) {
    }

    QueuedProbe failed;
    bool found = false;
    {
        std::scoped_lock lock(mutex_);
        const auto entry = queued_.find(probe_id);
        if (entry != queued_.end()) {
            failed = entry->second;
            queued_.erase(entry);
            ++request_failures_;
            found = true;
        }
    }
    if (found && failed.kind == ProbeKind::retirement) {
        const bool device_lost = server == nullptr;
        complete_retirement(
            failed.tag,
            device_lost,
            device_lost);
    } else if (found && failed.publish_allowed) {
        SpatialReadinessOverlay* readiness = nullptr;
        {
            std::scoped_lock lock(mutex_);
            readiness = readiness_;
        }
        if (readiness != nullptr) {
            (void)readiness->mark_gpu_completion(
                failed.tag,
                false);
        }
    }
}

/*
 * Render callbacks keep the ingress alive explicitly. This is separate from
 * queue admission so a scheduling failure can be converted to an owner-tagged
 * failure without allowing an exception to cross a noexcept adapter teardown.
 */
void GodotBufferCompletionIngress::run_owned_completion_probe(
    std::int64_t probe_id,
    godot::Ref<GodotBufferCompletionIngress> keep_alive) {
    (void)keep_alive;
    if (probe_id <= 0) {
        std::scoped_lock lock(mutex_);
        ++unknown_callbacks_;
        return;
    }

    QueuedProbe probe;
    {
        std::scoped_lock lock(mutex_);
        const auto entry =
            queued_.find(static_cast<std::uint64_t>(probe_id));
        if (entry == queued_.end()) {
            ++unknown_callbacks_;
            return;
        }
        probe = entry->second;
        queued_.erase(entry);
    }

    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    const bool on_render_thread =
        server != nullptr && server->is_on_render_thread();
    if (device == nullptr || !on_render_thread) {
        if (!on_render_thread) {
            std::scoped_lock lock(mutex_);
            ++callback_thread_violations_;
        }
        if (probe.kind == ProbeKind::retirement) {
            complete_retirement(probe.tag, true, true);
        } else if (probe.publish_allowed) {
            SpatialReadinessOverlay* readiness = nullptr;
            {
                std::scoped_lock lock(mutex_);
                readiness = readiness_;
            }
            if (readiness != nullptr) {
                (void)readiness->mark_gpu_completion(probe.tag, false);
            }
        }
        std::scoped_lock lock(mutex_);
        mark_probe_drained_locked(on_render_thread);
        return;
    }

    godot::PackedByteArray bytes;
    bytes.resize(probe.expected_bytes);
    for (std::uint32_t index = 0; index < probe.expected_bytes; ++index) {
        bytes.ptrw()[index] = static_cast<std::uint8_t>(
            (probe.tag.content_id + index) & 0xffU);
    }
    godot::RID buffer =
        device->storage_buffer_create(probe.expected_bytes, bytes);
    GodotCompletionIngressResult result =
        GodotCompletionIngressResult::invalid_buffer;
    if (buffer.is_valid()) {
        result = submit_buffer_completion_internal(
            *device,
            buffer,
            probe.tag,
            0,
            probe.expected_bytes,
            buffer,
            probe.kind,
            probe.publish_allowed);
    }
    if (result == GodotCompletionIngressResult::scheduled) {
        return;
    }

    if (buffer.is_valid()) {
        device->free_rid(buffer);
    }
    if (result != GodotCompletionIngressResult::request_failed) {
        if (probe.kind == ProbeKind::retirement) {
            complete_retirement(probe.tag, false, false);
        } else if (probe.publish_allowed) {
            SpatialReadinessOverlay* readiness = nullptr;
            {
                std::scoped_lock lock(mutex_);
                readiness = readiness_;
            }
            if (readiness != nullptr) {
                (void)readiness->mark_gpu_completion(probe.tag, false);
            }
        }
    }
    std::scoped_lock lock(mutex_);
    mark_probe_drained_locked(true);
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::consume_retirement_completion(
    const SpatialContentOwnerTag& tag) {
    if (!tag.valid()) {
        return GodotCompletionIngressResult::invalid_tag;
    }
    std::scoped_lock lock(mutex_);
    const auto completed = std::find_if(
        retirement_completions_.begin(),
        retirement_completions_.end(),
        [&tag](const RetirementCompletion& value) {
            return value.tag == tag;
        });
    if (completed != retirement_completions_.end()) {
        const bool success = completed->success;
        retirement_completions_.erase(completed);
        return success
            ? GodotCompletionIngressResult::retirement_complete
            : GodotCompletionIngressResult::request_failed;
    }
    const bool queued = std::any_of(
        queued_.begin(),
        queued_.end(),
        [&tag](const auto& entry) {
            return entry.second.tag == tag &&
                   entry.second.kind == ProbeKind::retirement;
        });
    const bool pending = std::any_of(
        pending_.begin(),
        pending_.end(),
        [&tag](const auto& entry) {
            return entry.second.tag == tag &&
                   entry.second.kind == ProbeKind::retirement;
        });
    return queued || pending
        ? GodotCompletionIngressResult::retirement_pending
        : GodotCompletionIngressResult::not_found;
}

void GodotBufferCompletionIngress::complete_retirement(
    const SpatialContentOwnerTag& tag,
    bool success,
    bool device_lost) {
    std::scoped_lock lock(mutex_);
    const auto existing = std::find_if(
        retirement_completions_.begin(),
        retirement_completions_.end(),
        [&tag](const RetirementCompletion& value) {
            return value.tag == tag;
        });
    if (existing == retirement_completions_.end()) {
        try {
            retirement_completions_.push_back({
                tag,
                success,
                device_lost,
            });
        } catch (...) {
            ++retirement_failures_;
            return;
        }
        if (!success) {
            ++retirement_failures_;
        }
        if (device_lost) {
            ++device_loss_retirements_;
        }
    }
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::cancel_content(
    const SpatialContentOwnerTag& tag) {
    SpatialReadinessOverlay* readiness = nullptr;
    bool pending_found = false;
    {
        std::scoped_lock lock(mutex_);
        readiness = readiness_;
        for (auto& [probe_id, probe] : queued_) {
            (void)probe_id;
            if (probe.tag == tag &&
                probe.kind == ProbeKind::upload) {
                probe.publish_allowed = false;
                pending_found = true;
            }
        }
        for (auto& [submission_id, pending] : pending_) {
            (void)submission_id;
            if (pending.tag == tag &&
                pending.kind == ProbeKind::upload) {
                pending.publish_allowed = false;
                pending_found = true;
            }
        }
    }
    if (readiness == nullptr) {
        return GodotCompletionIngressResult::invalid_owner;
    }
    const SpatialReadinessResult result = readiness->cancel_content(tag);
    if (result == SpatialReadinessResult::accepted) {
        std::scoped_lock lock(mutex_);
        ++logical_cancellations_;
        return GodotCompletionIngressResult::cancelled;
    }
    if (result == SpatialReadinessResult::already_applied) {
        return GodotCompletionIngressResult::cancelled;
    }
    return pending_found
        ? GodotCompletionIngressResult::invalid_tag
        : GodotCompletionIngressResult::not_found;
}

void GodotBufferCompletionIngress::begin_shutdown() {
    std::scoped_lock lock(mutex_);
    accepting_submissions_ = false;
    render_thread_drain_confirmed_ = false;
}

void GodotBufferCompletionIngress::suppress_all_pending() {
    std::scoped_lock lock(mutex_);
    accepting_submissions_ = false;
    for (auto& [probe_id, probe] : queued_) {
        (void)probe_id;
        if (probe.kind == ProbeKind::upload) {
            probe.publish_allowed = false;
        }
    }
    for (auto& [submission_id, pending] : pending_) {
        (void)submission_id;
        if (pending.kind == ProbeKind::upload) {
            pending.publish_allowed = false;
        }
    }
}

void GodotBufferCompletionIngress::
    request_render_thread_drain_confirmation() {
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    if (server == nullptr) {
        std::scoped_lock lock(mutex_);
        if (!accepting_submissions_ && queued_.empty() &&
            pending_.empty() && retirement_completions_.empty()) {
            // Once the RenderingServer is gone there is no device queue or
            // callback source left to drain. Owner-attributed retirement
            // completions are still consumed before this can become true.
            render_thread_drain_confirmed_ = true;
        }
        return;
    }
    {
        std::scoped_lock lock(mutex_);
        render_thread_drain_confirmed_ = false;
    }
    server->call_on_render_thread(
        callable_mp(
            this,
            &GodotBufferCompletionIngress::
                run_render_thread_drain_confirmation)
            .bind(
                godot::Ref<GodotBufferCompletionIngress>(
                    godot::Variant(this))));
}

void GodotBufferCompletionIngress::
    run_render_thread_drain_confirmation(
        godot::Ref<GodotBufferCompletionIngress> keep_alive) {
    (void)keep_alive;
    (void)confirm_render_thread_drain();
}

GodotCompletionIngressResult
GodotBufferCompletionIngress::confirm_render_thread_drain() {
    godot::RenderingServer* rendering_server =
        godot::RenderingServer::get_singleton();
    if (rendering_server == nullptr ||
        !rendering_server->is_on_render_thread()) {
        return GodotCompletionIngressResult::render_thread_required;
    }
    std::scoped_lock lock(mutex_);
    if (!queued_.empty() || !pending_.empty() ||
        !retirement_completions_.empty()) {
        return GodotCompletionIngressResult::drain_pending;
    }
    if (callback_thread_violations_ != 0) {
        return GodotCompletionIngressResult::callback_thread_violation;
    }
    render_thread_drain_confirmed_ = true;
    return GodotCompletionIngressResult::drained;
}

void GodotBufferCompletionIngress::mark_probe_drained_locked(
    bool callback_on_render_thread) {
    if (!accepting_submissions_ && queued_.empty() && pending_.empty() &&
        retirement_completions_.empty()) {
        render_thread_drain_confirmed_ = callback_on_render_thread;
    }
}

void GodotBufferCompletionIngress::on_buffer_readback(
    const godot::PackedByteArray& data,
    std::int64_t submission_id,
    godot::Ref<GodotBufferCompletionIngress> keep_alive) {
    (void)keep_alive;
    godot::RenderingServer* rendering_server =
        godot::RenderingServer::get_singleton();
    const bool callback_on_render_thread =
        rendering_server != nullptr &&
        rendering_server->is_on_render_thread();
    if (submission_id <= 0) {
        std::scoped_lock lock(mutex_);
        ++unknown_callbacks_;
        return;
    }

    PendingCompletion pending;
    SpatialReadinessOverlay* readiness = nullptr;
    {
        std::scoped_lock lock(mutex_);
        const auto entry =
            pending_.find(static_cast<std::uint64_t>(submission_id));
        if (entry == pending_.end()) {
            ++unknown_callbacks_;
            return;
        }
        pending = entry->second;
        readiness = readiness_;
        pending_.erase(entry);
        if (!callback_on_render_thread) {
            ++callback_thread_violations_;
        }
    }

    if (pending.owned_buffer.is_valid() &&
        rendering_server != nullptr) {
        godot::RenderingDevice* device =
            rendering_server->get_rendering_device();
        if (device != nullptr && callback_on_render_thread) {
            device->free_rid(pending.owned_buffer);
        }
    }
    const bool proof_valid =
        callback_on_render_thread &&
        static_cast<std::uint64_t>(data.size()) ==
            pending.expected_bytes;
    if (pending.kind == ProbeKind::retirement) {
        complete_retirement(pending.tag, proof_valid, false);
    } else if (!pending.publish_allowed) {
        std::scoped_lock lock(mutex_);
        ++suppressed_callbacks_;
    } else if (readiness == nullptr) {
        std::scoped_lock lock(mutex_);
        ++stale_callbacks_;
    } else {
        const SpatialReadinessResult result =
            readiness->mark_gpu_completion(
                pending.tag,
                proof_valid);
        std::scoped_lock lock(mutex_);
        if (result == SpatialReadinessResult::accepted) {
            ++accepted_completions_;
        } else if (
            result ==
            SpatialReadinessResult::completion_proof_rejected) {
            ++rejected_proofs_;
        } else {
            ++stale_callbacks_;
        }
    }

    std::scoped_lock lock(mutex_);
    mark_probe_drained_locked(callback_on_render_thread);
}

GodotCompletionIngressSnapshot
GodotBufferCompletionIngress::snapshot() const {
    std::scoped_lock lock(mutex_);
    return {
        tileset_owner_id_,
        readiness_ != nullptr,
        accepting_submissions_,
        !accepting_submissions_ && queued_.empty() &&
            pending_.empty() && retirement_completions_.empty() &&
            render_thread_drain_confirmed_ &&
            callback_thread_violations_ == 0,
        queued_.size() + pending_.size(),
        scheduled_callbacks_,
        accepted_completions_,
        logical_cancellations_,
        suppressed_callbacks_,
        stale_callbacks_,
        rejected_proofs_,
        request_failures_,
        unknown_callbacks_,
        callback_thread_violations_,
        queued_.size(),
        retirement_completions_.size(),
        retirement_probes_,
        retirement_failures_,
        device_loss_retirements_,
    };
}

const GodotCompletionIngressIdentity&
godot_buffer_completion_ingress_identity() noexcept {
    static constexpr GodotCompletionIngressIdentity identity{
        "gdspatial.godot.buffer_completion_ingress.internal.v1",
        "RenderingDevice.buffer_get_data_async/frame_fence",
        false,
    };
    return identity;
}

} // namespace gdspatial
