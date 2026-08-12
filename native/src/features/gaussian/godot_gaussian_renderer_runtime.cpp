#include <gdspatial/gaussian/godot_gaussian_renderer_runtime.h>

#include <gdspatial/gaussian/gaussian_occlusion_render_registry.h>
#include <gdspatial/gaussian/gaussian_renderer_budget.h>
#include <gdspatial/gaussian/godot_gaussian_page_source_resource.h>

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/string_name.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gdspatial::gaussian {
namespace {

constexpr char singleton_name[] = "GDSpatialGaussianRuntimeInternal";
GodotGaussianRendererRuntime* process_runtime = nullptr;

[[nodiscard]] std::string utf8_string(const godot::String& value) {
    const godot::CharString utf8 = value.utf8();
    return std::string(utf8.get_data(), utf8.length());
}

[[nodiscard]] godot::Dictionary result(
    std::string_view status,
    bool accepted = false) {
    godot::Dictionary value;
    value["accepted"] = accepted;
    value["status"] =
        godot::String::utf8(status.data(), static_cast<std::int64_t>(
            status.size()));
    return value;
}

[[nodiscard]] godot::Dictionary upload_priority_values_dictionary(
    const std::array<
        std::uint64_t,
        gaussian_upload_priority_tier_count>& values) {
    godot::Dictionary dictionary;
    for (std::size_t index = 0;
         index < gaussian_upload_priority_tier_count;
         ++index) {
        const auto priority =
            static_cast<GaussianUploadPriorityTier>(index);
        const std::string_view name =
            gaussian_upload_priority_tier_name(priority);
        dictionary[godot::String::utf8(
            name.data(),
            static_cast<std::int64_t>(name.size()))] =
            static_cast<std::int64_t>(values[index]);
    }
    return dictionary;
}

[[nodiscard]] bool positive_u64(
    std::int64_t value,
    std::uint64_t& converted) noexcept {
    if (value <= 0) {
        return false;
    }
    converted = static_cast<std::uint64_t>(value);
    return true;
}

[[nodiscard]] bool nonnegative_u64(
    std::int64_t value,
    std::uint64_t& converted) noexcept {
    if (value < 0) {
        return false;
    }
    converted = static_cast<std::uint64_t>(value);
    return true;
}

[[nodiscard]] std::uint64_t source_upload_frame_cap(
    const GaussianRendererBudgetConfig& config) noexcept {
    if (config.upload_bytes_per_frame == 0 ||
        config.maximum_pending_uploads == 0 ||
        config.allocation_alignment_bytes == 0 ||
        config.page_size_class_count == 0) {
        return 0;
    }
    const std::uint64_t alignment =
        config.allocation_alignment_bytes;
    const std::uint64_t fair_share =
        config.upload_bytes_per_frame /
        config.maximum_pending_uploads;
    const std::uint64_t aligned_fair_share =
        fair_share - fair_share % alignment;
    const std::uint64_t minimum_page_class =
        config.page_size_classes_bytes[0];
    return std::min(
        config.upload_bytes_per_frame,
        std::max(minimum_page_class, aligned_fair_share));
}

[[nodiscard]] bool dictionary_positive_u64(
    const godot::Dictionary& value,
    const char* key,
    std::uint64_t& converted) {
    if (!value.has(key)) {
        return false;
    }
    const godot::Variant field = value[key];
    return field.get_type() == godot::Variant::INT &&
        positive_u64(static_cast<std::int64_t>(field), converted);
}

[[nodiscard]] bool dictionary_positive_u32(
    const godot::Dictionary& value,
    const char* key,
    std::uint32_t& converted) {
    std::uint64_t parsed = 0;
    if (!dictionary_positive_u64(value, key, parsed) ||
        parsed > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    converted = static_cast<std::uint32_t>(parsed);
    return true;
}

[[nodiscard]] bool dictionary_nonnegative_u32(
    const godot::Dictionary& value,
    const char* key,
    std::uint32_t& converted) {
    if (!value.has(key)) {
        return false;
    }
    const godot::Variant field = value[key];
    const std::int64_t parsed = field.get_type() == godot::Variant::INT
        ? static_cast<std::int64_t>(field)
        : -1;
    if (parsed < 0 ||
        static_cast<std::uint64_t>(parsed) >
            std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    converted = static_cast<std::uint32_t>(parsed);
    return true;
}

[[nodiscard]] bool parse_occlusion_evidence(
    const godot::Dictionary& value,
    GaussianOcclusionEvidenceIdentity& evidence) {
    return dictionary_positive_u32(
               value,
               "tileset_generation",
               evidence.tileset_generation) &&
        dictionary_positive_u32(
            value,
            "view_group_identity",
            evidence.view_group_identity) &&
        dictionary_positive_u32(
            value,
            "view_generation",
            evidence.view_generation) &&
        dictionary_positive_u32(
            value,
            "camera_generation",
            evidence.camera_generation) &&
        dictionary_positive_u32(
            value,
            "selection_generation",
            evidence.selection_generation) &&
        dictionary_positive_u32(
            value,
            "render_publication_serial",
            evidence.render_publication_serial) &&
        dictionary_nonnegative_u32(
            value,
            "visible_target_index",
            evidence.visible_target_index) &&
        dictionary_positive_u32(
            value,
            "gpu_completion_token",
            evidence.gpu_completion_token) &&
        dictionary_positive_u32(
            value,
            "internal_render_width",
            evidence.internal_render_width) &&
        dictionary_positive_u32(
            value,
            "internal_render_height",
            evidence.internal_render_height) &&
        dictionary_positive_u32(
            value,
            "occlusion_policy_identity",
            evidence.occlusion_policy_identity) &&
        evidence.valid();
}

[[nodiscard]] std::array<double, 16> projection_values_f64(
    const godot::Projection& projection) noexcept {
    return {
        projection[0][0], projection[0][1], projection[0][2], projection[0][3],
        projection[1][0], projection[1][1], projection[1][2], projection[1][3],
        projection[2][0], projection[2][1], projection[2][2], projection[2][3],
        projection[3][0], projection[3][1], projection[3][2], projection[3][3],
    };
}

void encode_u32(
    godot::PackedByteArray& bytes,
    const std::int64_t offset,
    const std::uint32_t value) {
    bytes.encode_u32(offset, value);
}

[[nodiscard]] std::uint32_t decode_u32(
    const godot::PackedByteArray& bytes,
    const std::int64_t offset) {
    return static_cast<std::uint32_t>(bytes.decode_u32(offset));
}

[[nodiscard]] bool decode_occlusion_completion(
    const godot::PackedByteArray& bytes,
    const std::uint32_t expected_batch_serial,
    const std::uint64_t completion_presented_frame,
    GaussianOcclusionCompletedBatch& completed) {
    constexpr std::uint32_t header_bytes = 64;
    constexpr std::uint32_t record_bytes = 80;
    constexpr std::uint32_t result_magic = 0x4f434331;
    constexpr std::uint32_t result_complete = 0xc0dec0de;
    if (bytes.size() < header_bytes || expected_batch_serial == 0 ||
        completion_presented_frame == 0) {
        return false;
    }
    const std::uint32_t complete_results = decode_u32(bytes, 4);
    const std::uint32_t incomplete_results = decode_u32(bytes, 8);
    const std::uint32_t capacity_denied = decode_u32(bytes, 12);
    const std::uint32_t batch_serial = decode_u32(bytes, 16);
    const std::uint32_t query_count = decode_u32(bytes, 20);
    const std::uint32_t result_capacity = decode_u32(bytes, 24);
    if (batch_serial != expected_batch_serial || query_count == 0 ||
        query_count > gaussian_occlusion_maximum_queries ||
        result_capacity != query_count || complete_results != query_count ||
        incomplete_results != 0 || capacity_denied != 0 ||
        bytes.size() != header_bytes + query_count * record_bytes) {
        return false;
    }
    for (std::uint32_t word = 7; word < 16; ++word) {
        if (decode_u32(bytes, word * 4) != 0) {
            return false;
        }
    }

    completed.batch_serial = batch_serial;
    completed.decisions.reserve(query_count);
    for (std::uint32_t index = 0; index < query_count; ++index) {
        const std::int64_t base = header_bytes + index * record_bytes;
        const std::uint32_t verdict = decode_u32(bytes, base + 8);
        const std::uint32_t reason = decode_u32(bytes, base + 12);
        const std::uint32_t cells_tested = decode_u32(bytes, base + 40);
        const float maximum_depth = std::bit_cast<float>(
            decode_u32(bytes, base + 44));
        if (decode_u32(bytes, base) != result_magic || verdict > 1 ||
            decode_u32(bytes, base + 48) != batch_serial ||
            decode_u32(bytes, base + 52) != result_complete ||
            (verdict == 1 &&
             (reason != 0 || cells_tested == 0 ||
              !std::isfinite(maximum_depth) || maximum_depth <= 0.0F)) ||
            (verdict == 0 && (reason < 1 || reason > 5))) {
            return false;
        }
        GaussianOcclusionCompletedDecision decision;
        decision.handle.slot = decode_u32(bytes, base + 4);
        decision.handle.reuse_generation = decode_u32(bytes, base + 36);
        decision.state = verdict == 1
            ? GaussianOcclusionCompletedState::occluded
            : GaussianOcclusionCompletedState::not_occluded;
        decision.batch_serial = batch_serial;
        decision.completion_presented_frame = completion_presented_frame;
        decision.evidence.tileset_generation = decode_u32(bytes, base + 16);
        decision.evidence.view_generation = decode_u32(bytes, base + 20);
        decision.evidence.camera_generation = decode_u32(bytes, base + 24);
        decision.evidence.selection_generation = decode_u32(bytes, base + 28);
        decision.evidence.render_publication_serial =
            decode_u32(bytes, base + 32);
        decision.evidence.view_group_identity = decode_u32(bytes, base + 56);
        decision.evidence.visible_target_index = decode_u32(bytes, base + 60);
        decision.evidence.gpu_completion_token = decode_u32(bytes, base + 64);
        decision.evidence.internal_render_width = decode_u32(bytes, base + 68);
        decision.evidence.internal_render_height = decode_u32(bytes, base + 72);
        decision.evidence.occlusion_policy_identity =
            decode_u32(bytes, base + 76);
        if (!decision.handle.valid() || !decision.evidence.valid()) {
            return false;
        }
        completed.decisions.push_back(decision);
    }
    return true;
}

[[nodiscard]] bool parse_resolved_renderer_profile(
    const godot::Dictionary& value,
    std::string& profile_identity,
    GaussianRendererBudgetConfig& config,
    std::uint64_t& page_upload_slice_bytes) {
    page_upload_slice_bytes = 0;
    if (!value.has("profile_identity") ||
        !value.has("page_size_classes_bytes")) {
        return false;
    }
    const godot::Variant identity_value = value["profile_identity"];
    const godot::Variant classes_value =
        value["page_size_classes_bytes"];
    if (identity_value.get_type() != godot::Variant::STRING ||
        classes_value.get_type() != godot::Variant::ARRAY) {
        return false;
    }
    profile_identity =
        utf8_string(static_cast<godot::String>(identity_value));
    const godot::Array classes = classes_value;
    if ((profile_identity !=
             "gdspatial.gaussian.streaming_profile.v1" &&
         profile_identity !=
             "gdspatial.gaussian.streaming_profile.v2" &&
         profile_identity !=
             "gdspatial.gaussian.streaming_profile.v3" &&
         profile_identity !=
             "gdspatial.gaussian.streaming_profile.v4") ||
        classes.is_empty() ||
        classes.size() >
            static_cast<std::int64_t>(
                gaussian_renderer_budget_page_class_capacity) ||
        !dictionary_positive_u64(
            value,
            "total_device_budget_bytes",
            config.total_device_budget_bytes) ||
        !dictionary_positive_u64(
            value,
            "resident_bytes",
            config.resident_bytes) ||
        !dictionary_positive_u64(
            value,
            "staging_bytes",
            config.staging_bytes) ||
        !dictionary_positive_u64(
            value,
            "upload_bytes_per_frame",
            config.upload_bytes_per_frame) ||
        !dictionary_positive_u64(
            value,
            "overlap_pairs_per_view",
            config.overlap_pairs_per_view) ||
        !dictionary_positive_u64(
            value,
            "sort_workspace_bytes_per_view",
            config.sort_workspace_bytes_per_view) ||
        !dictionary_positive_u64(
            value,
            "incremental_transition_workspace_bytes_per_view",
            config.incremental_transition_workspace_bytes_per_view) ||
        !dictionary_positive_u64(
            value,
            "transition_reserve_limit_bytes",
            config.transition_reserve_limit_bytes) ||
        !dictionary_positive_u64(
            value,
            "quarantined_bytes",
            config.quarantined_bytes) ||
        !dictionary_positive_u64(
            value,
            "maximum_page_bytes",
            config.maximum_page_bytes) ||
        !dictionary_positive_u32(
            value,
            "maximum_active_views",
            config.maximum_active_views) ||
        !dictionary_positive_u32(
            value,
            "maximum_pending_uploads",
            config.maximum_pending_uploads) ||
        !dictionary_positive_u32(
            value,
            "allocation_alignment_bytes",
            config.allocation_alignment_bytes) ||
        !dictionary_positive_u32(
            value,
            "external_fragmentation_ratio_limit_scaled",
            config.external_fragmentation_ratio_limit_scaled)) {
        return false;
    }
    config.page_size_class_count =
        static_cast<std::uint32_t>(classes.size());
    for (std::int64_t index = 0; index < classes.size(); ++index) {
        const godot::Variant item = classes[index];
        std::uint64_t page_class = 0;
        if (item.get_type() != godot::Variant::INT ||
            !positive_u64(
                static_cast<std::int64_t>(item),
                page_class)) {
            return false;
        }
        config.page_size_classes_bytes[
            static_cast<std::size_t>(index)] = page_class;
    }
    if (validate_gaussian_renderer_budget(config) !=
        GaussianRendererBudgetResult::accepted) {
        return false;
    }
    if (profile_identity !=
            "gdspatial.gaussian.streaming_profile.v3" &&
        profile_identity !=
            "gdspatial.gaussian.streaming_profile.v4") {
        return true;
    }
    if (!value.has("v3_policy") ||
        value["v3_policy"].get_type() !=
            godot::Variant::DICTIONARY) {
        return false;
    }
    const godot::Dictionary v3_policy = value["v3_policy"];
    const auto string_field_equals = [&v3_policy](
                                         const char* key,
                                         const char* expected) {
        return v3_policy.has(key) &&
            v3_policy[key].get_type() == godot::Variant::STRING &&
            static_cast<godot::String>(v3_policy[key]) == expected;
    };
    const auto integer_field_equals = [&v3_policy](
                                          const char* key,
                                          std::int64_t expected) {
        return v3_policy.has(key) &&
            v3_policy[key].get_type() == godot::Variant::INT &&
            static_cast<std::int64_t>(v3_policy[key]) == expected;
    };
    if (!dictionary_positive_u64(
            v3_policy,
            "page_upload_slice_bytes",
            page_upload_slice_bytes) ||
        page_upload_slice_bytes % config.allocation_alignment_bytes != 0 ||
        page_upload_slice_bytes > config.upload_bytes_per_frame ||
        page_upload_slice_bytes > config.staging_bytes ||
        !string_field_equals(
            "publication_policy",
            "PAGE_READY_FRONTIER") ||
        !string_field_equals(
            "base_layout_identity",
            "gdspatial.gaussian.base.f32x16.v1") ||
        !string_field_equals(
            "enhancement_layout_identity",
            "gdspatial.gaussian.enhancement.sh_rest_f32.v1") ||
        !string_field_equals(
            "compositor_identity",
            "gdspatial.gaussian.compositor.page_tile_kway.v1") ||
        !integer_field_equals("compositor_tile_size", 16) ||
        !integer_field_equals("compositor_maximum_pages_per_tile", 32) ||
        !integer_field_equals("compositor_maximum_pairs_per_tile", 8192) ||
        !integer_field_equals(
            "compositor_maximum_pairs_per_view",
            8'388'608)) {
        return false;
    }
    return true;
}

[[nodiscard]] bool parse_transition_owned_bytes(
    const godot::Variant& value,
    GaussianTransitionOwnedBytes& output,
    bool allow_zero = false) {
    if (value.get_type() != godot::Variant::DICTIONARY) {
        return false;
    }
    const godot::Dictionary item = value;
    if (!item.has("identity") || !item.has("bytes")) {
        return false;
    }
    const godot::Variant bytes_value = item["bytes"];
    if (bytes_value.get_type() != godot::Variant::INT) {
        return false;
    }
    const std::int64_t bytes = bytes_value;
    std::uint64_t typed_bytes = 0;
    output.identity = utf8_string(item["identity"]);
    if (output.identity.empty() ||
        !(allow_zero
              ? nonnegative_u64(bytes, typed_bytes)
              : positive_u64(bytes, typed_bytes))) {
        return false;
    }
    output.bytes = typed_bytes;
    return true;
}

[[nodiscard]] bool parse_transition_owned_array(
    const godot::Variant& value,
    std::vector<GaussianTransitionOwnedBytes>& output) {
    if (value.get_type() != godot::Variant::ARRAY) {
        return false;
    }
    const godot::Array values = value;
    output.clear();
    output.reserve(static_cast<std::size_t>(values.size()));
    for (std::int64_t index = 0; index < values.size(); ++index) {
        GaussianTransitionOwnedBytes item;
        if (!parse_transition_owned_bytes(values[index], item)) {
            return false;
        }
        output.push_back(std::move(item));
    }
    return true;
}

[[nodiscard]] bool parse_transition_measurement(
    const godot::Dictionary& value,
    GaussianTransitionBudgetMeasurement& output) {
    constexpr std::array<std::string_view, 10> required{
        "retained_active_page",
        "other_non_transition_resident_pages",
        "outgoing_per_view_workspace",
        "existing_per_view_workspaces",
        "replacement_per_view_workspaces",
        "incoming_replacement_page",
        "incoming_replacement_aligned_bytes",
        "upload_staging",
        "incremental_per_view_transition_workspaces",
        "transition_metadata",
    };
    if (!std::all_of(
            required.begin(), required.end(),
            [&value](std::string_view key) {
                return value.has(godot::StringName(
                    godot::String::utf8(
                        key.data(),
                        static_cast<std::int64_t>(key.size()))));
            })) {
        return false;
    }
    const godot::Variant aligned_value =
        value["incoming_replacement_aligned_bytes"];
    if (aligned_value.get_type() != godot::Variant::INT) {
        return false;
    }
    std::uint64_t aligned_bytes = 0;
    if (!nonnegative_u64(
            static_cast<std::int64_t>(aligned_value),
            aligned_bytes) ||
        !parse_transition_owned_bytes(
            value["retained_active_page"],
            output.retained_active_page,
            true) ||
        !parse_transition_owned_array(
            value["other_non_transition_resident_pages"],
            output.other_non_transition_resident_pages) ||
        !parse_transition_owned_bytes(
            value["outgoing_per_view_workspace"],
            output.outgoing_per_view_workspace,
            true) ||
        !parse_transition_owned_array(
            value["existing_per_view_workspaces"],
            output.existing_per_view_workspaces) ||
        !parse_transition_owned_array(
            value["replacement_per_view_workspaces"],
            output.replacement_per_view_workspaces) ||
        !parse_transition_owned_bytes(
            value["incoming_replacement_page"],
            output.incoming_replacement_page,
            true) ||
        !parse_transition_owned_bytes(
            value["upload_staging"],
            output.upload_staging,
            true) ||
        !parse_transition_owned_array(
            value["incremental_per_view_transition_workspaces"],
            output.incremental_per_view_transition_workspaces) ||
        !parse_transition_owned_bytes(
            value["transition_metadata"],
            output.transition_metadata)) {
        return false;
    }
    output.incoming_replacement_aligned_bytes = aligned_bytes;
    return true;
}

[[nodiscard]] godot::Dictionary transition_snapshot_dictionary(
    const GaussianTransitionBudgetLedgerSnapshot& state) {
    godot::Dictionary value;
    value["schema"] =
        "gdspatial-gaussian-transition-budget-ledger-v1";
    value["stage"] = godot::String::utf8(
        gaussian_transition_budget_stage_name(state.stage).data());
    value["configured_total_device_budget"] =
        static_cast<std::int64_t>(
            state.configured_total_device_budget);
    value["configured_transition_reserve_limit"] =
        static_cast<std::int64_t>(
            state.configured_transition_reserve_limit);
    value["reserved_bytes"] =
        static_cast<std::int64_t>(state.reserved_bytes);
    value["committed_bytes"] =
        static_cast<std::int64_t>(state.committed_bytes);
    value["pending_retirement_bytes"] =
        static_cast<std::int64_t>(
            state.pending_retirement_bytes);
    value["device_bytes"] =
        static_cast<std::int64_t>(state.device_bytes);
    value["world_reserved_bytes"] =
        static_cast<std::int64_t>(
            state.world_reserved_bytes);
    value["world_committed_bytes"] =
        static_cast<std::int64_t>(
            state.world_committed_bytes);
    value["world_pending_retirement_bytes"] =
        static_cast<std::int64_t>(
            state.world_pending_retirement_bytes);
    value["view_reserved_bytes"] =
        static_cast<std::int64_t>(
            state.view_reserved_bytes);
    value["view_committed_bytes"] =
        static_cast<std::int64_t>(
            state.view_committed_bytes);
    value["view_pending_retirement_bytes"] =
        static_cast<std::int64_t>(
            state.view_pending_retirement_bytes);
    value["current_transition_delta"] =
        static_cast<std::int64_t>(
            state.current_transition_delta);
    value["peak_device_bytes"] =
        static_cast<std::int64_t>(state.peak_device_bytes);
    value["peak_transition_delta_bytes"] =
        static_cast<std::int64_t>(
            state.peak_transition_delta_bytes);
    value["active_transitions"] =
        static_cast<std::int64_t>(state.active_transitions);
    return value;
}

[[nodiscard]] godot::Dictionary transition_stage_dictionary(
    const GaussianTransitionBudgetStageSnapshot& stage) {
    godot::Dictionary value;
    value["stage"] = godot::String::utf8(
        gaussian_transition_budget_stage_name(stage.stage).data());
    value["retained_active_pages"] =
        static_cast<std::int64_t>(stage.retained_active_pages);
    value["other_non_transition_resident_pages"] =
        static_cast<std::int64_t>(
            stage.other_non_transition_resident_pages);
    value["existing_per_view_workspace"] =
        static_cast<std::int64_t>(
            stage.existing_per_view_workspace);
    value["incoming_replacement_pages"] =
        static_cast<std::int64_t>(
            stage.incoming_replacement_pages);
    value["upload_staging_peak"] =
        static_cast<std::int64_t>(stage.upload_staging_peak);
    value["pending_retirement_bytes"] =
        static_cast<std::int64_t>(
            stage.pending_retirement_bytes);
    value["incremental_per_view_transition_workspace"] =
        static_cast<std::int64_t>(
            stage.incremental_per_view_transition_workspace);
    value["transition_alignment_and_metadata"] =
        static_cast<std::int64_t>(
            stage.transition_alignment_and_metadata);
    value["steady_committed"] =
        static_cast<std::int64_t>(stage.steady_committed);
    value["transition_delta"] =
        static_cast<std::int64_t>(stage.transition_delta);
    value["required_peak"] =
        static_cast<std::int64_t>(stage.required_peak);
    value["world_bytes"] =
        static_cast<std::int64_t>(stage.world_bytes);
    value["view_bytes"] =
        static_cast<std::int64_t>(stage.view_bytes);
    value["mutually_exclusive"] = stage.mutually_exclusive;
    godot::Array entries;
    for (const GaussianTransitionBudgetEntry& entry : stage.entries) {
        godot::Dictionary item;
        item["identity"] =
            godot::String::utf8(entry.identity.c_str());
        item["category"] = godot::String::utf8(
            gaussian_transition_budget_category_name(
                entry.category)
                .data());
        item["bytes"] =
            static_cast<std::int64_t>(entry.bytes);
        entries.push_back(item);
    }
    value["entries"] = entries;
    return value;
}

void append_transition_plan(
    godot::Dictionary& value,
    const GaussianTransitionBudgetPlan& plan) {
    value["required_device_peak"] =
        static_cast<std::int64_t>(plan.required_device_peak);
    value["required_transition_reserve"] =
        static_cast<std::int64_t>(
            plan.required_transition_reserve);
    value["pre_switch_steady_committed"] =
        static_cast<std::int64_t>(
            plan.pre_switch.steady_committed);
    value["pre_switch_transition_delta"] =
        static_cast<std::int64_t>(
            plan.pre_switch.transition_delta);
    value["post_switch_steady_committed"] =
        static_cast<std::int64_t>(
            plan.post_switch.steady_committed);
    value["post_switch_transition_delta"] =
        static_cast<std::int64_t>(
            plan.post_switch.transition_delta);
    value["baseline"] =
        transition_stage_dictionary(plan.baseline);
    value["pre_switch"] =
        transition_stage_dictionary(plan.pre_switch);
    value["post_switch"] =
        transition_stage_dictionary(plan.post_switch);
    value["settled"] =
        transition_stage_dictionary(plan.settled);
}

} // namespace

void GodotGaussianRendererRuntime::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("configure_reference_high", "device_identity"),
        &GodotGaussianRendererRuntime::configure_reference_high);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_streaming_profile",
            "device_identity",
            "resolved_profile"),
        &GodotGaussianRendererRuntime::configure_streaming_profile);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "admit_page",
            "content_identity",
            "content_hash",
            "schema_version",
            "layout_version",
            "shader_version",
            "point_count",
            "aabb_min",
            "aabb_max",
            "coordinate_space",
            "payload"),
        &GodotGaussianRendererRuntime::admit_page);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "describe_page_source",
            "page_source"),
        &GodotGaussianRendererRuntime::describe_page_source);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "describe_page_enhancement_source",
            "page_source"),
        &GodotGaussianRendererRuntime::
            describe_page_enhancement_source);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "admit_page_source",
            "page_source"),
        &GodotGaussianRendererRuntime::admit_page_source);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "admit_page_enhancement_source",
            "page_source"),
        &GodotGaussianRendererRuntime::
            admit_page_enhancement_source);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "preflight_page_group",
            "page_definitions"),
        &GodotGaussianRendererRuntime::preflight_page_group);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "reserve_transition_budget",
            "transition_identity",
            "measurement"),
        &GodotGaussianRendererRuntime::reserve_transition_budget);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "commit_transition_pre_switch",
            "transition_identity"),
        &GodotGaussianRendererRuntime::
            commit_transition_pre_switch);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "commit_transition_frame_boundary",
            "transition_identity"),
        &GodotGaussianRendererRuntime::
            commit_transition_frame_boundary);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "finish_transition_retirement",
            "transition_identity"),
        &GodotGaussianRendererRuntime::
            finish_transition_retirement);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "cancel_transition_budget",
            "transition_identity"),
        &GodotGaussianRendererRuntime::cancel_transition_budget);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "enqueue_upload",
            "upload_id",
            "content_identity",
            "generation",
            "unaligned_bytes"),
        &GodotGaussianRendererRuntime::enqueue_upload);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "enqueue_upload_prioritized",
            "upload_id",
            "content_identity",
            "generation",
            "unaligned_bytes",
            "priority_tier",
            "priority_generation"),
        &GodotGaussianRendererRuntime::enqueue_upload_prioritized);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "update_upload_priority",
            "upload_id",
            "priority_tier",
            "priority_generation"),
        &GodotGaussianRendererRuntime::update_upload_priority);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "abandon_unsubmitted_page",
            "content_identity",
            "generation"),
        &GodotGaussianRendererRuntime::abandon_unsubmitted_page);
    godot::ClassDB::bind_method(
        godot::D_METHOD("begin_upload_frame"),
        &GodotGaussianRendererRuntime::begin_upload_frame);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "write_upload_slice",
            "upload_id",
            "submission_id",
            "source_offset_bytes",
            "data"),
        &GodotGaussianRendererRuntime::write_upload_slice);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "write_upload_slice_from_source",
            "upload_id",
            "submission_id",
            "source_offset_bytes"),
        &GodotGaussianRendererRuntime::
            write_upload_slice_from_source);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "record_readiness",
            "upload_id",
            "generation",
            "layout_version",
            "submission_id"),
        &GodotGaussianRendererRuntime::record_readiness);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "submit_completion_proof",
            "content_identity",
            "generation",
            "submission_id",
            "offset_bytes",
            "size_bytes"),
        &GodotGaussianRendererRuntime::submit_completion_proof);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "submit_completion_liveness_marker",
            "content_identity",
            "generation",
            "offset_bytes",
            "size_bytes"),
        &GodotGaussianRendererRuntime::
            submit_completion_liveness_marker);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "request_page_retirement",
            "content_identity",
            "generation",
            "offset_bytes",
            "size_bytes"),
        &GodotGaussianRendererRuntime::request_page_retirement);
    godot::ClassDB::bind_method(
        godot::D_METHOD("poll_publications"),
        &GodotGaussianRendererRuntime::poll_publications);
    godot::ClassDB::bind_method(
        godot::D_METHOD("poll_retirements"),
        &GodotGaussianRendererRuntime::poll_retirements);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "publish_occlusion_presented_target",
            "tileset_node_id",
            "tileset_generation",
            "evidence",
            "world_to_view",
            "view_to_clip",
            "presented_frame"),
        &GodotGaussianRendererRuntime::
            publish_occlusion_presented_target);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "publish_occlusion_unavailable",
            "tileset_node_id",
            "tileset_generation"),
        &GodotGaussianRendererRuntime::publish_occlusion_unavailable);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "submit_occlusion_query_completion",
            "tileset_node_id",
            "tileset_generation",
            "batch_serial",
            "completion_presented_frame",
            "bytes"),
        &GodotGaussianRendererRuntime::
            submit_occlusion_query_completion);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "fail_occlusion_query_batch",
            "tileset_node_id",
            "tileset_generation",
            "batch_serial",
            "device_unavailable"),
        &GodotGaussianRendererRuntime::fail_occlusion_query_batch);
    godot::ClassDB::bind_method(
        godot::D_METHOD("flush_completion_proofs"),
        &GodotGaussianRendererRuntime::flush_completion_proofs);
    godot::ClassDB::bind_method(
        godot::D_METHOD("begin_shutdown"),
        &GodotGaussianRendererRuntime::begin_shutdown);
    godot::ClassDB::bind_method(
        godot::D_METHOD("drain"),
        &GodotGaussianRendererRuntime::drain);
    godot::ClassDB::bind_method(
        godot::D_METHOD("finish_shutdown"),
        &GodotGaussianRendererRuntime::finish_shutdown);
    godot::ClassDB::bind_method(
        godot::D_METHOD("snapshot"),
        &GodotGaussianRendererRuntime::snapshot);
