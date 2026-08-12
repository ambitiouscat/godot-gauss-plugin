#[compute]
#version 450

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

const uint WORKGROUP_SIZE = 256u;
const uint PHASE_BUILD = 0u;
const uint PHASE_QUERY = 1u;
const uint RESULT_HEADER_WORDS = 16u;
const uint RESULT_WORDS = 20u;
const uint RESULT_MAGIC = 0x4f434331u;
const uint RESULT_COMPLETE = 0xc0dec0deu;
const uint MAX_VIEW_DIMENSION = 32768u;
const uint MAX_GRID_DIMENSION = 2048u;
const uint MAX_QUERY_COUNT = 4096u;

const uint VERDICT_NOT_OCCLUDED = 0u;
const uint VERDICT_OCCLUDED = 1u;

const uint REASON_OCCLUDED = 0u;
const uint REASON_UNSUPPORTED_BOUND = 1u;
const uint REASON_NEAR_PLANE = 2u;
const uint REASON_INVALID_QUERY = 3u;
const uint REASON_UNCOVERED_CELL = 4u;
const uint REASON_INSUFFICIENT_DEPTH_MARGIN = 5u;
const uint REASON_CAPACITY_DENIED = 6u;

const uint QUERY_FLAG_UNSUPPORTED_BOUND = 1u;
const uint QUERY_FLAG_NEAR_PLANE = 2u;
const uint QUERY_FLAG_INVALID = 4u;
const uint QUERY_FLAG_KNOWN_MASK =
    QUERY_FLAG_UNSUPPORTED_BOUND |
    QUERY_FLAG_NEAR_PLANE |
    QUERY_FLAG_INVALID;

struct PixelEvidence {
    float alpha;
    float threshold_depth;
};

struct MacroCell {
    float maximum_depth;
    uint valid;
    uint flags;
    uint reserved;
};

struct QueryInput {
    uint cell_x0;
    uint cell_y0;
    uint cell_x1;
    uint cell_y1;
    float nearest_depth;
    float depth_bias;
    float epsilon;
    uint query_id;
    uint tileset_generation;
    uint view_generation;
    uint camera_generation;
    uint selection_generation;
    uint publication_serial;
    uint proxy_reuse_generation;
    uint flags;
    uint active_query;
    uint view_group_identity;
    uint visible_target_index;
    uint gpu_completion_token;
    uint internal_render_width;
    uint internal_render_height;
    uint occlusion_policy_identity;
};

layout(std430, set = 0, binding = 0) restrict readonly buffer PixelBuffer {
    PixelEvidence pixels[];
};

layout(std430, set = 0, binding = 1) restrict buffer MacroGridBuffer {
    MacroCell cells[];
};

layout(std430, set = 0, binding = 2) restrict readonly buffer QueryBuffer {
    QueryInput queries[];
};

layout(std430, set = 0, binding = 3) restrict buffer ResultBuffer {
    uint result_words[];
};

layout(push_constant) uniform PushConstants {
    uint phase;
    uint width;
    uint height;
    uint grid_width;
    uint grid_height;
    uint query_count;
    uint result_capacity;
    uint batch_serial;
    uint incomplete_query_index;
    float opaque_threshold;
    float near_plane;
    float depth_epsilon;
    uint pixel_count;
    uint cell_count;
    uint query_buffer_count;
    uint result_word_count;
} pc;

shared uint shared_valid[WORKGROUP_SIZE];
shared float shared_maximum_depth[WORKGROUP_SIZE];

bool finite_float(float value) {
    return !isnan(value) && !isinf(value);
}

uint record_base(uint query_index) {
    return RESULT_HEADER_WORDS + query_index * RESULT_WORDS;
}

bool policy_valid() {
    return
        pc.width > 0u &&
        pc.height > 0u &&
        pc.width <= MAX_VIEW_DIMENSION &&
        pc.height <= MAX_VIEW_DIMENSION &&
        pc.grid_width > 0u &&
        pc.grid_height > 0u &&
        pc.grid_width <= MAX_GRID_DIMENSION &&
        pc.grid_height <= MAX_GRID_DIMENSION &&
        pc.query_count <= MAX_QUERY_COUNT &&
        pc.result_capacity <= MAX_QUERY_COUNT &&
        pc.pixel_count == pc.width * pc.height &&
        pc.cell_count == pc.grid_width * pc.grid_height &&
        pc.query_buffer_count == pc.query_count &&
        pc.result_word_count >= RESULT_HEADER_WORDS &&
        pc.result_capacity <=
            (pc.result_word_count - RESULT_HEADER_WORDS) / RESULT_WORDS &&
        finite_float(pc.opaque_threshold) &&
        pc.opaque_threshold > 0.0 &&
        pc.opaque_threshold <= 1.0 &&
        finite_float(pc.near_plane) &&
        pc.near_plane > 0.0 &&
        finite_float(pc.depth_epsilon) &&
        pc.depth_epsilon >= 0.0;
}

