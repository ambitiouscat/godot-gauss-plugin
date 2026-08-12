#!/usr/bin/env python3

"""Validate the controlled DG-5A Page A PLY without redistributing it."""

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
DEFAULT_MANIFEST = SCRIPT_DIR / "fixtures" / "page_a" / "manifest.json"


def fail(message: str) -> None:
    raise ValueError(message)


def require(condition: bool, message: str) -> None:
    if not condition:
        fail(message)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def validate_manifest(manifest: dict[str, Any], repo_root: Path) -> None:
    require(
        manifest.get("schema_version")
        == "gdspatial-gaussian-residency-page-a-v1",
        "unexpected manifest schema",
    )
    storage = manifest["storage"]
    require(storage["committed"] is False, "controlled Page A must not be committed")
    require(
        storage["redistributed"] is False,
        "controlled Page A must not claim redistribution rights",
    )
    require(
        not Path(storage["path_hint"]).is_absolute(),
        "Page A path hint must not disclose an absolute path",
    )

    source = manifest["source"]
    properties = source["properties"]
    require(source["format"] == "binary_little_endian", "format must be binary LE")
    require(source["ply_version"] == "1.0", "PLY version must be 1.0")
    require(source["line_ending"] == "LF", "Page A header must use LF")
    require(source["point_count"] > 0, "point count must be positive")
    require(
        source["record_stride_bytes"] == len(properties) * 4,
        "record stride must equal the float32 property width",
    )
    require(
        source["payload_bytes"]
        == source["point_count"] * source["record_stride_bytes"],
        "payload byte equation does not close",
    )
    require(
        source["bytes"] == source["header_bytes"] + source["payload_bytes"],
        "source byte equation does not close",
    )
    require(
        source["finite_float_count"]
        == source["point_count"] * len(properties),
        "finite float count does not match the declared layout",
    )
    require(source["non_finite_float_count"] == 0, "manifest permits non-finite data")

    canonical = manifest["canonical_sizes"]
    require(
        canonical["dg4_model_attribute_bytes"]
        == source["point_count"] * canonical["dg4_model_bytes_per_splat"],
        "DG-4 model byte equation does not close",
    )
    require(
        canonical["transitional_v1_total_bytes"]
        == source["point_count"] * canonical["transitional_v1_bytes_per_splat"],
        "transitional V1 byte equation does not close",
    )
    require(
        canonical["transitional_v1_is_permanent_cross_module_abi"] is False,
        "the V1 physical layout must not be frozen as the permanent ABI",
    )

    require(
        manifest["validation_basis"]
        == "metadata_equations_and_optional_local_source_hash",
        "unexpected validation basis",
    )


def expected_header_lines(manifest: dict[str, Any]) -> list[str]:
    source = manifest["source"]
    lines = [
        "ply",
        f"format {source['format']} {source['ply_version']}",
        f"element {source['element']} {source['point_count']}",
    ]
    lines.extend(
        f"property {item['type']} {item['name']}" for item in source["properties"]
    )
    lines.append("end_header")
    return lines


def validate_source(
    manifest: dict[str, Any], source_path: Path
) -> dict[str, Any]:
    require(source_path.is_file(), f"Page A source is missing: {source_path}")
    source = manifest["source"]
    require(source_path.stat().st_size == source["bytes"], "Page A byte mismatch")
    require(sha256(source_path) == source["sha256"], "Page A SHA-256 mismatch")

    data = source_path.read_bytes()
    marker = b"end_header\n"
    require(marker in data[:4096], "LF end_header marker is missing")
    header_end = data.index(marker) + len(marker)
    require(header_end == source["header_bytes"], "Page A header byte mismatch")
    header = data[:header_end].decode("ascii")
    require("\r" not in header, "Page A header is not LF-only")
    require(
        header.splitlines() == expected_header_lines(manifest),
        "Page A header/property profile mismatch",
    )

    payload = data[header_end:]
    stride = source["record_stride_bytes"]
    require(len(payload) == source["payload_bytes"], "Page A payload byte mismatch")
    require(len(payload) % stride == 0, "Page A payload is not record-aligned")
    float_count = len(source["properties"])
    unpacker = struct.Struct(f"<{float_count}f")
    require(unpacker.size == stride, "Page A unpack stride mismatch")

    minimum = [math.inf, math.inf, math.inf]
    maximum = [-math.inf, -math.inf, -math.inf]
    finite_count = 0
    non_finite_count = 0
    record_count = 0
    for record in struct.iter_unpack(unpacker.format, payload):
        record_count += 1
        for value in record:
            if math.isfinite(value):
                finite_count += 1
            else:
                non_finite_count += 1
        for axis in range(3):
            minimum[axis] = min(minimum[axis], record[axis])
            maximum[axis] = max(maximum[axis], record[axis])

    require(record_count == source["point_count"], "Page A point count mismatch")
    require(finite_count == source["finite_float_count"], "finite count mismatch")
    require(
        non_finite_count == source["non_finite_float_count"],
        "non-finite count mismatch",
    )
    require(minimum == source["aabb_min"], "Page A AABB minimum mismatch")
    require(maximum == source["aabb_max"], "Page A AABB maximum mismatch")

    return {
        "source_validated": True,
        "source_bytes": len(data),
        "source_sha256": source["sha256"],
        "point_count": record_count,
        "record_stride_bytes": stride,
        "aabb_min": minimum,
        "aabb_max": maximum,
        "finite_float_count": finite_count,
        "non_finite_float_count": non_finite_count,
    }


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Validate the controlled DG-5A real PLY Page A fixture."
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=DEFAULT_MANIFEST,
        help="Page A manifest (defaults to the committed manifest)",
    )
    parser.add_argument(
        "--source",
        type=Path,
        help="Controlled local Page A PLY; omitted for metadata-only validation",
    )
    args = parser.parse_args()

    manifest_path = args.manifest.resolve()
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    repo_root = SCRIPT_DIR.parents[2]
    validate_manifest(manifest, repo_root)
    result: dict[str, Any] = {
        "schema_version": "gdspatial-page-a-validation-v1",
        "result": "PASS",
        "fixture_id": manifest["fixture_id"],
        "manifest_sha256": sha256(manifest_path),
        "source_validated": False,
    }
    if args.source is not None:
        result.update(validate_source(manifest, args.source.resolve()))

    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, TypeError, ValueError, OSError, json.JSONDecodeError) as error:
        print(f"[gdspatial-page-a] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