#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_fragmentation_profile_for_test",
            "device_identity"),
        &GodotGaussianRendererRuntime::
            configure_fragmentation_profile_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_view_workspace_limit_for_test",
            "device_identity",
            "sort_workspace_bytes_per_view"),
        &GodotGaussianRendererRuntime::
            configure_view_workspace_limit_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_upload_frame_limit_for_test",
            "device_identity",
            "upload_bytes_per_frame"),
        &GodotGaussianRendererRuntime::
            configure_upload_frame_limit_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_overlap_limit_for_test",
            "device_identity",
            "overlap_pairs_per_view"),
        &GodotGaussianRendererRuntime::
            configure_overlap_limit_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "inject_fatal_device_failure_for_test",
            "reason"),
        &GodotGaussianRendererRuntime::
            inject_fatal_device_failure_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_budget_boundary_for_test",
            "device_identity",
            "total_device_budget_bytes",
            "transition_reserve_limit_bytes",
            "resident_bytes",
            "staging_bytes",
            "quarantined_bytes",
            "sort_workspace_bytes_per_view",
            "maximum_active_views"),
        &GodotGaussianRendererRuntime::
            configure_budget_boundary_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_completion_delay_for_test",
            "frame_count"),
        &GodotGaussianRendererRuntime::
            configure_completion_delay_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_retirement_completion_delay_for_test",
            "frame_count"),
        &GodotGaussianRendererRuntime::
            configure_retirement_completion_delay_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD("pump_completion_delay_for_test"),
        &GodotGaussianRendererRuntime::
            pump_completion_delay_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_completion_callback_drop_for_test",
            "callback_count"),
        &GodotGaussianRendererRuntime::
            configure_completion_callback_drop_for_test);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "configure_upload_failure_for_test",
            "content_identity",
            "failure_count"),
        &GodotGaussianRendererRuntime::
            configure_upload_failure_for_test);
#endif
}

bool GodotGaussianRendererRuntime::on_render_thread() const {
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    return server != nullptr && server->is_on_render_thread();
}

godot::Dictionary
GodotGaussianRendererRuntime::configure_reference_high(
    const godot::String& device_identity) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    return configure_budget(
        utf8_string(device_identity),
        std::string(gaussian_renderer_budget_contract().id),
        gaussian_renderer_reference_high_budget());
}

godot::Dictionary
GodotGaussianRendererRuntime::configure_streaming_profile(
    const godot::String& device_identity,
    const godot::Dictionary& resolved_profile) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::string profile_identity;
    GaussianRendererBudgetConfig config;
    std::uint64_t page_upload_slice_bytes = 0;
    if (!parse_resolved_renderer_profile(
            resolved_profile,
            profile_identity,
            config,
            page_upload_slice_bytes)) {
        return result("INVALID_STREAMING_PROFILE");
    }
    return configure_budget(
        utf8_string(device_identity),
        profile_identity,
        config,
        page_upload_slice_bytes);
}

godot::Dictionary GodotGaussianRendererRuntime::configure_budget(
    const std::string& identity,
    const std::string& profile_identity,
    const GaussianRendererBudgetConfig& config,
    std::uint64_t page_upload_slice_bytes) {
    const bool page_ready_profile =
        profile_identity == "gdspatial.gaussian.streaming_profile.v3" ||
        profile_identity == "gdspatial.gaussian.streaming_profile.v4";
    if (identity.empty() || profile_identity.empty() ||
        validate_gaussian_renderer_budget(config) !=
            GaussianRendererBudgetResult::accepted ||
        (page_ready_profile != (page_upload_slice_bytes != 0)) ||
        (page_ready_profile &&
         (page_upload_slice_bytes % config.allocation_alignment_bytes != 0 ||
          page_upload_slice_bytes > config.upload_bytes_per_frame ||
          page_upload_slice_bytes > config.staging_bytes))) {
        return result("INVALID_BUDGET_CONFIGURATION");
    }
    std::scoped_lock lock(mutex_);
    if (lifecycle_) {
        const GaussianLifecycleSnapshot state = lifecycle_->snapshot();
        if (state.phase == GaussianLifecyclePhase::destroyed &&
            state.terminal_zero() && pending_proofs_.empty()) {
            lifecycle_.reset();
            device_identity_.clear();
            pages_.clear();
            upload_pages_.clear();
            pending_upload_slices_.clear();
            readiness_submissions_.clear();
            transition_ledgers_.clear();
            transition_aggregate_generation_ = 0;
            configured_profile_identity_.clear();
            page_ready_upload_scheduling_ = false;
            page_upload_slice_bytes_ = 0;
            // A reload is a fresh runtime, so the high-water mark starts over
            // rather than carrying a previous device's peak into a new one.
            device_transition_peak_ = DeviceTransitionAggregate{};
            last_transition_snapshot_.clear();
            shutdown_requested_ = false;
            // This is the explicit reload the spec permits: the latch clears
            // only after a full teardown reached destroyed and terminal zero
            // with no pending proofs. It is never cleared in place.
            device_fatal_ = false;
            device_fatal_status_.clear();
            device_fatal_rejection_count_ = 0;
#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
            held_completion_proofs_.clear();
            completion_delay_frames_for_test_ = 0;
            retirement_completion_delay_frames_for_test_ = 0;
            completion_callback_drop_remaining_for_test_ = 0;
            completion_callback_drop_count_for_test_ = 0;
#endif
        } else {
            const bool same_configuration =
                device_identity_ == identity &&
                configured_profile_identity_ == profile_identity &&
                budget_config_ == config &&
                page_upload_slice_bytes_ == page_upload_slice_bytes;
            return result(
                same_configuration
                    ? "ALREADY_CONFIGURED"
                    : device_identity_ != identity
                        ? "DEVICE_IDENTITY_CONFLICT"
                        : "STREAMING_PROFILE_CONFLICT",
                same_configuration);
        }
    }
    auto creation = create_gaussian_renderer_lifecycle(
        identity, config);
    if (!creation.accepted()) {
        return result(gaussian_lifecycle_result_name(creation.result));
    }
    lifecycle_ = std::move(creation.lifecycle);
    budget_config_ = config;
    device_identity_ = identity;
    configured_profile_identity_ = profile_identity;
    page_ready_upload_scheduling_ = page_ready_profile;
    page_upload_slice_bytes_ = page_upload_slice_bytes;
    source_upload_frame_cap_bytes_ = page_ready_profile
        ? config.upload_bytes_per_frame
        : source_upload_frame_cap(config);
    upload_last_effective_frame_cap_bytes_ = 0;
    upload_last_source_frame_cap_applied_ = false;
    source_capped_upload_frame_count_ = 0;
    source_capped_upload_submitted_bytes_ = 0;
    source_capped_upload_peak_submitted_bytes_ = 0;
    return result("ACCEPTED", true);
}

void GodotGaussianRendererRuntime::latch_device_fatal_locked(
    const char* status) {
    if (device_fatal_) {
        return;
    }
    device_fatal_ = true;
    device_fatal_status_ = status;
}

bool GodotGaussianRendererRuntime::
reject_when_device_fatal_locked(godot::Dictionary& rejection) {
    if (!device_fatal_) {
        return false;
    }
    ++device_fatal_rejection_count_;
    rejection = result("DEVICE_FATAL");
    rejection["device_fatal_status"] =
        godot::String::utf8(device_fatal_status_.c_str());
    rejection["device_fatal_rejection_count"] =
        static_cast<std::int64_t>(device_fatal_rejection_count_);
    return true;
}

