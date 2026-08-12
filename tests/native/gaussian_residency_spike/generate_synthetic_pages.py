#!/usr/bin/env python3

"""Generate and verify deterministic DG-5A Page B and Page C fixtures."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import sys
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_MANIFEST = SCRIPT_DIR / "fixtures" / "synthetic_pages_manifest.json"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def align_up(value: int, alignment: int) -> int:
    require(value >= 0, "cannot align a negative value")
    require(alignment > 0, "alignment must be positive")
    return ((value + alignment - 1) // alignment) * alignment


def build_header(manifest: dict[str, Any], point_count: int) -> bytes:
    profile = manifest["property_profile"]
    lines = [
        "ply",
        f"format {profile['format']} {profile['ply_version']}",
        f"element vertex {point_count}",
    ]
    lines.extend(f"property float {name}" for name in profile["properties"])
    lines.append("end_header")
    return ("\n".join(lines) + "\n").encode("ascii")


def build_records(
    manifest: dict[str, Any], page: dict[str, Any]
) -> list[tuple[float, ...]]:
    profile = manifest["property_profile"]
    grid = page["grid"]
    records: list[tuple[float, ...]] = []
    log_scale = math.log(float(manifest["coverage_oracle"]["gaussian_sigma_world"]))
    for row in range(grid["rows"]):
        for column in range(grid["columns"]):
            x = (
                grid["start_xy"][0]
                + column * grid["step_xy"][0]
                + grid["shift_xy"][0]
            )
            y = (
                grid["start_xy"][1]
                + row * grid["step_xy"][1]
                + grid["shift_xy"][1]
            )
            records.append(
                (
                    x,
                    y,
                    grid["z"],
                    0.0,
                    0.0,
                    0.0,
                    *page["dc"],
                    profile["opacity_logit"],
                    log_scale,
                    log_scale,
                    log_scale,
                    *profile["rotation_wxyz"],
                )
            )
    return records


def coverage(
    oracle: dict[str, Any], records: list[tuple[float, ...]]
) -> dict[str, Any]:
    viewport_width, viewport_height = oracle["viewport"]
    pixels_per_unit = oracle["pixels_per_world_unit"]
    radius = oracle["coverage_radius_pixels"]
    bin_width, bin_height = oracle["screen_bin_size"]
    centers: list[list[float]] = []
    ranges: list[list[int]] = []
    overlap_entries = 0
    occupied: set[tuple[int, int]] = set()
    ranges_disjoint = True
    for record in records:
        pixel_x = viewport_width * 0.5 + record[0] * pixels_per_unit
        pixel_y = viewport_height * 0.5 - record[1] * pixels_per_unit
        x_min = math.floor((pixel_x - radius) / bin_width)
        x_max = math.floor((pixel_x + radius) / bin_width)
        y_min = math.floor((pixel_y - radius) / bin_height)
        y_max = math.floor((pixel_y + radius) / bin_height)
        centers.append([pixel_x, pixel_y])
        ranges.append([x_min, y_min, x_max, y_max])
        overlap_entries += (x_max - x_min + 1) * (y_max - y_min + 1)
        for y_bin in range(y_min, y_max + 1):
            for x_bin in range(x_min, x_max + 1):
                key = (x_bin, y_bin)
                if key in occupied:
                    ranges_disjoint = False
                occupied.add(key)
    return {
        "centers": centers,
        "ranges": ranges,
        "overlap_entries": overlap_entries,
        "ranges_disjoint": ranges_disjoint,
    }


def unique_axis_ranges(ranges: list[list[int]], axis: int) -> list[list[int]]:
    values = sorted({(item[axis], item[axis + 2]) for item in ranges})
    return [[start, end] for start, end in values]


def generate_page(
    manifest: dict[str, Any], page: dict[str, Any]
) -> tuple[bytes, dict[str, Any]]:
    records = build_records(manifest, page)
    point_count = len(records)
    profile = manifest["property_profile"]
    packer = struct.Struct("<17f")
    require(
        packer.size == profile["record_stride_bytes"],
        "synthetic record stride differs from the manifest",
    )
    payload = b"".join(packer.pack(*record) for record in records)
    header = build_header(manifest, point_count)
    ply = header + payload
    minimum = [min(record[axis] for record in records) for axis in range(3)]
    maximum = [max(record[axis] for record in records) for axis in range(3)]
    coverage_result = coverage(manifest["coverage_oracle"], records)

    actual = {
        "point_count": point_count,
        "aabb_min": minimum,
        "aabb_max": maximum,
        "header_bytes": len(header),
        "payload_bytes": len(payload),
        "ply_bytes": len(ply),
        "payload_sha256": digest(payload),
        "ply_sha256": digest(ply),
        "screen_center_min": [
            min(center[0] for center in coverage_result["centers"]),
            min(center[1] for center in coverage_result["centers"]),
        ],
        "screen_center_max": [
            max(center[0] for center in coverage_result["centers"]),
            max(center[1] for center in coverage_result["centers"]),
        ],
        "unique_x_bin_ranges": unique_axis_ranges(coverage_result["ranges"], 0),
        "unique_y_bin_ranges": unique_axis_ranges(coverage_result["ranges"], 1),
        "expected_overlap_entries": coverage_result["overlap_entries"],
        "ranges_are_pairwise_disjoint": coverage_result["ranges_disjoint"],
    }
    return ply, actual


def validate_layout(manifest: dict[str, Any]) -> None:
    layout = manifest["device_layout_expectation"]
    require(
        layout["dg4_model_attribute_bytes"]
        == layout["point_count"] * layout["dg4_model_bytes_per_splat"],
        "synthetic DG-4 model bytes do not close",
    )
    require(
        layout["transitional_v1_unaligned_bytes"]
        == layout["point_count"] * layout["transitional_v1_bytes_per_splat"],
        "synthetic V1 bytes do not close",
    )
    aligned = align_up(
        layout["transitional_v1_unaligned_bytes"],
        layout["page_alignment_bytes"],
    )
    require(aligned == layout["aligned_page_bytes"], "aligned page bytes mismatch")
    require(
        aligned - layout["transitional_v1_unaligned_bytes"]
        == layout["alignment_waste_bytes"],
        "alignment waste mismatch",
    )
    require(
        layout["transitional_v1_is_permanent_cross_module_abi"] is False,
        "synthetic fixture must not freeze V1 as the permanent ABI",
    )


def validate_page(
    manifest: dict[str, Any], page: dict[str, Any], actual: dict[str, Any]
) -> None:
    layout = manifest["device_layout_expectation"]
    require(actual["point_count"] == layout["point_count"], "point count mismatch")
    for key in (
        "aabb_min",
        "aabb_max",
        "header_bytes",
        "payload_bytes",
        "ply_bytes",
        "payload_sha256",
        "ply_sha256",
        "screen_center_min",
        "screen_center_max",
        "unique_x_bin_ranges",
        "unique_y_bin_ranges",
        "expected_overlap_entries",
    ):
        require(actual[key] == page[key], f"{page['id']} mismatch: {key}")
    require(
        actual["ranges_are_pairwise_disjoint"]
        == manifest["coverage_oracle"]["ranges_are_pairwise_disjoint"],
        f"{page['id']} coverage overlap differs from the oracle",
    )


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Generate deterministic DG-5A Page B/C fixtures."
    )
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument(
        "--output-directory",
        type=Path,
        help="Optional output directory for generated .ply files and summary",
    )
    args = parser.parse_args()

    manifest_path = args.manifest.resolve()
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    require(
        manifest["schema_version"]
        == "gdspatial-gaussian-residency-synthetic-pages-v1",
        "unexpected synthetic page manifest schema",
    )
    require(manifest["license"] == "MIT", "generated fixture license must be MIT")
    validate_layout(manifest)

    generated: dict[str, bytes] = {}
    summaries: dict[str, Any] = {}
    for page in manifest["pages"]:
        ply, actual = generate_page(manifest, page)
        validate_page(manifest, page, actual)
        generated[page["id"]] = ply
        summaries[page["id"]] = actual

    require(
        summaries["page_b"]["ply_sha256"] != summaries["page_c"]["ply_sha256"],
        "Page C must be distinguishable from Page B",
    )
    require(
        len(generated["page_b"]) == len(generated["page_c"]),
        "Page B and C must have equal capacity requirements",
    )

    result = {
        "schema_version": "gdspatial-synthetic-page-generation-v1",
        "result": "PASS",
        "manifest_sha256": digest(manifest_path.read_bytes()),
        "pages": summaries,
        "equal_page_capacity": True,
        "distinguishable_sentinel": True,
    }
    if args.output_directory is not None:
        output = args.output_directory.resolve()
        output.mkdir(parents=True, exist_ok=True)
        for page_id, ply in generated.items():
            (output / f"{page_id}.ply").write_bytes(ply)
        (output / "summary.json").write_text(
            json.dumps(result, indent=2) + "\n", encoding="utf-8"
        )
        result["output_directory"] = str(output)

    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, TypeError, ValueError, OSError, json.JSONDecodeError) as error:
        print(f"[gdspatial-synthetic-pages] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
