#!/usr/bin/env python3
"""Build or validate the non-redistributed Legacy LDG v1 asset manifest."""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import math
import mmap
from pathlib import Path
import struct
import sys
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[2]
DG5B_VALIDATOR_PATH = (
    REPO_ROOT
    / "tests"
    / "native"
    / "multitile_gaussian_renderer"
    / "validate_local_fixtures.py"
)
DG5B_BASELINE_PATH = (
    REPO_ROOT
    / "tests"
    / "native"
    / "multitile_gaussian_renderer"
    / "fixtures"
    / "local-ldg-39-manifest.json"
)
DEFAULT_BASELINE = SCRIPT_DIR / "fixtures" / "legacy-ldg-v1-assets.json"
RECORD_FORMAT = struct.Struct("<17f")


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


def load_dg5b_validator() -> Any:
    spec = importlib.util.spec_from_file_location(
        "gdspatial_dg5b_local_fixture_validator", DG5B_VALIDATOR_PATH
    )
    require(spec is not None and spec.loader is not None, "cannot load DG-5B validator")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def collect_node_metadata(
    node: Any, path: str, output: dict[str, dict[str, Any]]
) -> None:
    require(isinstance(node, dict), f"node is not an object: {path}")
    content = node.get("content")
    if isinstance(content, dict) and content.get("uri"):
        uri = content["uri"]
        require(uri not in output, f"duplicate node metadata URI: {uri}")
        output[uri] = {
            "node_path": path,
            "geometric_error": node.get("geometricError"),
            "refine": node.get("refine"),
            "bounding_volume": node.get("boundingVolume"),
            "transform_column_major": node.get("transform"),
        }
    children = node.get("children", [])
    require(isinstance(children, list), f"children is not an array: {path}")
    for index, child in enumerate(children):
        collect_node_metadata(child, f"{path}/children/{index}", output)


def scan_position_bounds(
    path: Path, header_bytes: int, point_count: int
) -> list[float]:
    require(path.is_file(), f"missing PLY: {path.name}")
    require(point_count > 0, f"empty PLY is outside the locked profile: {path.name}")
    payload_bytes = point_count * RECORD_FORMAT.size
    require(
        path.stat().st_size == header_bytes + payload_bytes,
        f"PLY payload equation changed: {path.name}",
    )

    minimum = [math.inf, math.inf, math.inf]
    maximum = [-math.inf, -math.inf, -math.inf]
    observed = 0
    with path.open("rb") as stream:
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as mapped:
            payload = memoryview(mapped)[header_bytes:]
            try:
                for record in RECORD_FORMAT.iter_unpack(payload):
                    x, y, z = record[0], record[1], record[2]
                    require(
                        math.isfinite(x) and math.isfinite(y) and math.isfinite(z),
                        f"non-finite position in {path.name} at point {observed}",
                    )
                    if x < minimum[0]:
                        minimum[0] = x
                    if y < minimum[1]:
                        minimum[1] = y
                    if z < minimum[2]:
                        minimum[2] = z
                    if x > maximum[0]:
                        maximum[0] = x
                    if y > maximum[1]:
                        maximum[1] = y
                    if z > maximum[2]:
                        maximum[2] = z
                    observed += 1
            finally:
                payload.release()
    require(observed == point_count, f"point count drift while scanning {path.name}")
    return minimum + maximum