godot::Dictionary
GodotGaussianRendererRuntime::preflight_page_group(
    const godot::Array& page_definitions) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t maximum_resident_page_count = 0;
    {
        std::scoped_lock lock(mutex_);
        godot::Dictionary rejection;
        if (reject_when_device_fatal_locked(rejection)) {
            return rejection;
        }
        if (!lifecycle_) {
            return result("NOT_CONFIGURED");
        }
        maximum_resident_page_count =
            budget_config_.resident_bytes /
            budget_config_.page_size_classes_bytes[0];
    }
    if (page_definitions.is_empty()) {
        return result("INVALID_PAGE_DEFINITION");
    }
    if (static_cast<std::uint64_t>(page_definitions.size()) >
        maximum_resident_page_count) {
        godot::Dictionary rejection = result("BUDGET_EXCEEDED");
        rejection["requested_page_count"] =
            static_cast<std::int64_t>(page_definitions.size());
        rejection["maximum_resident_page_count"] =
            static_cast<std::int64_t>(maximum_resident_page_count);
        return rejection;
    }
    std::vector<GaussianArenaPageDefinition> definitions;
    definitions.reserve(
        static_cast<std::size_t>(page_definitions.size()));
    for (std::int64_t index = 0;
         index < page_definitions.size();
         ++index) {
        const godot::Variant value = page_definitions[index];
        if (value.get_type() != godot::Variant::DICTIONARY) {
            return result("INVALID_PAGE_DEFINITION");
        }
        const godot::Dictionary item = value;
        if (!item.has("content_identity") ||
            !item.has("content_hash") ||
            !item.has("layout_version") ||
            !item.has("shader_version") ||
            !item.has("unaligned_bytes")) {
            return result("INVALID_PAGE_DEFINITION");
        }
        const std::int64_t layout_version = item["layout_version"];
        const std::int64_t shader_version = item["shader_version"];
        const std::int64_t unaligned_bytes = item["unaligned_bytes"];
        if (layout_version <= 0 ||
            layout_version >
                std::numeric_limits<std::uint32_t>::max() ||
            shader_version <= 0 ||
            shader_version >
                std::numeric_limits<std::uint32_t>::max() ||
            unaligned_bytes <= 0) {
            return result("INVALID_PAGE_DEFINITION");
        }
        GaussianArenaPageDefinition definition;
        definition.identity.content_identity =
            utf8_string(item["content_identity"]);
        definition.identity.content_hash =
            utf8_string(item["content_hash"]);
        definition.identity.layout_version =
            static_cast<std::uint32_t>(layout_version);
        definition.identity.shader_version =
            static_cast<std::uint32_t>(shader_version);
        definition.unaligned_bytes =
            static_cast<std::uint64_t>(unaligned_bytes);
        definitions.push_back(std::move(definition));
    }

    std::scoped_lock lock(mutex_);
    const GaussianArenaGroupPreflightResult preflight =
        lifecycle_->preflight_pages(definitions);
    godot::Dictionary value = result(
        gaussian_device_arena_result_name(preflight.result),
        preflight.accepted());
    value["requested_page_count"] =
        static_cast<std::int64_t>(
            preflight.requested_page_count);
    value["incoming_page_count"] =
        static_cast<std::int64_t>(
            preflight.incoming_page_count);
    value["incoming_class_bytes"] =
        static_cast<std::int64_t>(
            preflight.incoming_class_bytes);
    value["projected_total_free_bytes"] =
        static_cast<std::int64_t>(
            preflight.projected_total_free_bytes);
    value["projected_largest_free_block_bytes"] =
        static_cast<std::int64_t>(
            preflight.projected_largest_free_block_bytes);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::reserve_transition_budget(
    const godot::String& transition_identity,
    const godot::Dictionary& measurement) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    {
        std::scoped_lock lock(mutex_);
        godot::Dictionary rejection;
        if (reject_when_device_fatal_locked(rejection)) {
            return rejection;
        }
    }
    const std::string identity =
        utf8_string(transition_identity);
    if (identity.empty()) {
        return result("INVALID_TRANSITION_IDENTITY");
    }
    GaussianTransitionBudgetMeasurement typed_measurement;
    if (!parse_transition_measurement(
            measurement, typed_measurement)) {
        return result("INVALID_TRANSITION_MEASUREMENT");
    }
    const GaussianTransitionBudgetPlan plan =
        build_gaussian_transition_budget_plan(
            typed_measurement);
    if (!plan.valid()) {
        return result("INVALID_TRANSITION_PLAN");
    }

    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    if (lifecycle_->phase() != GaussianLifecyclePhase::running) {
        return result("SHUTTING_DOWN");
    }
    if (transition_ledgers_.contains(identity)) {
        return result("TRANSITION_ALREADY_RESERVED");
    }
    auto ledger = std::make_unique<GaussianTransitionBudgetLedger>(
        GaussianTransitionBudgetConfig{
            budget_config_.total_device_budget_bytes,
            budget_config_.transition_reserve_limit_bytes,
        },
        plan);
    if (!ledger->valid()) {
        return result("INVALID_TRANSITION_PLAN");
    }
    // The device aggregate is computed and acted on inside this same locked
    // region as the insertion, so two overlapping requests can never both be
    // admitted against a pre-insert view of the device.
    const DeviceTransitionAggregate aggregate =
        aggregate_device_transitions_locked(&plan, identity);
    const bool aggregate_fits =
        aggregate.device_peak_bytes <=
            budget_config_.total_device_budget_bytes &&
        aggregate.transition_reserve_bytes <=
            budget_config_.transition_reserve_limit_bytes;
    const GaussianTransitionBudgetResult admission =
        aggregate_fits
            ? ledger->begin_transition()
            : GaussianTransitionBudgetResult::budget_exceeded;
    godot::Dictionary value = result(
        gaussian_transition_budget_result_name(admission),
        admission == GaussianTransitionBudgetResult::accepted);
    value["transition_identity"] = transition_identity;
    append_transition_plan(value, plan);
    value["ledger"] =
        transition_snapshot_dictionary(ledger->snapshot());
    godot::Dictionary aggregate_value;
    aggregate_value["device_peak_bytes"] =
        static_cast<std::int64_t>(aggregate.device_peak_bytes);
    aggregate_value["transition_reserve_bytes"] =
        static_cast<std::int64_t>(aggregate.transition_reserve_bytes);
    aggregate_value["distinct_entries"] =
        static_cast<std::int64_t>(aggregate.distinct_entries);
    aggregate_value["shared_entries_counted_once"] =
        static_cast<std::int64_t>(
            aggregate.shared_entries_counted_once);
    aggregate_value["active_transitions_before"] =
        static_cast<std::int64_t>(transition_ledgers_.size());
    aggregate_value["generation"] = static_cast<std::int64_t>(
        transition_aggregate_generation_);
    aggregate_value["fits"] = aggregate_fits;
    value["device_aggregate"] = aggregate_value;
    if (admission != GaussianTransitionBudgetResult::accepted) {
        if (admission ==
            GaussianTransitionBudgetResult::budget_exceeded) {
            ++transition_budget_rejection_count_;
        }
        last_transition_snapshot_ = value.duplicate(true);
        return value;
    }
    transition_ledgers_.emplace(identity, std::move(ledger));
    ++transition_aggregate_generation_;
    update_device_transition_peak_locked();
    aggregate_value["generation_after"] = static_cast<std::int64_t>(
        transition_aggregate_generation_);
    aggregate_value["active_transitions_after"] =
        static_cast<std::int64_t>(transition_ledgers_.size());
    value["device_aggregate"] = aggregate_value;
    ++transition_admission_count_;
    last_transition_snapshot_ = value.duplicate(true);
    return value;
}

void GodotGaussianRendererRuntime::update_device_transition_peak_locked() {
    const DeviceTransitionAggregate live =
        aggregate_device_transitions_locked(nullptr, std::string());
    device_transition_peak_.device_peak_bytes = std::max(
        device_transition_peak_.device_peak_bytes, live.device_peak_bytes);
    device_transition_peak_.transition_reserve_bytes =
        std::max(device_transition_peak_.transition_reserve_bytes,
                 live.transition_reserve_bytes);
    device_transition_peak_.distinct_entries = std::max(
        device_transition_peak_.distinct_entries, live.distinct_entries);
    device_transition_peak_.shared_entries_counted_once =
        std::max(device_transition_peak_.shared_entries_counted_once,
                 live.shared_entries_counted_once);
    device_transition_peak_.active_transitions = std::max(
        device_transition_peak_.active_transitions, live.active_transitions);
}

GodotGaussianRendererRuntime::DeviceTransitionAggregate
GodotGaussianRendererRuntime::aggregate_device_transitions_locked(
    const GaussianTransitionBudgetPlan* candidate,
    const std::string& candidate_identity) const {
    DeviceTransitionAggregate aggregate;
    std::unordered_map<std::string, std::uint64_t> deduped;
    std::uint64_t repeated = 0;

    const auto absorb =
        [&](const GaussianTransitionBudgetStageSnapshot& stage) {
            for (const GaussianTransitionBudgetEntry& entry :
                 stage.entries) {
                auto [it, inserted] =
                    deduped.try_emplace(entry.identity, entry.bytes);
                if (!inserted) {
                    // Same identity from another transition: a shared
                    // immutable page. Counted once, at its largest claim.
                    ++repeated;
                    it->second = std::max(it->second, entry.bytes);
                }
            }
        };

    for (const auto& [identity, ledger] : transition_ledgers_) {
        if (identity == candidate_identity || !ledger) {
            continue;
        }
        absorb(ledger->current_stage_snapshot());
        aggregate.transition_reserve_bytes +=
            ledger->current_stage_snapshot().transition_delta;
        ++aggregate.active_transitions;
    }
    if (candidate != nullptr) {
        // A plan's four stages are sequential, not concurrent, so the device
        // only ever holds the largest one. Absorbing all four would inflate the
        // candidate far past its real peak and reject admissions that fit.
        const GaussianTransitionBudgetStageSnapshot* peak_stage =
            &candidate->baseline;
        for (const GaussianTransitionBudgetStageSnapshot* stage :
             {&candidate->pre_switch, &candidate->post_switch,
              &candidate->settled}) {
            if (stage->required_peak > peak_stage->required_peak) {
                peak_stage = stage;
            }
        }
        absorb(*peak_stage);
        aggregate.transition_reserve_bytes +=
            candidate->required_transition_reserve;
        ++aggregate.active_transitions;
    }
    for (const auto& [entry_identity, bytes] : deduped) {
        static_cast<void>(entry_identity);
        aggregate.device_peak_bytes += bytes;
    }
    aggregate.distinct_entries = deduped.size();
    aggregate.shared_entries_counted_once = repeated;
    return aggregate;
}

godot::Dictionary
GodotGaussianRendererRuntime::commit_transition_pre_switch(
    const godot::String& transition_identity) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    const std::string identity =
        utf8_string(transition_identity);
    std::scoped_lock lock(mutex_);
    if (transition_ledgers_.empty()) {
        return result("NO_ACTIVE_TRANSITION");
    }
    const auto entry = transition_ledgers_.find(identity);
    if (entry == transition_ledgers_.end()) {
        return result("TRANSITION_IDENTITY_MISMATCH");
    }
    const GaussianTransitionBudgetResult outcome =
        entry->second->commit_pre_switch();
    godot::Dictionary value = result(
        gaussian_transition_budget_result_name(outcome),
        outcome == GaussianTransitionBudgetResult::committed);
    value["transition_identity"] = transition_identity;
    value["ledger"] = transition_snapshot_dictionary(
        entry->second->snapshot());
    last_transition_snapshot_ = value.duplicate(true);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::commit_transition_frame_boundary(
    const godot::String& transition_identity) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    const std::string identity =
        utf8_string(transition_identity);
    std::scoped_lock lock(mutex_);
    if (transition_ledgers_.empty()) {
        return result("NO_ACTIVE_TRANSITION");
    }
    const auto entry = transition_ledgers_.find(identity);
    if (entry == transition_ledgers_.end()) {
        return result("TRANSITION_IDENTITY_MISMATCH");
    }
    const GaussianTransitionBudgetResult outcome =
        entry->second->commit_frame_boundary();
    // The switch changes this ledger's contribution without inserting or
    // erasing one, so the peak is refreshed here too. Post-switch is normally
    // below the pre-switch peak, but a max is monotone and relying on
    // "normally" is how a high-water mark quietly stops being one.
    update_device_transition_peak_locked();
    godot::Dictionary value = result(
        gaussian_transition_budget_result_name(outcome),
        outcome ==
            GaussianTransitionBudgetResult::retirement_started);
    value["transition_identity"] = transition_identity;
    value["ledger"] = transition_snapshot_dictionary(
        entry->second->snapshot());
    last_transition_snapshot_ = value.duplicate(true);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::finish_transition_retirement(
    const godot::String& transition_identity) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    const std::string identity =
        utf8_string(transition_identity);
    std::scoped_lock lock(mutex_);
    if (transition_ledgers_.empty()) {
        return result("NO_ACTIVE_TRANSITION");
    }
    const auto entry = transition_ledgers_.find(identity);
    if (entry == transition_ledgers_.end()) {
        return result("TRANSITION_IDENTITY_MISMATCH");
    }
    const GaussianTransitionBudgetResult outcome =
        entry->second->finish_retirement();
    godot::Dictionary value = result(
        gaussian_transition_budget_result_name(outcome),
        outcome == GaussianTransitionBudgetResult::released);
    value["transition_identity"] = transition_identity;
    value["ledger"] = transition_snapshot_dictionary(
        entry->second->snapshot());
    if (outcome == GaussianTransitionBudgetResult::released) {
        static_cast<void>(entry->second->close());
        transition_ledgers_.erase(entry);
        ++transition_aggregate_generation_;
    }
    last_transition_snapshot_ = value.duplicate(true);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::cancel_transition_budget(
    const godot::String& transition_identity) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    const std::string identity =
        utf8_string(transition_identity);
    std::scoped_lock lock(mutex_);
    if (transition_ledgers_.empty()) {
        return result("NO_ACTIVE_TRANSITION");
    }
    const auto entry = transition_ledgers_.find(identity);
    if (entry == transition_ledgers_.end()) {
        return result("TRANSITION_IDENTITY_MISMATCH");
    }
    const GaussianTransitionBudgetResult outcome =
        entry->second->cancel_transition();
    godot::Dictionary value = result(
        gaussian_transition_budget_result_name(outcome),
        outcome == GaussianTransitionBudgetResult::released);
    value["transition_identity"] = transition_identity;
    value["ledger"] = transition_snapshot_dictionary(
        entry->second->snapshot());
    if (outcome == GaussianTransitionBudgetResult::released) {
        ++transition_cancellation_count_;
        transition_ledgers_.erase(entry);
        ++transition_aggregate_generation_;
    }
    last_transition_snapshot_ = value.duplicate(true);
    return value;
}

godot::Dictionary GodotGaussianRendererRuntime::admit_page(
    const godot::String& content_identity,
    const godot::String& content_hash,
    std::int64_t schema_version,
    std::int64_t layout_version,
    std::int64_t shader_version,
    std::int64_t point_count,
    const godot::Vector3& aabb_min,
    const godot::Vector3& aabb_max,
    const godot::String& coordinate_space,
    const godot::PackedByteArray& payload) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    {
        std::scoped_lock lock(mutex_);
        godot::Dictionary rejection;
        if (reject_when_device_fatal_locked(rejection)) {
            return rejection;
        }
    }
    std::uint64_t typed_point_count = 0;
    if (!positive_u64(point_count, typed_point_count) ||
        schema_version <= 0 ||
        schema_version >
            std::numeric_limits<std::uint32_t>::max() ||
        layout_version <= 0 ||
        layout_version >
            std::numeric_limits<std::uint32_t>::max() ||
        shader_version <= 0 ||
        shader_version >
            std::numeric_limits<std::uint32_t>::max()) {
        return result("INVALID_PAGE_DEFINITION");
    }
    const std::string identity = utf8_string(content_identity);
    const std::string hash = utf8_string(content_hash);
    const std::string coordinate = utf8_string(coordinate_space);
    GaussianPageCoordinateSpace typed_coordinate =
        GaussianPageCoordinateSpace::model_local_meters;
    if (coordinate == "model_local_meters") {
        typed_coordinate =
            GaussianPageCoordinateSpace::model_local_meters;
    } else if (coordinate == "rebased_local_meters") {
        typed_coordinate =
            GaussianPageCoordinateSpace::rebased_local_meters;
    } else if (coordinate == "ecef_meters") {
        typed_coordinate = GaussianPageCoordinateSpace::ecef_meters;
    } else {
        return result("INVALID_COORDINATE_SPACE");
    }
    const auto* payload_begin = reinterpret_cast<const std::byte*>(
        payload.ptr());
    GaussianPageDescriptorViewInput descriptor_input;
    descriptor_input.schema_version =
        static_cast<std::uint32_t>(schema_version);
    descriptor_input.content_identity = identity;
    descriptor_input.content_hash = hash;
    descriptor_input.layout_version =
        static_cast<std::uint32_t>(layout_version);
    descriptor_input.shader_version =
        static_cast<std::uint32_t>(shader_version);
    descriptor_input.point_count = typed_point_count;
    descriptor_input.aabb_min = {
        aabb_min.x,
        aabb_min.y,
        aabb_min.z,
    };
    descriptor_input.aabb_max = {
        aabb_max.x,
        aabb_max.y,
        aabb_max.z,
    };
    descriptor_input.coordinate_space = typed_coordinate;
    descriptor_input.payload_bytes = {
        payload_begin,
        static_cast<std::size_t>(payload.size()),
    };
    const GaussianPageDescriptorResult descriptor_result =
        validate_gaussian_page_descriptor_view(descriptor_input);
    if (descriptor_result != GaussianPageDescriptorResult::accepted) {
        return result(
            gaussian_page_descriptor_result_name(descriptor_result));
    }
    GaussianArenaPageIdentity page_identity;
    page_identity.content_identity = identity;
    page_identity.content_hash = hash;
    page_identity.layout_version =
        static_cast<std::uint32_t>(layout_version);
    page_identity.shader_version =
        static_cast<std::uint32_t>(shader_version);
    return admit_validated_page(
        page_identity,
        static_cast<std::uint64_t>(payload.size()),
        {});
}

godot::Dictionary
GodotGaussianRendererRuntime::describe_page_source(
    godot::Object* page_source) const {
    auto* const typed_source =
        godot::Object::cast_to<
            GodotGaussianPageSourceResource>(page_source);
    if (typed_source == nullptr) {
        return result("INVALID_PAGE_SOURCE");
    }
    return describe_source_descriptor(
        typed_source->page_descriptor());
}

godot::Dictionary
GodotGaussianRendererRuntime::describe_page_enhancement_source(
    godot::Object* page_source) const {
    auto* const typed_source =
        godot::Object::cast_to<
            GodotGaussianPageSourceResource>(page_source);
    if (typed_source == nullptr) {
        return result("INVALID_PAGE_SOURCE");
    }
    const std::shared_ptr<const GaussianPageDescriptor> descriptor =
        typed_source->enhancement_page_descriptor();
    if (!descriptor) {
        godot::Dictionary value = result("NO_ENHANCEMENT", true);
        value["present"] = false;
        return value;
    }
    godot::Dictionary value = describe_source_descriptor(descriptor);
    value["present"] = bool(value.get("accepted", false));
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::describe_source_descriptor(
    const std::shared_ptr<const GaussianPageDescriptor>& descriptor)
    const {
    if (!descriptor ||
        descriptor->point_count() >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max()) ||
        descriptor->unaligned_bytes() >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max()) ||
        descriptor->payload_bytes().size() !=
            descriptor->unaligned_bytes()) {
        return result("INVALID_PAGE_SOURCE");
    }
    const GaussianArenaPageIdentity& identity =
        descriptor->identity();
    const std::array<double, 3>& minimum =
        descriptor->aabb_min();
    const std::array<double, 3>& maximum =
        descriptor->aabb_max();
    godot::Dictionary value = result("ACCEPTED", true);
    value["content_identity"] = godot::String::utf8(
        identity.content_identity.data(),
        static_cast<std::int64_t>(
            identity.content_identity.size()));
    value["content_hash"] = godot::String::utf8(
        identity.content_hash.data(),
        static_cast<std::int64_t>(
            identity.content_hash.size()));
    value["schema_version"] =
        static_cast<std::int64_t>(
            descriptor->schema_version());
    value["layout_version"] =
        static_cast<std::int64_t>(
            identity.layout_version);
    value["shader_version"] =
        static_cast<std::int64_t>(
            identity.shader_version);
    value["sh_degree"] =
        static_cast<std::int64_t>(descriptor->sh_degree());
    value["point_count"] =
        static_cast<std::int64_t>(
            descriptor->point_count());
    value["aabb_min"] = godot::Vector3{
        static_cast<godot::real_t>(minimum[0]),
        static_cast<godot::real_t>(minimum[1]),
        static_cast<godot::real_t>(minimum[2]),
    };
    value["aabb_max"] = godot::Vector3{
        static_cast<godot::real_t>(maximum[0]),
        static_cast<godot::real_t>(maximum[1]),
        static_cast<godot::real_t>(maximum[2]),
    };
    const std::string_view coordinate =
        gaussian_page_coordinate_space_name(
            descriptor->coordinate_space());
    value["coordinate_space"] = godot::String::utf8(
        coordinate.data(),
        static_cast<std::int64_t>(coordinate.size()));
    value["unaligned_bytes"] =
        static_cast<std::int64_t>(
            descriptor->unaligned_bytes());
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::admit_page_source(
    godot::Object* page_source) {
    auto* const typed_source =
        godot::Object::cast_to<
            GodotGaussianPageSourceResource>(page_source);
    if (typed_source == nullptr) {
        return result("INVALID_PAGE_SOURCE");
    }
    return admit_source_descriptor(
        typed_source->page_descriptor());
}

godot::Dictionary
GodotGaussianRendererRuntime::admit_page_enhancement_source(
    godot::Object* page_source) {
    auto* const typed_source =
        godot::Object::cast_to<
            GodotGaussianPageSourceResource>(page_source);
    if (typed_source == nullptr) {
        return result("INVALID_PAGE_SOURCE");
    }
    const std::shared_ptr<const GaussianPageDescriptor> descriptor =
        typed_source->enhancement_page_descriptor();
    if (!descriptor) {
        return result("NO_ENHANCEMENT");
    }
    return admit_source_descriptor(std::move(descriptor));
}

