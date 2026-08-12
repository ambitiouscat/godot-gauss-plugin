#[compute]
#version 450

#define MAX_PAGES 32u

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

struct Fragment {
    vec4 color;
    float depth;
    uint page_id;
    uint pixel_id;
    uint sequence;
};

layout(std430, set = 0, binding = 0) restrict readonly buffer FragmentBuffer {
    Fragment fragments[];
};

layout(std430, set = 0, binding = 1) restrict readonly buffer RangeBuffer {
    uvec2 ranges[];
};

layout(std430, set = 0, binding = 2) restrict readonly buffer PageDepthBuffer {
    vec2 page_depth_intervals[];
};

layout(std430, set = 0, binding = 3) restrict buffer OutputBuffer {
    vec4 output_pixels[];
};

layout(std430, set = 0, binding = 4) restrict buffer StatsBuffer {
    uint denied;
    uint required_max;
    uint operations;
    uint writes;
} stats;

layout(push_constant) uniform PushConstants {
    uint pixel_count;
    uint page_count;
    uint record_capacity_per_pixel;
    uint mode;
    uint motion_phase;
    uint phase;
    uint _pad1;
    uint _pad2;
} pc;

const uint MODE_PAGE_DEPTH = 0u;
const uint MODE_GLOBAL_MERGE = 1u;
const uint MODE_WEIGHTED_OIT = 2u;
const float EPSILON = 1e-7;

float motion_depth(float depth, uint page_id) {
    int offset = int((pc.motion_phase + page_id * 17u) % 7u) - 3;
    return depth + float(offset) * 1e-5;
}

void composite_front_to_back(inout vec4 accumulated, vec4 straight_color) {
    float alpha = clamp(straight_color.a, 0.0, 1.0);
    float remaining = 1.0 - accumulated.a;
    accumulated.rgb += remaining * straight_color.rgb * alpha;
    accumulated.a += remaining * alpha;
}

void main() {
    uint pixel = gl_GlobalInvocationID.x;
    if (pixel >= pc.pixel_count || pc.page_count == 0u || pc.page_count > MAX_PAGES) {
        return;
    }

    uint cursor[MAX_PAGES];
    uint end[MAX_PAGES];
    uint order[MAX_PAGES];
    uint required = 0u;
    for (uint page = 0u; page < pc.page_count; ++page) {
        uvec2 range = ranges[pixel * pc.page_count + page];
        cursor[page] = range.x;
        end[page] = range.x + range.y;
        order[page] = page;
        required += range.y;
    }
    atomicMax(stats.required_max, required);
    if (required > pc.record_capacity_per_pixel) {
        atomicOr(stats.denied, 1u);
    }
    // Admission and rendering are separate dispatches. Phase 0 computes the
    // complete image decision. The host inserts a GPU barrier and begins
    // phase 1 without reading that decision back.
    if (pc.phase == 0u) {
        return;
    }
    // Every phase-1 invocation observes phase 0's aggregate decision. A
    // denied image therefore remains entirely untouched.
    if (pc.phase != 1u || stats.denied != 0u) {
        return;
    }

    vec4 accumulated = vec4(0.0);
    uint local_operations = 0u;
    if (pc.mode == MODE_PAGE_DEPTH) {
        for (uint left = 0u; left < pc.page_count; ++left) {
            uint best = left;
            for (uint right = left + 1u; right < pc.page_count; ++right) {
                float best_center = 0.5 * (
                    page_depth_intervals[order[best]].x +
                    page_depth_intervals[order[best]].y
                );
                float right_center = 0.5 * (
                    page_depth_intervals[order[right]].x +
                    page_depth_intervals[order[right]].y
                );
                best_center = motion_depth(best_center, order[best]);
                right_center = motion_depth(right_center, order[right]);
                if (
                    right_center < best_center ||
                    (right_center == best_center && order[right] < order[best])
                ) {
                    best = right;
                }
                ++local_operations;
            }
            uint swap_page = order[left];
            order[left] = order[best];
            order[best] = swap_page;
        }
        for (uint slot = 0u; slot < pc.page_count; ++slot) {
            uint page = order[slot];
            while (cursor[page] < end[page]) {
                composite_front_to_back(accumulated, fragments[cursor[page]].color);
                ++cursor[page];
                ++local_operations;
            }
        }
    } else if (pc.mode == MODE_GLOBAL_MERGE) {
        for (uint emitted = 0u; emitted < required; ++emitted) {
            uint best_page = MAX_PAGES;
            float best_depth = uintBitsToFloat(0x7f800000u);
            uint best_sequence = 0xffffffffu;
            for (uint page = 0u; page < pc.page_count; ++page) {
                if (cursor[page] >= end[page]) {
                    continue;
                }
                Fragment candidate = fragments[cursor[page]];
                float candidate_depth = motion_depth(candidate.depth, page);
                if (
                    best_page == MAX_PAGES ||
                    candidate_depth < best_depth ||
                    (
                        candidate_depth == best_depth &&
                        (
                            page < best_page ||
                            (page == best_page && candidate.sequence < best_sequence)
                        )
                    )
                ) {
                    best_page = page;
                    best_depth = candidate_depth;
                    best_sequence = candidate.sequence;
                }
                ++local_operations;
            }
            if (best_page == MAX_PAGES) {
                break;
            }
            composite_front_to_back(
                accumulated,
                fragments[cursor[best_page]].color
            );
            ++cursor[best_page];
        }
    } else if (pc.mode == MODE_WEIGHTED_OIT) {
        vec4 weighted = vec4(0.0);
        float revealage = 1.0;
        for (uint page = 0u; page < pc.page_count; ++page) {
            while (cursor[page] < end[page]) {
                vec4 color = fragments[cursor[page]].color;
                float alpha = clamp(color.a, 0.0, 1.0);
                float weight = clamp(alpha * 8.0 + 0.01, 0.01, 8.0);
                weighted.rgb += color.rgb * alpha * weight;
                weighted.a += alpha * weight;
                revealage *= 1.0 - alpha;
                ++cursor[page];
                ++local_operations;
            }
        }
        float alpha = 1.0 - revealage;
        if (weighted.a > EPSILON) {
            accumulated = vec4((weighted.rgb / weighted.a) * alpha, alpha);
        }
    } else {
        atomicOr(stats.denied, 2u);
        return;
    }

    output_pixels[pixel] = accumulated;
    atomicAdd(stats.operations, local_operations);
    atomicAdd(stats.writes, 1u);
}