void write_result(
    uint query_index,
    QueryInput query,
    uint verdict,
    uint reason,
    uint cells_tested,
    float maximum_depth
) {
    if (query_index >= pc.result_capacity) {
        atomicAdd(result_words[3], 1u);
        return;
    }
    uint base = record_base(query_index);
    uint result_length = pc.result_word_count;
    if (
        base < RESULT_HEADER_WORDS ||
        base > result_length ||
        RESULT_WORDS > result_length - base
    ) {
        atomicAdd(result_words[3], 1u);
        return;
    }
    result_words[base + 0u] = RESULT_MAGIC;
    result_words[base + 1u] = query.query_id;
    result_words[base + 2u] = verdict;
    result_words[base + 3u] = reason;
    result_words[base + 4u] = query.tileset_generation;
    result_words[base + 5u] = query.view_generation;
    result_words[base + 6u] = query.camera_generation;
    result_words[base + 7u] = query.selection_generation;
    result_words[base + 8u] = query.publication_serial;
    result_words[base + 9u] = query.proxy_reuse_generation;
    result_words[base + 10u] = cells_tested;
    result_words[base + 11u] = floatBitsToUint(maximum_depth);
    result_words[base + 12u] = pc.batch_serial;
    result_words[base + 14u] = query.view_group_identity;
    result_words[base + 15u] = query.visible_target_index;
    result_words[base + 16u] = query.gpu_completion_token;
    result_words[base + 17u] = query.internal_render_width;
    result_words[base + 18u] = query.internal_render_height;
    result_words[base + 19u] = query.occlusion_policy_identity;
    memoryBarrierBuffer();
    if (query_index == pc.incomplete_query_index) {
        result_words[base + 13u] = 0u;
        atomicAdd(result_words[2], 1u);
    } else {
        result_words[base + 13u] = RESULT_COMPLETE;
        atomicAdd(result_words[1], 1u);
    }
}

void build_macro_grid() {
    uint local_index = gl_LocalInvocationIndex;
    uvec2 pixel = gl_WorkGroupID.xy * uvec2(16u) + gl_LocalInvocationID.xy;
    bool in_bounds =
        policy_valid() &&
        gl_WorkGroupID.z == 0u &&
        gl_WorkGroupID.x < pc.grid_width &&
        gl_WorkGroupID.y < pc.grid_height &&
        pixel.x < pc.width &&
        pixel.y < pc.height;
    uint valid = 0u;
    float maximum_depth = -3.402823466e+38;
    if (in_bounds) {
        uint pixel_index = pixel.y * pc.width + pixel.x;
        if (pixel_index < pc.pixel_count) {
            PixelEvidence evidence = pixels[pixel_index];
            bool evidence_valid =
                finite_float(evidence.alpha) &&
                finite_float(evidence.threshold_depth) &&
                evidence.alpha >= pc.opaque_threshold &&
                evidence.threshold_depth > pc.near_plane + pc.depth_epsilon;
            if (evidence_valid) {
                valid = 1u;
                maximum_depth = evidence.threshold_depth;
            }
        }
    }
    shared_valid[local_index] = valid;
    shared_maximum_depth[local_index] = maximum_depth;
    barrier();
    for (uint stride = WORKGROUP_SIZE / 2u; stride > 0u; stride >>= 1u) {
        if (local_index < stride) {
            shared_valid[local_index] &= shared_valid[local_index + stride];
            shared_maximum_depth[local_index] = max(
                shared_maximum_depth[local_index],
                shared_maximum_depth[local_index + stride]
            );
        }
        barrier();
    }
    if (local_index == 0u) {
        uint cell_index = gl_WorkGroupID.y * pc.grid_width + gl_WorkGroupID.x;
        if (
            gl_WorkGroupID.z == 0u &&
            gl_WorkGroupID.x < pc.grid_width &&
            gl_WorkGroupID.y < pc.grid_height &&
            cell_index < pc.cell_count
        ) {
            cells[cell_index].valid = shared_valid[0];
            cells[cell_index].maximum_depth =
                shared_valid[0] != 0u ? shared_maximum_depth[0] : 3.402823466e+38;
            cells[cell_index].flags = shared_valid[0] != 0u ? 0u : 1u;
            cells[cell_index].reserved = 0u;
            atomicAdd(result_words[0], 1u);
        }
    }
}

