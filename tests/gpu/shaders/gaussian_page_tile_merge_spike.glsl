#[compute]
#version 450

#define TILE_SIZE 16u
#define MAX_PAGES 32u
#define INVALID_INDEX 0xffffffffu

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

struct Splat {
    vec4 color;
    vec4 geometry0; // image position xy, conic xy
    vec4 geometry1; // conic z, depth, page id, sequence
};

layout(std430, set = 0, binding = 0) restrict readonly buffer SplatBuffer {
    Splat splats[];
};

// A page-local stream is ordered by (tile, depth, splat index). The tile and
// page are implicit in PageTileRange, so each materialized pair is only the
// ordered depth plus a splat index instead of a full per-pixel fragment.
layout(std430, set = 0, binding = 1) restrict readonly buffer PairBuffer {
    uvec2 pairs[];
};

layout(std430, set = 0, binding = 2) restrict readonly buffer RangeBuffer {
    uvec2 page_tile_ranges[];
};

layout(std430, set = 0, binding = 3) restrict buffer OutputBuffer {
    vec4 output_pixels[];
};

layout(std430, set = 0, binding = 4) restrict buffer StatsBuffer {
    uint denied;
    uint required_max;
    uint comparisons;
    uint writes;
} stats;

layout(push_constant) uniform PushConstants {
    uint width;
    uint height;
    uint page_count;
    uint splat_count;
    uint pair_count;
    uint pair_capacity_per_tile;
    uint phase;
    uint motion_phase;
} pc;

shared uint cursors[MAX_PAGES];
shared uint ends[MAX_PAGES];
shared uint heap_pages[MAX_PAGES];
shared uint heap_size;
shared uint next_splat_index;
shared uint local_comparisons;

float moved_depth(float depth, uint page_id) {
    int offset = int((pc.motion_phase + page_id * 17u) % 7u) - 3;
    return depth + float(offset) * 1e-5;
}

bool page_before(uint left_page, uint right_page) {
    uvec2 left = pairs[cursors[left_page]];
    uvec2 right = pairs[cursors[right_page]];
    uint left_depth = floatBitsToUint(
        moved_depth(uintBitsToFloat(left.x), left_page)
    );
    uint right_depth = floatBitsToUint(
        moved_depth(uintBitsToFloat(right.x), right_page)
    );
    ++local_comparisons;
    return (
        left_depth < right_depth ||
        (left_depth == right_depth && (
            left_page < right_page ||
            (left_page == right_page && left.y < right.y)
        ))
    );
}

void heap_sift_down(uint root) {
    while (true) {
        uint left = root * 2u + 1u;
        if (left >= heap_size) {
            return;
        }
        uint best = left;
        uint right = left + 1u;
        if (
            right < heap_size &&
            page_before(heap_pages[right], heap_pages[left])
        ) {
            best = right;
        }
        if (!page_before(heap_pages[best], heap_pages[root])) {
            return;
        }
        uint swap_page = heap_pages[root];
        heap_pages[root] = heap_pages[best];
        heap_pages[best] = swap_page;
        root = best;
    }
}

void main() {
    uint lane = gl_LocalInvocationIndex;
    uvec2 tile_grid = uvec2(
        (pc.width + TILE_SIZE - 1u) / TILE_SIZE,
        (pc.height + TILE_SIZE - 1u) / TILE_SIZE
    );
    uint tile_id = gl_WorkGroupID.y * tile_grid.x + gl_WorkGroupID.x;

    if (pc.page_count == 0u || pc.page_count > MAX_PAGES) {
        if (pc.phase == 0u && tile_id == 0u && lane == 0u) {
            atomicOr(stats.denied, 4u);
        }
        return;
    }

    if (pc.phase == 0u) {
        if (lane != 0u) {
            return;
        }
        uint required = 0u;
        for (uint page = 0u; page < pc.page_count; ++page) {
            uvec2 range = page_tile_ranges[tile_id * pc.page_count + page];
            bool invalid = range.x > pc.pair_count || range.y > pc.pair_count - min(range.x, pc.pair_count);
            if (invalid) {
                atomicOr(stats.denied, 2u);
                continue;
            }
            for (uint pair_index = range.x; pair_index < range.x + range.y; ++pair_index) {
                if (pairs[pair_index].y >= pc.splat_count) {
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
        if (required > pc.pair_capacity_per_tile) {
            atomicOr(stats.denied, 1u);
        }
        return;
    }

    // Phase 0 covers the complete image. A host-inserted GPU barrier makes the
    // aggregate decision visible here without a CPU readback.
    if (pc.phase != 1u || stats.denied != 0u) {
        return;
    }

    if (lane < pc.page_count) {
        uvec2 range = page_tile_ranges[tile_id * pc.page_count + lane];
        cursors[lane] = range.x;
        ends[lane] = range.x + range.y;
    }
    if (lane == 0u) {
        local_comparisons = 0u;
        heap_size = 0u;
        for (uint page = 0u; page < pc.page_count; ++page) {
            if (cursors[page] < ends[page]) {
                heap_pages[heap_size++] = page;
            }
        }
        for (int root = int(heap_size / 2u) - 1; root >= 0; --root) {
            heap_sift_down(uint(root));
        }
    }
    barrier();

    uvec2 pixel = gl_WorkGroupID.xy * TILE_SIZE + gl_LocalInvocationID.xy;
    bool pixel_in_bounds = pixel.x < pc.width && pixel.y < pc.height;
    vec4 accumulated = vec4(0.0);

    while (true) {
        if (lane == 0u) {
            next_splat_index = INVALID_INDEX;
            if (heap_size != 0u) {
                uint best_page = heap_pages[0];
                next_splat_index = pairs[cursors[best_page]].y;
                ++cursors[best_page];
                if (cursors[best_page] >= ends[best_page]) {
                    --heap_size;
                    if (heap_size != 0u) {
                        heap_pages[0] = heap_pages[heap_size];
                    }
                }
                if (heap_size != 0u) {
                    heap_sift_down(0u);
                }
            }
        }
        barrier();
        uint splat_index = next_splat_index;
        if (splat_index == INVALID_INDEX) {
            break;
        }
        if (pixel_in_bounds) {
            Splat splat = splats[splat_index];
            vec2 offset = splat.geometry0.xy - vec2(pixel);
            vec3 conic = vec3(
                splat.geometry0.z,
                splat.geometry0.w,
                splat.geometry1.x
            );
            float power = -0.5 * (
                conic.x * offset.x * offset.x +
                conic.z * offset.y * offset.y
            ) - conic.y * offset.x * offset.y;
            if (power <= 0.0) {
                float alpha = min(0.99, splat.color.a * exp(power));
                if (alpha >= (1.0 / 255.0)) {
                    float remaining = 1.0 - accumulated.a;
                    accumulated.rgb += remaining * splat.color.rgb * alpha;
                    accumulated.a += remaining * alpha;
                }
            }
        }
        barrier();
    }

    if (lane == 0u) {
        atomicAdd(stats.comparisons, local_comparisons);
    }
    if (pixel_in_bounds) {
        output_pixels[pixel.y * pc.width + pixel.x] = accumulated;
        atomicAdd(stats.writes, 1u);
    }
}
