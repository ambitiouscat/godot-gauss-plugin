#!/usr/bin/env python3
"""Build or validate the immutable Legacy LDG v1 selection trace."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import sys
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[2]
ASSET_MANIFEST_PATH = SCRIPT_DIR / "fixtures" / "legacy-ldg-v1-assets.json"
ACCESSOR_PATH = SCRIPT_DIR / "fixtures" / "legacy-ldg-v1-accessor.json"
BUDGET_PATH = REPO_ROOT / "native" / "contracts" / "gaussian-multitile-budget-v1.json"
DEFAULT_BASELINE = SCRIPT_DIR / "fixtures" / "legacy-ldg-v1-trace.json"

ORIGIN_WGS84 = [116.18418608646236, 40.232498008481, 0.0]
TARGET_LOCAL = [-28.3318099975586, 84.7508316040039, 176.739151000977]
MAXIMUM_SIMULTANEOUS_TILE_LOADS = 8
CAMERAS = {
    "far": [TARGET_LOCAL[0], TARGET_LOCAL[1] + 2000.0, TARGET_LOCAL[2] + 20000.0],
    "mid": [TARGET_LOCAL[0], TARGET_LOCAL[1] + 1000.0, TARGET_LOCAL[2] + 5000.0],
    "near": [TARGET_LOCAL[0], TARGET_LOCAL[1] + 600.0, TARGET_LOCAL[2] + 1200.0],
}
FAR_SELECTED = [
    "15_26959_9058.ply",
    "15_26959_9059.ply",
    "15_26959_9060.ply",
    "15_26960_9059.ply",
    "15_26960_9060.ply",
]
MID_SELECTED = [
    "16_53919_18117.ply",
    "16_53919_18118.ply",
    "16_53919_18119.ply",
    "16_53919_18120.ply",
    "16_53919_18121.ply",
    "16_53920_18118.ply",
    "16_53920_18119.ply",
    "16_53920_18120.ply",
]
NEAR_SELECTED = [
    "17_107838_36235.ply",
    "17_107838_36236.ply",
    "17_107838_36237.ply",
    "17_107838_36238.ply",
    "17_107838_36239.ply",
    "17_107838_36240.ply",
    "17_107838_36241.ply",
    "17_107839_36235.ply",
    "17_107839_36236.ply",
    "17_107839_36237.ply",
    "17_107839_36238.ply",
    "17_107839_36239.ply",
    "17_107839_36240.ply",
    "17_107839_36241.ply",
    "17_107839_36242.ply",
    "17_107839_36243.ply",
    "17_107840_36236.ply",
    "17_107840_36237.ply",
    "17_107840_36238.ply",
    "17_107840_36239.ply",
    "17_107840_36240.ply",
    "17_107840_36241.ply",
]
KEYFRAME_DECLARATIONS = [
    ("forward_far", 0, "far", FAR_SELECTED, 0),
    ("forward_mid", 120, "mid", MID_SELECTED, len(FAR_SELECTED)),
    ("forward_near", 240, "near", NEAR_SELECTED, len(MID_SELECTED)),
    ("reverse_mid", 360, "mid", MID_SELECTED, len(NEAR_SELECTED)),
    ("reverse_far", 480, "far", FAR_SELECTED, len(MID_SELECTED)),
]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def canonical_sha256(value: Any) -> str:
    encoded = json.dumps(
        value, ensure_ascii=False, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def add(left: list[float], right: list[float]) -> list[float]:
    return [left[index] + right[index] for index in range(3)]


def subtract(left: list[float], right: list[float]) -> list[float]:
    return [left[index] - right[index] for index in range(3)]


def scale(value: list[float], scalar: float) -> list[float]:
    return [component * scalar for component in value]


def dot(left: list[float], right: list[float]) -> float:
    return sum(left[index] * right[index] for index in range(3))


def cross(left: list[float], right: list[float]) -> list[float]:
    return [
        left[1] * right[2] - left[2] * right[1],
        left[2] * right[0] - left[0] * right[2],
        left[0] * right[1] - left[1] * right[0],
    ]


def normalize(value: list[float]) -> list[float]:
    length = math.sqrt(dot(value, value))
    require(math.isfinite(length) and length > 0.0, "zero/non-finite vector")
    return scale(value, 1.0 / length)


def coordinate_basis() -> dict[str, list[float]]:
    longitude = math.radians(ORIGIN_WGS84[0])
    latitude = math.radians(ORIGIN_WGS84[1])
    sin_lon = math.sin(longitude)
    cos_lon = math.cos(longitude)
    sin_lat = math.sin(latitude)
    cos_lat = math.cos(latitude)
    return {
        "east": [-sin_lon, cos_lon, 0.0],
        "north": [-sin_lat * cos_lon, -sin_lat * sin_lon, cos_lat],
        "up": [cos_lat * cos_lon, cos_lat * sin_lon, sin_lat],
    }


def wgs84_origin_ecef() -> list[float]:
    longitude = math.radians(ORIGIN_WGS84[0])
    latitude = math.radians(ORIGIN_WGS84[1])
    height = ORIGIN_WGS84[2]
    semi_major = 6378137.0
    flattening = 1.0 / 298.257223563
    eccentricity_squared = flattening * (2.0 - flattening)
    prime_vertical = semi_major / math.sqrt(
        1.0 - eccentricity_squared * math.sin(latitude) ** 2
    )
    return [
        (prime_vertical + height) * math.cos(latitude) * math.cos(longitude),
        (prime_vertical + height) * math.cos(latitude) * math.sin(longitude),
        (
            prime_vertical * (1.0 - eccentricity_squared) + height
        ) * math.sin(latitude),
    ]


def local_vector_to_ecef(value: list[float]) -> list[float]:
    basis = coordinate_basis()
    # Godot local is X=east, Y=up, Z=-north.
    return add(
        add(scale(basis["east"], value[0]), scale(basis["up"], value[1])),
        scale(basis["north"], -value[2]),
    )


def local_point_to_ecef(value: list[float]) -> list[float]:
    return add(wgs84_origin_ecef(), local_vector_to_ecef(value))


def look_at_column_major(
    eye: list[float], direction: list[float], up_hint: list[float]
) -> list[float]:
    forward = normalize(direction)
    side = normalize(cross(forward, up_hint))
    up = cross(side, forward)
    return [
        side[0],
        up[0],
        -forward[0],
        0.0,
        side[1],
        up[1],
        -forward[1],
        0.0,
        side[2],
        up[2],
        -forward[2],
        0.0,
        -dot(side, eye),
        -dot(up, eye),
        dot(forward, eye),
        1.0,
    ]


def build_view(camera_local: list[float]) -> dict[str, Any]:
    ecef_position = local_point_to_ecef(camera_local)
    ecef_target = local_point_to_ecef(TARGET_LOCAL)
    ecef_direction = normalize(subtract(ecef_target, ecef_position))
    ecef_up = normalize(local_vector_to_ecef([0.0, 1.0, 0.0]))
    vertical_fov_degrees = 60.0
    vertical_fov_radians = math.radians(vertical_fov_degrees)
    aspect_ratio = 16.0 / 9.0
    horizontal_fov_radians = 2.0 * math.atan(
        math.tan(vertical_fov_radians * 0.5) * aspect_ratio
    )
    return {
        "view_id": "runtime_main",
        "registration_order": 0,
        "weight": 1.0,
        "camera_local_position_m": camera_local,
        "camera_local_target_m": TARGET_LOCAL,
        "camera_local_up": [0.0, 1.0, 0.0],
        "camera_ecef_position_m": ecef_position,
        "camera_ecef_direction": ecef_direction,
        "camera_ecef_up": ecef_up,
        "view_matrix_ecef_column_major": look_at_column_major(
            ecef_position, ecef_direction, ecef_up
        ),
        "viewport_physical_pixels": [1920, 1080],
        "device_pixel_ratio": 1.0,
        "projection": "perspective",
        "vertical_fov_degrees": vertical_fov_degrees,
        "vertical_fov_radians": vertical_fov_radians,
        "horizontal_fov_radians": horizontal_fov_radians,
        "aspect_ratio": aspect_ratio,
        "near_plane_m": 0.1,
        "far_plane_m": 10000000.0,
    }


def build_candidate() -> dict[str, Any]:
    assets = json.loads(ASSET_MANIFEST_PATH.read_text(encoding="utf-8"))
    accessor = json.loads(ACCESSOR_PATH.read_text(encoding="utf-8"))
    budget = json.loads(BUDGET_PATH.read_text(encoding="utf-8"))
    content_uris = sorted(content["uri"] for content in assets["contents"])
    content_uri_set = set(content_uris)
    require(len(content_uris) == 39, "trace requires 39 controlled URIs")
    require(len(content_uri_set) == 39, "controlled URI identities are not unique")
    require(accessor["cesium"]["commit"] == "004a56acdd0bd9c5c1f6142dc5c1264c639d5a83", "Cesium commit drift")
    require(
        budget["policy_id"]
        == "gdspatial.gaussian.multitile_budget.reference_high.v1",
        "DG-5B budget drift",
    )

    keyframes = []
    for generation, declaration in enumerate(KEYFRAME_DECLARATIONS, start=1):
        frame_id, tick, camera_name, selected, retiring_cap = declaration
        require(selected == sorted(selected), f"{frame_id} selected set not sorted")
        require(set(selected) <= content_uri_set, f"{frame_id} unknown selected URI")
        require(len(selected) < 39, f"{frame_id} accidentally selects all PLY")
        requested_cap = min(len(selected), MAXIMUM_SIMULTANEOUS_TILE_LOADS)
        keyframes.append(
            {
                "id": frame_id,
                "selection_generation": generation,
                "render_tick": tick,
                "simulation_time_seconds": tick / 60.0,
                "local_origin_generation": 0,
                "local_origin_m": [0.0, 0.0, 0.0],
                "registered_view_order": ["runtime_main"],
                "views": [build_view(CAMERAS[camera_name])],
                "maximum_screen_space_error": 16.0,
                "expected": {
                    "selected_g": selected,
                    "prefetch_g": [],
                    "eligible_g": selected,
                    "retiring_g": (
                        []
                        if generation == 1
                        else KEYFRAME_DECLARATIONS[generation - 2][3]
                    ),
                    "caps": {
                        "requested_g": requested_cap,
                        "decoded_g": len(selected),
                        "ready_g": len(selected),
                        "resident_g": len(selected),
                        "retiring_g": retiring_cap,
                    },
                },
            }
        )

    return {
        "schema_version": "gdspatial-legacy-ldg-selection-trace-v1",
        "trace_id": "legacy-ldg-v1-trace",
        "source_profile": "legacy-ldg-manifest-v1",
        "normalizer_profile": "legacy-ldg-normalizer-v1",
        "bridge_profile": "legacy-ldg-ply-bridge-v1",
        "coordinate_policy": {
            "id": "WGS84",
            "origin_wgs84": ORIGIN_WGS84,
            "godot_axes": "X=east,Y=up,Z=-north",
            "units": "meters",
            "matrix_order": "column_major",
        },
        "frozen_inputs": {
            "asset_manifest": {
                "path": "tests/native/legacy_ldg_streaming/fixtures/legacy-ldg-v1-assets.json",
                "bytes": ASSET_MANIFEST_PATH.stat().st_size,
                "sha256": sha256_file(ASSET_MANIFEST_PATH),
                "canonical_identity_sha256": canonical_sha256(assets),
            },
            "accessor_script": {
                "id": accessor["script_id"],
                "path": "tests/native/legacy_ldg_streaming/fixtures/legacy-ldg-v1-accessor.json",
                "bytes": ACCESSOR_PATH.stat().st_size,
                "sha256": sha256_file(ACCESSOR_PATH),
                "canonical_identity_sha256": canonical_sha256(accessor),
            },
            "dg5b_budget": {
                "id": budget["policy_id"],
                "path": "native/contracts/gaussian-multitile-budget-v1.json",
                "bytes": BUDGET_PATH.stat().st_size,
                "sha256": sha256_file(BUDGET_PATH),
                "policy_schema": budget["schema_version"],
                "policy_status": budget["status"],
            },
            "cesium": accessor["cesium"],
        },
        "clock": {
            "tick_source": "explicit_integer_tick",
            "fixed_time_step": {
                "numerator_seconds": 1,
                "denominator": 60,
                "decimal_seconds": 1.0 / 60.0,
            },
            "render_ticks_per_selection_keyframe": 120,
            "selection_update_cadence": "exactly_once_at_each_keyframe_render_tick",
            "accessor_completion_cadence": "once_after_each_render_tick",
            "wall_clock_used": False,
        },
        "registered_views": [
            {
                "view_id": "runtime_main",
                "registration_order": 0,
                "weight": 1.0,
                "role": "runtime",
            }
        ],
        "cesium_selection_options": {
            "option_source": "trace_explicit_no_runtime_defaults",
            "credit": None,
            "show_credits_on_screen": False,
            "maximum_screen_space_error": 16.0,
            "maximum_simultaneous_tile_loads": (
                MAXIMUM_SIMULTANEOUS_TILE_LOADS
            ),
            "preload_ancestors": False,
            "preload_siblings": False,
            "loading_descendant_limit": 1000,
            "forbid_holes": True,
            "enable_frustum_culling": False,
            "enable_occlusion_culling": False,
            "delay_refinement_for_occlusion": False,
            "enable_fog_culling": False,
            "fog_density_table": [
                {"camera_height_m": -1000.0, "fog_density": 0.0},
                {"camera_height_m": 10000000.0, "fog_density": 0.0},
            ],
            "enforce_culled_screen_space_error": False,
            "culled_screen_space_error": 64.0,
            "maximum_cached_bytes": 268435456,
            "render_tiles_under_camera": False,
            "tile_excluders": [],
            "enable_lod_transition_period": False,
            "lod_transition_length_seconds": 0.0,
            "kick_descendants_while_fading_in": False,
            "main_thread_loading_time_limit_ms": 0.0,
            "tile_cache_unload_time_limit_ms": 0.0,
            "content_enable_water_mask": False,
            "content_generate_missing_normals_smooth": False,
            "content_apply_texture_transform": False,
            "ellipsoid": "WGS84",
            "request_headers": [],
            "skip_lod_policy": "loading_descendant_limit_1000_forbid_holes",
            "selection_hysteresis_policy": "disabled",
        },
        "acceptance": {
            "required_identical_cold_runs": 3,
            "real_network_enabled": False,
            "compare_every_keyframe": True,
            "selected_and_prefetch_must_be_disjoint": True,
            "visited_available_cached_fading_not_reclassified": True,
            "maximum_selected_g": max(
                len(frame["expected"]["selected_g"]) for frame in keyframes
            ),
            "maximum_prefetch_g": 0,
            "maximum_requested_g": MAXIMUM_SIMULTANEOUS_TILE_LOADS,
            "all_39_selected_or_requested_in_one_generation": False,
            "expected_unique_content_io_across_path": 35,
            "unchanged_active_content_repeated_io": 0,
        },
        "keyframes": keyframes,
    }


def validate_candidate(candidate: dict[str, Any]) -> None:
    keyframes = candidate["keyframes"]
    require(len(keyframes) == 5, "trace keyframe count drift")
    required_view_fields = {
        "view_id",
        "registration_order",
        "weight",
        "camera_local_position_m",
        "camera_local_target_m",
        "camera_local_up",
        "camera_ecef_position_m",
        "camera_ecef_direction",
        "camera_ecef_up",
        "view_matrix_ecef_column_major",
        "viewport_physical_pixels",
        "device_pixel_ratio",
        "projection",
        "vertical_fov_degrees",
        "vertical_fov_radians",
        "horizontal_fov_radians",
        "aspect_ratio",
        "near_plane_m",
        "far_plane_m",
    }
    for expected_generation, keyframe in enumerate(keyframes, start=1):
        require(
            keyframe["selection_generation"] == expected_generation,
            "non-contiguous selection generation",
        )
        require(len(keyframe["views"]) == 1, "unexpected view count")
        require(
            set(keyframe["views"][0]) == required_view_fields,
            "view field set drift",
        )
        require(
            len(keyframe["views"][0]["view_matrix_ecef_column_major"]) == 16,
            "view matrix is not 4x4",
        )
        selected = keyframe["expected"]["selected_g"]
        prefetch = keyframe["expected"]["prefetch_g"]
        eligible = keyframe["expected"]["eligible_g"]
        retiring = keyframe["expected"]["retiring_g"]
        require(not (set(selected) & set(prefetch)), "selected/prefetch overlap")
        require(eligible == selected + prefetch, "eligible union drift")
        require(
            len(retiring) == keyframe["expected"]["caps"]["retiring_g"],
            "retiring set/cap drift",
        )
        caps = keyframe["expected"]["caps"]
        require(
            set(caps)
            == {
                "requested_g",
                "decoded_g",
                "ready_g",
                "resident_g",
                "retiring_g",
            },
            "keyframe cap field drift",
        )
        require(
            caps["requested_g"] <= MAXIMUM_SIMULTANEOUS_TILE_LOADS,
            "request cap drift",
        )
        require(caps["decoded_g"] < 39, "decode-all-39 cap regression")
        require(caps["resident_g"] < 39, "resident-all-39 cap regression")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--print-candidate", action="store_true")
    args = parser.parse_args()

    candidate = build_candidate()
    validate_candidate(candidate)
    rendered = json.dumps(candidate, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with args.output.open("w", encoding="utf-8", newline="\n") as stream:
            stream.write(rendered)
    if args.print_candidate:
        print(rendered, end="")
        return 0

    baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
    require(candidate == baseline, "selection trace differs from frozen baseline")
    evidence = {
        "schema_version": "gdspatial-legacy-ldg-selection-trace-validation-v1",
        "result": "PASS",
        "baseline": str(args.baseline.resolve().relative_to(REPO_ROOT)).replace(
            "\\", "/"
        ),
        "baseline_bytes": args.baseline.stat().st_size,
        "baseline_sha256": sha256_file(args.baseline),
        "canonical_identity_sha256": canonical_sha256(candidate),
        "keyframes": len(candidate["keyframes"]),
        "selected_counts": [
            len(keyframe["expected"]["selected_g"])
            for keyframe in candidate["keyframes"]
        ],
        "maximum_requested_g": candidate["acceptance"]["maximum_requested_g"],
        "expected_unique_content_io_across_path": candidate["acceptance"][
            "expected_unique_content_io_across_path"
        ],
        "cold_runs": candidate["acceptance"]["required_identical_cold_runs"],
        "network_enabled": candidate["acceptance"]["real_network_enabled"],
    }
    print(json.dumps(evidence, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, TypeError, ValueError, OSError, json.JSONDecodeError) as error:
        print(f"[legacy-ldg-trace] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
