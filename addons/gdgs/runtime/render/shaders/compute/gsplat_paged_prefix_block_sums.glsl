#[compute]
#version 460

#define FLAG_OVERFLOW (1u)
#define FLAG_COUNTER_SATURATED (2u)
#define FLAG_GROUP_ORDER (16u)
#define SORT_PARTITION_SIZE (4096u)
#define BOUNDARY_WORKGROUP_SIZE (256u)
#define GROUP_LAYOUT_VERSION (1u)
#define GROUP_DECISION_PENDING (0u)
#define GROUP_DECISION_ACCEPTED (1u)
#define GROUP_DECISION_REJECTED (2u)
#define GROUP_PHASE_COUNT (0u)
#define GROUP_PHASE_FULL (1u)
#define GROUP_PHASE_SPECULATIVE (2u)

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(std430, set = 0, binding = 0) restrict buffer BlockSumsBuffer {
	uint block_sums[];
};

layout(std430, set = 0, binding = 1) restrict buffer TelemetryBuffer {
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

layout(std140, set = 0, binding = 2) restrict uniform PrefixConstants {
	uint point_count;
	uint block_count;
	uint capacity;
	uint frame_generation;
	uint grid_width;
	uint grid_height;
	uint allocated_workspace_bytes;
	uint workspace_layout_version;
};

// Two tightly packed VkDispatchIndirectCommand records. Keep this as six
// scalar uint values: a uvec3 array uses a 16-byte std430 stride and would no
// longer match Vulkan's 12-byte command layout.
layout(std430, set = 0, binding = 3) restrict writeonly buffer IndirectDispatchBuffer {
	uint indirect_dispatch[6];
};

layout(push_constant) uniform GroupPass {
	uint group_phase;
	uint group_batch_index;
	uint group_batch_count;
	uint group_serial;
};

uint ceil_div(uint value, uint divisor) {
	return value / divisor + uint((value % divisor) != 0u);
}

void add_u32_to_u64(
	inout uint low,
	inout uint high,
	in uint value
) {
	uint previous = low;
	low += value;
	high += uint(low < previous);
}

void main() {
	uint running_total = 0u;
	uint telemetry_flags = 0u;
	for (uint block_index = 0u; block_index < block_count; ++block_index) {
		uint block_total = block_sums[block_index];
		block_sums[block_index] = running_total;
		if (running_total > 0xffffffffu - block_total) {
			running_total = 0xffffffffu;
			telemetry_flags |= FLAG_COUNTER_SATURATED;
		} else {
			running_total += block_total;
		}
	}

	bool local_batch_fits = running_total <= capacity &&
		(telemetry_flags & FLAG_COUNTER_SATURATED) == 0u;
	bool group_record_matches =
		telemetry.group_layout_version == GROUP_LAYOUT_VERSION &&
		telemetry.group_submission_serial == group_serial &&
		telemetry.group_view_generation == frame_generation &&
		telemetry.group_expected_batches == group_batch_count;
	if (group_phase == GROUP_PHASE_COUNT && group_record_matches) {
		if (telemetry.group_count_completed != group_batch_index) {
			telemetry.group_flags |= FLAG_GROUP_ORDER;
		}
		add_u32_to_u64(
			telemetry.group_requested_low,
			telemetry.group_requested_high,
			running_total
		);
		telemetry.group_flags |= telemetry_flags |
			(local_batch_fits ? 0u : FLAG_OVERFLOW);
		telemetry.group_count_completed += 1u;
		if (group_batch_index + 1u == group_batch_count) {
			bool complete_group =
				telemetry.group_count_completed ==
					telemetry.group_expected_batches &&
				telemetry.group_flags == 0u &&
				local_batch_fits;
			telemetry.group_decision = complete_group
				? GROUP_DECISION_ACCEPTED
				: GROUP_DECISION_REJECTED;
		}
	}
	if (
		group_phase == GROUP_PHASE_SPECULATIVE &&
		group_record_matches
	) {
		if (
			telemetry.group_count_completed != group_batch_index ||
			telemetry.group_full_completed != group_batch_index
		) {
			telemetry.group_flags |= FLAG_GROUP_ORDER;
		}
		add_u32_to_u64(
			telemetry.group_requested_low,
			telemetry.group_requested_high,
			running_total
		);
		telemetry.group_flags |= telemetry_flags |
			(local_batch_fits ? 0u : FLAG_OVERFLOW);
		telemetry.group_count_completed += 1u;
		telemetry.group_decision =
			telemetry.group_flags == 0u && local_batch_fits
				? GROUP_DECISION_ACCEPTED
				: GROUP_DECISION_REJECTED;
	}
	bool full_group_accepted =
		group_phase == GROUP_PHASE_FULL &&
		group_record_matches &&
		telemetry.group_decision == GROUP_DECISION_ACCEPTED &&
		telemetry.group_flags == 0u &&
		telemetry.group_count_completed ==
			telemetry.group_expected_batches;
	bool speculative_batch_accepted =
		group_phase == GROUP_PHASE_SPECULATIVE &&
		group_record_matches &&
		telemetry.group_decision == GROUP_DECISION_ACCEPTED &&
		telemetry.group_flags == 0u &&
		telemetry.group_count_completed == group_batch_index + 1u &&
		telemetry.group_full_completed == group_batch_index;
	bool batch_admitted =
		(full_group_accepted || speculative_batch_accepted) &&
		local_batch_fits;
	uint admitted_count = batch_admitted ? running_total : 0u;
	indirect_dispatch[0] = ceil_div(
		admitted_count,
		SORT_PARTITION_SIZE
	);
	indirect_dispatch[1] = 1u;
	indirect_dispatch[2] = 1u;
	indirect_dispatch[3] = ceil_div(
		admitted_count,
		BOUNDARY_WORKGROUP_SIZE
	);
	indirect_dispatch[4] = 1u;
	indirect_dispatch[5] = 1u;
	telemetry.layout_version = workspace_layout_version;
	telemetry.generation = frame_generation;
	telemetry.resident_splats = point_count;
	telemetry.visible_splats = 0u;
	telemetry.requested_pairs = running_total;
	telemetry.admitted_pairs = 0u;
	telemetry.emitted_pairs = 0u;
	telemetry.dropped_pairs = batch_admitted ? 0u : running_total;
	telemetry.pair_capacity = capacity;
	telemetry.workspace_bytes = allocated_workspace_bytes;
	telemetry.high_water = 0u;
	telemetry.invalid_projection_splats = 0u;
	telemetry.flags = telemetry_flags |
		(local_batch_fits ? 0u : FLAG_OVERFLOW);
	telemetry.grid_x = grid_width;
	telemetry.grid_y = grid_height;
	telemetry.first_dropped_splat =
		batch_admitted ? 0xffffffffu : 0u;
}
