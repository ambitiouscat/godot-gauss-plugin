#[compute]
#version 460

#extension GL_KHR_shader_subgroup_arithmetic: enable

#define MIN_FACTOR     (255)
#define MIN_ALPHA      (1.0 / MIN_FACTOR)
#define DEPTH_ALPHA    (1e-6)
#define TILE_SIZE      (16)
#define WORKGROUP_SIZE (TILE_SIZE*TILE_SIZE)

layout (local_size_x = TILE_SIZE, local_size_y = TILE_SIZE, local_size_z = 1) in;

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

layout (std430, set = 0, binding = 1) restrict readonly buffer SortBuffer {
    uint sort_buffer[];
};

layout (std430, set = 0, binding = 2) restrict readonly buffer BoundsBuffer {
    uvec2 bounds_buffer[];
};

layout (std430, set = 0, binding = 3) restrict writeonly buffer TargetTileSplatBuffer {
    vec3 splat_pos; // Used only to retrieve the splat position at the cursor's tile.
    float num_tile_splats;
};

layout(rgba16f, set = 0, binding = 4) uniform restrict image2D rasterized_image;
layout(r32f, set = 0, binding = 5) uniform restrict image2D rasterized_depth;

layout(std430, set = 0, binding = 6) restrict readonly buffer TelemetryBuffer {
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
	float heatmap_factor;
    uint target_tile_id;
    float depth_capture_alpha;
    uint accumulate_previous_batches;
};

shared vec3[WORKGROUP_SIZE] conic_tile;
shared vec4[WORKGROUP_SIZE] color_tile;
shared vec2[WORKGROUP_SIZE] image_pos_tile;
shared float[WORKGROUP_SIZE] depth_tile;
shared uint shared_t;

const float INVALID_DEPTH = 1e20;