void query_macro_grid() {
    uint query_index = gl_WorkGroupID.x;
    uint local_index = gl_LocalInvocationIndex;
    if (
        gl_WorkGroupID.y != 0u ||
        gl_WorkGroupID.z != 0u ||
        query_index >= pc.query_count
    ) {
        return;
    }
    if (query_index >= pc.result_capacity) {
        if (local_index == 0u) {
            atomicAdd(result_words[3], 1u);
        }
        return;
    }
    if (query_index >= pc.query_buffer_count) {
        if (local_index == 0u) {
            atomicAdd(result_words[3], 1u);
        }
        return;
    }
    QueryInput query = queries[query_index];
    uint valid = 1u;
    float maximum_depth = -3.402823466e+38;
    bool invalid_range =
        !policy_valid() ||
        query.active_query != 1u ||
        (query.flags & ~QUERY_FLAG_KNOWN_MASK) != 0u ||
        query.cell_x1 <= query.cell_x0 ||
        query.cell_y1 <= query.cell_y0 ||
        query.cell_x1 > pc.grid_width ||
        query.cell_y1 > pc.grid_height;
    uint query_width = invalid_range ? 0u : query.cell_x1 - query.cell_x0;
    uint query_height = invalid_range ? 0u : query.cell_y1 - query.cell_y0;
    uint cell_count = query_width * query_height;
    invalid_range = invalid_range || cell_count == 0u;
    if (invalid_range) {
        valid = 0u;
    } else {
        for (uint relative = local_index; relative < cell_count; relative += WORKGROUP_SIZE) {
            uint cell_x = query.cell_x0 + relative % query_width;
            uint cell_y = query.cell_y0 + relative / query_width;
            uint cell_index = cell_y * pc.grid_width + cell_x;
            if (cell_index >= pc.cell_count) {
                valid = 0u;
            } else {
                MacroCell cell = cells[cell_index];
                if (
                    cell.valid != 1u ||
                    cell.flags != 0u ||
                    !finite_float(cell.maximum_depth)
                ) {
                    valid = 0u;
                } else {
                    maximum_depth = max(maximum_depth, cell.maximum_depth);
                }
            }
        }
    }
    shared_valid[local_index] = valid;
    shared_maximum_depth[local_index] = maximum_depth;
    barrier();
    for (uint stride = WORKGROUP_SIZE / 2u; stride > 0u; stride >>= 1u) {
        if (local_index < stride) {
            shared_valid[local_index] &= shared_valid[local_index + stride];
            shared_maximum_depth[local_index] = max(
                shared_maximum_depth[local_index],
                shared_maximum_depth[local_index + stride]
            );
        }
        barrier();
    }
    if (local_index != 0u) {
        return;
    }
    uint verdict = VERDICT_NOT_OCCLUDED;
    uint reason = REASON_INVALID_QUERY;
    float reduced_depth = shared_maximum_depth[0];
    if ((query.flags & QUERY_FLAG_UNSUPPORTED_BOUND) != 0u) {
        reason = REASON_UNSUPPORTED_BOUND;
    } else if ((query.flags & QUERY_FLAG_NEAR_PLANE) != 0u) {
        reason = REASON_NEAR_PLANE;
    } else if ((query.flags & QUERY_FLAG_INVALID) != 0u || invalid_range) {
        reason = REASON_INVALID_QUERY;
    } else if (shared_valid[0] == 0u || !finite_float(reduced_depth)) {
        reason = REASON_UNCOVERED_CELL;
    } else if (
        !finite_float(query.nearest_depth) ||
        !finite_float(query.depth_bias) ||
        !finite_float(query.epsilon) ||
        query.depth_bias < 0.0 ||
        query.epsilon < 0.0
    ) {
        reason = REASON_INVALID_QUERY;
    } else if (
        query.nearest_depth <= reduced_depth + query.depth_bias + query.epsilon
    ) {
        reason = REASON_INSUFFICIENT_DEPTH_MARGIN;
    } else {
        verdict = VERDICT_OCCLUDED;
        reason = REASON_OCCLUDED;
    }
    write_result(
        query_index,
        query,
        verdict,
        reason,
        cell_count,
        reduced_depth
    );
}

void main() {
    if (pc.result_word_count < RESULT_HEADER_WORDS) {
        return;
    }
    if (pc.phase == PHASE_BUILD) {
        build_macro_grid();
    } else if (pc.phase == PHASE_QUERY) {
        query_macro_grid();
    }
}
