#pragma once

#include <gdspatial/gaussian/gaussian_page_descriptor.h>
#include <gdspatial/gaussian/gaussian_renderer_lifecycle.h>
#include <gdspatial/gaussian/gaussian_transition_budget.h>

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace gdspatial::gaussian {

class GodotGaussianPageSourceResource;

struct GodotGaussianRuntimeIdentity final {
    std::string_view id;
    std::string_view singleton_name;
    std::string_view completion_primitive;
    bool public_classdb_api;
};

// Internal GDScript/native bridge for the authoritative addons/gdgs renderer.
// The class is registered unexposed; the process-owned Engine singleton is the
// only script entry. All mutating methods require the render thread.
class GodotGaussianRendererRuntime final : public godot::Object {
    GDCLASS(GodotGaussianRendererRuntime, godot::Object)

public:
    [[nodiscard]] godot::Dictionary configure_reference_high(
        const godot::String& device_identity);
    [[nodiscard]] godot::Dictionary configure_streaming_profile(
        const godot::String& device_identity,
        const godot::Dictionary& resolved_profile);
    [[nodiscard]] godot::Dictionary admit_page(
        const godot::String& content_identity,
        const godot::String& content_hash,
        std::int64_t schema_version,
        std::int64_t layout_version,
        std::int64_t shader_version,
        std::int64_t point_count,
        const godot::Vector3& aabb_min,
        const godot::Vector3& aabb_max,
        const godot::String& coordinate_space,
        const godot::PackedByteArray& payload);
    [[nodiscard]] godot::Dictionary describe_page_source(
        godot::Object* page_source) const;
    [[nodiscard]] godot::Dictionary describe_page_enhancement_source(
        godot::Object* page_source) const;
    [[nodiscard]] godot::Dictionary admit_page_source(
        godot::Object* page_source);
    [[nodiscard]] godot::Dictionary admit_page_enhancement_source(
        godot::Object* page_source);
    [[nodiscard]] godot::Dictionary preflight_page_group(
        const godot::Array& page_definitions);
    [[nodiscard]] godot::Dictionary reserve_transition_budget(
        const godot::String& transition_identity,
        const godot::Dictionary& measurement);
    [[nodiscard]] godot::Dictionary commit_transition_pre_switch(
        const godot::String& transition_identity);
    [[nodiscard]] godot::Dictionary commit_transition_frame_boundary(
        const godot::String& transition_identity);
    [[nodiscard]] godot::Dictionary finish_transition_retirement(
        const godot::String& transition_identity);
    [[nodiscard]] godot::Dictionary cancel_transition_budget(
        const godot::String& transition_identity);
    [[nodiscard]] godot::Dictionary enqueue_upload(
        const godot::String& upload_id,
        const godot::String& content_identity,
        std::int64_t generation,
        std::int64_t unaligned_bytes);
    [[nodiscard]] godot::Dictionary enqueue_upload_prioritized(
        const godot::String& upload_id,
        const godot::String& content_identity,
        std::int64_t generation,
        std::int64_t unaligned_bytes,
        const godot::String& priority_tier,
        std::int64_t priority_generation);
    [[nodiscard]] godot::Dictionary update_upload_priority(
        const godot::String& upload_id,
        const godot::String& priority_tier,
        std::int64_t priority_generation);
    [[nodiscard]] godot::Dictionary abandon_unsubmitted_page(
        const godot::String& content_identity,
        std::int64_t generation);
    [[nodiscard]] godot::Dictionary begin_upload_frame();
    [[nodiscard]] godot::Dictionary write_upload_slice(
        const godot::String& upload_id,
        std::int64_t submission_id,
        std::int64_t source_offset_bytes,
        const godot::PackedByteArray& data);
    [[nodiscard]] godot::Dictionary
    write_upload_slice_from_source(
        const godot::String& upload_id,
        std::int64_t submission_id,
        std::int64_t source_offset_bytes);
    [[nodiscard]] godot::Dictionary record_readiness(
        const godot::String& upload_id,
        std::int64_t generation,
        std::int64_t layout_version,
        std::int64_t submission_id);
    [[nodiscard]] godot::Dictionary submit_completion_proof(
        const godot::String& content_identity,
        std::int64_t generation,
        std::int64_t submission_id,
        std::int64_t offset_bytes,
        std::int64_t size_bytes);
    [[nodiscard]] godot::Dictionary submit_completion_liveness_marker(
        const godot::String& content_identity,
        std::int64_t generation,
        std::int64_t offset_bytes,
        std::int64_t size_bytes);
    [[nodiscard]] godot::Dictionary request_page_retirement(
        const godot::String& content_identity,
        std::int64_t generation,
        std::int64_t offset_bytes,
        std::int64_t size_bytes);
    [[nodiscard]] godot::Array poll_publications();
    [[nodiscard]] godot::Array poll_retirements();

    [[nodiscard]] godot::Dictionary publish_occlusion_presented_target(
        std::int64_t tileset_node_id,
        std::int64_t tileset_generation,
        const godot::Dictionary& evidence,
        const godot::Projection& world_to_view,
        const godot::Projection& view_to_clip,
        std::int64_t presented_frame);
    [[nodiscard]] godot::Dictionary publish_occlusion_unavailable(
        std::int64_t tileset_node_id,
        std::int64_t tileset_generation);
    [[nodiscard]] godot::Dictionary submit_occlusion_query_completion(
        std::int64_t tileset_node_id,
        std::int64_t tileset_generation,
        std::int64_t batch_serial,
        std::int64_t completion_presented_frame,
        const godot::PackedByteArray& bytes);
    [[nodiscard]] godot::Dictionary fail_occlusion_query_batch(
        std::int64_t tileset_node_id,
        std::int64_t tileset_generation,
        std::int64_t batch_serial,
        bool device_unavailable);

    // C++ lifecycle entry used as a later RenderingServer queue barrier. It
    // is intentionally not a public ClassDB API.
    void confirm_occlusion_render_drain(
        std::int64_t tileset_node_id,
        std::int64_t tileset_generation);

    [[nodiscard]] godot::Dictionary flush_completion_proofs();
    [[nodiscard]] godot::Dictionary begin_shutdown();
    [[nodiscard]] godot::Dictionary drain();
    [[nodiscard]] godot::Dictionary finish_shutdown();
    [[nodiscard]] godot::Dictionary snapshot() const;

#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    [[nodiscard]] godot::Dictionary
    configure_fragmentation_profile_for_test(
        const godot::String& device_identity);
    // Test-only ingress for the unsupported device-failure path. It latches
    // exactly the same production fatal state that a real
    // RENDERING_DEVICE_UNAVAILABLE, BUFFER_UPDATE_FAILED or
    // COMPLETION_REQUEST_FAILED would latch; it does not simulate a device
    // loss, and it adds no state that production cannot reach on its own.
    [[nodiscard]] godot::Dictionary
    inject_fatal_device_failure_for_test(
        const godot::String& reason);
    // Exact-boundary budget admission. Every field except the two limits is
    // supplied by the caller and held identical across phases, so the measured
    // transition is byte-identical and only `total_device_budget_bytes` and
    // `transition_reserve_limit_bytes` move. The standard budget validator
    // still runs, so an incoherent set is rejected rather than silently used.
    [[nodiscard]] godot::Dictionary
    configure_budget_boundary_for_test(
        const godot::String& device_identity,
        std::int64_t total_device_budget_bytes,
        std::int64_t transition_reserve_limit_bytes,
        std::int64_t resident_bytes,
        std::int64_t staging_bytes,
        std::int64_t quarantined_bytes,
        std::int64_t sort_workspace_bytes_per_view,
        std::int64_t maximum_active_views);
    // Configures the approved reference-high budget with only
    // sort_workspace_bytes_per_view overridden, so a fixture can drive the
    // per-view workspace ceiling to an exact boundary. The production ceiling
    // is 512 MiB, which no acceptance-sized view can reach.
    [[nodiscard]] godot::Dictionary
    configure_view_workspace_limit_for_test(
        const godot::String& device_identity,
        std::int64_t sort_workspace_bytes_per_view);
    [[nodiscard]] godot::Dictionary
    configure_overlap_limit_for_test(
        const godot::String& device_identity,
        std::int64_t overlap_pairs_per_view);
    [[nodiscard]] godot::Dictionary
    configure_upload_frame_limit_for_test(
        const godot::String& device_identity,
        std::int64_t upload_bytes_per_frame);
    [[nodiscard]] godot::Dictionary
    configure_completion_delay_for_test(std::int64_t frame_count);
    [[nodiscard]] godot::Dictionary
    configure_retirement_completion_delay_for_test(
        std::int64_t frame_count);
    [[nodiscard]] godot::Dictionary
    pump_completion_delay_for_test();
    [[nodiscard]] godot::Dictionary
    configure_completion_callback_drop_for_test(
        std::int64_t callback_count);
    [[nodiscard]] godot::Dictionary
    configure_upload_failure_for_test(
        const godot::String& content_identity,
        std::int64_t failure_count);
#endif

protected:
    static void _bind_methods();

private:
    enum class ProofPurpose : std::uint8_t {
        upload_readiness,
        page_retirement,
        completion_marker,
    };

    struct PendingProof final {
        std::uint32_t expected_bytes = 0;
        ProofPurpose purpose = ProofPurpose::completion_marker;
        std::string content_identity;
        std::uint64_t generation = 0;
        godot::RID owned_buffer;
        std::uint64_t owned_buffer_bytes = 0;
    };

    struct ResidentPage final {
        std::shared_ptr<const GaussianArenaPageHandle> handle;
        godot::RID buffer;
        std::uint64_t physical_bytes = 0;
        std::uint64_t physical_upload_count = 0;
        std::uint64_t physical_uploaded_bytes = 0;
        // Keep the immutable native descriptor, never the Godot Resource.
        // This prevents the resident/upload lifecycle from making the render
        // thread the final owner of a RefCounted Godot object.
        std::shared_ptr<const GaussianPageDescriptor>
            source_descriptor;
    };

    struct UploadRecord final {
        std::string content_identity;
        std::uint64_t written_bytes = 0;
        std::uint64_t final_submission_id = 0;
        bool final_slice_written = false;
    };

    struct PendingUploadSlice final {
        std::uint64_t submission_id = 0;
        std::uint64_t source_offset_bytes = 0;
        std::uint64_t slice_bytes = 0;
        bool final_slice = false;
    };

#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    struct HeldCompletionProof final {
        godot::PackedByteArray data;
        std::uint64_t callback_frame = 0;
        std::uint64_t release_after_frame = 0;
    };
#endif

    void on_completion_proof(
        const godot::PackedByteArray& data,
        std::int64_t submission_id);
    void complete_proof_locked(
        const godot::PackedByteArray& data,
        std::int64_t submission_id);
    void advance_requested_shutdown_locked();

    [[nodiscard]] bool on_render_thread() const;
    [[nodiscard]] godot::Dictionary configure_budget(
        const std::string& device_identity,
        const std::string& profile_identity,
        const GaussianRendererBudgetConfig& config,
        std::uint64_t page_upload_slice_bytes = 0);
    [[nodiscard]] godot::Dictionary admit_validated_page(
        const GaussianArenaPageIdentity& identity,
        std::uint64_t unaligned_bytes,
        std::shared_ptr<const GaussianPageDescriptor>
            source_descriptor);
    [[nodiscard]] godot::Dictionary describe_source_descriptor(
        const std::shared_ptr<const GaussianPageDescriptor>& descriptor)
        const;
    [[nodiscard]] godot::Dictionary admit_source_descriptor(
        std::shared_ptr<const GaussianPageDescriptor> descriptor);

    mutable std::mutex mutex_;
    std::unique_ptr<GaussianRendererLifecycle> lifecycle_;
    GaussianRendererBudgetConfig budget_config_;
    std::string configured_profile_identity_;
    bool page_ready_upload_scheduling_ = false;
    std::uint64_t page_upload_slice_bytes_ = 0;
    // Transitions from different worlds, views or tilesets can overlap on one
    // RenderingDevice, so the runtime owns the device-level aggregation the
    // per-transition ledger explicitly does not: that type documents itself as
    // covering "one atomic selected-set replacement", with multi-transition
    // aggregation layered above.
    std::map<std::string,
             std::unique_ptr<GaussianTransitionBudgetLedger>>
        transition_ledgers_;
    // Bumped on every reservation, cancellation and retirement so a caller can
    // prove the aggregate it was admitted against was not stale.
    std::uint64_t transition_aggregate_generation_ = 0;

    struct DeviceTransitionAggregate final {
        std::uint64_t device_peak_bytes = 0;
        std::uint64_t transition_reserve_bytes = 0;
        std::uint64_t distinct_entries = 0;
        std::uint64_t shared_entries_counted_once = 0;
        std::uint64_t active_transitions = 0;
    };

    // Per-field high-water mark of the committed device aggregate.
    //
    // The snapshot's aggregate is instantaneous, and transitions are short
    // relative to any practical sampling interval: a 30-minute trace sampling
    // every two seconds reports zeros throughout even while thousands of
    // transitions are admitted. That is a counter that looks like evidence of
    // no concurrency rather than evidence of unobserved concurrency, so the
    // runtime records the peak itself, at the moments it actually changes.
    //
    // Fields are maxed independently: the largest observed reserve and the
    // largest observed entry count need not have occurred in the same instant,
    // and pretending otherwise would understate one of them.
    DeviceTransitionAggregate device_transition_peak_;

    // Recomputes the committed aggregate and folds it into the high-water
    // mark. Candidate plans are deliberately excluded - a plan that is
    // evaluated and rejected never becomes committed device state, and
    // counting it would inflate the peak with bytes that were never held.
    // Caller must hold mutex_.
    void update_device_transition_peak_locked();

    // Aggregates every active ledger's current stage plus an optional candidate
    // plan. Entries are deduplicated by identity, so an immutable page shared
    // between two transitions is counted once while per-view workspaces, which
    // carry distinct identities, are counted per view. Caller must hold mutex_.
    [[nodiscard]] DeviceTransitionAggregate
    aggregate_device_transitions_locked(
        const GaussianTransitionBudgetPlan* candidate,
        const std::string& candidate_identity) const;
    godot::Dictionary last_transition_snapshot_;
    std::uint64_t transition_admission_count_ = 0;
    std::uint64_t transition_budget_rejection_count_ = 0;
    std::uint64_t transition_cancellation_count_ = 0;
    std::string device_identity_;
    std::map<std::string, ResidentPage> pages_;
    std::map<std::string, UploadRecord> upload_pages_;
    std::map<
        std::pair<std::string, std::uint64_t>,
        PendingUploadSlice>
        pending_upload_slices_;
    std::map<std::uint64_t, PendingProof> pending_proofs_;
    std::multimap<std::uint64_t, std::string> readiness_submissions_;
    godot::Array publications_;
    godot::Array retirements_;
    bool shutdown_requested_ = false;
    bool completion_flush_active_ = false;
    std::vector<godot::RID> completion_flush_deferred_frees_;
    std::uint64_t completion_flush_count_ = 0;
    std::uint64_t completion_callbacks_ = 0;
    std::uint64_t completion_liveness_markers_scheduled_ = 0;
    std::uint64_t completion_proofs_superseded_ = 0;
    std::uint64_t superseded_completion_callbacks_ = 0;
    std::uint64_t rejected_completion_proofs_ = 0;
    std::uint64_t stale_completion_callbacks_ = 0;
    std::uint64_t physical_attribute_upload_count_ = 0;
    std::uint64_t physical_attribute_upload_bytes_ = 0;
    // The public profile keeps upload_bytes_per_frame as its immutable hard
    // ceiling. Native page sources use an internal fair-share cap derived
    // only from already-approved budget fields so their unavoidable
    // PackedByteArray copy + RenderingDevice update cannot consume the whole
    // ceiling in one render frame.
    std::uint64_t source_upload_frame_cap_bytes_ = 0;
    std::uint64_t upload_last_effective_frame_cap_bytes_ = 0;
    bool upload_last_source_frame_cap_applied_ = false;
    std::uint64_t source_capped_upload_frame_count_ = 0;
    std::uint64_t source_capped_upload_submitted_bytes_ = 0;
    std::uint64_t source_capped_upload_peak_submitted_bytes_ = 0;
    // Production fatal-device latch. Set by unrecoverable RenderingDevice
    // failures, cleared only by a full teardown plus explicit reconfigure.
    // While set, every new-work admission is refused with one stable status;
    // in-flight completion, retirement and shutdown stay open so the
    // completion/teardown guarantees still hold.
    bool device_fatal_ = false;
    std::string device_fatal_status_;
    std::uint64_t device_fatal_rejection_count_ = 0;
    // First cause wins, so owners see one stable status rather than whichever
    // failure happened to be observed last. Caller must hold mutex_.
    void latch_device_fatal_locked(const char* status);
    // Returns true and fills `rejection` when the latch is set. Caller must
    // hold mutex_.
    [[nodiscard]] bool reject_when_device_fatal_locked(
        godot::Dictionary& rejection);
#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    std::map<std::uint64_t, HeldCompletionProof>
        held_completion_proofs_;
    std::uint64_t completion_delay_frames_for_test_ = 0;
    std::uint64_t
        retirement_completion_delay_frames_for_test_ = 0;
    std::uint64_t
        completion_callback_drop_remaining_for_test_ = 0;
    std::uint64_t
        completion_callback_drop_count_for_test_ = 0;
    std::string upload_failure_identity_for_test_;
    std::string upload_failure_last_injected_identity_for_test_;
    std::uint64_t upload_failure_remaining_for_test_ = 0;
    std::uint64_t upload_failure_injected_for_test_ = 0;
#endif
};

[[nodiscard]] const GodotGaussianRuntimeIdentity&
godot_gaussian_renderer_runtime_identity() noexcept;

[[nodiscard]] bool initialize_godot_gaussian_renderer_runtime();
[[nodiscard]] bool shutdown_godot_gaussian_renderer_runtime();

} // namespace gdspatial::gaussian
