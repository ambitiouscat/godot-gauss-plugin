#!/usr/bin/env python3
"""Validate the non-redistributed Page A and 39-tile LDG DG-5B fixtures.

This validator deliberately stops at the accepted change boundary.  It binds
the local bytes, PLY headers and the 39 content URIs to a committed manifest;
it does not normalize the private tileSet.json dialect, select tiles, decode
all 39 payloads or claim that Legacy LDG streaming is implemented.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import struct
import sys
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[2]
DEFAULT_BASELINE = SCRIPT_DIR / "fixtures" / "local-ldg-39-manifest.json"
PAGE_A_MANIFEST = (
    REPO_ROOT
    / "tests"
    / "native"
    / "gaussian_residency_spike"
    / "fixtures"
    / "page_a"
    / "manifest.json"
)

TYPE_WIDTHS = {
    "char": 1,
    "uchar": 1,
    "int8": 1,
    "uint8": 1,
    "short": 2,
    "ushort": 2,
    "int16": 2,
    "uint16": 2,
    "int": 4,
    "uint": 4,
    "int32": 4,
    "uint32": 4,
    "float": 4,
    "float32": 4,
    "double": 8,
    "float64": 8,
}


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


def safe_content_uri(uri: str) -> str:
    normalized = uri.replace("\\", "/")
    path = PurePosixPath(normalized)
    require(normalized == path.as_posix(), f"non-canonical content URI: {uri!r}")
    require(not path.is_absolute(), f"absolute content URI: {uri!r}")
    require(".." not in path.parts, f"parent traversal in content URI: {uri!r}")
    require(len(path.parts) == 1, f"nested content URI is not in profile: {uri!r}")
    require(path.suffix.lower() == ".ply", f"non-PLY content URI: {uri!r}")
    return normalized


def collect_content_uris(node: Any, output: list[str]) -> None:
    require(isinstance(node, dict), "tileset node must be an object")
    content = node.get("content")
    if content is not None:
        require(isinstance(content, dict), "node content must be an object")
        uri = content.get("uri", "")
        require(isinstance(uri, str), "content URI must be a string")
        if uri:
            output.append(safe_content_uri(uri))
    children = node.get("children", [])
    require(isinstance(children, list), "node children must be an array")
    for child in children:
        collect_content_uris(child, output)


def parse_ply(path: Path) -> tuple[dict[str, Any], list[dict[str, str]]]:
    require(path.is_file(), f"PLY is missing: {path.name}")
    with path.open("rb") as stream:
        prefix = stream.read(64 * 1024)
    marker = b"end_header\n"
    require(marker in prefix, f"PLY header exceeds 64 KiB: {path.name}")
    header_bytes = prefix.index(marker) + len(marker)
    try:
        lines = prefix[:header_bytes].decode("ascii").splitlines()
    except UnicodeDecodeError as error:
        raise ValueError(f"PLY header is not ASCII: {path.name}") from error

    require(lines and lines[0] == "ply", f"PLY magic mismatch: {path.name}")
    require(
        lines[1] == "format binary_little_endian 1.0",
        f"unsupported PLY format: {path.name}",
    )

    point_count: int | None = None
    in_vertex = False
    properties: list[dict[str, str]] = []
    stride = 0
    for line in lines[2:]:
        parts = line.split()
        if not parts or parts[0] in {"comment", "obj_info"}:
            continue
        if parts[0] == "element":
            require(len(parts) == 3, f"malformed element line: {path.name}")
            in_vertex = parts[1] == "vertex"
            if in_vertex:
                require(point_count is None, f"duplicate vertex element: {path.name}")
                point_count = int(parts[2])
                require(point_count >= 0, f"negative vertex count: {path.name}")
            continue
        if parts[0] == "property" and in_vertex:
            require(
                len(parts) == 3 and parts[1] != "list",
                f"unsupported vertex property: {path.name}",
            )
            width = TYPE_WIDTHS.get(parts[1])
            require(width is not None, f"unknown PLY scalar type: {parts[1]}")
            properties.append({"type": parts[1], "name": parts[2]})
            stride += int(width)

    require(point_count is not None, f"vertex element is missing: {path.name}")
    require(properties, f"vertex properties are missing: {path.name}")
    payload_bytes = int(point_count) * stride
    require(
        path.stat().st_size == header_bytes + payload_bytes,
        f"PLY size equation does not close: {path.name}",
    )
    return (
        {
            "uri": path.name,
            "bytes": path.stat().st_size,
            "sha256": sha256_file(path),
            "point_count": point_count,
            "header_bytes": header_bytes,
            "record_stride_bytes": stride,
            "payload_bytes": payload_bytes,
        },
        properties,
    )


def build_candidate(fixture_root: Path) -> dict[str, Any]:
    fixture_root = fixture_root.resolve()
    require(fixture_root.is_dir(), "fixture root is not a directory")
    tileset_path = fixture_root / "tileSet.json"
    require(tileset_path.is_file(), "tileSet.json is missing")
    tileset = json.loads(tileset_path.read_text(encoding="utf-8"))
    require(set(tileset) == {"root"}, "private LDG root shape changed")
    root = tileset["root"]

    uris: list[str] = []
    collect_content_uris(root, uris)
    require(len(uris) == 39, f"expected 39 content URIs, found {len(uris)}")
    require(len(set(uris)) == 39, "content URIs are not unique")
    actual_names = sorted(path.name for path in fixture_root.glob("*.ply"))
    require(sorted(uris) == actual_names, "tileset URI set differs from local PLY set")

    contents: list[dict[str, Any]] = []
    common_properties: list[dict[str, str]] | None = None
    for uri in sorted(uris):
        entry, properties = parse_ply(fixture_root / uri)
        if common_properties is None:
            common_properties = properties
        require(
            properties == common_properties,
            f"PLY vertex profile differs from the first tile: {uri}",
        )
        contents.append(entry)
    assert common_properties is not None

    page_a = json.loads(PAGE_A_MANIFEST.read_text(encoding="utf-8"))
    selected_uri = page_a["storage"]["source_tileset"]["selected_uri"]
    selected = next((item for item in contents if item["uri"] == selected_uri), None)
    require(selected is not None, "Page A URI is absent from the 39-tile set")
    require(
        selected["bytes"] == page_a["source"]["bytes"]
        and selected["sha256"] == page_a["source"]["sha256"]
        and selected["point_count"] == page_a["source"]["point_count"],
        "Page A bytes/hash/point count differ from the admitted Page A manifest",
    )

    compact_contents = [
        [
            item["uri"],
            item["bytes"],
            item["sha256"],
            item["point_count"],
            item["header_bytes"],
        ]
        for item in contents
    ]
    return {
        "schema_version": "gdspatial-dg5b-local-ldg-39-manifest-v1",
        "fixture_id": "gauss-test-ldg-plys-39-controlled-input",
        "scope": {
            "committed_source_bytes": False,
            "redistributed": False,
            "rights_basis": (
                "User-provided local project input; internal validation only; "
                "no redistribution rights assumed."
            ),
            "path_hint": "gauss-test/ldg_plys",
            "validation_only": True,
            "streaming_or_normalization_claim": False,
        },
        "tileset": {
            "uri": "tileSet.json",
            "bytes": tileset_path.stat().st_size,
            "sha256": sha256_file(tileset_path),
            "content_uri_count": len(uris),
            "root_refine": root.get("refine"),
            "enu_center_wgs84": root.get("enuCenterForWGS84"),
            "enu_center_gcj02": root.get("enuCenterForGCJ02"),
            "bounds": root.get("bounds"),
            "bounding_sphere": (root.get("boundingVolume") or {}).get("sphere"),
        },
        "vertex_profile": {
            "format": "binary_little_endian",
            "version": "1.0",
            "properties": common_properties,
            "profile_sha256": canonical_sha256(common_properties),
        },
        "content_entry_fields": [
            "uri",
            "bytes",
            "sha256",
            "point_count",
            "header_bytes",
        ],
        "contents": compact_contents,
        "totals": {
            "content_files": len(contents),
            "source_bytes": sum(item["bytes"] for item in contents),
            "point_count": sum(item["point_count"] for item in contents),
            "minimum_source_bytes": min(item["bytes"] for item in contents),
            "maximum_source_bytes": max(item["bytes"] for item in contents),
            "minimum_point_count": min(item["point_count"] for item in contents),
            "maximum_point_count": max(item["point_count"] for item in contents),
        },
        "page_a_binding": {
            "uri": selected_uri,
            "manifest": (
                "tests/native/gaussian_residency_spike/fixtures/page_a/manifest.json"
            ),
            "manifest_sha256": sha256_file(PAGE_A_MANIFEST),
            "bytes": selected["bytes"],
            "sha256": selected["sha256"],
            "point_count": selected["point_count"],
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture-root", required=True, type=Path)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--output", type=Path)
    parser.add_argument(
        "--print-candidate",
        action="store_true",
        help="print the deterministic manifest candidate instead of validating",
    )
    args = parser.parse_args()

    candidate = build_candidate(args.fixture_root)
    if args.print_candidate:
        print(json.dumps(candidate, ensure_ascii=False, indent=2))
        return 0

    baseline_path = args.baseline.resolve()
    require(baseline_path.is_file(), f"fixture baseline is missing: {baseline_path}")
    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    require(candidate == baseline, "local fixture differs from the frozen manifest")

    evidence = {
        "schema_version": "gdspatial-dg5b-local-fixture-validation-v1",
        "result": "PASS",
        "fixture_root": "provided_non_redistributed_root",
        "baseline": str(baseline_path.relative_to(REPO_ROOT)).replace("\\", "/"),
        "baseline_sha256": sha256_file(baseline_path),
        "fixture_identity_sha256": canonical_sha256(candidate),
        "tileset": candidate["tileset"],
        "totals": candidate["totals"],
        "page_a_binding": candidate["page_a_binding"],
        "streaming_or_normalization_claim": False,
    }
    rendered = json.dumps(evidence, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(rendered, encoding="utf-8")
    print(rendered, end="")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (
        KeyError,
        TypeError,
        ValueError,
        OSError,
        json.JSONDecodeError,
        struct.error,
    ) as error:
        print(f"[gdspatial-dg5b-local-fixtures] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
