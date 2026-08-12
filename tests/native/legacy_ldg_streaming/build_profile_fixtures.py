#!/usr/bin/env python3
"""Generate and validate commit-safe Legacy LDG v1 profile fixtures."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
from pathlib import Path
import struct
import sys
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_OUTPUT = SCRIPT_DIR / "fixtures" / "profile"
IDENTITY = [
    1.0,
    0.0,
    0.0,
    0.0,
    0.0,
    1.0,
    0.0,
    0.0,
    0.0,
    0.0,
    1.0,
    0.0,
    0.0,
    0.0,
    0.0,
    1.0,
]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def json_bytes(value: Any) -> bytes:
    return (
        json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + "\n"
    ).encode("utf-8")


def make_positive_document() -> dict[str, Any]:
    children = []
    for index in range(39):
        x = float((index % 8) * 4 - 14)
        y = float((index // 8) * 4 - 8)
        children.append(
            {
                "boundingVolume": {
                    "box": [
                        x,
                        y,
                        2.0,
                        2.0,
                        0.0,
                        0.0,
                        0.0,
                        2.0,
                        0.0,
                        0.0,
                        0.0,
                        2.0,
                    ]
                },
                "geometricError": 0.0,
                "refine": "REPLACE",
                "content": {"uri": f"tile-{index:02d}.ply"},
                "children": [],
                "transform": IDENTITY,
            }
        )
    return {
        "root": {
            "enuCenterForWGS84": [116.18418608646236, 40.232498008481, 0.0],
            "enuCenterForGCJ02": [116.19035331311177, 40.2337976447043, 0.0],
            "geometricError": 40703.66271009213,
            "bounds": [-16.0, -10.0, 0.0, 16.0, 10.0, 4.0],
            "boundingVolume": {"sphere": [0.0, 0.0, 2.0, 24.0]},
            "content": {"uri": ""},
            "refine": "NONE",
            "children": children,
            "transform": IDENTITY,
        }
    }


def make_ply_header(point_count: int, format_line: str) -> bytes:
    properties = [
        "x",
        "y",
        "z",
        "nx",
        "ny",
        "nz",
        "f_dc_0",
        "f_dc_1",
        "f_dc_2",
        "opacity",
        "scale_0",
        "scale_1",
        "scale_2",
        "rot_0",
        "rot_1",
        "rot_2",
        "rot_3",
    ]
    lines = ["ply", format_line, f"element vertex {point_count}"]
    lines.extend(f"property float {name}" for name in properties)
    lines.append("end_header")
    return ("\n".join(lines) + "\n").encode("ascii")


def b64(data: bytes) -> str:
    return base64.b64encode(data).decode("ascii")


def make_cases() -> dict[str, Any]:
    valid_payload = struct.pack(
        "<17f",
        1.0,
        2.0,
        3.0,
        0.0,
        0.0,
        1.0,
        0.1,
        0.2,
        0.3,
        1.0,
        -2.0,
        -2.0,
        -2.0,
        1.0,
        0.0,
        0.0,
        0.0,
    )
    valid_ply = make_ply_header(1, "format binary_little_endian 1.0") + valid_payload
    malformed_ply = [
        {
            "id": "ply_bad_magic",
            "base64": b64(b"not-ply\n"),
            "expected": "GDGS_LDG_PLY_MALFORMED",
        },
        {
            "id": "ply_truncated_header",
            "base64": b64(b"ply\nformat binary_little_endian 1.0\n"),
            "expected": "GDGS_LDG_PLY_MALFORMED",
        },
        {
            "id": "ply_unsupported_ascii",
            "base64": b64(make_ply_header(1, "format ascii 1.0") + b"0 0 0\n"),
            "expected": "GDGS_LDG_PLY_PROFILE_MISMATCH",
        },
        {
            "id": "ply_truncated_record",
            "base64": b64(
                make_ply_header(1, "format binary_little_endian 1.0")
                + valid_payload[:-4]
            ),
            "expected": "GDGS_LDG_PLY_MALFORMED",
        },
    ]
    return {
        "schema_version": "gdspatial-legacy-ldg-malicious-cases-v1",
        "base_document": "positive-locked-mini.json",
        "all_manifest_rejections_before_content_io": True,
        "cases": [
            {
                "id": "strict_missing_wrapper",
                "mode": "strict",
                "mutation": {"op": "none"},
                "expected": [
                    "GDGS_LDG_STRICT_MISSING_ASSET",
                    "GDGS_LDG_STRICT_MISSING_GEOMETRIC_ERROR",
                    "GDGS_LDG_STRICT_INVALID_REFINE_NONE",
                ],
            },
            {
                "id": "missing_private_wgs84_center",
                "mutation": {"op": "remove", "path": "/root/enuCenterForWGS84"},
                "expected": ["GDGS_LDG_INVALID_WGS84_CENTER"],
            },
            {
                "id": "invalid_private_gcj02_center_arity",
                "mutation": {
                    "op": "replace",
                    "path": "/root/enuCenterForGCJ02",
                    "value": [116.0, 40.0],
                },
                "expected": ["GDGS_LDG_INVALID_GCJ02_CENTER"],
            },
            {
                "id": "root_none_with_content",
                "mutation": {
                    "op": "replace",
                    "path": "/root/content/uri",
                    "value": "root.ply",
                },
                "expected": ["GDGS_LDG_ROOT_NONE_WITH_CONTENT_UNSUPPORTED"],
            },
            {
                "id": "child_none",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/refine",
                    "value": "NONE",
                },
                "expected": ["GDGS_LDG_NON_ROOT_REFINE_NONE"],
            },
            {
                "id": "duplicate_uri",
                "mutation": {
                    "op": "copy",
                    "from": "/root/children/0/content/uri",
                    "path": "/root/children/1/content/uri",
                },
                "expected": ["GDGS_LDG_DUPLICATE_CONTENT_URI"],
            },
            {
                "id": "empty_child_uri",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/content/uri",
                    "value": "",
                },
                "expected": ["GDGS_LDG_INVALID_CONTENT_URI"],
            },
            {
                "id": "parent_traversal_uri",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/content/uri",
                    "value": "../escape.ply",
                },
                "expected": ["GDGS_LDG_UNSAFE_CONTENT_URI"],
            },
            {
                "id": "encoded_traversal_uri",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/content/uri",
                    "value": "%2e%2e%2fescape.ply",
                },
                "expected": ["GDGS_LDG_UNSAFE_CONTENT_URI"],
            },
            {
                "id": "absolute_uri",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/content/uri",
                    "value": "/escape.ply",
                },
                "expected": ["GDGS_LDG_UNSAFE_CONTENT_URI"],
            },
            {
                "id": "invalid_transform",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/transform",
                    "value": IDENTITY[:-1],
                },
                "expected": ["GDGS_LDG_INVALID_TRANSFORM"],
            },
            {
                "id": "invalid_bounding_volume",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/boundingVolume/box",
                    "value": [0.0] * 11,
                },
                "expected": ["GDGS_LDG_INVALID_BOUNDING_VOLUME"],
            },
            {
                "id": "invalid_geometric_error",
                "mutation": {
                    "op": "replace",
                    "path": "/root/children/0/geometricError",
                    "value": -1.0,
                },
                "expected": ["GDGS_LDG_INVALID_NODE_GEOMETRIC_ERROR"],
            },
            {
                "id": "unknown_top_level_field",
                "mutation": {"op": "add", "path": "/guessedProfile", "value": True},
                "expected": ["GDGS_LDG_INVALID_TOP_LEVEL_FIELD"],
            },
            {
                "id": "excessive_depth",
                "generator": {"kind": "child_chain", "depth": 65},
                "expected": ["GDGS_LDG_LIMIT_DEPTH"],
            },
            {
                "id": "excessive_nodes",
                "generator": {"kind": "flat_children", "nodes": 4097},
                "expected": ["GDGS_LDG_LIMIT_NODES"],
            },
            {
                "id": "excessive_uri_bytes",
                "generator": {"kind": "uri_ascii_bytes", "bytes": 2049},
                "expected": ["GDGS_LDG_LIMIT_URI_BYTES"],
            },
            {
                "id": "excessive_uri_count",
                "generator": {"kind": "flat_unique_content_uris", "count": 40},
                "expected": ["GDGS_LDG_LIMIT_URI_COUNT"],
            },
            {
                "id": "raw_json_nan",
                "raw_document": "non-finite-nan.json",
                "expected": ["GDGS_LDG_INVALID_JSON"],
            },
            {
                "id": "raw_json_infinity",
                "raw_document": "non-finite-infinity.json",
                "expected": ["GDGS_LDG_INVALID_JSON"],
            },
        ],
        "ply_fixtures": {
            "valid_one_point": {
                "base64": b64(valid_ply),
                "bytes": len(valid_ply),
                "sha256": sha256_bytes(valid_ply),
                "expected_point_count": 1,
            },
            "malformed": malformed_ply,
        },
    }


def build_documents() -> dict[str, bytes]:
    positive = json_bytes(make_positive_document())
    nan_document = b'{"root":{"geometricError":NaN}}\n'
    infinity_document = b'{"root":{"geometricError":Infinity}}\n'
    cases = json_bytes(make_cases())
    documents = {
        "positive-locked-mini.json": positive,
        "non-finite-nan.json": nan_document,
        "non-finite-infinity.json": infinity_document,
        "malicious-cases.json": cases,
    }
    manifest = {
        "schema_version": "gdspatial-legacy-ldg-profile-fixtures-v1",
        "origin": "self-generated for this repository",
        "license": "MIT",
        "copied_reference_source_count": 0,
        "fixtures": [
            {
                "path": name,
                "bytes": len(data),
                "sha256": sha256_bytes(data),
            }
            for name, data in sorted(documents.items())
        ],
        "coverage": {
            "positive_nodes": 40,
            "positive_content_uris": 39,
            "manifest_malicious_cases": len(make_cases()["cases"]),
            "malformed_ply_cases": len(make_cases()["ply_fixtures"]["malformed"]),
        },
    }
    documents["fixture-manifest.json"] = json_bytes(manifest)
    return documents


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--write", action="store_true")
    args = parser.parse_args()

    documents = build_documents()
    if args.write:
        args.output.mkdir(parents=True, exist_ok=True)
        for name, data in documents.items():
            (args.output / name).write_bytes(data)

    for name, expected in documents.items():
        path = args.output / name
        require(path.is_file(), f"missing frozen fixture: {name}")
        actual = path.read_bytes()
        require(actual == expected, f"fixture drift: {name}")

    evidence = {
        "schema_version": "gdspatial-legacy-ldg-profile-fixture-validation-v1",
        "result": "PASS",
        "fixtures": len(documents),
        "fixture_manifest_sha256": sha256_bytes(
            documents["fixture-manifest.json"]
        ),
        "positive_nodes": 40,
        "positive_content_uris": 39,
        "manifest_malicious_cases": len(make_cases()["cases"]),
        "malformed_ply_cases": len(make_cases()["ply_fixtures"]["malformed"]),
    }
    print(json.dumps(evidence, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, TypeError, ValueError, OSError) as error:
        print(f"[legacy-ldg-profile-fixtures] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
