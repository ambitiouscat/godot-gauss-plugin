#!/usr/bin/env python3

"""Validate the deterministic DG-5A device/world/view accounting topology."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[2]
DEFAULT_MANIFEST = SCRIPT_DIR / "fixtures" / "topology_manifest.json"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def align_up(value: int, alignment: int) -> int:
    require(value >= 0, "cannot align a negative value")
    require(alignment > 0, "alignment must be positive")
    return ((value + alignment - 1) // alignment) * alignment


def load_bound_manifest(binding: dict[str, Any]) -> dict[str, Any]:
    path = REPO_ROOT / binding["path"]
    require(path.is_file(), f"bound manifest is missing: {path}")
    require(sha256(path) == binding["sha256"], f"bound manifest drift: {path}")
    return json.loads(path.read_text(encoding="utf-8"))


def expected_trace(
    page_a_bytes: int, page_b_bytes: int, workspace_a: int, workspace_b: int
) -> list[dict[str, Any]]:
    total_workspace = workspace_a + workspace_b

    def stage(
        name: str,
        *,
        device_domains: int,
        worlds: int,
        views: int,
        active_pages: int,
        pending_pages: int,
        active_bytes: int,
        pending_bytes: int,
        world_a_refs: int,
        world_a_bytes: int,
        world_b_refs: int,
        world_b_bytes: int,
        view_a_refs: int,
        view_a_workspace: int,
        view_b_refs: int,
        view_b_workspace: int,
    ) -> dict[str, Any]:
        return {
            "stage": name,
            "device_domains": device_domains,
            "worlds": worlds,
            "views": views,
            "active_pages": active_pages,
            "pending_retirement_pages": pending_pages,
            "active_physical_bytes": active_bytes,
            "pending_retirement_bytes": pending_bytes,
            "committed_device_bytes": active_bytes + pending_bytes,
            "world_a_page_references": world_a_refs,
            "world_a_referenced_bytes": world_a_bytes,
            "world_b_page_references": world_b_refs,
            "world_b_referenced_bytes": world_b_bytes,
            "view_a_page_references": view_a_refs,
            "view_a_workspace_bytes": view_a_workspace,
            "view_b_page_references": view_b_refs,
            "view_b_workspace_bytes": view_b_workspace,
            "total_view_workspace_bytes": view_a_workspace + view_b_workspace,
        }

    return [
        stage(
            "empty",
            device_domains=0,
            worlds=0,
            views=0,
            active_pages=0,
            pending_pages=0,
            active_bytes=0,
            pending_bytes=0,
            world_a_refs=0,
            world_a_bytes=0,
            world_b_refs=0,
            world_b_bytes=0,
            view_a_refs=0,
            view_a_workspace=0,
            view_b_refs=0,
            view_b_workspace=0,
        ),
        stage(
            "register_topology",
            device_domains=1,
            worlds=2,
            views=2,
            active_pages=0,
            pending_pages=0,
            active_bytes=0,
            pending_bytes=0,
            world_a_refs=0,
            world_a_bytes=0,
            world_b_refs=0,
            world_b_bytes=0,
            view_a_refs=0,
            view_a_workspace=workspace_a,
            view_b_refs=0,
            view_b_workspace=workspace_b,
        ),
        stage(
            "share_page_a",
            device_domains=1,
            worlds=2,
            views=2,
            active_pages=1,
            pending_pages=0,
            active_bytes=page_a_bytes,
            pending_bytes=0,
            world_a_refs=1,
            world_a_bytes=page_a_bytes,
            world_b_refs=1,
            world_b_bytes=page_a_bytes,
            view_a_refs=1,
            view_a_workspace=workspace_a,
            view_b_refs=1,
            view_b_workspace=workspace_b,
        ),
        stage(
            "add_page_b_to_world_a_views",
            device_domains=1,
            worlds=2,
            views=2,
            active_pages=2,
            pending_pages=0,
            active_bytes=page_a_bytes + page_b_bytes,
            pending_bytes=0,
            world_a_refs=2,
            world_a_bytes=page_a_bytes + page_b_bytes,
            world_b_refs=1,
            world_b_bytes=page_a_bytes,
            view_a_refs=2,
            view_a_workspace=workspace_a,
            view_b_refs=2,
            view_b_workspace=workspace_b,
        ),
        stage(
            "remove_page_b_from_view_a",
            device_domains=1,
            worlds=2,
            views=2,
            active_pages=2,
            pending_pages=0,
            active_bytes=page_a_bytes + page_b_bytes,
            pending_bytes=0,
            world_a_refs=2,
            world_a_bytes=page_a_bytes + page_b_bytes,
            world_b_refs=1,
            world_b_bytes=page_a_bytes,
            view_a_refs=1,
            view_a_workspace=workspace_a,
            view_b_refs=2,
            view_b_workspace=workspace_b,
        ),
        stage(
            "retire_page_b_after_final_owner",
            device_domains=1,
            worlds=2,
            views=2,
            active_pages=1,
            pending_pages=1,
            active_bytes=page_a_bytes,
            pending_bytes=page_b_bytes,
            world_a_refs=1,
            world_a_bytes=page_a_bytes,
            world_b_refs=1,
            world_b_bytes=page_a_bytes,
            view_a_refs=1,
            view_a_workspace=workspace_a,
            view_b_refs=1,
            view_b_workspace=workspace_b,
        ),
        stage(
            "release_world_a_views_and_references",
            device_domains=1,
            worlds=2,
            views=0,
            active_pages=1,
            pending_pages=1,
            active_bytes=page_a_bytes,
            pending_bytes=page_b_bytes,
            world_a_refs=0,
            world_a_bytes=0,
            world_b_refs=1,
            world_b_bytes=page_a_bytes,
            view_a_refs=0,
            view_a_workspace=0,
            view_b_refs=0,
            view_b_workspace=0,
        ),
        stage(
            "complete_page_b_retirement",
            device_domains=1,
            worlds=2,
            views=0,
            active_pages=1,
            pending_pages=0,
            active_bytes=page_a_bytes,
            pending_bytes=0,
            world_a_refs=0,
            world_a_bytes=0,
            world_b_refs=1,
            world_b_bytes=page_a_bytes,
            view_a_refs=0,
            view_a_workspace=0,
            view_b_refs=0,
            view_b_workspace=0,
        ),
        stage(
            "release_world_b_and_retire_page_a",
            device_domains=1,
            worlds=0,
            views=0,
            active_pages=0,
            pending_pages=1,
            active_bytes=0,
            pending_bytes=page_a_bytes,
            world_a_refs=0,
            world_a_bytes=0,
            world_b_refs=0,
            world_b_bytes=0,
            view_a_refs=0,
            view_a_workspace=0,
            view_b_refs=0,
            view_b_workspace=0,
        ),
        stage(
            "complete_device_teardown",
            device_domains=0,
            worlds=0,
            views=0,
            active_pages=0,
            pending_pages=0,
            active_bytes=0,
            pending_bytes=0,
            world_a_refs=0,
            world_a_bytes=0,
            world_b_refs=0,
            world_b_bytes=0,
            view_a_refs=0,
            view_a_workspace=0,
            view_b_refs=0,
            view_b_workspace=0,
        ),
    ]


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Validate the DG-5A device/world/view topology fixture."
    )
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    args = parser.parse_args()

    manifest_path = args.manifest.resolve()
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    require(
        manifest["schema_version"]
        == "gdspatial-gaussian-residency-topology-v1",
        "unexpected topology manifest schema",
    )
    page_a = load_bound_manifest(manifest["input_manifests"]["page_a"])
    synthetic = load_bound_manifest(
        manifest["input_manifests"]["synthetic_pages"]
    )

    device_id = manifest["device"]["symbolic_id"]
    worlds = manifest["worlds"]
    views = manifest["views"]
    require(len(worlds) == 2, "topology must contain exactly two worlds")
    require(len(views) == 2, "World A must contain exactly two views")
    require(
        len({world["symbolic_id"] for world in worlds}) == 2,
        "world identities must be distinct",
    )
    require(
        all(world["device"] == device_id for world in worlds),
        "both worlds must share one RenderingDevice",
    )
    require(
        len({view["symbolic_id"] for view in views}) == 2,
        "view identities must be distinct",
    )
    require(
        all(view["world"] == "world-a" for view in views),
        "both explicit views must belong to World A",
    )
    require(
        views[0]["resolution"] != views[1]["resolution"],
        "view resolutions must differ",
    )
    require(views[0]["camera"] != views[1]["camera"], "view cameras must differ")
    for view in views:
        width, height = view["resolution"]
        require(
            view["prototype_workspace_bytes"] == width * height,
            f"{view['symbolic_id']} workspace formula mismatch",
        )

    alignment = manifest["device"]["page_alignment_bytes"]
    page_a_unaligned = page_a["canonical_sizes"]["transitional_v1_total_bytes"]
    page_a_aligned = align_up(page_a_unaligned, alignment)
    synthetic_layout = synthetic["device_layout_expectation"]
    page_b_unaligned = synthetic_layout["transitional_v1_unaligned_bytes"]
    page_b_aligned = align_up(page_b_unaligned, alignment)
    require(
        manifest["pages"]["page_a"]
        == {
            "unaligned_bytes": page_a_unaligned,
            "aligned_bytes": page_a_aligned,
            "alignment_waste_bytes": page_a_aligned - page_a_unaligned,
        },
        "Page A topology byte declaration mismatch",
    )
    require(
        manifest["pages"]["page_b"]
        == {
            "unaligned_bytes": page_b_unaligned,
            "aligned_bytes": page_b_aligned,
            "alignment_waste_bytes": page_b_aligned - page_b_unaligned,
        },
        "Page B topology byte declaration mismatch",
    )

    calculated = expected_trace(
        page_a_aligned,
        page_b_aligned,
        views[0]["prototype_workspace_bytes"],
        views[1]["prototype_workspace_bytes"],
    )
    require(
        calculated == manifest["expected_trace"],
        "topology accounting trace differs from the deterministic oracle",
    )
    require(
        calculated[2]["active_physical_bytes"] == page_a_aligned,
        "two-world Page A reference duplicated physical bytes",
    )
    require(
        calculated[6]["active_physical_bytes"] == page_a_aligned,
        "World B did not keep Page A physically resident",
    )
    require(
        calculated[5]["pending_retirement_bytes"] == page_b_aligned,
        "Page B retirement bytes were not retained",
    )
    final = calculated[-1]
    require(
        all(
            value == 0
            for key, value in final.items()
            if key != "stage" and isinstance(value, int)
        ),
        "final topology counters did not return to zero",
    )

    result = {
        "schema_version": "gdspatial-topology-validation-v1",
        "result": "PASS",
        "manifest_sha256": sha256(manifest_path),
        "stage_count": len(calculated),
        "device_domain_count": 1,
        "world_count": 2,
        "view_count": 2,
        "page_a_aligned_bytes": page_a_aligned,
        "page_b_aligned_bytes": page_b_aligned,
        "view_workspace_bytes": [
            views[0]["prototype_workspace_bytes"],
            views[1]["prototype_workspace_bytes"],
        ],
        "physical_page_a_copy_count": 1,
        "terminal_counters_zero": True,
    }
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, TypeError, ValueError, OSError, json.JSONDecodeError) as error:
        print(f"[gdspatial-topology] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
