#!/usr/bin/env python3
"""Fail when a shader names a third-party component that is not reviewed.

The gap this closes: six shaders derived from `jaesung-cs/vulkan_radix_sort`
carried an inline MIT provenance header, yet the component appeared nowhere in
`third-party-license-review.candidate.json`, the repository LICENSE, the docs,
or any NOTICE. Nothing in the build could notice, because
`GdSpatialDependencyAudit.cmake` guards *reference-checkout paths* and never
inspects shaders at all.

Two rules, both mechanical:

1. Every shader carrying a third-party provenance marker must name a component
   present in the reviewed list.
2. Every shader without a marker must be listed as first-party, so "original"
   is an asserted fact rather than the absence of a comment.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

MARKER_PATTERN = re.compile(
    r"(?:modified under|derived from|adapted from|Source:)\s*(.*)",
    re.IGNORECASE,
)
REPO_PATTERN = re.compile(r"github\.com/([\w.-]+/[\w.-]+)")
HEADER_LINES = 24


def load_reviewed(path: pathlib.Path) -> dict[str, str]:
    data = json.loads(path.read_text(encoding="utf-8"))
    reviewed: dict[str, str] = {}
    for component in data.get("components", []):
        name = component.get("name", "")
        reviewed[name.lower()] = name
        repository = component.get("repository", "")
        if repository:
            reviewed[repository.lower()] = name
    return reviewed


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--addons-root", type=pathlib.Path, required=True)
    parser.add_argument("--review", type=pathlib.Path, required=True)
    parser.add_argument("--first-party", type=pathlib.Path, required=True)
    args = parser.parse_args()

    reviewed = load_reviewed(args.review)
    first_party = {
        line.strip()
        for line in args.first_party.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.startswith("#")
    }

    shaders = sorted(args.addons_root.rglob("*.glsl"))
    if not shaders:
        print("[gdspatial-shader-provenance] FAIL no shaders found")
        return 1

    failures: list[str] = []
    third_party: list[tuple[str, str]] = []
    declared_first_party: list[str] = []

    for shader in shaders:
        rel = shader.relative_to(args.addons_root.parent).as_posix()
        head = "\n".join(
            shader.read_text(encoding="utf-8", errors="replace").splitlines()[
                :HEADER_LINES
            ]
        )
        repo_match = REPO_PATTERN.search(head)
        marker_match = MARKER_PATTERN.search(head)
        if repo_match or marker_match:
            component = repo_match.group(1) if repo_match else ""
            key = component.lower()
            short = key.split("/")[-1] if key else ""
            if key in reviewed or short in reviewed:
                third_party.append((rel, reviewed.get(key, reviewed.get(short, component))))
            else:
                failures.append(
                    f"{rel} names third-party component "
                    f"{component or marker_match.group(1).strip()!r} which is "
                    f"absent from the reviewed component list"
                )
        else:
            if rel in first_party:
                declared_first_party.append(rel)
            else:
                failures.append(
                    f"{rel} carries no provenance marker and is not declared "
                    f"first-party; absence of a comment is not evidence of "
                    f"authorship"
                )

    if failures:
        print("[gdspatial-shader-provenance] FAIL")
        for failure in failures:
            print(f"  {failure}")
        return 1

    print(
        "[gdspatial-shader-provenance] PASS "
        f"({len(shaders)} shaders; {len(third_party)} reviewed third-party; "
        f"{len(declared_first_party)} declared first-party)"
    )
    for rel, component in third_party:
        print(f"  third-party: {rel} -> {component}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
