#!/usr/bin/env python3
"""Build or validate the deterministic Legacy LDG v1 accessor script."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[2]
ASSET_MANIFEST_PATH = SCRIPT_DIR / "fixtures" / "legacy-ldg-v1-assets.json"
DEFAULT_BASELINE = SCRIPT_DIR / "fixtures" / "legacy-ldg-v1-accessor.json"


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


def build_candidate() -> dict[str, Any]:
    assets = json.loads(ASSET_MANIFEST_PATH.read_text(encoding="utf-8"))
    require(assets["profile_id"] == "legacy-ldg-manifest-v1", "asset profile drift")
    contents = assets["contents"]
    require(len(contents) == 39, "accessor script requires exactly 39 contents")

    resources = [
        {
            "uri": "tileSet.json",
            "kind": "manifest",
            "bytes": assets["tileset"]["bytes"],
            "sha256": assets["tileset"]["sha256"],
            "pck_uri": "res://legacy_ldg_v1/tileSet.json",
            "in_memory_key": f"sha256:{assets['tileset']['sha256']}",
            "materialize": "on_explicit_manifest_get",
            "completion_slot": 0,
            "delay_ticks": 0,
        }
    ]
    for index, content in enumerate(contents, start=1):
        resources.append(
            {
                "uri": content["uri"],
                "kind": "ply",
                "node_path": content["node_path"],
                "tree_depth": content["node_path"].count("/children/"),
                "bytes": content["bytes"],
                "sha256": content["sha256"],
                "point_count": content["point_count"],
                "pck_uri": f"res://legacy_ldg_v1/{content['uri']}",
                "in_memory_key": f"sha256:{content['sha256']}",
                "materialize": "on_cesium_content_ticket_get_only",
                "completion_slot": index,
                "delay_ticks": 1 + ((index - 1) % 4),
            }
        )

    representative_by_depth: dict[str, str] = {}
    for content in contents:
        depth = str(content["node_path"].count("/children/"))
        representative_by_depth.setdefault(depth, content["uri"])
    require(
        sorted(representative_by_depth) == ["1", "2", "3", "4"],
        "expected representative content at every tree depth",
    )

    return {
        "schema_version": "gdspatial-legacy-ldg-accessor-script-v1",
        "script_id": "legacy-ldg-v1-accessor",
        "source_profile": "legacy-ldg-manifest-v1",
        "normalizer_profile": "legacy-ldg-normalizer-v1",
        "bridge_profile": "legacy-ldg-ply-bridge-v1",
        "asset_manifest": {
            "path": (
                "tests/native/legacy_ldg_streaming/fixtures/"
                "legacy-ldg-v1-assets.json"
            ),
            "bytes": ASSET_MANIFEST_PATH.stat().st_size,
            "sha256": sha256_file(ASSET_MANIFEST_PATH),
            "canonical_identity_sha256": canonical_sha256(assets),
        },
        "cesium": {
            "commit": "004a56acdd0bd9c5c1f6142dc5c1264c639d5a83",
            "build_flags": {
                "BUILD_SHARED_LIBS": False,
                "CESIUM_USE_EZVCPKG": False,
                "CESIUM_TESTS_ENABLED": False,
                "CESIUM_ENABLE_CLANG_TIDY": False,
                "CESIUM_ENABLE_CLANG_TIDY_ON_BUILD": False,
                "CESIUM_TRACING_ENABLED": False,
                "CESIUM_COVERAGE_ENABLED": False,
                "CESIUM_INSTALL_STATIC_LIBS": False,
                "CESIUM_INSTALL_HEADERS": False,
                "CESIUM_MSVC_STATIC_RUNTIME_ENABLED": True,
                "CESIUM_DEBUG_TILE_UNLOADING": False,
                "CESIUM_CLANG_TIME_TRACE": False,
                "CESIUM_GLM_STRICT_ENABLED": True,
                "CESIUM_DISABLE_CURL": False,
                "CESIUM_DISABLE_LIBJPEG_TURBO": False,
            },
        },
        "transport": {
            "modes": ["pck_res", "in_memory"],
            "declared_root": "res://legacy_ldg_v1",
            "os_path_fallback": False,
            "real_network_enabled": False,
            "http_selection_oracle": False,
            "body_preload": False,
            "body_materialization": "only_after_matching_IAssetAccessor_get",
            "source_io_owner": "Cesium_IAssetAccessor",
            "raw_cache_owner": "Cesium_accessor_partition",
            "cancellation_owner": "Cesium_content_ticket",
        },
        "scheduler": {
            "tick_source": "explicit_integer_tick",
            "wall_clock_used": False,
            "completion_order": "completion_slot_then_canonical_uri",
            "same_slot_order": "canonical_uri_ascii",
            "request_order_source": "Cesium_content_ticket",
            "unrequested_resource_completions": 0,
            "worker_count": 1,
            "deterministic_seed": 1279543126,
        },
        "partitions": {
            "credential_partition": "legacy-ldg-v1-local-anonymous",
            "cold_runs": [
                {
                    "run": 1,
                    "cache_partition": "legacy-ldg-v1-cold-001",
                    "initial_snapshot": [],
                },
                {
                    "run": 2,
                    "cache_partition": "legacy-ldg-v1-cold-002",
                    "initial_snapshot": [],
                },
                {
                    "run": 3,
                    "cache_partition": "legacy-ldg-v1-cold-003",
                    "initial_snapshot": [],
                },
            ],
            "declared_warm_snapshot": {
                "snapshot_id": "legacy-ldg-v1-warm-manifest-only",
                "cache_partition": "legacy-ldg-v1-warm-001",
                "resources": ["tileSet.json"],
                "ply_resources": [],
            },
        },
        "resources": resources,
        "scripted_events": {
            "baseline": {
                "outcome": "success",
                "completion_policy": "resource_descriptor",
            },
            "delayed_replacement": {
                "uri": "17_107839_36240.ply",
                "request_tick": 10,
                "completion_tick": 41,
                "minimum_rendered_delay_frames": 30,
                "outcome": "success",
            },
            "failure_by_tree_depth": [
                {
                    "tree_depth": int(depth),
                    "uri": uri,
                    "outcome": "io_failure",
                    "error": "GDGS_LDG_ACCESSOR_SCRIPTED_FAILURE",
                }
                for depth, uri in sorted(representative_by_depth.items())
            ],
            "cancellation": {
                "uri": representative_by_depth["4"],
                "request_tick": 20,
                "cancel_tick": 22,
                "late_completion_tick": 26,
                "transport_abort_owned_by": "Cesium_content_ticket",
                "adapter_action": "drain_stale_completion_without_publish",
            },
        },
        "acceptance": {
            "required_identical_cold_runs": 3,
            "compare_per_generation_sets": True,
            "compare_event_trace": True,
            "network_must_be_disabled": True,
            "manifest_get_reads_ply_body": False,
            "unrequested_ply_io_count": 0,
            "second_source_io_owner_count": 0,
            "second_raw_cache_count": 0,
            "second_cancellation_domain_count": 0,
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--print-candidate", action="store_true")
    args = parser.parse_args()

    candidate = build_candidate()
    rendered = json.dumps(candidate, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with args.output.open("w", encoding="utf-8", newline="\n") as stream:
            stream.write(rendered)
    if args.print_candidate:
        print(rendered, end="")
        return 0

    baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
    require(candidate == baseline, "accessor script differs from frozen baseline")
    evidence = {
        "schema_version": "gdspatial-legacy-ldg-accessor-validation-v1",
        "result": "PASS",
        "baseline": str(args.baseline.resolve().relative_to(REPO_ROOT)).replace(
            "\\", "/"
        ),
        "baseline_bytes": args.baseline.stat().st_size,
        "baseline_sha256": sha256_file(args.baseline),
        "canonical_identity_sha256": canonical_sha256(candidate),
        "resources": len(candidate["resources"]),
        "ply_resources": sum(
            resource["kind"] == "ply" for resource in candidate["resources"]
        ),
        "cold_runs": len(candidate["partitions"]["cold_runs"]),
        "network_enabled": candidate["transport"]["real_network_enabled"],
        "cesium_commit": candidate["cesium"]["commit"],
    }
    print(json.dumps(evidence, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, TypeError, ValueError, OSError, json.JSONDecodeError) as error:
        print(f"[legacy-ldg-accessor] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
