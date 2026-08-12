#[compute]
#version 460

#define FLAG_COMPOSITOR_RANGE (32u)

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(std430, set = 0, binding = 0) restrict readonly buffer HistogramBuffer {
	uint pair_count;
	uint histogram[];
};
layout(std430, set = 0, binding = 1) restrict readonly buffer SortKeysBuffer {
	uvec2 sort_keys[];
};
layout(std430, set = 0, binding = 2) restrict readonly buffer SortValuesBuffer {
	uint sort_values[];
};
layout(std430, set = 0, binding = 3) restrict writeonly buffer PairBuffer {
	uvec2 page_pairs[];
};
// Scalar words avoid two invocations racing on separate members of one uvec2.
layout(std430, set = 0, binding = 4) restrict buffer RangeBuffer {
	uint page_tile_range_words[];
};
layout(std430, set = 0, binding = 5) restrict readonly buffer PageStateBuffer {
	uvec4 page_state;
};
layout(std430, set = 0, binding = 6) restrict buffer TelemetryBuffer {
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

layout(push_constant) uniform PushConstants {
	uint splat_count;
	uint _pad0;
	uint _pad1;
	uint _pad2;
} pc;

void deny() {
	atomicOr(telemetry.group_flags, FLAG_COMPOSITOR_RANGE);
	telemetry.group_decision = 2u;
}

void main() {
	uint id = gl_GlobalInvocationID.x;
	uint base = page_state.x;
	uint count = page_state.y;
	uint page_slot = page_state.z;
	uint page_count = page_state.w;
	if (id >= count) return;
	if (
		page_count == 0u || page_slot >= page_count ||
		count != pair_count || base > telemetry.pair_capacity ||
		count > telemetry.pair_capacity - min(base, telemetry.pair_capacity)
	) {
		deny();
		return;
	}
	uvec2 key = sort_keys[id];
	uint value = sort_values[id];
	uint tile_count = telemetry.grid_x * telemetry.grid_y;
	if (key.x >= tile_count || value >= pc.splat_count) {
		deny();
		return;
	}
	page_pairs[base + id] = uvec2(key.y, value);
	uint range_index = (key.x * page_count + page_slot) * 2u;
	if (id == 0u || sort_keys[id - 1u].x != key.x) {
		uint end = id + 1u;
		while (end < count && sort_keys[end].x == key.x) ++end;
		page_tile_range_words[range_index] = base + id;
		page_tile_range_words[range_index + 1u] = end - id;
	}
}