void main() {
    // Prefix/admission/emit own the batch decision on the GPU. If any stage
    // rejected the batch, do not touch the existing complete target. A later
    // bounded telemetry read reports the reason; it is not needed to protect
    // the pixels.
    if (
        telemetry.group_decision != 1u ||
        telemetry.group_flags != 0u ||
        (
            telemetry.group_count_completed !=
                telemetry.group_expected_batches &&
            telemetry.group_count_completed !=
                telemetry.group_full_completed
        ) ||
        telemetry.requested_pairs > telemetry.pair_capacity ||
        (telemetry.flags & 0x0fu) != 0u
    ) {
        return;
    }
    if (gl_LocalInvocationIndex == 0) {
        shared_t = ~0u; // Initialize shared alpha to MAX_UINT
    }
    barrier();
	const ivec2 dims = imageSize(rasterized_image);
	const uvec2 grid_size = (dims + TILE_SIZE - 1) / TILE_SIZE;

    const uvec2 id_block = gl_WorkGroupID.xy;
    const uint id_local = gl_LocalInvocationIndex;
    const uint tile_id = id_block.y*grid_size.x + id_block.x;
    const uvec2 pixel = id_block*TILE_SIZE + gl_LocalInvocationID.xy;
    const bool pixel_in_bounds = pixel.x < uint(dims.x) && pixel.y < uint(dims.y);
    const vec2 image_pos = vec2(pixel);

    const uvec2 bounds = bounds_buffer[tile_id];
    const uint num_splats = uint(max(0, int(bounds.y - bounds.x)));
    const uint num_iterations = uint(ceil(float(num_splats) / float(WORKGROUP_SIZE)));

    vec3 blended_color = vec3(0.0);
    float t = pixel_in_bounds ? 1.0 : 0.0;
    float first_hit_depth = INVALID_DEPTH;
    for (uint i = 0; i < num_iterations && shared_t > MIN_FACTOR; ++i) {
        const uint sort_offset = WORKGROUP_SIZE*i;
        const uint chunk_size = min(uint(WORKGROUP_SIZE), num_splats - sort_offset);

        barrier();
        // Coalesced load of the next tile of data into shared memory.
        RasterizeData data;
        if (id_local < chunk_size) {
            data = culled_buffer[sort_buffer[(bounds.x + sort_offset) + id_local]];
        } else {
            data.conic = vec3(0.0);
            data.color = vec4(0.0);
            data.image_pos = vec2(0.0);
            data.depth_data = vec4(INVALID_DEPTH, 0.0, 0.0, 0.0);
        }
        conic_tile[id_local] = data.conic;
        color_tile[id_local] = data.color;
        image_pos_tile[id_local] = data.image_pos;
        depth_tile[id_local] = data.depth_data.x;
        if (id_local == 0) {
            shared_t = 0u; // Reset shared alpha
        }
        barrier();

        for (uint j = 0; pixel_in_bounds && j < chunk_size && t > MIN_ALPHA; ++j) {
            vec3 conic = conic_tile[j];
            vec4 color = color_tile[j];
            vec2 offset = image_pos_tile[j] - image_pos;
            float splat_depth = depth_tile[j];

            float power = -0.5 * (conic.x * offset.x*offset.x + conic.z * offset.y*offset.y) - conic.y * offset.x*offset.y;
            if (power > 0.0) continue;
            float alpha = min(0.99, color.a * exp(power));
            if (alpha < MIN_ALPHA) continue;
            float next_t = t * (1.0 - alpha);
            if (
                alpha > DEPTH_ALPHA &&
                first_hit_depth == INVALID_DEPTH &&
                (1.0 - next_t) >= depth_capture_alpha
            ) {
                first_hit_depth = splat_depth;
            }

            blended_color += color.rgb * alpha * t;
            t = next_t;
        }

        // We add up all the alpha across the block; if it is greater than MIN_FACTOR, the
        // alpha of the entire block will be greater than MIN_ALPHA.
        // In such case, some threads still have splats to draw and all threads in the block
        // will continue to loop fetching the remaining splats into shared memory.
        atomicAdd(shared_t, uint(t*MIN_FACTOR));
        barrier();
    }
    vec3 heatmap_color = mix(vec3(0,0,1), vec3(1,0.2,0.2), float(num_splats) * 5e-4) * (1.0 - t) * heatmap_factor;
    if (pixel_in_bounds) {
        vec4 local_color = vec4(
            blended_color + heatmap_color,
            1.0 - t
        );
        float local_depth = first_hit_depth;
        if (accumulate_previous_batches != 0u) {
            vec4 previous_color = imageLoad(
                rasterized_image,
                ivec2(pixel)
            );
            float previous_depth = imageLoad(
                rasterized_depth,
                ivec2(pixel)
            ).x;
            // Batches are submitted nearest-centre first. Each batch is
            // internally depth sorted, so compose its premultiplied result
            // front-to-back without the order-dependent max() shortcut used
            // by the reference renderer.
            float remaining = max(0.0, 1.0 - previous_color.a);
            local_color = vec4(
                previous_color.rgb + remaining * local_color.rgb,
                previous_color.a + remaining * local_color.a
            );
            local_depth = min(previous_depth, local_depth);
        }
	    imageStore(rasterized_image, ivec2(pixel), local_color);
        imageStore(
            rasterized_depth,
            ivec2(pixel),
            vec4(local_depth, 0.0, 0.0, 0.0)
        );
    }

    // Used for when the user selects a tile to move the cursor to. This is not as accurate as checking
    // for the closest splat in the cursor position, but it is much faster.
    if (subgroupElect() && pixel_in_bounds && tile_id == target_tile_id && t != 1.0) {
        // roundi(lerpf(bounds[0], bounds[1], 0.1))
        RasterizeData target_data = culled_buffer[sort_buffer[bounds.x + (bounds.y - bounds.x)/10]];
        splat_pos = vec3(target_data.pos_xy, target_data.pos_z);
        num_tile_splats = float(num_splats);
    }
}