godot::Dictionary
GodotGaussianRendererRuntime::admit_source_descriptor(
    std::shared_ptr<const GaussianPageDescriptor> descriptor) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    {
        std::scoped_lock lock(mutex_);
        godot::Dictionary rejection;
        if (reject_when_device_fatal_locked(rejection)) {
            return rejection;
        }
    }
    if (!descriptor ||
        descriptor->payload_bytes().size() !=
            descriptor->unaligned_bytes()) {
        return result("INVALID_PAGE_SOURCE");
    }
    godot::Dictionary value = admit_validated_page(
        descriptor->identity(),
        descriptor->unaligned_bytes(),
        descriptor);
    const GaussianArenaPageIdentity& identity =
        descriptor->identity();
    value["content_identity"] = godot::String::utf8(
        identity.content_identity.data(),
        static_cast<std::int64_t>(identity.content_identity.size()));
    value["content_hash"] = godot::String::utf8(
        identity.content_hash.data(),
        static_cast<std::int64_t>(identity.content_hash.size()));
    value["schema_version"] = static_cast<std::int64_t>(
        descriptor->schema_version());
    value["layout_version"] = static_cast<std::int64_t>(
        identity.layout_version);
    value["shader_version"] = static_cast<std::int64_t>(
        identity.shader_version);
    value["sh_degree"] = static_cast<std::int64_t>(
        descriptor->sh_degree());
    value["point_count"] = static_cast<std::int64_t>(
        descriptor->point_count());
    const std::array<double, 3>& minimum =
        descriptor->aabb_min();
    const std::array<double, 3>& maximum =
        descriptor->aabb_max();
    value["aabb_min"] = godot::Vector3{
        static_cast<godot::real_t>(minimum[0]),
        static_cast<godot::real_t>(minimum[1]),
        static_cast<godot::real_t>(minimum[2]),
    };
    value["aabb_max"] = godot::Vector3{
        static_cast<godot::real_t>(maximum[0]),
        static_cast<godot::real_t>(maximum[1]),
        static_cast<godot::real_t>(maximum[2]),
    };
    const std::string_view coordinate =
        gaussian_page_coordinate_space_name(
            descriptor->coordinate_space());
    value["coordinate_space"] = godot::String::utf8(
        coordinate.data(),
        static_cast<std::int64_t>(coordinate.size()));
    value["unaligned_bytes"] =
        static_cast<std::int64_t>(
            descriptor->unaligned_bytes());
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::admit_validated_page(
    const GaussianArenaPageIdentity& identity,
    std::uint64_t unaligned_bytes,
    std::shared_ptr<const GaussianPageDescriptor>
        source_descriptor) {
    if (unaligned_bytes == 0 ||
        unaligned_bytes >
            std::numeric_limits<std::uint32_t>::max()) {
        return result("PAGE_EXCEEDS_RENDERING_DEVICE_RANGE");
    }
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    const auto existing =
        pages_.find(identity.content_identity);
    if (existing != pages_.end()) {
        ResidentPage& resident = existing->second;
        const auto& handle = resident.handle;
        if (handle->identity().content_hash !=
                identity.content_hash ||
            handle->identity().layout_version !=
                identity.layout_version ||
            handle->identity().shader_version !=
                identity.shader_version ||
            handle->unaligned_bytes() != unaligned_bytes ||
            !resident.buffer.is_valid() ||
            resident.physical_bytes != unaligned_bytes) {
            return result("DUPLICATE_CONFLICT");
        }
        if (source_descriptor &&
            !resident.source_descriptor &&
            resident.physical_uploaded_bytes == 0 &&
            resident.physical_upload_count == 0) {
            resident.source_descriptor =
                std::move(source_descriptor);
        }
        godot::Dictionary value = result("ALREADY_ADMITTED", true);
        value["generation"] =
            static_cast<std::int64_t>(handle->generation());
        value["byte_offset"] =
            static_cast<std::int64_t>(handle->byte_offset());
        value["class_bytes"] =
            static_cast<std::int64_t>(handle->class_bytes());
        value["buffer_rid"] = resident.buffer;
        value["buffer_offset_bytes"] = 0;
        value["physical_bytes"] =
            static_cast<std::int64_t>(resident.physical_bytes);
        return value;
    }
    GaussianArenaPageDefinition definition;
    definition.identity = identity;
    definition.unaligned_bytes = unaligned_bytes;
    const GaussianLifecycleAdmissionResult admission =
        lifecycle_->admit_page(definition);
    if (!admission.accepted()) {
        return result(
            admission.lifecycle != GaussianLifecycleResult::accepted
                ? gaussian_lifecycle_result_name(admission.lifecycle)
                : gaussian_device_arena_result_name(
                      admission.admission.result));
    }
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    if (device == nullptr) {
        static_cast<void>(lifecycle_->discard_unsubmitted_page(
            admission.admission.handle));
        return result("RENDERING_DEVICE_UNAVAILABLE");
    }
    const godot::RID buffer = device->storage_buffer_create(
        static_cast<std::uint32_t>(unaligned_bytes),
        godot::PackedByteArray());
    if (!buffer.is_valid()) {
        static_cast<void>(lifecycle_->discard_unsubmitted_page(
            admission.admission.handle));
        return result("GPU_ALLOCATION_FAILED");
    }
    pages_.emplace(
        identity.content_identity,
        ResidentPage{
            admission.admission.handle,
            buffer,
            unaligned_bytes,
            0,
            0,
            std::move(source_descriptor),
        });
    godot::Dictionary value = result("ACCEPTED", true);
    value["generation"] = static_cast<std::int64_t>(
        admission.admission.handle->generation());
    value["byte_offset"] = static_cast<std::int64_t>(
        admission.admission.handle->byte_offset());
    value["class_bytes"] = static_cast<std::int64_t>(
        admission.admission.handle->class_bytes());
    value["buffer_rid"] = buffer;
    value["buffer_offset_bytes"] = 0;
    value["physical_bytes"] =
        static_cast<std::int64_t>(unaligned_bytes);
    return value;
}

godot::Dictionary GodotGaussianRendererRuntime::enqueue_upload(
    const godot::String& upload_id,
    const godot::String& content_identity,
    std::int64_t generation,
    std::int64_t unaligned_bytes) {
    return enqueue_upload_prioritized(
        upload_id,
        content_identity,
        generation,
        unaligned_bytes,
        godot::String("current_frontier_missing_base"),
        0);
}

godot::Dictionary
GodotGaussianRendererRuntime::enqueue_upload_prioritized(
    const godot::String& upload_id,
    const godot::String& content_identity,
    std::int64_t generation,
    std::int64_t unaligned_bytes,
    const godot::String& priority_tier,
    std::int64_t priority_generation) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    {
        std::scoped_lock lock(mutex_);
        godot::Dictionary rejection;
        if (reject_when_device_fatal_locked(rejection)) {
            return rejection;
        }
    }
    std::uint64_t typed_generation = 0;
    std::uint64_t bytes = 0;
    std::uint64_t typed_priority_generation = 0;
    GaussianUploadPriorityTier typed_priority =
        GaussianUploadPriorityTier::current_frontier_missing_base;
    if (!positive_u64(generation, typed_generation) ||
        !positive_u64(unaligned_bytes, bytes) ||
        !nonnegative_u64(
            priority_generation, typed_priority_generation) ||
        !parse_gaussian_upload_priority_tier(
            utf8_string(priority_tier), typed_priority)) {
        return result("INVALID_REQUEST");
    }
    const std::string identity = utf8_string(content_identity);
    const std::string upload = utf8_string(upload_id);
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    const auto page = pages_.find(identity);
    if (page == pages_.end() ||
        page->second.handle->generation() != typed_generation ||
        page->second.handle->unaligned_bytes() != bytes ||
        !page->second.buffer.is_valid()) {
        return result("IDENTITY_MISMATCH");
    }
    if (upload_pages_.contains(upload)) {
        return result("DUPLICATE_UPLOAD_ID");
    }
    for (const auto& [existing_upload_id, existing_upload] :
         upload_pages_) {
        static_cast<void>(existing_upload_id);
        if (existing_upload.content_identity == identity) {
            return result("PAGE_UPLOAD_ALREADY_BOUND");
        }
    }
    if (page->second.physical_upload_count != 0 ||
        page->second.physical_uploaded_bytes != 0) {
        return result("IMMUTABLE_PAGE_ALREADY_UPLOADED");
    }
    GaussianUploadRequest request;
    request.upload_id = upload;
    request.page_identity = page->second.handle->identity();
    request.owner_generation = typed_generation;
    request.unaligned_bytes = bytes;
    request.priority = typed_priority;
    request.priority_generation = typed_priority_generation;
    const GaussianLifecycleEnqueueResult enqueue =
        lifecycle_->enqueue_upload(request);
    if (!enqueue.accepted()) {
        return result(
            enqueue.lifecycle != GaussianLifecycleResult::accepted
                ? gaussian_lifecycle_result_name(enqueue.lifecycle)
                : gaussian_upload_queue_result_name(enqueue.enqueue));
    }
    upload_pages_.emplace(
        upload,
        UploadRecord{
            identity,
            0,
            0,
            false,
        });
    return result("ACCEPTED", true);
}

godot::Dictionary GodotGaussianRendererRuntime::update_upload_priority(
    const godot::String& upload_id,
    const godot::String& priority_tier,
    std::int64_t priority_generation) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t typed_priority_generation = 0;
    GaussianUploadPriorityTier typed_priority =
        GaussianUploadPriorityTier::current_frontier_missing_base;
    if (!positive_u64(
            priority_generation, typed_priority_generation) ||
        !parse_gaussian_upload_priority_tier(
            utf8_string(priority_tier), typed_priority)) {
        return result("INVALID_REQUEST");
    }
    const std::string upload = utf8_string(upload_id);
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    if (!upload_pages_.contains(upload)) {
        return result("UNKNOWN_UPLOAD");
    }
    const GaussianUploadQueueResult updated =
        lifecycle_->update_upload_priority(
            upload,
            typed_priority,
            typed_priority_generation);
    return result(
        gaussian_upload_queue_result_name(updated),
        updated == GaussianUploadQueueResult::accepted);
}

godot::Dictionary
GodotGaussianRendererRuntime::abandon_unsubmitted_page(
    const godot::String& content_identity,
    std::int64_t generation) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t typed_generation = 0;
    if (!positive_u64(generation, typed_generation)) {
        return result("INVALID_IDENTITY");
    }
    const std::string identity = utf8_string(content_identity);
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    const auto page = pages_.find(identity);
    if (page == pages_.end() ||
        page->second.handle->generation() != typed_generation) {
        return result("IDENTITY_MISMATCH");
    }
    if (page->second.physical_uploaded_bytes != 0 ||
        page->second.physical_upload_count != 0) {
        return result("PAGE_ALREADY_SUBMITTED");
    }
    std::vector<std::string> queued_uploads;
    for (const auto& [upload_id, upload] : upload_pages_) {
        if (upload.content_identity != identity) {
            continue;
        }
        if (upload.written_bytes != 0 ||
            upload.final_submission_id != 0 ||
            upload.final_slice_written) {
            return result("PAGE_ALREADY_SUBMITTED");
        }
        for (const auto& [slice_key, slice] :
             pending_upload_slices_) {
            static_cast<void>(slice);
            if (slice_key.first == upload_id) {
                return result("PAGE_ALREADY_SUBMITTED");
            }
        }
        queued_uploads.push_back(upload_id);
    }
    if (!queued_uploads.empty()) {
        const GaussianLifecycleResult cancelled =
            lifecycle_->cancel_page_uploads(page->second.handle);
        if (cancelled != GaussianLifecycleResult::accepted) {
            return result(gaussian_lifecycle_result_name(cancelled));
        }
        for (const std::string& upload_id : queued_uploads) {
            upload_pages_.erase(upload_id);
        }
    }
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    if (device == nullptr) {
        // A vanished RenderingDevice is device loss in Godot's terms and is
        // not recoverable in place, so it latches the fatal state rather than
        // being reported as a one-off error.
        // mutex_ is already held for this whole function; re-locking a
        // non-recursive std::mutex here would deadlock.
        latch_device_fatal_locked("RENDERING_DEVICE_UNAVAILABLE");
        return result("RENDERING_DEVICE_UNAVAILABLE");
    }
    const GaussianLifecycleResult discarded =
        lifecycle_->discard_unsubmitted_page(page->second.handle);
    if (discarded != GaussianLifecycleResult::accepted) {
        return result(gaussian_lifecycle_result_name(discarded));
    }
    if (page->second.buffer.is_valid()) {
        device->free_rid(page->second.buffer);
    }
    pages_.erase(page);
    return result("ACCEPTED", true);
}

godot::Dictionary
GodotGaussianRendererRuntime::begin_upload_frame() {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    if (!pending_upload_slices_.empty()) {
        return result("UPLOAD_SLICE_PENDING");
    }
    bool source_frame_cap_applied = false;
    for (const auto& [upload_id, upload] : upload_pages_) {
        static_cast<void>(upload_id);
        if (upload.final_slice_written) {
            continue;
        }
        const auto page = pages_.find(upload.content_identity);
        if (page != pages_.end() &&
            page->second.source_descriptor) {
            source_frame_cap_applied = true;
            break;
        }
    }
    const std::uint64_t effective_frame_cap =
        source_frame_cap_applied
        ? source_upload_frame_cap_bytes_
        : budget_config_.upload_bytes_per_frame;
    if (effective_frame_cap == 0) {
        return result("INVALID_UPLOAD_FRAME_CAP");
    }
    const GaussianUploadFrameResult frame =
        lifecycle_->begin_frame(
            effective_frame_cap,
            page_ready_upload_scheduling_
                ? page_upload_slice_bytes_
                : 0);
    if (!frame.accepted()) {
        return result(gaussian_upload_queue_result_name(frame.result));
    }
    upload_last_effective_frame_cap_bytes_ =
        effective_frame_cap;
    upload_last_source_frame_cap_applied_ =
        source_frame_cap_applied;
    if (source_frame_cap_applied &&
        frame.submitted_bytes != 0) {
        ++source_capped_upload_frame_count_;
        source_capped_upload_submitted_bytes_ +=
            frame.submitted_bytes;
        source_capped_upload_peak_submitted_bytes_ =
            std::max(
                source_capped_upload_peak_submitted_bytes_,
                frame.submitted_bytes);
    }
    godot::Dictionary value = result("ACCEPTED", true);
    value["submission_id"] =
        static_cast<std::int64_t>(frame.frame_submission_id);
    value["submitted_bytes"] =
        static_cast<std::int64_t>(frame.submitted_bytes);
    value["configured_cap_bytes"] =
        static_cast<std::int64_t>(
            budget_config_.upload_bytes_per_frame);
    value["effective_cap_bytes"] =
        static_cast<std::int64_t>(effective_frame_cap);
    value["source_cap_applied"] =
        source_frame_cap_applied;
    const GaussianLifecycleSnapshot scheduler_state =
        lifecycle_->snapshot();
    value["upload_scheduling_epoch"] =
        static_cast<std::int64_t>(
            scheduler_state.upload_scheduling_epoch);
    value["queued_upload_count_by_priority"] =
        upload_priority_values_dictionary(
            scheduler_state.queued_upload_count_by_priority);
    value["queued_upload_bytes_by_priority"] =
        upload_priority_values_dictionary(
            scheduler_state.queued_upload_bytes_by_priority);
    value["oldest_queue_age_frames_by_tier"] =
        upload_priority_values_dictionary(
            scheduler_state.oldest_queue_age_frames_by_priority);
    value["submitted_slice_count_by_priority"] =
        upload_priority_values_dictionary(
            scheduler_state.submitted_slice_count_by_priority);
    value["starved_frame_count_by_priority"] =
        upload_priority_values_dictionary(
            scheduler_state.starved_frame_count_by_priority);
    value["upload_priority_update_count"] =
        static_cast<std::int64_t>(
            scheduler_state.upload_priority_update_count);
    value["stale_upload_priority_update_count"] =
        static_cast<std::int64_t>(
            scheduler_state.stale_upload_priority_update_count);
    value["conflicting_upload_priority_update_count"] =
        static_cast<std::int64_t>(
            scheduler_state.conflicting_upload_priority_update_count);
    godot::Array slices;
    for (const GaussianUploadFrameSlice& slice : frame.slices) {
        const auto upload = upload_pages_.find(slice.upload_id);
        if (upload == upload_pages_.end()) {
            return result("UPLOAD_BINDING_MISSING");
        }
        const auto pending_key =
            std::make_pair(slice.upload_id, slice.source_offset_bytes);
        if (!pending_upload_slices_
                 .emplace(
                     pending_key,
                     PendingUploadSlice{
                         frame.frame_submission_id,
                         slice.source_offset_bytes,
                         slice.slice_bytes,
                         slice.final_slice,
                     })
                 .second) {
            return result("DUPLICATE_UPLOAD_SLICE");
        }
        godot::Dictionary item;
        item["upload_id"] = godot::String::utf8(slice.upload_id.c_str());
        item["source_offset_bytes"] =
            static_cast<std::int64_t>(slice.source_offset_bytes);
        item["slice_bytes"] =
            static_cast<std::int64_t>(slice.slice_bytes);
        item["final_slice"] = slice.final_slice;
        const std::string_view priority_name =
            gaussian_upload_priority_tier_name(slice.priority);
        item["priority_tier"] = godot::String::utf8(
            priority_name.data(),
            static_cast<std::int64_t>(priority_name.size()));
        item["queue_age_frames"] =
            static_cast<std::int64_t>(slice.queue_age_frames);
        slices.push_back(item);
    }
    value["slices"] = slices;
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::write_upload_slice_from_source(
    const godot::String& upload_id,
    std::int64_t submission_id,
    std::int64_t source_offset_bytes) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t typed_submission = 0;
    if (!positive_u64(submission_id, typed_submission) ||
        source_offset_bytes < 0) {
        return result("INVALID_UPLOAD_SLICE");
    }
    const std::uint64_t typed_offset =
        static_cast<std::uint64_t>(source_offset_bytes);
    const std::string upload = utf8_string(upload_id);
    std::shared_ptr<const GaussianPageDescriptor>
        source_descriptor;
    GaussianArenaPageIdentity expected_identity;
    std::uint64_t expected_page_bytes = 0;
    std::uint64_t expected_slice_bytes = 0;
    {
        std::scoped_lock lock(mutex_);
        godot::Dictionary rejection;
        if (reject_when_device_fatal_locked(rejection)) {
            return rejection;
        }
        if (!lifecycle_) {
            return result("NOT_CONFIGURED");
        }
        const auto pending = pending_upload_slices_.find(
            std::make_pair(upload, typed_offset));
        if (pending == pending_upload_slices_.end() ||
            pending->second.submission_id != typed_submission) {
            return result("UPLOAD_SLICE_MISMATCH");
        }
        const auto upload_record = upload_pages_.find(upload);
        if (upload_record == upload_pages_.end()) {
            return result("UPLOAD_SEQUENCE_MISMATCH");
        }
        const auto page =
            pages_.find(upload_record->second.content_identity);
        if (page == pages_.end() ||
            !page->second.source_descriptor) {
            return result("PAGE_SOURCE_MISSING");
        }
        source_descriptor =
            page->second.source_descriptor;
        expected_identity = page->second.handle->identity();
        expected_page_bytes =
            page->second.handle->unaligned_bytes();
        expected_slice_bytes =
            pending->second.slice_bytes;
    }
    if (!source_descriptor ||
        source_descriptor->identity() != expected_identity ||
        source_descriptor->unaligned_bytes() !=
            expected_page_bytes ||
        expected_slice_bytes == 0 ||
        expected_slice_bytes >
            std::numeric_limits<std::uint32_t>::max()) {
        return result("PAGE_SOURCE_MISMATCH");
    }
    const std::span<const std::byte> payload =
        source_descriptor->payload_bytes();
    if (typed_offset > payload.size() ||
        expected_slice_bytes >
            payload.size() - typed_offset) {
        return result("PAGE_SOURCE_SLICE_INVALID");
    }
    godot::PackedByteArray data;
    data.resize(
        static_cast<std::int64_t>(
            expected_slice_bytes));
    if (data.size() !=
        static_cast<std::int64_t>(
            expected_slice_bytes)) {
        return result("PAGE_SOURCE_SLICE_INVALID");
    }
    std::memcpy(
        data.ptrw(),
        payload.data() + typed_offset,
        static_cast<std::size_t>(
            expected_slice_bytes));
    return write_upload_slice(
        upload_id,
        submission_id,
        source_offset_bytes,
        data);
}

