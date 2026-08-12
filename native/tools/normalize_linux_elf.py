#!/usr/bin/env python3
"""Normalize approved Linux dependency paths embedded in a linked Edition ELF."""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import sys


class NormalizationError(ValueError):
    pass


def same_size_replacement(label: bytes, size: int) -> bytes:
    if len(label) > size:
        raise NormalizationError(
            f"safe replacement is longer than the embedded path: {label!r}"
        )
    return label + (b"/" * (size - len(label)))


def replace_required(
    payload: bytes,
    old: bytes,
    new_label: bytes,
    logical_name: str,
) -> tuple[bytes, int]:
    count = payload.count(old)
    if count == 0:
        raise NormalizationError(
            f"expected embedded {logical_name} was not found: {old!r}"
        )
    replacement = same_size_replacement(new_label, len(old))
    return payload.replace(old, replacement), count


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=pathlib.Path, required=True)
    parser.add_argument(
        "--dependency-root",
        type=pathlib.Path,
        required=True,
        help="vcpkg build root containing b/ and i/",
    )
    arguments = parser.parse_args()

    try:
        binary = arguments.binary.resolve()
        dependency_root = arguments.dependency_root.resolve()
        if not binary.is_file():
            raise NormalizationError(f"ELF binary is missing: {binary}")
        if dependency_root == pathlib.Path("/"):
            raise NormalizationError("dependency root may not be the filesystem root")
        payload = binary.read_bytes()
        if payload[:4] != b"\x7fELF":
            raise NormalizationError(f"not an ELF binary: {binary}")

        root = os.fsencode(str(dependency_root))
        source_prefix = root + b"/b/"
        engines_directory = root + b"/i/x64-linux/lib/engines-3"
        modules_directory = root + b"/i/x64-linux/lib/ossl-modules"

        payload, source_count = replace_required(
            payload,
            source_prefix,
            b"gdspatial-src:",
            "dependency source prefix",
        )
        payload, engines_count = replace_required(
            payload,
            engines_directory,
            b"/dev/null",
            "OpenSSL engines directory",
        )
        payload, modules_count = replace_required(
            payload,
            modules_directory,
            b"/dev/null",
            "OpenSSL modules directory",
        )

        if root in payload:
            raise NormalizationError(
                "dependency root remains embedded after exact normalization"
            )
        forbidden = re.compile(
            rb"(?i)(?:/tmp/|/home/|/mnt/[a-z]/|"
            rb"[a-z]:[\\/](?:users|code|ai-work|project|build|src)[\\/])"
        )
        if forbidden.search(payload):
            raise NormalizationError(
                "an absolute build/source path remains after normalization"
            )

        mode = binary.stat().st_mode
        temporary = binary.with_name(binary.name + ".normalize.tmp")
        temporary.write_bytes(payload)
        os.chmod(temporary, mode)
        os.replace(temporary, binary)
        print(
            "[gdspatial-linux-elf-normalize] PASS "
            f"(source={source_count}; engines={engines_count}; "
            f"modules={modules_count})"
        )
        return 0
    except (NormalizationError, OSError) as error:
        print(f"[gdspatial-linux-elf-normalize] FAIL: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
