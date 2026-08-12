#[compute]
#version 460

#define GROUP_DECISION_ACCEPTED (1u)
#define GROUP_DECISION_REJECTED (2u)
#define FLAG_GROUP_ORDER (16u)

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(std430, set = 0, binding = 0) restrict buffer TelemetryBuffer {
	uint layout_version;
	uint generation;
	uint resident_splats;
	uint visible_splats;
	uint requested_pairs;
	uint admitted_pairs;
	uint emitted_pairs;
	uint dropped_pairs;
	uint pair_capacity;
	uint workspace_bytes;
	uint high_water;
	uint invalid_projection_splats;
	uint flags;
	uint grid_x;
	uint grid_y;
	uint first_dropped_splat;
	uint group_layout_version;
	uint group_submission_serial;
	uint group_view_generation;
	uint group_expected_batches;
	uint group_count_completed;
	uint group_full_completed;
	uint group_decision;
	uint group_flags;
	uint group_requested_low;
	uint group_requested_high;
	uint group_admitted_low;
	uint group_admitted_high;
	uint group_emitted_low;
	uint group_emitted_high;
	uint group_rejected_low;
	uint group_rejected_high;
} telemetry;

// Two tightly packed VkDispatchIndirectCommand records. A rejected or stale
// group must zero both records before the later sort/boundary lists execute;
// emit may have detected an invariant after admission already published a
// non-zero pair count.
layout(std430, set = 0, binding = 1) restrict buffer IndirectDispatchBuffer {
	uint indirect_dispatch[6];
};

layout(push_constant) uniform GroupCompletion {
	uint group_batch_index;
	uint group_batch_count;
	uint group_serial;
	uint group_view_generation;
};

void add_u32_to_u64(
	inout uint low,
	inout uint high,
	in uint value
) {
	uint previous = low;
	low += value;
	high += uint(low < previous);
}

void reject_and_disable_indirect() {
	telemetry.group_flags |= FLAG_GROUP_ORDER;
	telemetry.group_decision = GROUP_DECISION_REJECTED;
	for (uint index = 0u; index < 6u; ++index) {
		indirect_dispatch[index] = 0u;
	}
}

void main() {
	bool record_matches =
		telemetry.group_layout_version == 1u &&
		telemetry.group_submission_serial == group_serial &&
		telemetry.group_view_generation == group_view_generation &&
		telemetry.group_expected_batches == group_batch_count &&
		(
			telemetry.group_count_completed ==
				telemetry.group_expected_batches ||
			telemetry.group_count_completed ==
				telemetry.group_full_completed + 1u
		);
	if (!record_matches) {
		reject_and_disable_indirect();
		return;
	}
	if (telemetry.group_full_completed != group_batch_index) {
		telemetry.group_flags |= FLAG_GROUP_ORDER;
	}
	add_u32_to_u64(
		telemetry.group_admitted_low,
		telemetry.group_admitted_high,
		telemetry.admitted_pairs
	);
	add_u32_to_u64(
		telemetry.group_emitted_low,
		telemetry.group_emitted_high,
		telemetry.emitted_pairs
	);
	add_u32_to_u64(
		telemetry.group_rejected_low,
		telemetry.group_rejected_high,
		telemetry.dropped_pairs
	);
	telemetry.group_flags |= telemetry.flags;
	telemetry.group_full_completed += 1u;
	if (
		telemetry.group_flags != 0u ||
		telemetry.group_full_completed >
			telemetry.group_expected_batches
	) {
		telemetry.group_decision = GROUP_DECISION_REJECTED;
		for (uint index = 0u; index < 6u; ++index) {
			indirect_dispatch[index] = 0u;
		}
	} else if (
		telemetry.group_full_completed ==
			telemetry.group_expected_batches
	) {
		telemetry.group_decision = GROUP_DECISION_ACCEPTED;
	}
}