def build_candidate(fixture_root: Path) -> dict[str, Any]:
    fixture_root = fixture_root.resolve()
    require(fixture_root.is_dir(), "fixture root is not a directory")

    dg5b_validator = load_dg5b_validator()
    dg5b_candidate = dg5b_validator.build_candidate(fixture_root)
    dg5b_baseline = json.loads(DG5B_BASELINE_PATH.read_text(encoding="utf-8"))
    require(
        dg5b_candidate == dg5b_baseline,
        "local closure differs from the accepted DG-5B fixture manifest",
    )

    tileset_path = fixture_root / "tileSet.json"
    tileset = json.loads(tileset_path.read_text(encoding="utf-8"))
    root = tileset["root"]
    node_metadata: dict[str, dict[str, Any]] = {}
    collect_node_metadata(root, "/root", node_metadata)
    require(len(node_metadata) == 39, "expected metadata for exactly 39 content nodes")

    fields = dg5b_baseline["content_entry_fields"]
    compact_entries = dg5b_baseline["contents"]
    contents: list[dict[str, Any]] = []
    union_minimum = [math.inf, math.inf, math.inf]
    union_maximum = [-math.inf, -math.inf, -math.inf]
    for compact in compact_entries:
        base = dict(zip(fields, compact, strict=True))
        bounds = scan_position_bounds(
            fixture_root / base["uri"],
            int(base["header_bytes"]),
            int(base["point_count"]),
        )
        for axis in range(3):
            union_minimum[axis] = min(union_minimum[axis], bounds[axis])
            union_maximum[axis] = max(union_maximum[axis], bounds[axis + 3])
        node = node_metadata[base["uri"]]
        contents.append(
            {
                **base,
                "expected_position_bounds_source_local": bounds,
                **node,
            }
        )

    require(
        [entry["uri"] for entry in contents]
        == [entry[0] for entry in compact_entries],
        "content order differs from the accepted manifest",
    )

    return {
        "schema_version": "gdspatial-legacy-ldg-test-asset-manifest-v1",
        "fixture_id": "legacy-ldg-v1-gauss-test-ldg-plys-39",
        "profile_id": "legacy-ldg-manifest-v1",
        "rights_and_provenance": {
            "redistributed": False,
            "committed_source_bytes": False,
            "rights_basis": (
                "User-provided local project input; internal validation only; "
                "no redistribution rights assumed."
            ),
            "implementation_provenance": (
                "Manifest and bounds validator are an independent implementation; "
                "no digitalearth-dev source, constants, binary or asset is copied."
            ),
        },
        "acquisition_and_mirror": {
            "acquisition": "workspace-user-provided Godot project data",
            "project_relative_locator": "gauss-test/ldg_plys",
            "validation_argument": "--fixture-root <workspace>/gauss-test/ldg_plys",
            "controlled_local_mirror": "workspace/gauss-test/ldg_plys",
            "remote_mirror": None,
            "redistributable_mirror_available": False,
        },
        "tileset": {
            **dg5b_baseline["tileset"],
            "sha256_recomputed": sha256_file(tileset_path),
            "expected_normalized_node_count": 40,
            "expected_normalized_content_uri_count": 39,
            "expected_normalized_root_refine": "ADD",
            "expected_descendant_replace_count": 39,
        },
        "vertex_profile": dg5b_baseline["vertex_profile"],
        "content_entry_fields": [
            "uri",
            "bytes",
            "sha256",
            "point_count",
            "header_bytes",
            "expected_position_bounds_source_local",
            "node_path",
            "geometric_error",
            "refine",
            "bounding_volume",
            "transform_column_major",
        ],
        "contents": contents,
        "totals": {
            **dg5b_baseline["totals"],
            "expected_position_bounds_source_local_union": (
                union_minimum + union_maximum
            ),
        },
        "reference_fixture_binding": {
            "path": (
                "tests/native/multitile_gaussian_renderer/fixtures/"
                "local-ldg-39-manifest.json"
            ),
            "bytes": DG5B_BASELINE_PATH.stat().st_size,
            "sha256": sha256_file(DG5B_BASELINE_PATH),
            "canonical_identity_sha256": canonical_sha256(dg5b_baseline),
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture-root", required=True, type=Path)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--print-candidate", action="store_true")
    args = parser.parse_args()

    candidate = build_candidate(args.fixture_root)
    rendered = json.dumps(candidate, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with args.output.open("w", encoding="utf-8", newline="\n") as stream:
            stream.write(rendered)
    if args.print_candidate:
        print(rendered, end="")
        return 0

    baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
    require(candidate == baseline, "local asset closure differs from frozen manifest")
    evidence = {
        "schema_version": "gdspatial-legacy-ldg-asset-validation-v1",
        "result": "PASS",
        "fixture_root": "provided_non_redistributed_root",
        "baseline": str(args.baseline.resolve().relative_to(REPO_ROOT)).replace(
            "\\", "/"
        ),
        "baseline_bytes": args.baseline.stat().st_size,
        "baseline_sha256": sha256_file(args.baseline),
        "canonical_identity_sha256": canonical_sha256(candidate),
        "tileset": candidate["tileset"],
        "totals": candidate["totals"],
        "content_uri_count": len(candidate["contents"]),
        "content_uri_sha256": canonical_sha256(
            [entry["uri"] for entry in candidate["contents"]]
        ),
    }
    print(json.dumps(evidence, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, TypeError, ValueError, OSError, json.JSONDecodeError) as error:
        print(f"[legacy-ldg-assets] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
