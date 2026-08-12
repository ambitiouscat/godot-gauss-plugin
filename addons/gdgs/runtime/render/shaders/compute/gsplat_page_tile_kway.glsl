#[compute]
#version 460

#extension GL_KHR_shader_subgroup_arithmetic: enable

#define TILE_SIZE 16u
#define MAX_PAGES 32u
#define INVALID_INDEX 0xffffffffu
#define MIN_FACTOR 255u
#define MIN_ALPHA (1.0 / 255.0)
#define DEPTH_ALPHA 1e-6
#define INVALID_DEPTH 1e20
#define FLAG_COMPOSITOR_RANGE 32u
#define FLAG_COMPOSITOR_CAPACITY 64u
#define FLAG_COMPOSITOR_PAGE_LIMIT 128u

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

struct RasterizeData {
	vec2 image_pos;
	vec2 pos_xy;
	vec3 conic;
	float pos_z;
	vec4 color;
	vec4 depth_data;
};

layout(std430, set = 0, binding = 0) restrict readonly buffer CulledBuffer {
	RasterizeData culled_buffer[];
};
layout(std430, set = 0, binding = 1) restrict readonly buffer PairBuffer {
	uvec2 page_pairs[];
};
layout(std430, set = 0, binding = 2) restrict readonly buffer RangeBuffer {
	uint page_tile_range_words[];
};
// x = stable physical page ID, y = logical splat base used to recover the
// page-local point index for deterministic cross-stream ordering.
layout(std430, set = 0, binding = 3) restrict readonly buffer StreamInfoBuffer {
	uvec2 page_stream_info[];
};
layout(rgba16f, set = 0, binding = 4) uniform restrict image2D rasterized_image;
layout(r32f, set = 0, binding = 5) uniform restrict image2D rasterized_depth;
layout(std430, set = 0, binding = 6) restrict buffer StatsBuffer {
	uint denied;
	uint required_max;
	uint comparisons;
	uint writes;
} stats;
layout(std430, set = 0, binding = 7) restrict buffer TelemetryBuffer {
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
layout(std430, set = 0, binding = 8) restrict writeonly buffer TargetTileSplatBuffer {
	vec3 splat_pos;
	float num_tile_splats;
};
layout(std430, set = 0, binding = 9) restrict writeonly buffer OcclusionSummaryBuffer {
	uvec4 occlusion_summary_cells[];
};

layout(push_constant) uniform PushConstants {
	uint page_count;
	uint splat_count;
	uint pair_capacity_per_tile;
	uint phase;
	float depth_capture_alpha;
	uint target_tile_id;
	float occlusion_opaque_threshold;
	uint occlusion_enabled;
} pc;

shared uint cursors[MAX_PAGES];
shared uint ends[MAX_PAGES];
shared uint heap_pages[MAX_PAGES];
shared uint heap_size;
shared uint next_splat_index;
shared uint local_comparisons;
shared uint shared_t;
shared uint occlusion_covered_lanes;
shared uint occlusion_maximum_depth_bits;

bool finite_float(float value) {
	return !isnan(value) && !isinf(value);
}

uvec2 range_for(uint tile_id, uint page) {
	uint index = (tile_id * pc.page_count + page) * 2u;
	return uvec2(
		page_tile_range_words[index],
		page_tile_range_words[index + 1u]
	);
}

bool page_before(uint left_page, uint right_page) {
	uvec2 left = page_pairs[cursors[left_page]];
	uvec2 right = page_pairs[cursors[right_page]];
	uvec2 left_info = page_stream_info[left_page];
	uvec2 right_info = page_stream_info[right_page];
	uint left_point_index = left.y - left_info.y;
	uint right_point_index = right.y - right_info.y;
	++local_comparisons;
	return left.x < right.x || (left.x == right.x && (
		left_info.x < right_info.x ||
		(left_info.x == right_info.x && (
			left_point_index < right_point_index ||
			(left_point_index == right_point_index && left_page < right_page)
		))
	));
}

void heap_sift_down(uint root) {
	while (true) {
		uint left = root * 2u + 1u;
		if (left >= heap_size) return;
		uint best = left;
		uint right = left + 1u;
		if (right < heap_size && page_before(heap_pages[right], heap_pages[left])) {
			best = right;
		}
		if (!page_before(heap_pages[best], heap_pages[root])) return;
		uint swap_page = heap_pages[root];
		heap_pages[root] = heap_pages[best];
		heap_pages[best] = swap_page;
		root = best;
	}
}

void publish_denial() {
	if ((stats.denied & 1u) != 0u) atomicOr(telemetry.group_flags, FLAG_COMPOSITOR_CAPACITY);
	if ((stats.denied & 2u) != 0u) atomicOr(telemetry.group_flags, FLAG_COMPOSITOR_RANGE);
	if ((stats.denied & 4u) != 0u) atomicOr(telemetry.group_flags, FLAG_COMPOSITOR_PAGE_LIMIT);
	if (stats.denied != 0u) telemetry.group_decision = 2u;
}

void main() {
	uint lane = gl_LocalInvocationIndex;
	uvec2 dims = uvec2(imageSize(rasterized_image));
	uvec2 tile_grid = (dims + TILE_SIZE - 1u) / TILE_SIZE;
	uint tile_id = gl_WorkGroupID.y * tile_grid.x + gl_WorkGroupID.x;
	uint pair_count = telemetry.group_admitted_low;
	if (
		telemetry.group_admitted_high != 0u ||
		telemetry.group_emitted_high != 0u ||
		telemetry.group_admitted_low != telemetry.group_emitted_low
	) {
		if (lane == 0u) atomicOr(stats.denied, 2u);
		return;
	}
	if (pc.page_count == 0u || pc.page_count > MAX_PAGES) {
		if (lane == 0u) atomicOr(stats.denied, 4u);
		return;
	}

	if (pc.phase == 0u) {
		if (lane != 0u) return;
		uint required = 0u;
		for (uint page = 0u; page < pc.page_count; ++page) {
			uvec2 range = range_for(tile_id, page);
			bool invalid = range.x > pair_count ||
				range.y > pair_count - min(range.x, pair_count);
			if (invalid) {
				atomicOr(stats.denied, 2u);
				continue;
			}
			for (uint pair_index = range.x; pair_index < range.x + range.y; ++pair_index) {
				uint logical_splat = page_pairs[pair_index].y;
				if (
					logical_splat < page_stream_info[page].y ||
					logical_splat >= pc.splat_count
				) {
					atomicOr(stats.denied, 2u);
				}
			}
			if (required > 0xffffffffu - range.y) {
				atomicOr(stats.denied, 2u);
				required = 0xffffffffu;
			} else {
				required += range.y;
			}
		}
		atomicMax(stats.required_max, required);
		if (required > pc.pair_capacity_per_tile) atomicOr(stats.denied, 1u);
		return;
	}

	if (pc.phase != 1u) return;
	if (tile_id == 0u && lane == 0u) {
		// Phase zero has completed for the whole dispatch before this phase is
		// submitted. Reuse the bounded projection high-water telemetry word for
		// the compositor's exact maximum tile demand so the existing async proof
		// can report capacity without a second blocking readback.
		telemetry.high_water = stats.required_max;
		publish_denial();
	}
	if (
		stats.denied != 0u || telemetry.group_flags != 0u ||
		telemetry.group_decision != 1u ||
		telemetry.group_full_completed != telemetry.group_expected_batches
	) return;

	if (lane < pc.page_count) {
		uvec2 range = range_for(tile_id, lane);
		cursors[lane] = range.x;
		ends[lane] = range.x + range.y;
	}
	if (lane == 0u) {
		local_comparisons = 0u;
		heap_size = 0u;
		shared_t = 0xffffffffu;
		occlusion_covered_lanes = 0u;
		occlusion_maximum_depth_bits = 0u;
		for (uint page = 0u; page < pc.page_count; ++page) {
			if (cursors[page] < ends[page]) heap_pages[heap_size++] = page;
		}
		for (int root = int(heap_size / 2u) - 1; root >= 0; --root) {
			heap_sift_down(uint(root));
		}
	}
	barrier();

	uvec2 pixel = gl_WorkGroupID.xy * TILE_SIZE + gl_LocalInvocationID.xy;
	bool pixel_in_bounds = pixel.x < dims.x && pixel.y < dims.y;
	vec3 blended_color = vec3(0.0);
	float t = pixel_in_bounds ? 1.0 : 0.0;
	float first_hit_depth = INVALID_DEPTH;
	float opaque_threshold_depth = INVALID_DEPTH;
	uint num_splats = 0u;
	while (shared_t > MIN_FACTOR) {
		if (lane == 0u) {
			next_splat_index = INVALID_INDEX;
			if (heap_size != 0u) {
				uint best_page = heap_pages[0];
				next_splat_index = page_pairs[cursors[best_page]].y;
				++cursors[best_page];
				if (cursors[best_page] >= ends[best_page]) {
					--heap_size;
					if (heap_size != 0u) heap_pages[0] = heap_pages[heap_size];
				}
				if (heap_size != 0u) heap_sift_down(0u);
				++num_splats;
			}
			shared_t = 0u;
		}
		barrier();
		uint splat_index = next_splat_index;
		if (splat_index == INVALID_INDEX) break;
		if (pixel_in_bounds && t > MIN_ALPHA) {
			RasterizeData data = culled_buffer[splat_index];
			vec2 offset = data.image_pos - vec2(pixel);
			float power = -0.5 * (
				data.conic.x * offset.x * offset.x +
				data.conic.z * offset.y * offset.y
			) - data.conic.y * offset.x * offset.y;
			if (power <= 0.0) {
				float alpha = min(0.99, data.color.a * exp(power));
				if (alpha >= MIN_ALPHA) {
					float next_t = t * (1.0 - alpha);
					if (
						alpha > DEPTH_ALPHA && first_hit_depth == INVALID_DEPTH &&
						(1.0 - next_t) >= pc.depth_capture_alpha
					) first_hit_depth = data.depth_data.x;
					if (
						pc.occlusion_enabled != 0u &&
						opaque_threshold_depth == INVALID_DEPTH &&
						(1.0 - next_t) >= pc.occlusion_opaque_threshold
					) opaque_threshold_depth = data.depth_data.x;
					blended_color += data.color.rgb * alpha * t;
					t = next_t;
				}
			}
		}
		atomicAdd(shared_t, uint(t * float(MIN_FACTOR)));
		barrier();
	}
	if (lane == 0u) atomicAdd(stats.comparisons, local_comparisons);
	if (pc.occlusion_enabled != 0u) {
		bool policy_valid = finite_float(pc.occlusion_opaque_threshold) &&
			pc.occlusion_opaque_threshold >= 0.99 &&
			pc.occlusion_opaque_threshold <= 1.0;
		bool covered = pixel_in_bounds && policy_valid &&
			finite_float(opaque_threshold_depth) &&
			opaque_threshold_depth > 0.0 &&
			opaque_threshold_depth < INVALID_DEPTH;
		if (covered) {
			atomicAdd(occlusion_covered_lanes, 1u);
			atomicMax(
				occlusion_maximum_depth_bits,
				floatBitsToUint(opaque_threshold_depth)
			);
		}
		barrier();
		if (lane == 0u) {
			uint inflated_depth_bits = occlusion_maximum_depth_bits;
			bool complete = occlusion_covered_lanes == 256u &&
				inflated_depth_bits != 0u &&
				inflated_depth_bits < 0x7f7fffffu;
			if (complete) {
				++inflated_depth_bits;
				occlusion_summary_cells[tile_id] = uvec4(
					inflated_depth_bits,
					1u,
					0u,
					0u
				);
			} else {
				occlusion_summary_cells[tile_id] = uvec4(
					0u,
					0u,
					1u,
					0u
				);
			}
		}
	}
	if (pixel_in_bounds) {
		imageStore(rasterized_image, ivec2(pixel), vec4(blended_color, 1.0 - t));
		imageStore(rasterized_depth, ivec2(pixel), vec4(first_hit_depth, 0.0, 0.0, 0.0));
		atomicAdd(stats.writes, 1u);
	}
	if (
		subgroupElect() && pixel_in_bounds && tile_id == pc.target_tile_id &&
		t != 1.0 && pair_count > 0u
	) {
		uvec2 first_range = range_for(tile_id, 0u);
		if (first_range.y > 0u) {
			RasterizeData target = culled_buffer[page_pairs[first_range.x].y];
			splat_pos = vec3(target.pos_xy, target.pos_z);
			num_tile_splats = float(num_splats);
		}
	}
}