godot::Dictionary GodotGaussianRendererRuntime::write_upload_slice(
    const godot::String& upload_id,
    std::int64_t submission_id,
    std::int64_t source_offset_bytes,
    const godot::PackedByteArray& data) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    {
        std::scoped_lock lock(mutex_);
        godot::Dictionary rejection;
        if (reject_when_device_fatal_locked(rejection)) {
            return rejection;
        }
    }
    std::uint64_t typed_submission = 0;
    if (!positive_u64(submission_id, typed_submission) ||
        source_offset_bytes < 0 || data.is_empty()) {
        return result("INVALID_UPLOAD_SLICE");
    }
    const std::uint64_t typed_offset =
        static_cast<std::uint64_t>(source_offset_bytes);
    const std::uint64_t typed_bytes =
        static_cast<std::uint64_t>(data.size());
    if (typed_offset >
            std::numeric_limits<std::uint32_t>::max() ||
        typed_bytes > std::numeric_limits<std::uint32_t>::max() ||
        typed_offset >
            std::numeric_limits<std::uint32_t>::max() - typed_bytes) {
        return result("UPLOAD_SLICE_ARITHMETIC_OVERFLOW");
    }
    const std::string upload = utf8_string(upload_id);
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    const auto pending = pending_upload_slices_.find(
        std::make_pair(upload, typed_offset));
    if (pending == pending_upload_slices_.end() ||
        pending->second.submission_id != typed_submission ||
        pending->second.slice_bytes != typed_bytes) {
        return result("UPLOAD_SLICE_MISMATCH");
    }
    const auto upload_record = upload_pages_.find(upload);
    if (upload_record == upload_pages_.end() ||
        upload_record->second.final_slice_written ||
        upload_record->second.written_bytes != typed_offset) {
        return result("UPLOAD_SEQUENCE_MISMATCH");
    }
    const auto page =
        pages_.find(upload_record->second.content_identity);
    if (page == pages_.end() || !page->second.buffer.is_valid() ||
        typed_offset + typed_bytes >
            page->second.handle->unaligned_bytes()) {
        return result("UPLOAD_PAGE_MISSING");
    }
    if (page->second.physical_uploaded_bytes != typed_offset) {
        return result("IMMUTABLE_PAGE_WRITE_SEQUENCE_MISMATCH");
    }
    if (pending->second.final_slice !=
        (typed_offset + typed_bytes ==
         page->second.physical_bytes)) {
        return result("UPLOAD_FINAL_SLICE_MISMATCH");
    }
#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    if (upload_failure_remaining_for_test_ != 0 &&
        (upload_failure_identity_for_test_ == "*" ||
         upload_record->second.content_identity ==
             upload_failure_identity_for_test_)) {
        --upload_failure_remaining_for_test_;
        ++upload_failure_injected_for_test_;
        upload_failure_last_injected_identity_for_test_ =
            upload_record->second.content_identity;
        godot::Dictionary value =
            result("TEST_UPLOAD_FAILURE");
        value["content_identity"] = godot::String::utf8(
            upload_record->second.content_identity.c_str());
        value["remaining_failures"] =
            static_cast<std::int64_t>(
                upload_failure_remaining_for_test_);
        value["injected_failures"] =
            static_cast<std::int64_t>(
                upload_failure_injected_for_test_);
        return value;
    }
#endif
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    if (device == nullptr) {
        // A vanished RenderingDevice is device loss in Godot's terms and is
        // not recoverable in place, so it latches the fatal state rather than
        // being reported as a one-off error.
        // mutex_ is already held for this whole function; re-locking a
        // non-recursive std::mutex here would deadlock.
        latch_device_fatal_locked("RENDERING_DEVICE_UNAVAILABLE");
        return result("RENDERING_DEVICE_UNAVAILABLE");
    }
    const godot::Error update = device->buffer_update(
        page->second.buffer,
        static_cast<std::uint32_t>(typed_offset),
        static_cast<std::uint32_t>(typed_bytes),
        data);
    if (update != godot::OK) {
        // The RID was valid and the arena had already admitted the bytes, so a
        // rejected write is a device-level failure the runtime cannot retry.
        // mutex_ is already held for this whole function; re-locking a
        // non-recursive std::mutex here would deadlock.
        latch_device_fatal_locked("BUFFER_UPDATE_FAILED");
        godot::Dictionary value =
            result("BUFFER_UPDATE_FAILED");
        value["error"] = static_cast<std::int64_t>(update);
        return value;
    }
    upload_record->second.written_bytes += typed_bytes;
    page->second.physical_uploaded_bytes += typed_bytes;
    physical_attribute_upload_bytes_ += typed_bytes;
    if (pending->second.final_slice) {
        upload_record->second.final_slice_written = true;
        upload_record->second.final_submission_id = typed_submission;
        ++page->second.physical_upload_count;
        ++physical_attribute_upload_count_;
        page->second.source_descriptor.reset();
    }
    const bool final_slice = pending->second.final_slice;
    pending_upload_slices_.erase(pending);
    godot::Dictionary value = result("ACCEPTED", true);
    value["written_bytes"] = static_cast<std::int64_t>(
        upload_record->second.written_bytes);
    value["final_slice"] = final_slice;
    return value;
}

godot::Dictionary GodotGaussianRendererRuntime::record_readiness(
    const godot::String& upload_id,
    std::int64_t generation,
    std::int64_t layout_version,
    std::int64_t submission_id) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t typed_generation = 0;
    std::uint64_t typed_submission = 0;
    if (!positive_u64(generation, typed_generation) ||
        !positive_u64(submission_id, typed_submission) ||
        layout_version <= 0 ||
        layout_version >
            std::numeric_limits<std::uint32_t>::max()) {
        return result("INVALID_IDENTITY");
    }
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    const std::string upload = utf8_string(upload_id);
    const auto upload_record = upload_pages_.find(upload);
    if (upload_record == upload_pages_.end() ||
        !upload_record->second.final_slice_written ||
        upload_record->second.final_submission_id != typed_submission) {
        return result("UPLOAD_NOT_PHYSICALLY_COMPLETE");
    }
    const auto page =
        pages_.find(upload_record->second.content_identity);
    if (page == pages_.end() ||
        page->second.handle->generation() != typed_generation ||
        page->second.handle->identity().layout_version !=
            static_cast<std::uint32_t>(layout_version) ||
        upload_record->second.written_bytes !=
            page->second.handle->unaligned_bytes()) {
        return result("UPLOAD_PAGE_IDENTITY_MISMATCH");
    }
    GaussianReadinessSubmission submission;
    submission.owner_id = upload;
    submission.owner_generation = typed_generation;
    submission.layout_version =
        static_cast<std::uint32_t>(layout_version);
    submission.submission_id = typed_submission;
    const GaussianLifecycleRecordResult record =
        lifecycle_->record_readiness(submission);
    if (!record.accepted()) {
        return result(
            record.lifecycle != GaussianLifecycleResult::accepted
                ? gaussian_lifecycle_result_name(record.lifecycle)
                : gaussian_readiness_result_name(record.record));
    }
    readiness_submissions_.emplace(
        typed_submission, submission.owner_id);
    return result("ACCEPTED", true);
}

godot::Dictionary
GodotGaussianRendererRuntime::submit_completion_proof(
    const godot::String& content_identity,
    std::int64_t generation,
    std::int64_t submission_id,
    std::int64_t offset_bytes,
    std::int64_t size_bytes) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t typed_generation = 0;
    std::uint64_t typed_submission = 0;
    if (!positive_u64(generation, typed_generation) ||
        !positive_u64(submission_id, typed_submission) ||
        offset_bytes < 0 || size_bytes <= 0 ||
        offset_bytes > std::numeric_limits<std::uint32_t>::max() ||
        size_bytes > std::numeric_limits<std::uint32_t>::max() ||
        static_cast<std::uint64_t>(offset_bytes) +
                static_cast<std::uint64_t>(size_bytes) >
            std::numeric_limits<std::uint32_t>::max()) {
        return result("INVALID_COMPLETION_PROOF");
    }
    godot::RenderingDevice* device =
        godot::RenderingServer::get_singleton()->get_rendering_device();
    if (device == nullptr) {
        // A vanished RenderingDevice is device loss in Godot's terms and is
        // not recoverable in place, so it latches the fatal state rather than
        // being reported as a one-off error.
        {
            std::scoped_lock lock(mutex_);
            latch_device_fatal_locked("RENDERING_DEVICE_UNAVAILABLE");
        }
        return result("RENDERING_DEVICE_UNAVAILABLE");
    }
    godot::RID source_buffer;
    const std::string identity = utf8_string(content_identity);
    {
        std::scoped_lock lock(mutex_);
        if (!lifecycle_) {
            return result("NOT_CONFIGURED");
        }
        const auto page = pages_.find(identity);
        if (page == pages_.end() ||
            page->second.handle->generation() != typed_generation ||
            !page->second.buffer.is_valid() ||
            static_cast<std::uint64_t>(offset_bytes) +
                    static_cast<std::uint64_t>(size_bytes) >
                page->second.physical_bytes) {
            return result("COMPLETION_PAGE_IDENTITY_MISMATCH");
        }
        bool matching_readiness = false;
        const auto [first, last] =
            readiness_submissions_.equal_range(typed_submission);
        for (auto readiness = first; readiness != last; ++readiness) {
            const auto upload = upload_pages_.find(readiness->second);
            if (upload != upload_pages_.end() &&
                upload->second.content_identity == identity) {
                matching_readiness = true;
                break;
            }
        }
        if (!matching_readiness) {
            return result("UNKNOWN_READINESS_SUBMISSION");
        }
        source_buffer = page->second.buffer;
        const auto existing_proof =
            pending_proofs_.find(typed_submission);
        if (existing_proof != pending_proofs_.end()) {
            if (existing_proof->second.purpose ==
                ProofPurpose::upload_readiness) {
                return result("ALREADY_SCHEDULED", true);
            }
            return result("DUPLICATE_SUBMISSION");
        }
        if (!pending_proofs_
                 .emplace(
                     typed_submission,
                     PendingProof{
                         static_cast<std::uint32_t>(size_bytes),
                         ProofPurpose::upload_readiness,
                         {},
                         0,
                         {}})
                 .second) {
            return result("DUPLICATE_SUBMISSION");
        }
    }
    const godot::Callable callback = callable_mp(
        this, &GodotGaussianRendererRuntime::on_completion_proof)
        .bind(submission_id);
    const godot::Error error = device->buffer_get_data_async(
        source_buffer,
        callback,
        static_cast<std::uint32_t>(offset_bytes),
        static_cast<std::uint32_t>(size_bytes));
    if (error != godot::OK) {
        std::scoped_lock lock(mutex_);
        pending_proofs_.erase(typed_submission);
        ++rejected_completion_proofs_;
        // Without a scheduled readback there is no completion primitive left,
        // so readiness and retirement could never be proven again.
        latch_device_fatal_locked("COMPLETION_REQUEST_FAILED");
        return result("COMPLETION_REQUEST_FAILED");
    }
    return result("SCHEDULED", true);
}

godot::Dictionary
GodotGaussianRendererRuntime::submit_completion_liveness_marker(
    const godot::String& content_identity,
    std::int64_t generation,
    std::int64_t offset_bytes,
    std::int64_t size_bytes) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t typed_generation = 0;
    if (!positive_u64(generation, typed_generation) ||
        offset_bytes < 0 || size_bytes <= 0 ||
        offset_bytes > std::numeric_limits<std::uint32_t>::max() ||
        size_bytes > std::numeric_limits<std::uint32_t>::max() ||
        static_cast<std::uint64_t>(offset_bytes) +
                static_cast<std::uint64_t>(size_bytes) >
            std::numeric_limits<std::uint32_t>::max()) {
        return result("INVALID_COMPLETION_LIVENESS_MARKER");
    }
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    if (device == nullptr) {
        {
            std::scoped_lock lock(mutex_);
            latch_device_fatal_locked("RENDERING_DEVICE_UNAVAILABLE");
        }
        return result("RENDERING_DEVICE_UNAVAILABLE");
    }

    const std::string identity = utf8_string(content_identity);
    godot::RID source_buffer;
    std::uint64_t marker_submission = 0;
    {
        std::scoped_lock lock(mutex_);
        if (!lifecycle_) {
            return result("NOT_CONFIGURED");
        }
        const auto page = pages_.find(identity);
        if (page == pages_.end() ||
            page->second.handle->generation() != typed_generation ||
            !page->second.buffer.is_valid() ||
            static_cast<std::uint64_t>(offset_bytes) +
                    static_cast<std::uint64_t>(size_bytes) >
                page->second.physical_bytes) {
            return result("COMPLETION_PAGE_IDENTITY_MISMATCH");
        }

        std::uint64_t newest_upload_readiness = 0;
        std::uint64_t newest_liveness_marker = 0;
        for (const auto& [submission_id, proof] : pending_proofs_) {
            if (proof.purpose == ProofPurpose::completion_marker) {
                newest_liveness_marker = std::max(
                    newest_liveness_marker, submission_id);
            }
            if (proof.purpose == ProofPurpose::upload_readiness) {
                newest_upload_readiness = std::max(
                    newest_upload_readiness, submission_id);
            }
        }
        if (newest_upload_readiness == 0) {
            return result("NO_PENDING_UPLOAD_COMPLETION");
        }
        if (newest_liveness_marker > newest_upload_readiness) {
            godot::Dictionary value =
                result("ALREADY_SCHEDULED", true);
            value["submission_id"] =
                static_cast<std::int64_t>(
                    newest_liveness_marker);
            value["covers_through_submission_id"] =
                static_cast<std::int64_t>(
                    newest_upload_readiness);
            return value;
        }

        marker_submission =
            lifecycle_->reserve_completion_submission();
        if (marker_submission == 0) {
            return result("SHUTTING_DOWN");
        }
        if (!pending_proofs_
                 .emplace(
                     marker_submission,
                     PendingProof{
                         static_cast<std::uint32_t>(size_bytes),
                         ProofPurpose::completion_marker,
                         identity,
                         typed_generation,
                         {}})
                 .second) {
            return result("DUPLICATE_SUBMISSION");
        }
        source_buffer = page->second.buffer;
    }

    const godot::Callable callback = callable_mp(
        this, &GodotGaussianRendererRuntime::on_completion_proof)
        .bind(static_cast<std::int64_t>(marker_submission));
    const godot::Error error = device->buffer_get_data_async(
        source_buffer,
        callback,
        static_cast<std::uint32_t>(offset_bytes),
        static_cast<std::uint32_t>(size_bytes));
    if (error != godot::OK) {
        std::scoped_lock lock(mutex_);
        pending_proofs_.erase(marker_submission);
        ++rejected_completion_proofs_;
        latch_device_fatal_locked("COMPLETION_REQUEST_FAILED");
        return result("COMPLETION_REQUEST_FAILED");
    }

    {
        std::scoped_lock lock(mutex_);
        ++completion_liveness_markers_scheduled_;
    }
    godot::Dictionary value = result("SCHEDULED", true);
    value["submission_id"] =
        static_cast<std::int64_t>(marker_submission);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::request_page_retirement(
    const godot::String& content_identity,
    std::int64_t generation,
    std::int64_t offset_bytes,
    std::int64_t size_bytes) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::uint64_t typed_generation = 0;
    if (!positive_u64(generation, typed_generation) ||
        offset_bytes < 0 || size_bytes <= 0 ||
        offset_bytes > std::numeric_limits<std::uint32_t>::max() ||
        size_bytes > std::numeric_limits<std::uint32_t>::max() ||
        static_cast<std::uint64_t>(offset_bytes) +
                static_cast<std::uint64_t>(size_bytes) >
            std::numeric_limits<std::uint32_t>::max()) {
        return result("INVALID_RETIREMENT_PROOF");
    }
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    if (device == nullptr) {
        // A vanished RenderingDevice is device loss in Godot's terms and is
        // not recoverable in place, so it latches the fatal state rather than
        // being reported as a one-off error.
        {
            std::scoped_lock lock(mutex_);
            latch_device_fatal_locked("RENDERING_DEVICE_UNAVAILABLE");
        }
        return result("RENDERING_DEVICE_UNAVAILABLE");
    }
    const std::string identity = utf8_string(content_identity);
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    const auto page = pages_.find(identity);
    if (page == pages_.end() ||
        page->second.handle->generation() != typed_generation ||
        !page->second.buffer.is_valid() ||
        static_cast<std::uint64_t>(offset_bytes) +
                static_cast<std::uint64_t>(size_bytes) >
            page->second.physical_bytes) {
        return result("IDENTITY_MISMATCH");
    }
    std::vector<std::string> cancelled_uploads;
    for (const auto& [upload_id, upload] : upload_pages_) {
        if (upload.content_identity == identity) {
            cancelled_uploads.push_back(upload_id);
        }
    }
    const GaussianLifecycleResult cancelled =
        lifecycle_->cancel_page_uploads(page->second.handle);
    if (cancelled != GaussianLifecycleResult::accepted) {
        return result(gaussian_lifecycle_result_name(cancelled));
    }
    for (const std::string& upload_id : cancelled_uploads) {
        upload_pages_.erase(upload_id);
        for (auto slice = pending_upload_slices_.begin();
             slice != pending_upload_slices_.end();) {
            if (slice->first.first == upload_id) {
                slice = pending_upload_slices_.erase(slice);
            } else {
                ++slice;
            }
        }
        for (auto readiness = readiness_submissions_.begin();
             readiness != readiness_submissions_.end();) {
            if (readiness->second == upload_id) {
                readiness = readiness_submissions_.erase(readiness);
            } else {
                ++readiness;
            }
        }
    }
    const godot::RID source_buffer = page->second.buffer;
    const std::uint64_t submission_id =
        lifecycle_->reserve_completion_submission();
    if (submission_id == 0) {
        return result("SHUTTING_DOWN");
    }
    auto [proof, inserted] = pending_proofs_.emplace(
        submission_id,
        PendingProof{
            static_cast<std::uint32_t>(size_bytes),
            ProofPurpose::completion_marker,
            identity,
            typed_generation,
            {}});
    if (!inserted) {
        return result("DUPLICATE_SUBMISSION");
    }
    const godot::Callable callback = callable_mp(
        this, &GodotGaussianRendererRuntime::on_completion_proof)
        .bind(static_cast<std::int64_t>(submission_id));
    const godot::Error error = device->buffer_get_data_async(
        source_buffer,
        callback,
        static_cast<std::uint32_t>(offset_bytes),
        static_cast<std::uint32_t>(size_bytes));
    if (error != godot::OK) {
        pending_proofs_.erase(proof);
        ++rejected_completion_proofs_;
        return result("COMPLETION_REQUEST_FAILED");
    }
    const GaussianLifecycleResult retired =
        lifecycle_->retire_page(page->second.handle, submission_id);
    if (retired != GaussianLifecycleResult::accepted) {
        // The scheduled marker still has to advance the shared submission
        // sequence, but it must not publish a retirement.
        return result(gaussian_lifecycle_result_name(retired));
    }
    proof->second.purpose = ProofPurpose::page_retirement;
    proof->second.owned_buffer = source_buffer;
    proof->second.owned_buffer_bytes = page->second.physical_bytes;
    pages_.erase(page);
    godot::Dictionary value = result("SCHEDULED", true);
    value["submission_id"] =
        static_cast<std::int64_t>(submission_id);
    return value;
}

