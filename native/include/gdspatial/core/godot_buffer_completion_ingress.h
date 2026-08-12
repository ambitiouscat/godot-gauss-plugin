#pragma once

#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace godot {
class RenderingDevice;
} // namespace godot

namespace gdspatial {

enum class GodotCompletionIngressResult : std::uint8_t {
    configured,
    queued,
    scheduled,
    cancelled,
    drained,
    retirement_complete,
    retirement_pending,
    already_configured,
    invalid_owner,
    invalid_tag,
    invalid_buffer,
    invalid_range,
    admission_closed,
    duplicate_content,
    submission_id_exhausted,
    request_failed,
    drain_pending,
    render_thread_required,
    callback_thread_violation,
    not_found,
};

struct GodotCompletionIngressSnapshot final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    bool configured = false;
    bool accepting_submissions = false;
    bool safe_to_destroy = false;
    std::size_t pending_callbacks = 0;
    std::uint64_t scheduled_callbacks = 0;
    std::uint64_t accepted_completions = 0;
    std::uint64_t logical_cancellations = 0;
    std::uint64_t suppressed_callbacks = 0;
    std::uint64_t stale_callbacks = 0;
    std::uint64_t rejected_proofs = 0;
    std::uint64_t request_failures = 0;
    std::uint64_t unknown_callbacks = 0;
    std::uint64_t callback_thread_violations = 0;
    std::size_t queued_probes = 0;
    std::size_t completed_retirements = 0;
    std::uint64_t retirement_probes = 0;
    std::uint64_t retirement_failures = 0;
    std::uint64_t device_loss_retirements = 0;
};

struct GodotCompletionIngressIdentity final {
    std::string_view id;
    std::string_view primitive;
    bool arbitrary_frame_delay_is_completion = false;
};

// Holds callback ownership for RenderingDevice::buffer_get_data_async. The
// caller must keep this RefCounted owner, its SpatialReadinessOverlay and each
// source RID alive until a later render-thread task confirms callback drain and
// safe_to_destroy becomes true. Shutdown closes upload admission but still
// permits owner-attributed retirement probes.
class GodotBufferCompletionIngress final : public godot::RefCounted {
    GDCLASS(GodotBufferCompletionIngress, godot::RefCounted)

public:
    [[nodiscard]] GodotCompletionIngressResult configure(
        SpatialReadinessOverlay& readiness);
    [[nodiscard]] GodotCompletionIngressResult submit_buffer_completion(
        godot::RenderingDevice& device,
        const godot::RID& source_buffer,
        const SpatialContentOwnerTag& tag,
        std::uint32_t offset_bytes,
        std::uint32_t size_bytes);

    // Queues a tiny adapter-owned storage-buffer round trip after the main
    // thread has submitted all resource commands for this content.
    [[nodiscard]] GodotCompletionIngressResult
    queue_owned_completion_probe(
        const SpatialContentOwnerTag& tag,
        std::uint32_t proof_bytes = 16);

    // Retirement remains admissible after begin_shutdown. It is queued only
    // after instance/resource release commands and must complete before the
    // adapter finishes budget retirement or drops its owner context.
    [[nodiscard]] GodotCompletionIngressResult
    queue_owned_retirement_probe(
        const SpatialContentOwnerTag& tag,
        std::uint32_t proof_bytes = 16);
    [[nodiscard]] GodotCompletionIngressResult
    consume_retirement_completion(
        const SpatialContentOwnerTag& tag);

    [[nodiscard]] GodotCompletionIngressResult cancel_content(
        const SpatialContentOwnerTag& tag);
    void begin_shutdown();
    void suppress_all_pending();
    void request_render_thread_drain_confirmation();
    [[nodiscard]] GodotCompletionIngressResult confirm_render_thread_drain();
    [[nodiscard]] GodotCompletionIngressSnapshot snapshot() const;

    // Internal deterministic-test control. A zero delay is the production
    // path. advance_frame ignores duplicate calls for one process frame.
    void set_owned_completion_delay_frames(
        std::uint32_t delay_frames) noexcept;
    void advance_frame(std::uint64_t process_frame);

protected:
    static void _bind_methods();

private:
    enum class ProbeKind : std::uint8_t {
        upload,
        retirement,
    };

    struct QueuedProbe final {
        SpatialContentOwnerTag tag;
        std::uint32_t expected_bytes = 0;
        std::uint32_t frames_remaining = 0;
        ProbeKind kind = ProbeKind::upload;
        bool render_queued = false;
        bool publish_allowed = true;
    };

    struct PendingCompletion final {
        SpatialContentOwnerTag tag;
        std::uint32_t expected_bytes = 0;
        ProbeKind kind = ProbeKind::upload;
        bool publish_allowed = true;
        godot::RID owned_buffer;
    };

    struct RetirementCompletion final {
        SpatialContentOwnerTag tag;
        bool success = false;
        bool device_lost = false;
    };

    [[nodiscard]] GodotCompletionIngressResult queue_owned_probe(
        const SpatialContentOwnerTag& tag,
        std::uint32_t proof_bytes,
        ProbeKind kind);
    void schedule_render_probe(std::uint64_t probe_id);
    [[nodiscard]] GodotCompletionIngressResult
    submit_buffer_completion_internal(
        godot::RenderingDevice& device,
        const godot::RID& source_buffer,
        const SpatialContentOwnerTag& tag,
        std::uint32_t offset_bytes,
        std::uint32_t size_bytes,
        godot::RID owned_buffer,
        ProbeKind kind,
        bool publish_allowed);
    void run_owned_completion_probe(
        std::int64_t probe_id,
        godot::Ref<GodotBufferCompletionIngress> keep_alive);
    void run_render_thread_drain_confirmation(
        godot::Ref<GodotBufferCompletionIngress> keep_alive);
    void on_buffer_readback(
        const godot::PackedByteArray& data,
        std::int64_t submission_id,
        godot::Ref<GodotBufferCompletionIngress> keep_alive);
    void complete_retirement(
        const SpatialContentOwnerTag& tag,
        bool success,
        bool device_lost);
    void mark_probe_drained_locked(bool callback_on_render_thread);

    mutable std::mutex mutex_;
    SpatialReadinessOverlay* readiness_ = nullptr;
    SpatialTilesetOwnerId tileset_owner_id_ = 0;
    std::uint64_t next_probe_id_ = 1;
    std::uint64_t next_submission_id_ = 1;
    std::uint64_t last_advanced_frame_ = 0;
    std::uint32_t completion_delay_frames_ = 0;
    bool accepting_submissions_ = false;
    bool render_thread_drain_confirmed_ = true;
    std::unordered_map<std::uint64_t, QueuedProbe> queued_;
    std::unordered_map<std::uint64_t, PendingCompletion> pending_;
    std::vector<RetirementCompletion> retirement_completions_;
    std::uint64_t scheduled_callbacks_ = 0;
    std::uint64_t accepted_completions_ = 0;
    std::uint64_t logical_cancellations_ = 0;
    std::uint64_t suppressed_callbacks_ = 0;
    std::uint64_t stale_callbacks_ = 0;
    std::uint64_t rejected_proofs_ = 0;
    std::uint64_t request_failures_ = 0;
    std::uint64_t unknown_callbacks_ = 0;
    std::uint64_t callback_thread_violations_ = 0;
    std::uint64_t retirement_probes_ = 0;
    std::uint64_t retirement_failures_ = 0;
    std::uint64_t device_loss_retirements_ = 0;
};

[[nodiscard]] const GodotCompletionIngressIdentity&
godot_buffer_completion_ingress_identity() noexcept;

} // namespace gdspatial
