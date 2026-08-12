#!/usr/bin/env python3
"""Compute a deterministic SHA-256 identity for a staged addon tree."""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import sys


def framed(digest: "hashlib._Hash", payload: bytes) -> None:
    digest.update(len(payload).to_bytes(8, "big"))
    digest.update(payload)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path)
    args = parser.parse_args()

    root = args.root.resolve()
    if not root.is_dir():
        print(f"addon tree is not a directory: {root}", file=sys.stderr)
        return 1

    files = sorted(
        (path for path in root.rglob("*") if path.is_file()),
        key=lambda path: path.relative_to(root).as_posix(),
    )
    if not files:
        print(f"addon tree is empty: {root}", file=sys.stderr)
        return 1

    digest = hashlib.sha256()
    framed(digest, b"gdspatial-dg5b-addon-tree-v1")
    for path in files:
        framed(digest, path.relative_to(root).as_posix().encode("utf-8"))
        framed(digest, path.read_bytes())
    print(digest.hexdigest())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