void GodotGaussianRendererRuntime::on_completion_proof(
    const godot::PackedByteArray& data,
    std::int64_t submission_id) {
    std::scoped_lock lock(mutex_);
#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    const auto pending = pending_proofs_.find(
        static_cast<std::uint64_t>(submission_id));
    if (submission_id <= 0 ||
        held_completion_proofs_.contains(
            static_cast<std::uint64_t>(submission_id))) {
        ++stale_completion_callbacks_;
        return;
    }
    if (pending == pending_proofs_.end()) {
        const bool superseded =
            lifecycle_ &&
            static_cast<std::uint64_t>(submission_id) <=
                lifecycle_->snapshot().completion_watermark;
        if (superseded) {
            ++superseded_completion_callbacks_;
        } else {
            ++stale_completion_callbacks_;
        }
        return;
    }
    if (pending->second.purpose ==
            ProofPurpose::upload_readiness &&
        completion_callback_drop_remaining_for_test_ != 0) {
        --completion_callback_drop_remaining_for_test_;
        ++completion_callback_drop_count_for_test_;
        return;
    }
    std::uint64_t delay_frames =
        completion_delay_frames_for_test_;
    if (pending->second.purpose ==
        ProofPurpose::page_retirement) {
        delay_frames = std::max(
            delay_frames,
            retirement_completion_delay_frames_for_test_);
    }
    if (delay_frames != 0) {
        godot::Engine* engine = godot::Engine::get_singleton();
        const std::int32_t signed_frame =
            engine == nullptr ? 0 : engine->get_frames_drawn();
        const std::uint64_t callback_frame =
            signed_frame < 0
                ? 0
                : static_cast<std::uint64_t>(signed_frame);
        held_completion_proofs_.emplace(
            static_cast<std::uint64_t>(submission_id),
            HeldCompletionProof{
                data,
                callback_frame,
                callback_frame + delay_frames,
            });
        return;
    }
#endif
    complete_proof_locked(data, submission_id);
}

void GodotGaussianRendererRuntime::complete_proof_locked(
    const godot::PackedByteArray& data,
    std::int64_t submission_id) {
    if (submission_id <= 0) {
        ++stale_completion_callbacks_;
        return;
    }
    const std::uint64_t typed_submission =
        static_cast<std::uint64_t>(submission_id);
    const auto pending = pending_proofs_.find(
        typed_submission);
    if (pending == pending_proofs_.end()) {
        const bool superseded =
            lifecycle_ &&
            typed_submission <=
                lifecycle_->snapshot().completion_watermark;
        if (superseded) {
            ++superseded_completion_callbacks_;
        } else {
            ++stale_completion_callbacks_;
        }
        return;
    }
    // RenderingDevice owns this Callable and invokes it on the render thread.
    // Re-querying RenderingServer here is both redundant and unsafe during
    // engine teardown, after singleton instance bindings begin disappearing.
    const auto release_retirement_buffer =
        [this](PendingProof& proof) {
            if (proof.purpose != ProofPurpose::page_retirement ||
                !proof.owned_buffer.is_valid()) {
                return;
            }
            if (completion_flush_active_) {
                completion_flush_deferred_frees_.push_back(
                    proof.owned_buffer);
                return;
            }
            godot::RenderingServer* server =
                godot::RenderingServer::get_singleton();
            godot::RenderingDevice* device =
                server == nullptr
                    ? nullptr
                    : server->get_rendering_device();
            if (device != nullptr) {
                device->free_rid(proof.owned_buffer);
            }
        };
    const bool proof_valid =
        static_cast<std::uint64_t>(data.size()) ==
        pending->second.expected_bytes;
    if (!proof_valid || !lifecycle_) {
        PendingProof rejected = std::move(pending->second);
        pending_proofs_.erase(pending);
        release_retirement_buffer(rejected);
        ++rejected_completion_proofs_;
        return;
    }

    const GaussianLifecycleSnapshot before_completion =
        lifecycle_->snapshot();
    const bool callback_is_stale =
        typed_submission <
        before_completion.completion_watermark;
    if (callback_is_stale) {
        pending_proofs_.erase(pending);
        ++superseded_completion_callbacks_;
        return;
    }

    // RenderingDevice completion is monotonic on one device queue. A valid
    // readback for this submission therefore proves every earlier submission
    // too. Consume the covered proof records together so a later liveness
    // marker can recover from an engine callback that was retained
    // indefinitely without inventing a frame-count completion rule.
    std::vector<std::pair<std::uint64_t, PendingProof>>
        completed_proofs;
    const auto completed_end =
        pending_proofs_.upper_bound(typed_submission);
    for (auto proof = pending_proofs_.begin();
         proof != completed_end;
         ++proof) {
        completed_proofs.emplace_back(
            proof->first, std::move(proof->second));
    }
    pending_proofs_.erase(
        pending_proofs_.begin(), completed_end);
    if (completed_proofs.size() > 1) {
        completion_proofs_superseded_ +=
            static_cast<std::uint64_t>(
                completed_proofs.size() - 1);
    }

    const GaussianLifecycleCompletionResult completion =
        lifecycle_->complete_up_to(typed_submission);
    if (!completion.accepted()) {
        for (auto& [completed_submission, proof] :
             completed_proofs) {
            static_cast<void>(completed_submission);
            release_retirement_buffer(proof);
        }
        ++rejected_completion_proofs_;
        return;
    }
    readiness_submissions_.erase(
        readiness_submissions_.begin(),
        readiness_submissions_.upper_bound(typed_submission));
    for (const GaussianReadinessPublication& publication :
         completion.publications) {
        godot::Dictionary item;
        item["owner_id"] =
            godot::String::utf8(publication.owner_id.c_str());
        item["owner_generation"] =
            static_cast<std::int64_t>(
                publication.owner_generation);
        item["layout_version"] =
            static_cast<std::int64_t>(publication.layout_version);
        item["submission_id"] =
            static_cast<std::int64_t>(publication.submission_id);
        const auto upload = upload_pages_.find(publication.owner_id);
        if (upload != upload_pages_.end()) {
            item["content_identity"] =
                godot::String::utf8(
                    upload->second.content_identity.c_str());
            upload_pages_.erase(upload);
        }
        publications_.push_back(item);
    }
    for (auto& [completed_submission, proof] :
         completed_proofs) {
        if (proof.purpose != ProofPurpose::page_retirement) {
            continue;
        }
        release_retirement_buffer(proof);
        godot::Dictionary retirement;
        retirement["content_identity"] =
            godot::String::utf8(proof.content_identity.c_str());
        retirement["generation"] =
            static_cast<std::int64_t>(proof.generation);
        retirement["submission_id"] =
            static_cast<std::int64_t>(completed_submission);
        retirements_.push_back(retirement);
    }
    ++completion_callbacks_;
    advance_requested_shutdown_locked();
}

#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
godot::Dictionary
GodotGaussianRendererRuntime::
configure_fragmentation_profile_for_test(
    const godot::String& device_identity) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    const std::string identity = utf8_string(device_identity);
    std::scoped_lock lock(mutex_);
    if (lifecycle_) {
        return result("ALREADY_CONFIGURED");
    }
    GaussianRendererBudgetConfig config =
        gaussian_renderer_reference_high_budget();
    // The page arena stays deliberately tiny: fragmentation is driven by
    // resident_bytes, maximum_page_bytes and the page classes below, all
    // unchanged. The per-view workspace ceiling, however, must be able to
    // host one real 64x64 view (~213 KiB accounted). At the previous 16'384 it
    // was smaller than the radix histogram alone (16'388 B), which only went
    // unnoticed while the per-view ceiling was never enforced. The total is
    // raised to keep the budget validator's
    // resident + staging + views*workspace + quarantine <= total relationship
    // satisfiable.
    config.total_device_budget_bytes = 1'048'576;
    config.resident_bytes = 32'768;
    config.staging_bytes = 8'192;
    config.upload_bytes_per_frame = 8'192;
    config.overlap_pairs_per_view = 1'024;
    config.sort_workspace_bytes_per_view = 262'144;
    config.incremental_transition_workspace_bytes_per_view = 4'096;
    config.transition_reserve_limit_bytes = 8'192;
    config.quarantined_bytes = 32'768;
    config.maximum_page_bytes = 8'192;
    config.maximum_active_views = 2;
    config.maximum_pending_uploads = 16;
    config.allocation_alignment_bytes = 256;
    config.page_size_class_count = 6;
    config.page_size_classes_bytes.fill(0);
    config.page_size_classes_bytes[0] = 256;
    config.page_size_classes_bytes[1] = 512;
    config.page_size_classes_bytes[2] = 1'024;
    config.page_size_classes_bytes[3] = 2'048;
    config.page_size_classes_bytes[4] = 4'096;
    config.page_size_classes_bytes[5] = 8'192;
    config.external_fragmentation_ratio_limit_scaled = 500'000;
    auto creation = create_gaussian_renderer_lifecycle(
        identity, config);
    if (!creation.accepted()) {
        return result(
            gaussian_lifecycle_result_name(creation.result));
    }
    lifecycle_ = std::move(creation.lifecycle);
    budget_config_ = config;
    device_identity_ = identity;
    godot::Dictionary value = result("ACCEPTED", true);
    value["resident_bytes"] =
        static_cast<std::int64_t>(config.resident_bytes);
    value["maximum_page_bytes"] =
        static_cast<std::int64_t>(config.maximum_page_bytes);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::
configure_view_workspace_limit_for_test(
    const godot::String& device_identity,
    std::int64_t sort_workspace_bytes_per_view) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (sort_workspace_bytes_per_view <= 0) {
        return result("INVALID_TEST_VIEW_WORKSPACE_LIMIT");
    }
    const std::string identity = utf8_string(device_identity);
    std::scoped_lock lock(mutex_);
    if (lifecycle_) {
        return result("ALREADY_CONFIGURED");
    }
    // Only the per-view workspace ceiling is overridden. Every other field
    // stays at the approved reference-high value, and the standard budget
    // validator still runs inside create_gaussian_renderer_lifecycle, so an
    // override that breaks a contract relationship is rejected rather than
    // silently accepted.
    GaussianRendererBudgetConfig config =
        gaussian_renderer_reference_high_budget();
    config.sort_workspace_bytes_per_view =
        static_cast<std::uint64_t>(sort_workspace_bytes_per_view);
    auto creation = create_gaussian_renderer_lifecycle(
        identity, config);
    if (!creation.accepted()) {
        return result(
            gaussian_lifecycle_result_name(creation.result));
    }
    lifecycle_ = std::move(creation.lifecycle);
    budget_config_ = config;
    device_identity_ = identity;
    godot::Dictionary value = result("ACCEPTED", true);
    value["sort_workspace_bytes_per_view"] =
        static_cast<std::int64_t>(
            config.sort_workspace_bytes_per_view);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::
configure_overlap_limit_for_test(
    const godot::String& device_identity,
    std::int64_t overlap_pairs_per_view) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (overlap_pairs_per_view <= 0) {
        return result("INVALID_TEST_OVERLAP_LIMIT");
    }
    const std::string identity = utf8_string(device_identity);
    std::scoped_lock lock(mutex_);
    if (lifecycle_) {
        return result("ALREADY_CONFIGURED");
    }
    // Only the per-view overlap ceiling is overridden. The approved
    // reference-high budget remains the authority for every other field.
    GaussianRendererBudgetConfig config =
        gaussian_renderer_reference_high_budget();
    config.overlap_pairs_per_view =
        static_cast<std::uint64_t>(overlap_pairs_per_view);
    auto creation = create_gaussian_renderer_lifecycle(
        identity, config);
    if (!creation.accepted()) {
        return result(
            gaussian_lifecycle_result_name(creation.result));
    }
    lifecycle_ = std::move(creation.lifecycle);
    budget_config_ = config;
    device_identity_ = identity;
    godot::Dictionary value = result("ACCEPTED", true);
    value["overlap_pairs_per_view"] =
        static_cast<std::int64_t>(
            config.overlap_pairs_per_view);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::
configure_upload_frame_limit_for_test(
    const godot::String& device_identity,
    std::int64_t upload_bytes_per_frame) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (upload_bytes_per_frame <= 0) {
        return result("INVALID_TEST_UPLOAD_FRAME_LIMIT");
    }
    const std::string identity = utf8_string(device_identity);
    std::scoped_lock lock(mutex_);
    if (lifecycle_) {
        return result("ALREADY_CONFIGURED");
    }
    GaussianRendererBudgetConfig config =
        gaussian_renderer_reference_high_budget();
    config.upload_bytes_per_frame =
        static_cast<std::uint64_t>(upload_bytes_per_frame);
    auto creation = create_gaussian_renderer_lifecycle(
        identity, config);
    if (!creation.accepted()) {
        return result(
            gaussian_lifecycle_result_name(creation.result));
    }
    lifecycle_ = std::move(creation.lifecycle);
    budget_config_ = config;
    device_identity_ = identity;
    godot::Dictionary value = result("ACCEPTED", true);
    value["upload_bytes_per_frame"] =
        static_cast<std::int64_t>(
            config.upload_bytes_per_frame);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::configure_budget_boundary_for_test(
    const godot::String& device_identity,
    std::int64_t total_device_budget_bytes,
    std::int64_t transition_reserve_limit_bytes,
    std::int64_t resident_bytes,
    std::int64_t staging_bytes,
    std::int64_t quarantined_bytes,
    std::int64_t sort_workspace_bytes_per_view,
    std::int64_t maximum_active_views) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (total_device_budget_bytes <= 0 ||
        transition_reserve_limit_bytes <= 0 || resident_bytes <= 0 ||
        staging_bytes <= 0 || quarantined_bytes <= 0 ||
        sort_workspace_bytes_per_view <= 0 || maximum_active_views <= 0) {
        return result("INVALID_TEST_BUDGET_BOUNDARY");
    }
    const std::string identity = utf8_string(device_identity);
    std::scoped_lock lock(mutex_);
    if (lifecycle_) {
        return result("ALREADY_CONFIGURED");
    }
    GaussianRendererBudgetConfig config =
        gaussian_renderer_reference_high_budget();
    config.total_device_budget_bytes =
        static_cast<std::uint64_t>(total_device_budget_bytes);
    config.transition_reserve_limit_bytes =
        static_cast<std::uint64_t>(transition_reserve_limit_bytes);
    config.resident_bytes =
        static_cast<std::uint64_t>(resident_bytes);
    config.staging_bytes =
        static_cast<std::uint64_t>(staging_bytes);
    config.quarantined_bytes =
        static_cast<std::uint64_t>(quarantined_bytes);
    config.sort_workspace_bytes_per_view =
        static_cast<std::uint64_t>(sort_workspace_bytes_per_view);
    config.maximum_active_views =
        static_cast<std::uint32_t>(maximum_active_views);
    // Keep the frame cap inside the smaller staging pool, otherwise the
    // validator rejects the relationship before the boundary under test is
    // ever reached.
    if (config.upload_bytes_per_frame > config.staging_bytes) {
        config.upload_bytes_per_frame = config.staging_bytes;
    }
    // The reference-high classes start at 256 KiB, which forces the resident,
    // staging and quarantine pools to be far larger than a small fixture ever
    // uses. The test boundary therefore derives a bounded power-of-two ladder
    // ending at the requested cap. Small DG-5B fixtures still receive the
    // original 256-byte start, while controlled production-sized fixtures can
    // exercise page and transition admission without being rejected merely
    // because the test-only ladder has eleven entries.
    std::uint64_t page_cap = config.maximum_page_bytes;
    page_cap = std::min(page_cap, config.staging_bytes);
    page_cap = std::min(page_cap, config.resident_bytes);
    if (page_cap < 256) {
        return result("TEST_BUDGET_BOUNDARY_NO_PAGE_CLASS_FITS");
    }
    const std::uint64_t maximum_page_class =
        std::bit_floor(page_cap);
    std::uint64_t minimum_page_class = maximum_page_class;
    std::uint32_t requested_class_count = 1;
    while (minimum_page_class > 256 &&
           requested_class_count <
               config.page_size_classes_bytes.size()) {
        minimum_page_class /= 2;
        ++requested_class_count;
    }
    config.page_size_classes_bytes.fill(0);
    std::uint32_t class_count = 0;
    for (std::uint64_t page_class = minimum_page_class;
         page_class <= maximum_page_class &&
         class_count < requested_class_count;
         page_class *= 2) {
        config.page_size_classes_bytes[class_count] = page_class;
        ++class_count;
    }
    if (class_count == 0) {
        return result("TEST_BUDGET_BOUNDARY_NO_PAGE_CLASS_FITS");
    }
    config.page_size_class_count = class_count;
    config.maximum_page_bytes =
        config.page_size_classes_bytes[class_count - 1];
    if (config.incremental_transition_workspace_bytes_per_view >
        config.transition_reserve_limit_bytes /
            static_cast<std::uint64_t>(maximum_active_views)) {
        config.incremental_transition_workspace_bytes_per_view =
            config.transition_reserve_limit_bytes /
            static_cast<std::uint64_t>(maximum_active_views);
    }
    auto creation = create_gaussian_renderer_lifecycle(
        identity, config);
    if (!creation.accepted()) {
        godot::Dictionary value = result(
            gaussian_lifecycle_result_name(creation.result));
        value["total_device_budget_bytes"] =
            total_device_budget_bytes;
        value["transition_reserve_limit_bytes"] =
            transition_reserve_limit_bytes;
        return value;
    }
    lifecycle_ = std::move(creation.lifecycle);
    budget_config_ = config;
    device_identity_ = identity;
    godot::Dictionary value = result("ACCEPTED", true);
    value["total_device_budget_bytes"] = static_cast<std::int64_t>(
        config.total_device_budget_bytes);
    value["transition_reserve_limit_bytes"] =
        static_cast<std::int64_t>(
            config.transition_reserve_limit_bytes);
    value["maximum_page_bytes"] = static_cast<std::int64_t>(
        config.maximum_page_bytes);
    value["upload_bytes_per_frame"] = static_cast<std::int64_t>(
        config.upload_bytes_per_frame);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::inject_fatal_device_failure_for_test(
    const godot::String& reason) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    const std::string typed_reason = utf8_string(reason);
    if (typed_reason != "RENDERING_DEVICE_UNAVAILABLE" &&
        typed_reason != "BUFFER_UPDATE_FAILED" &&
        typed_reason != "COMPLETION_REQUEST_FAILED") {
        // Restricted to the statuses production can actually latch, so the
        // fixture cannot invent a failure mode the runtime never produces.
        return result("INVALID_TEST_DEVICE_FAILURE_REASON");
    }
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    latch_device_fatal_locked(typed_reason.c_str());
    godot::Dictionary value = result("ACCEPTED", true);
    value["device_fatal_status"] =
        godot::String::utf8(device_fatal_status_.c_str());
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::configure_completion_delay_for_test(
    std::int64_t frame_count) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (frame_count < 0 || frame_count > 120) {
        return result("INVALID_TEST_COMPLETION_DELAY");
    }
    std::scoped_lock lock(mutex_);
    if (!held_completion_proofs_.empty()) {
        return result("TEST_COMPLETION_ALREADY_HELD");
    }
    completion_delay_frames_for_test_ =
        static_cast<std::uint64_t>(frame_count);
    godot::Dictionary value = result("ACCEPTED", true);
    value["frame_count"] = frame_count;
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::
configure_retirement_completion_delay_for_test(
    std::int64_t frame_count) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (frame_count < 0 || frame_count > 120) {
        return result(
            "INVALID_TEST_RETIREMENT_COMPLETION_DELAY");
    }
    std::scoped_lock lock(mutex_);
    if (!held_completion_proofs_.empty()) {
        return result("TEST_COMPLETION_ALREADY_HELD");
    }
    retirement_completion_delay_frames_for_test_ =
        static_cast<std::uint64_t>(frame_count);
    godot::Dictionary value = result("ACCEPTED", true);
    value["frame_count"] = frame_count;
    value["purpose"] = "page_retirement";
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::pump_completion_delay_for_test() {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    godot::Engine* engine = godot::Engine::get_singleton();
    const std::int32_t signed_frame =
        engine == nullptr ? 0 : engine->get_frames_drawn();
    const std::uint64_t current_frame =
        signed_frame < 0
            ? 0
            : static_cast<std::uint64_t>(signed_frame);
    std::scoped_lock lock(mutex_);
    std::uint64_t completed = 0;
    for (auto held = held_completion_proofs_.begin();
         held != held_completion_proofs_.end();) {
        if (current_frame <=
            held->second.release_after_frame) {
            ++held;
            continue;
        }
        const std::int64_t submission_id =
            static_cast<std::int64_t>(held->first);
        godot::PackedByteArray data =
            std::move(held->second.data);
        held = held_completion_proofs_.erase(held);
        complete_proof_locked(data, submission_id);
        ++completed;
    }
    godot::Dictionary value = result("ACCEPTED", true);
    value["current_frame"] =
        static_cast<std::int64_t>(current_frame);
    value["completed_count"] =
        static_cast<std::int64_t>(completed);
    value["held_count"] = static_cast<std::int64_t>(
        held_completion_proofs_.size());
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::
configure_completion_callback_drop_for_test(
    std::int64_t callback_count) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (callback_count < 0 || callback_count > 16) {
        return result("INVALID_TEST_COMPLETION_CALLBACK_DROP");
    }
    std::scoped_lock lock(mutex_);
    if (completion_callback_drop_remaining_for_test_ != 0) {
        return result("TEST_COMPLETION_CALLBACK_DROP_ACTIVE");
    }
    completion_callback_drop_remaining_for_test_ =
        static_cast<std::uint64_t>(callback_count);
    godot::Dictionary value = result("ACCEPTED", true);
    value["callback_count"] = callback_count;
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::configure_upload_failure_for_test(
    const godot::String& content_identity,
    std::int64_t failure_count) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (content_identity.is_empty() ||
        failure_count < 0 || failure_count > 16) {
        return result("INVALID_TEST_UPLOAD_FAILURE");
    }
    std::scoped_lock lock(mutex_);
    upload_failure_identity_for_test_ =
        utf8_string(content_identity);
    upload_failure_last_injected_identity_for_test_.clear();
    upload_failure_remaining_for_test_ =
        static_cast<std::uint64_t>(failure_count);
    upload_failure_injected_for_test_ = 0;
    godot::Dictionary value = result("ACCEPTED", true);
    value["content_identity"] = content_identity;
    value["failure_count"] = failure_count;
    return value;
}
#endif

godot::Array GodotGaussianRendererRuntime::poll_publications() {
    std::scoped_lock lock(mutex_);
    godot::Array result_value = publications_.duplicate();
    publications_.clear();
    return result_value;
}

godot::Array GodotGaussianRendererRuntime::poll_retirements() {
    std::scoped_lock lock(mutex_);
    godot::Array result_value = retirements_.duplicate();
    retirements_.clear();
    return result_value;
}

godot::Dictionary
GodotGaussianRendererRuntime::publish_occlusion_presented_target(
    const std::int64_t tileset_node_id,
    const std::int64_t tileset_generation,
    const godot::Dictionary& evidence_dictionary,
    const godot::Projection& world_to_view,
    const godot::Projection& view_to_clip,
    const std::int64_t presented_frame) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (tileset_node_id <= 0 || tileset_generation <= 0 ||
        tileset_generation >
            static_cast<std::int64_t>(
                std::numeric_limits<std::uint32_t>::max()) ||
        presented_frame <= 0) {
        return result("INVALID_OCCLUSION_PRESENTATION");
    }
    GaussianOcclusionProjectionContext context;
    if (!parse_occlusion_evidence(
            evidence_dictionary,
            context.source.evidence) ||
        context.source.evidence.tileset_generation !=
            static_cast<std::uint32_t>(tileset_generation)) {
        return result("INVALID_OCCLUSION_EVIDENCE");
    }
    context.source.presented_frame =
        static_cast<std::uint64_t>(presented_frame);
    context.world_to_view = projection_values_f64(world_to_view);
    context.view_to_clip = projection_values_f64(view_to_clip);
    if (!gaussian_occlusion_extract_reverse_z_near_plane(
            context.view_to_clip,
            context.near_plane)) {
        return result("INVALID_OCCLUSION_PROJECTION");
    }
    context.width = context.source.evidence.internal_render_width;
    context.height = context.source.evidence.internal_render_height;

    const GaussianOcclusionRenderAcquireResult acquired =
        publish_and_acquire_gaussian_occlusion_queries(
            static_cast<std::uint64_t>(tileset_node_id),
            static_cast<std::uint32_t>(tileset_generation),
            context);
    const char* status = gaussian_occlusion_render_registry_result_name(
        acquired.result);
    if (acquired.result !=
        GaussianOcclusionRenderRegistryResult::accepted) {
        return result(
            status,
            acquired.result ==
                GaussianOcclusionRenderRegistryResult::no_query_batch);
    }

    const std::uint32_t query_count = static_cast<std::uint32_t>(
        acquired.encoded.records.size());
    const std::uint32_t grid_width =
        (context.width + gaussian_occlusion_macro_cell_size - 1) /
        gaussian_occlusion_macro_cell_size;
    const std::uint32_t grid_height =
        (context.height + gaussian_occlusion_macro_cell_size - 1) /
        gaussian_occlusion_macro_cell_size;
    const std::uint32_t cell_count = grid_width * grid_height;
    constexpr std::uint32_t header_bytes = 64;
    constexpr std::uint32_t result_record_bytes = 80;

    godot::PackedByteArray query_bytes;
    query_bytes.resize(static_cast<std::int64_t>(
        query_count * sizeof(GaussianOcclusionGpuQueryRecord)));
    std::memcpy(
        query_bytes.ptrw(),
        acquired.encoded.records.data(),
        static_cast<std::size_t>(query_bytes.size()));

    godot::PackedByteArray result_bytes;
    result_bytes.resize(header_bytes + query_count * result_record_bytes);
    result_bytes.fill(0);
    encode_u32(result_bytes, 0, cell_count);
    encode_u32(result_bytes, 16, acquired.encoded.batch_serial);
    encode_u32(result_bytes, 20, query_count);
    encode_u32(result_bytes, 24, query_count);

    godot::PackedByteArray push_constants;
    push_constants.resize(64);
    push_constants.fill(0);
    encode_u32(push_constants, 0, 1);
    encode_u32(push_constants, 4, context.width);
    encode_u32(push_constants, 8, context.height);
    encode_u32(push_constants, 12, grid_width);
    encode_u32(push_constants, 16, grid_height);
    encode_u32(push_constants, 20, query_count);
    encode_u32(push_constants, 24, query_count);
    encode_u32(push_constants, 28, acquired.encoded.batch_serial);
    encode_u32(
        push_constants,
        32,
        std::numeric_limits<std::uint32_t>::max());
    push_constants.encode_float(36, acquired.opaque_threshold);
    push_constants.encode_float(40, context.near_plane);
    push_constants.encode_float(44, acquired.depth_epsilon_view_units);
    encode_u32(push_constants, 48, context.width * context.height);
    encode_u32(push_constants, 52, cell_count);
    encode_u32(push_constants, 56, query_count);
    encode_u32(
        push_constants,
        60,
        static_cast<std::uint32_t>(result_bytes.size() / 4));

    godot::Dictionary value = result(status, true);
    value["batch_serial"] =
        static_cast<std::int64_t>(acquired.encoded.batch_serial);
    value["query_count"] = static_cast<std::int64_t>(query_count);
    value["query_bytes"] = query_bytes;
    value["result_initial_bytes"] = result_bytes;
    value["push_constants"] = push_constants;
    value["completion_presented_frame"] = presented_frame;
    value["projected_queries"] =
        static_cast<std::int64_t>(acquired.encoded.projected_queries);
    value["near_plane_fail_open"] = static_cast<std::int64_t>(
        acquired.encoded.near_plane_fail_open);
    value["viewport_fail_open"] = static_cast<std::int64_t>(
        acquired.encoded.viewport_fail_open);
    value["invalid_fail_open"] = static_cast<std::int64_t>(
        acquired.encoded.invalid_fail_open);
    return value;
}

godot::Dictionary
GodotGaussianRendererRuntime::publish_occlusion_unavailable(
    const std::int64_t tileset_node_id,
    const std::int64_t tileset_generation) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (tileset_node_id <= 0 || tileset_generation <= 0 ||
        tileset_generation >
            static_cast<std::int64_t>(
                std::numeric_limits<std::uint32_t>::max())) {
        return result("INVALID_OCCLUSION_OWNER");
    }
    const GaussianOcclusionRenderRegistryResult published =
        publish_gaussian_occlusion_unavailable(
            static_cast<std::uint64_t>(tileset_node_id),
            static_cast<std::uint32_t>(tileset_generation));
    return result(
        gaussian_occlusion_render_registry_result_name(published),
        published == GaussianOcclusionRenderRegistryResult::accepted);
}

godot::Dictionary
GodotGaussianRendererRuntime::submit_occlusion_query_completion(
    const std::int64_t tileset_node_id,
    const std::int64_t tileset_generation,
    const std::int64_t batch_serial,
    const std::int64_t completion_presented_frame,
    const godot::PackedByteArray& bytes) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (tileset_node_id <= 0 || tileset_generation <= 0 ||
        tileset_generation >
            static_cast<std::int64_t>(
                std::numeric_limits<std::uint32_t>::max()) ||
        batch_serial <= 0 || batch_serial >
            static_cast<std::int64_t>(
                std::numeric_limits<std::uint32_t>::max()) ||
        completion_presented_frame <= 0) {
        return result("INVALID_OCCLUSION_COMPLETION");
    }
    GaussianOcclusionCompletedBatch completed;
    if (!decode_occlusion_completion(
            bytes,
            static_cast<std::uint32_t>(batch_serial),
            static_cast<std::uint64_t>(completion_presented_frame),
            completed)) {
        (void)fail_gaussian_occlusion_render_batch(
            static_cast<std::uint64_t>(tileset_node_id),
            static_cast<std::uint32_t>(tileset_generation),
            static_cast<std::uint32_t>(batch_serial),
            false);
        return result("INVALID_OCCLUSION_COMPLETION_BYTES");
    }
    const GaussianOcclusionRenderRegistryResult submitted =
        complete_gaussian_occlusion_render_batch(
            static_cast<std::uint64_t>(tileset_node_id),
            static_cast<std::uint32_t>(tileset_generation),
            std::move(completed));
    return result(
        gaussian_occlusion_render_registry_result_name(submitted),
        submitted == GaussianOcclusionRenderRegistryResult::accepted);
}

godot::Dictionary
GodotGaussianRendererRuntime::fail_occlusion_query_batch(
    const std::int64_t tileset_node_id,
    const std::int64_t tileset_generation,
    const std::int64_t batch_serial,
    const bool device_unavailable) {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    if (tileset_node_id <= 0 || tileset_generation <= 0 ||
        tileset_generation >
            static_cast<std::int64_t>(
                std::numeric_limits<std::uint32_t>::max()) ||
        batch_serial <= 0 || batch_serial >
            static_cast<std::int64_t>(
                std::numeric_limits<std::uint32_t>::max())) {
        return result("INVALID_OCCLUSION_BATCH_FAILURE");
    }
    const GaussianOcclusionRenderRegistryResult failed =
        fail_gaussian_occlusion_render_batch(
            static_cast<std::uint64_t>(tileset_node_id),
            static_cast<std::uint32_t>(tileset_generation),
            static_cast<std::uint32_t>(batch_serial),
            device_unavailable);
    return result(
        gaussian_occlusion_render_registry_result_name(failed),
        failed == GaussianOcclusionRenderRegistryResult::accepted);
}

void GodotGaussianRendererRuntime::confirm_occlusion_render_drain(
    const std::int64_t tileset_node_id,
    const std::int64_t tileset_generation) {
    if (!on_render_thread() || tileset_node_id <= 0 ||
        tileset_generation <= 0 || tileset_generation >
            static_cast<std::int64_t>(
                std::numeric_limits<std::uint32_t>::max())) {
        return;
    }
    confirm_gaussian_occlusion_render_owner_drain(
        static_cast<std::uint64_t>(tileset_node_id),
        static_cast<std::uint32_t>(tileset_generation));
}

godot::Dictionary
GodotGaussianRendererRuntime::flush_completion_proofs() {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    godot::RenderingServer* server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    if (device == nullptr) {
        return result("RENDERING_DEVICE_UNAVAILABLE");
    }

    godot::RID flush_source;
    std::uint32_t flush_size = 0;
    std::uint64_t pending_before = 0;
    {
        std::scoped_lock lock(mutex_);
        if (!lifecycle_) {
            return result("NOT_CONFIGURED");
        }
        if (completion_flush_active_) {
            return result("COMPLETION_FLUSH_REENTRANT");
        }
        pending_before =
            static_cast<std::uint64_t>(pending_proofs_.size());
        if (pending_before == 0) {
            godot::Dictionary value = result("ACCEPTED", true);
            value["pending_before"] = static_cast<std::int64_t>(0);
            value["pending_after"] = static_cast<std::int64_t>(0);
            value["freed_buffer_count"] =
                static_cast<std::int64_t>(0);
            return value;
        }

        for (const auto& [submission_id, proof] :
             pending_proofs_) {
            static_cast<void>(submission_id);
            if (proof.owned_buffer.is_valid() &&
                proof.owned_buffer_bytes != 0) {
                flush_source = proof.owned_buffer;
                flush_size = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(
                        proof.owned_buffer_bytes, 4));
                break;
            }
        }
        if (!flush_source.is_valid()) {
            // The stall is device-wide, so any live page is a valid
            // synchronous readback source. This fallback is required for an
            // upload-readiness callback whose page has already entered a
            // separate retirement proof: cancellation removes its upload
            // bookkeeping, but the earlier Godot callback must still be
            // delivered before teardown.
            for (const auto& [identity, page] : pages_) {
                static_cast<void>(identity);
                if (page.buffer.is_valid() &&
                    page.physical_bytes != 0) {
                    flush_source = page.buffer;
                    flush_size = static_cast<std::uint32_t>(
                        std::min<std::uint64_t>(
                            page.physical_bytes, 4));
                    break;
                }
            }
        }
        if (!flush_source.is_valid() || flush_size == 0) {
            godot::Dictionary value =
                result("COMPLETION_FLUSH_SOURCE_UNAVAILABLE");
            value["pending_before"] =
                static_cast<std::int64_t>(pending_before);
            return value;
        }
        completion_flush_active_ = true;
    }

    // A synchronous readback on Godot's main RenderingDevice executes
    // _flush_and_stall_for_all_frames(), which is the engine-owned boundary
    // that delivers every earlier buffer_get_data_async callback. Retirement
    // buffers completed reentrantly are kept alive until this readback returns
    // so the chosen source cannot be freed while the flush is still using it.
    const godot::PackedByteArray flush_data =
        device->buffer_get_data(flush_source, 0, flush_size);
    static_cast<void>(flush_data);

    std::vector<godot::RID> deferred_frees;
    std::uint64_t pending_after = 0;
    {
        std::scoped_lock lock(mutex_);
        completion_flush_active_ = false;
        deferred_frees.swap(
            completion_flush_deferred_frees_);
        pending_after =
            static_cast<std::uint64_t>(pending_proofs_.size());
        ++completion_flush_count_;
    }
    for (const godot::RID& buffer : deferred_frees) {
        if (buffer.is_valid()) {
            device->free_rid(buffer);
        }
    }

    godot::Dictionary value = result(
        pending_after == 0
            ? "ACCEPTED"
            : "COMPLETION_PENDING",
        pending_after == 0);
    value["pending_before"] =
        static_cast<std::int64_t>(pending_before);
    value["pending_after"] =
        static_cast<std::int64_t>(pending_after);
    value["freed_buffer_count"] =
        static_cast<std::int64_t>(deferred_frees.size());
    return value;
}

godot::Dictionary GodotGaussianRendererRuntime::begin_shutdown() {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    // Every overlapping transition must cancel cleanly before shutdown; a
    // single one still retiring blocks the whole device.
    for (auto& [ledger_identity, ledger] : transition_ledgers_) {
        static_cast<void>(ledger_identity);
        if (!ledger) {
            continue;
        }
        if (ledger->cancel_transition() !=
            GaussianTransitionBudgetResult::released) {
            return result("TRANSITION_RETIREMENT_REQUIRED");
        }
        ++transition_cancellation_count_;
    }
    if (!transition_ledgers_.empty()) {
        transition_ledgers_.clear();
        ++transition_aggregate_generation_;
    }
    if (!pages_.empty()) {
        return result("LIVE_PAGE_RETIREMENT_REQUIRED");
    }
    const GaussianLifecycleResult shutdown =
        lifecycle_->begin_shutdown();
    if (shutdown == GaussianLifecycleResult::accepted) {
        shutdown_requested_ = true;
        advance_requested_shutdown_locked();
    }
    return result(
        gaussian_lifecycle_result_name(shutdown),
        shutdown == GaussianLifecycleResult::accepted);
}

godot::Dictionary GodotGaussianRendererRuntime::drain() {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    const GaussianLifecycleResult drained = lifecycle_->drain();
    return result(
        gaussian_lifecycle_result_name(drained),
        drained == GaussianLifecycleResult::accepted);
}

godot::Dictionary GodotGaussianRendererRuntime::finish_shutdown() {
    if (!on_render_thread()) {
        return result("RENDER_THREAD_REQUIRED");
    }
    std::scoped_lock lock(mutex_);
    if (!lifecycle_) {
        return result("NOT_CONFIGURED");
    }
    if (!pending_proofs_.empty()) {
        return result("COMPLETION_PENDING");
    }
    const GaussianLifecycleResult retired =
        lifecycle_->retire_pages();
    if (retired != GaussianLifecycleResult::accepted) {
        return result(gaussian_lifecycle_result_name(retired));
    }
    const GaussianLifecycleResult destroyed =
        lifecycle_->destroy();
    if (destroyed != GaussianLifecycleResult::accepted) {
        return result(gaussian_lifecycle_result_name(destroyed));
    }
    pages_.clear();
    upload_pages_.clear();
    pending_upload_slices_.clear();
    readiness_submissions_.clear();
    transition_ledgers_.clear();
    shutdown_requested_ = false;
    return result("ACCEPTED", true);
}

void GodotGaussianRendererRuntime::advance_requested_shutdown_locked() {
    if (!shutdown_requested_ || !lifecycle_) {
        return;
    }
    const GaussianLifecycleSnapshot before = lifecycle_->snapshot();
    if (before.phase == GaussianLifecyclePhase::draining &&
        !before.drained) {
        const GaussianLifecycleResult drained = lifecycle_->drain();
        if (drained == GaussianLifecycleResult::completion_pending) {
            return;
        }
        if (drained != GaussianLifecycleResult::accepted) {
            return;
        }
    }
    const GaussianLifecycleSnapshot drained = lifecycle_->snapshot();
    if (drained.phase != GaussianLifecyclePhase::draining ||
        !drained.drained || !pending_proofs_.empty()) {
        return;
    }
    if (lifecycle_->retire_pages() !=
        GaussianLifecycleResult::accepted) {
        return;
    }
    if (lifecycle_->destroy() != GaussianLifecycleResult::accepted) {
        return;
    }
    pages_.clear();
    upload_pages_.clear();
    pending_upload_slices_.clear();
    readiness_submissions_.clear();
    transition_ledgers_.clear();
    shutdown_requested_ = false;
}

godot::Dictionary GodotGaussianRendererRuntime::snapshot() const {
    std::scoped_lock lock(mutex_);
    std::uint64_t physical_resident_bytes = 0;
    godot::Array page_table;
    for (const auto& [identity, resident] : pages_) {
        physical_resident_bytes += resident.physical_bytes;
        godot::Dictionary page;
        page["content_identity"] =
            godot::String::utf8(identity.c_str());
        page["content_hash"] = godot::String::utf8(
            resident.handle->identity().content_hash.c_str());
        page["layout_version"] = static_cast<std::int64_t>(
            resident.handle->identity().layout_version);
        page["shader_version"] = static_cast<std::int64_t>(
            resident.handle->identity().shader_version);
        page["allocation_id"] = static_cast<std::int64_t>(
            resident.handle->allocation_id());
        page["generation"] = static_cast<std::int64_t>(
            resident.handle->generation());
        page["virtual_offset_bytes"] =
            static_cast<std::int64_t>(
                resident.handle->byte_offset());
        page["class_bytes"] = static_cast<std::int64_t>(
            resident.handle->class_bytes());
        page["physical_bytes"] =
            static_cast<std::int64_t>(resident.physical_bytes);
        page["buffer_offset_bytes"] = 0;
        page["buffer_valid"] = resident.buffer.is_valid();
        page["attribute_upload_count"] =
            static_cast<std::int64_t>(
                resident.physical_upload_count);
        page["attribute_upload_bytes"] =
            static_cast<std::int64_t>(
                resident.physical_uploaded_bytes);
        page_table.push_back(page);
    }
    std::uint64_t physical_retiring_pages = 0;
    std::uint64_t physical_retiring_bytes = 0;
    for (const auto& [submission_id, proof] : pending_proofs_) {
        static_cast<void>(submission_id);
        if (proof.purpose == ProofPurpose::page_retirement &&
            proof.owned_buffer.is_valid()) {
            ++physical_retiring_pages;
            physical_retiring_bytes += proof.owned_buffer_bytes;
        }
    }
    godot::Dictionary value;
    value["schema"] = "gdspatial-gaussian-runtime-snapshot-v1";
    value["configured"] = static_cast<bool>(lifecycle_);
    value["device_identity"] =
        godot::String::utf8(device_identity_.c_str());
    value["configured_profile_identity"] =
        godot::String::utf8(configured_profile_identity_.c_str());
    value["page_count"] =
        static_cast<std::int64_t>(pages_.size());
    value["physical_resident_page_count"] =
        static_cast<std::int64_t>(pages_.size());
    value["physical_resident_bytes"] =
        static_cast<std::int64_t>(physical_resident_bytes);
    value["physical_retiring_page_count"] =
        static_cast<std::int64_t>(physical_retiring_pages);
    value["physical_retiring_bytes"] =
        static_cast<std::int64_t>(physical_retiring_bytes);
    value["page_table"] = page_table;
    value["pending_upload_slice_count"] =
        static_cast<std::int64_t>(pending_upload_slices_.size());
    value["physical_attribute_upload_count"] =
        static_cast<std::int64_t>(
            physical_attribute_upload_count_);
    value["physical_attribute_upload_bytes"] =
        static_cast<std::int64_t>(
            physical_attribute_upload_bytes_);
    value["source_upload_frame_cap_bytes"] =
        static_cast<std::int64_t>(
            source_upload_frame_cap_bytes_);
    value["upload_last_effective_frame_cap_bytes"] =
        static_cast<std::int64_t>(
            upload_last_effective_frame_cap_bytes_);
    value["upload_last_source_frame_cap_applied"] =
        upload_last_source_frame_cap_applied_;
    value["source_capped_upload_frame_count"] =
        static_cast<std::int64_t>(
            source_capped_upload_frame_count_);
    value["source_capped_upload_submitted_bytes"] =
        static_cast<std::int64_t>(
            source_capped_upload_submitted_bytes_);
    value["source_capped_upload_peak_submitted_bytes"] =
        static_cast<std::int64_t>(
            source_capped_upload_peak_submitted_bytes_);
    if (page_ready_upload_scheduling_) {
        value["page_ready_upload_scheduling"] = true;
        value["page_upload_slice_bytes"] =
            static_cast<std::int64_t>(page_upload_slice_bytes_);
    }
    value["pending_completion_proofs"] =
        static_cast<std::int64_t>(pending_proofs_.size());
    value["queued_publications"] =
        static_cast<std::int64_t>(publications_.size());
    value["queued_retirements"] =
        static_cast<std::int64_t>(retirements_.size());
    value["shutdown_requested"] = shutdown_requested_;
    value["completion_flush_active"] =
        completion_flush_active_;
    value["completion_flush_deferred_free_count"] =
        static_cast<std::int64_t>(
            completion_flush_deferred_frees_.size());
    value["completion_flush_count"] =
        static_cast<std::int64_t>(completion_flush_count_);
    value["completion_callbacks"] =
        static_cast<std::int64_t>(completion_callbacks_);
    {
        const GaussianOcclusionRenderRegistrySnapshot occlusion =
            gaussian_occlusion_render_registry_snapshot();
        godot::Dictionary occlusion_value;
        occlusion_value["active_owners"] =
            static_cast<std::int64_t>(occlusion.active_owners);
        occlusion_value["retiring_owners"] =
            static_cast<std::int64_t>(occlusion.retiring_owners);
        occlusion_value["presented_sources"] =
            static_cast<std::int64_t>(occlusion.presented_sources);
        occlusion_value["pending_callbacks"] =
            static_cast<std::int64_t>(occlusion.pending_callbacks);
        occlusion_value["registrations"] =
            static_cast<std::int64_t>(occlusion.registrations);
        occlusion_value["publications"] =
            static_cast<std::int64_t>(occlusion.publications);
        occlusion_value["unavailable_publications"] =
            static_cast<std::int64_t>(
                occlusion.unavailable_publications);
        occlusion_value["query_batches_acquired"] =
            static_cast<std::int64_t>(
                occlusion.query_batches_acquired);
        occlusion_value["query_batches_completed"] =
            static_cast<std::int64_t>(
                occlusion.query_batches_completed);
        occlusion_value["query_batches_failed"] =
            static_cast<std::int64_t>(
                occlusion.query_batches_failed);
        occlusion_value["stale_publications"] =
            static_cast<std::int64_t>(occlusion.stale_publications);
        occlusion_value["georeference_invalidations"] =
            static_cast<std::int64_t>(
                occlusion.georeference_invalidations);
        value["occlusion_registry"] = occlusion_value;
    }
    value["completion_liveness_markers_scheduled"] =
        static_cast<std::int64_t>(
            completion_liveness_markers_scheduled_);
    value["completion_proofs_superseded"] =
        static_cast<std::int64_t>(
            completion_proofs_superseded_);
    value["superseded_completion_callbacks"] =
        static_cast<std::int64_t>(
            superseded_completion_callbacks_);
    value["rejected_completion_proofs"] =
        static_cast<std::int64_t>(rejected_completion_proofs_);
    value["stale_completion_callbacks"] =
        static_cast<std::int64_t>(stale_completion_callbacks_);
    value["transition_active"] = !transition_ledgers_.empty();
    value["transition_identity"] = godot::String::utf8(
        transition_ledgers_.empty()
            ? ""
            : transition_ledgers_.begin()->first.c_str());
    value["active_transition_count"] =
        static_cast<std::int64_t>(transition_ledgers_.size());
    value["transition_aggregate_generation"] =
        static_cast<std::int64_t>(
            transition_aggregate_generation_);
    {
        // Device-level view across every overlapping transition: shared
        // immutable pages counted once, per-view workspaces per view.
        const DeviceTransitionAggregate live =
            aggregate_device_transitions_locked(nullptr, std::string());
        godot::Dictionary live_value;
        live_value["device_peak_bytes"] =
            static_cast<std::int64_t>(live.device_peak_bytes);
        live_value["transition_reserve_bytes"] =
            static_cast<std::int64_t>(live.transition_reserve_bytes);
        live_value["distinct_entries"] =
            static_cast<std::int64_t>(live.distinct_entries);
        live_value["shared_entries_counted_once"] =
            static_cast<std::int64_t>(
                live.shared_entries_counted_once);
        live_value["active_transitions"] =
            static_cast<std::int64_t>(live.active_transitions);
        value["device_transition_aggregate"] = live_value;

        // The instantaneous view above is almost always zero when sampled,
        // because transitions are far shorter than any practical sampling
        // interval. The peak is what a concurrent-transition report needs.
        godot::Dictionary peak_value;
        peak_value["device_peak_bytes"] = static_cast<std::int64_t>(
            device_transition_peak_.device_peak_bytes);
        peak_value["transition_reserve_bytes"] = static_cast<std::int64_t>(
            device_transition_peak_.transition_reserve_bytes);
        peak_value["distinct_entries"] = static_cast<std::int64_t>(
            device_transition_peak_.distinct_entries);
        peak_value["shared_entries_counted_once"] = static_cast<std::int64_t>(
            device_transition_peak_.shared_entries_counted_once);
        peak_value["active_transitions"] = static_cast<std::int64_t>(
            device_transition_peak_.active_transitions);
        peak_value["fields_maxed_independently"] = true;
        value["device_transition_aggregate_peak"] = peak_value;
    }
    {
        godot::Array active_value;
        for (const auto& [ledger_identity, ledger] :
             transition_ledgers_) {
            if (!ledger) {
                continue;
            }
            godot::Dictionary row;
            row["transition_identity"] =
                godot::String::utf8(ledger_identity.c_str());
            row["ledger"] = transition_snapshot_dictionary(
                ledger->snapshot());
            active_value.push_back(row);
        }
        value["active_transitions"] = active_value;
    }
    value["transition_admission_count"] =
        static_cast<std::int64_t>(
            transition_admission_count_);
    value["transition_budget_rejection_count"] =
        static_cast<std::int64_t>(
            transition_budget_rejection_count_);
    value["transition_cancellation_count"] =
        static_cast<std::int64_t>(
            transition_cancellation_count_);
    value["configured_total_device_budget_bytes"] =
        static_cast<std::int64_t>(
            budget_config_.total_device_budget_bytes);
    value["configured_resident_bytes"] =
        static_cast<std::int64_t>(
            budget_config_.resident_bytes);
    value["configured_staging_bytes"] =
        static_cast<std::int64_t>(
            budget_config_.staging_bytes);
    value["configured_upload_bytes_per_frame"] =
        static_cast<std::int64_t>(
            budget_config_.upload_bytes_per_frame);
    value["configured_transition_reserve_limit_bytes"] =
        static_cast<std::int64_t>(
            budget_config_.transition_reserve_limit_bytes);
    value["configured_quarantined_bytes"] =
        static_cast<std::int64_t>(
            budget_config_.quarantined_bytes);
    value["configured_maximum_page_bytes"] =
        static_cast<std::int64_t>(
            budget_config_.maximum_page_bytes);
    value["configured_maximum_pending_uploads"] =
        static_cast<std::int64_t>(
            budget_config_.maximum_pending_uploads);
    value["configured_incremental_transition_workspace_bytes_per_view"] =
        static_cast<std::int64_t>(
            budget_config_
                .incremental_transition_workspace_bytes_per_view);
    godot::Array configured_page_size_classes;
    for (std::uint32_t index = 0;
         index < budget_config_.page_size_class_count;
         ++index) {
        configured_page_size_classes.push_back(
            static_cast<std::int64_t>(
                budget_config_.page_size_classes_bytes[index]));
    }
    value["configured_page_size_classes_bytes"] =
        configured_page_size_classes;
    // Per-view ceilings are published so the GDScript paged path can derive
    // its admission gates from the approved budget instead of re-declaring
    // the values as its own constants.
    value["configured_maximum_active_views"] =
        static_cast<std::int64_t>(
            budget_config_.maximum_active_views);
    value["configured_sort_workspace_bytes_per_view"] =
        static_cast<std::int64_t>(
            budget_config_.sort_workspace_bytes_per_view);
    value["configured_overlap_pairs_per_view"] =
        static_cast<std::int64_t>(
            budget_config_.overlap_pairs_per_view);
    // Production telemetry: owners need a stable, observable failure state,
    // not just a rejected call.
    value["device_fatal"] = device_fatal_;
    value["device_fatal_status"] =
        godot::String::utf8(device_fatal_status_.c_str());
    value["device_fatal_rejection_count"] =
        static_cast<std::int64_t>(device_fatal_rejection_count_);
    value["last_transition"] =
        last_transition_snapshot_.duplicate(true);
    if (!transition_ledgers_.empty()) {
        // Retained for existing consumers: the first active ledger. Callers
        // needing the whole picture read `active_transitions`.
        value["transition_ledger"] =
            transition_snapshot_dictionary(
                transition_ledgers_.begin()->second->snapshot());
    }
#ifdef GDSPATIAL_GAUSSIAN_TEST_HOOKS
    value["test_hooks_enabled"] = true;
    value["test_completion_delay_frames"] =
        static_cast<std::int64_t>(
            completion_delay_frames_for_test_);
    value["test_retirement_completion_delay_frames"] =
        static_cast<std::int64_t>(
            retirement_completion_delay_frames_for_test_);
    value["test_completion_callback_drop_remaining"] =
        static_cast<std::int64_t>(
            completion_callback_drop_remaining_for_test_);
    value["test_completion_callback_drop_count"] =
        static_cast<std::int64_t>(
            completion_callback_drop_count_for_test_);
    value["test_held_completion_proofs"] =
        static_cast<std::int64_t>(
            held_completion_proofs_.size());
    godot::Array held_completion_entries;
    for (const auto& [submission_id, held] :
         held_completion_proofs_) {
        const auto pending = pending_proofs_.find(submission_id);
        if (pending == pending_proofs_.end()) {
            continue;
        }
        godot::String purpose;
        switch (pending->second.purpose) {
        case ProofPurpose::upload_readiness:
            purpose = "upload_readiness";
            break;
        case ProofPurpose::page_retirement:
            purpose = "page_retirement";
            break;
        case ProofPurpose::completion_marker:
            purpose = "completion_marker";
            break;
        }
        godot::Dictionary entry;
        entry["submission_id"] =
            static_cast<std::int64_t>(submission_id);
        entry["purpose"] = purpose;
        entry["content_identity"] = godot::String::utf8(
            pending->second.content_identity.c_str());
        entry["generation"] = static_cast<std::int64_t>(
            pending->second.generation);
        entry["expected_bytes"] = static_cast<std::int64_t>(
            pending->second.expected_bytes);
        entry["callback_frame"] = static_cast<std::int64_t>(
            held.callback_frame);
        entry["release_after_frame"] =
            static_cast<std::int64_t>(
                held.release_after_frame);
        held_completion_entries.push_back(entry);
    }
    value["test_held_completion_entries"] =
        held_completion_entries;
    value["test_upload_failure_identity"] =
        godot::String::utf8(
            upload_failure_identity_for_test_.c_str());
    value["test_upload_failure_last_injected_identity"] =
        godot::String::utf8(
            upload_failure_last_injected_identity_for_test_.c_str());
    value["test_upload_failure_remaining"] =
        static_cast<std::int64_t>(
            upload_failure_remaining_for_test_);
    value["test_upload_failure_injected"] =
        static_cast<std::int64_t>(
            upload_failure_injected_for_test_);
    if (!held_completion_proofs_.empty()) {
        value["test_oldest_completion_callback_frame"] =
            static_cast<std::int64_t>(
                held_completion_proofs_.begin()
                    ->second.callback_frame);
        value["test_oldest_completion_release_after_frame"] =
            static_cast<std::int64_t>(
                held_completion_proofs_.begin()
                    ->second.release_after_frame);
    }
#endif
    if (lifecycle_) {
        const GaussianLifecycleSnapshot state =
            lifecycle_->snapshot();
        value["phase"] = godot::String::utf8(
            gaussian_lifecycle_phase_name(state.phase).data());
        value["active_pages"] =
            static_cast<std::int64_t>(state.active_pages);
        value["quarantined_pages"] =
            static_cast<std::int64_t>(state.quarantined_pages);
        value["resident_capacity_bytes"] =
            static_cast<std::int64_t>(
                state.resident_capacity_bytes);
        value["active_bytes"] =
            static_cast<std::int64_t>(state.active_bytes);
        value["quarantined_bytes"] =
            static_cast<std::int64_t>(state.quarantined_bytes);
        value["total_free_bytes"] =
            static_cast<std::int64_t>(state.total_free_bytes);
        value["largest_free_block_bytes"] =
            static_cast<std::int64_t>(
                state.largest_free_block_bytes);
        value["free_block_count"] =
            static_cast<std::int64_t>(state.free_block_count);
        value["allocation_alignment_bytes"] =
            static_cast<std::int64_t>(
                state.allocation_alignment_bytes);
        value["external_fragmentation_ratio_scaled"] =
            static_cast<std::int64_t>(
                state.external_fragmentation_ratio_scaled);
        value["external_fragmentation_ratio_limit_scaled"] =
            static_cast<std::int64_t>(
                state.external_fragmentation_ratio_limit_scaled);
        value["fragmentation_threshold_breach_count"] =
            static_cast<std::int64_t>(
                state.fragmentation_threshold_breach_count);
        value["fragmentation_threshold_breached"] =
            state.fragmentation_threshold_breached;
        value["allocation_count"] =
            static_cast<std::int64_t>(state.allocation_count);
        value["budget_rejection_count"] =
            static_cast<std::int64_t>(
                state.budget_rejection_count);
        value["fragmented_rejection_count"] =
            static_cast<std::int64_t>(
                state.fragmented_rejection_count);
        value["staging_committed_bytes"] =
            static_cast<std::int64_t>(
                state.staging_committed_bytes);
        value["staging_peak_bytes"] =
            static_cast<std::int64_t>(
                state.staging_peak_bytes);
        value["pending_readiness"] =
            static_cast<std::int64_t>(state.pending_readiness);
        value["upload_binding_count"] =
            static_cast<std::int64_t>(state.upload_binding_count);
        value["upload_bytes_per_frame"] =
            static_cast<std::int64_t>(state.upload_bytes_per_frame);
        value["upload_frames_submitted"] =
            static_cast<std::int64_t>(
                state.upload_frames_submitted);
        value["upload_last_frame_submitted_bytes"] =
            static_cast<std::int64_t>(
                state.upload_last_frame_submitted_bytes);
        value["upload_peak_frame_submitted_bytes"] =
            static_cast<std::int64_t>(
                state.upload_peak_frame_submitted_bytes);
        value["upload_scheduling_epoch"] =
            static_cast<std::int64_t>(state.upload_scheduling_epoch);
        value["queued_upload_count_by_priority"] =
            upload_priority_values_dictionary(
                state.queued_upload_count_by_priority);
        value["queued_upload_bytes_by_priority"] =
            upload_priority_values_dictionary(
                state.queued_upload_bytes_by_priority);
        value["oldest_queue_age_frames_by_tier"] =
            upload_priority_values_dictionary(
                state.oldest_queue_age_frames_by_priority);
        value["submitted_slice_count_by_priority"] =
            upload_priority_values_dictionary(
                state.submitted_slice_count_by_priority);
        value["starved_frame_count_by_priority"] =
            upload_priority_values_dictionary(
                state.starved_frame_count_by_priority);
        value["upload_priority_update_count"] =
            static_cast<std::int64_t>(
                state.upload_priority_update_count);
        value["stale_upload_priority_update_count"] =
            static_cast<std::int64_t>(
                state.stale_upload_priority_update_count);
        value["conflicting_upload_priority_update_count"] =
            static_cast<std::int64_t>(
                state.conflicting_upload_priority_update_count);
        value["completion_watermark"] =
            static_cast<std::int64_t>(state.completion_watermark);
        value["terminal_zero"] = state.terminal_zero();
    }
    return value;
}

const GodotGaussianRuntimeIdentity&
godot_gaussian_renderer_runtime_identity() noexcept {
    static constexpr GodotGaussianRuntimeIdentity identity{
        "gdspatial.gaussian.godot_renderer_runtime.internal.v1",
        singleton_name,
        "RenderingDevice.buffer_get_data_async/frame_fence",
        false,
    };
    return identity;
}

bool initialize_godot_gaussian_renderer_runtime() {
    godot::Engine* engine = godot::Engine::get_singleton();
    if (engine == nullptr) {
        return false;
    }
    if (process_runtime != nullptr) {
        return engine->has_singleton(singleton_name);
    }
    process_runtime = memnew(GodotGaussianRendererRuntime);
    engine->register_singleton(singleton_name, process_runtime);
    return engine->has_singleton(singleton_name);
}

bool shutdown_godot_gaussian_renderer_runtime() {
    godot::Engine* engine = godot::Engine::get_singleton();
    if (engine == nullptr) {
        return false;
    }
    if (process_runtime == nullptr) {
        return true;
    }
    const godot::Dictionary state = process_runtime->snapshot();
    if (static_cast<std::int64_t>(
            state["pending_completion_proofs"]) != 0) {
        return false;
    }
    if (static_cast<bool>(state["configured"]) &&
        (godot::String(state["phase"]) != "destroyed" ||
         !static_cast<bool>(state["terminal_zero"]))) {
        return false;
    }
    if (engine->has_singleton(singleton_name)) {
        engine->unregister_singleton(singleton_name);
    }
    memdelete(process_runtime);
    process_runtime = nullptr;
    return true;
}

} // namespace gdspatial::gaussian
