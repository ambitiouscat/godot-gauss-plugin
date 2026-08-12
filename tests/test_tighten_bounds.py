"""Unit tests for the standalone tight-bounds utility."""

from __future__ import annotations

import importlib.util
import json
import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path


TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
SCRIPT_PATH = TOOLS_DIR / "tighten_bounds.py"
SPEC = importlib.util.spec_from_file_location("tighten_bounds", SCRIPT_PATH)
tighten_bounds = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
sys.modules[SPEC.name] = tighten_bounds
SPEC.loader.exec_module(tighten_bounds)


def make_ply(
    points,
    *,
    properties=("x", "y", "z"),
    format_name="binary_little_endian",
    values=None,
):
    """Build a minimal binary PLY fixture with float scalar properties."""

    header = [
        "ply",
        f"format {format_name} 1.0",
        f"element vertex {len(points)}",
        *(f"property float {name}" for name in properties),
        "end_header",
        "",
    ]
    rows = points if values is None else values
    payload = b"".join(
        struct.pack(f"<{len(properties)}f", *row) for row in rows
    )
    return "\n".join(header).encode("ascii") + payload


def make_tileset(
    directory: Path,
    *,
    ply_bytes: bytes | None,
    content_uri: str = "tile.ply",
) -> Path:
    if ply_bytes is not None:
        (directory / "tile.ply").write_bytes(ply_bytes)
    document = {
        "root": {
            "boundingVolume": {"sphere": [0.0, 0.0, 0.0, 100.0]},
            "children": [
                {
                    "boundingVolume": {"box": [0.0] * 12},
                    "content": {"uri": content_uri},
                }
            ],
        }
    }
    path = directory / "tileSet.json"
    path.write_text(json.dumps(document, indent=2), encoding="utf-8")
    return path


class TightenBoundsTests(unittest.TestCase):
    def assert_prewrite_failure(self, directory, json_path, error_type):
        original = json_path.read_bytes()
        with self.assertRaises(error_type):
            tighten_bounds.main([str(directory)])
        self.assertEqual(json_path.read_bytes(), original)
        self.assertFalse((directory / "tileSet.json.bak").exists())
        self.assertEqual(list(directory.glob(".tileSet.json.*.tmp")), [])

    def test_success_rewrites_leaf_and_preserves_root_sphere(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            json_path = make_tileset(
                directory,
                ply_bytes=make_ply(
                    [(-2.0, 3.0, 1.0), (4.0, -1.0, 7.0), (0.0, 2.0, 5.0)]
                ),
            )

            self.assertEqual(tighten_bounds.main([str(directory)]), 0)
            self.assertTrue((directory / "tileSet.json.bak").exists())
            updated = json.loads(json_path.read_text(encoding="utf-8"))
            self.assertEqual(
                updated["root"]["boundingVolume"]["sphere"],
                [0.0, 0.0, 0.0, 100.0],
            )
            self.assertEqual(
                updated["root"]["children"][0]["boundingVolume"]["box"],
                [1.0, 1.0, 4.0, 3.0, 0, 0, 0, 2.0, 0, 0, 0, 3.0],
            )

    def test_internal_tile_unions_own_content_with_children(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            (directory / "parent.ply").write_bytes(
                make_ply([(-12.0, -2.0, -1.0), (-8.0, 2.0, 1.0)])
            )
            (directory / "child.ply").write_bytes(
                make_ply([(4.0, -3.0, -2.0), (10.0, 3.0, 2.0)])
            )
            document = {
                "root": {
                    "boundingVolume": {
                        "sphere": [0.0, 0.0, 0.0, 100.0]
                    },
                    "content": {"uri": ""},
                    "children": [
                        {
                            "boundingVolume": {"box": [0.0] * 12},
                            "content": {"uri": "parent.ply"},
                            "children": [
                                {
                                    "boundingVolume": {
                                        "box": [0.0] * 12
                                    },
                                    "content": {"uri": "child.ply"},
                                }
                            ],
                        }
                    ],
                }
            }
            json_path = directory / "tileSet.json"
            json_path.write_text(
                json.dumps(document, indent=2), encoding="utf-8"
            )

            self.assertEqual(tighten_bounds.main([str(directory)]), 0)
            updated = json.loads(json_path.read_text(encoding="utf-8"))
            parent = updated["root"]["children"][0]
            child = parent["children"][0]
            self.assertEqual(
                parent["boundingVolume"]["box"],
                [-1.0, 0.0, 0.0, 11.0, 0, 0, 0, 3.0, 0, 0, 0, 2.0],
            )
            self.assertEqual(
                child["boundingVolume"]["box"],
                [7.0, 0.0, 0.0, 3.0, 0, 0, 0, 3.0, 0, 0, 0, 2.0],
            )
            self.assertEqual(
                updated["root"]["boundingVolume"]["sphere"],
                [0.0, 0.0, 0.0, 100.0],
            )

    def test_dry_run_does_not_create_backup_or_change_json(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            json_path = make_tileset(
                directory,
                ply_bytes=make_ply([(1.0, 2.0, 3.0)]),
            )
            original = json_path.read_bytes()

            self.assertEqual(tighten_bounds.main([str(directory), "--dry-run"]), 0)
            self.assertEqual(json_path.read_bytes(), original)
            self.assertFalse((directory / "tileSet.json.bak").exists())
            self.assertEqual(
                list(directory.glob(".tileSet.json.*.tmp")), []
            )

    def test_existing_backup_refuses_second_write_and_preserves_first_backup(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            json_path = make_tileset(
                directory,
                ply_bytes=make_ply([(1.0, 2.0, 3.0)]),
            )
            self.assertEqual(tighten_bounds.main([str(directory)]), 0)
            backup_path = directory / "tileSet.json.bak"
            first_backup = backup_path.read_bytes()
            current_json = json_path.read_bytes()

            with self.assertRaises(FileExistsError):
                tighten_bounds.main([str(directory)])
            self.assertEqual(backup_path.read_bytes(), first_backup)
            self.assertEqual(json_path.read_bytes(), current_json)

    def test_truncated_data_is_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "truncated.ply"
            valid = make_ply([(1.0, 2.0, 3.0)])
            path.write_bytes(valid[:-1])
            with self.assertRaises(tighten_bounds.PlyError):
                tighten_bounds.read_ply_aabb(path)

    def test_non_finite_data_is_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "nonfinite.ply"
            path.write_bytes(make_ply([(math.nan, 2.0, 3.0)]))
            with self.assertRaises(tighten_bounds.PlyError):
                tighten_bounds.read_ply_aabb(path)

    def test_unsupported_format_and_property_type_are_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            ascii_path = directory / "ascii.ply"
            ascii_path.write_bytes(
                make_ply([(1.0, 2.0, 3.0)], format_name="ascii")
            )
            with self.assertRaises(tighten_bounds.PlyError):
                tighten_bounds.read_ply_aabb(ascii_path)

            type_path = directory / "unsupported-type.ply"
            type_path.write_bytes(
                make_ply([(1.0, 2.0, 3.0)], properties=("x", "y", "z"))
                .replace(b"property float y", b"property uchar y")
            )
            with self.assertRaises(tighten_bounds.PlyError):
                tighten_bounds.read_ply_aabb(type_path)

    def test_missing_content_fails_before_backup_or_write(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            json_path = make_tileset(directory, ply_bytes=None)
            self.assert_prewrite_failure(
                directory, json_path, FileNotFoundError
            )

    def test_parent_traversal_fails_before_backup_or_write(self):
        with tempfile.TemporaryDirectory() as temp:
            parent = Path(temp)
            directory = parent / "tileset"
            directory.mkdir()
            (parent / "outside.ply").write_bytes(
                make_ply([(1.0, 2.0, 3.0)])
            )
            json_path = make_tileset(
                directory,
                ply_bytes=None,
                content_uri="../outside.ply",
            )
            self.assert_prewrite_failure(directory, json_path, ValueError)

    def test_absolute_content_path_fails_before_backup_or_write(self):
        with tempfile.TemporaryDirectory() as temp:
            parent = Path(temp)
            directory = parent / "tileset"
            directory.mkdir()
            outside = parent / "outside.ply"
            outside.write_bytes(make_ply([(1.0, 2.0, 3.0)]))
            json_path = make_tileset(
                directory,
                ply_bytes=None,
                content_uri=str(outside),
            )
            self.assert_prewrite_failure(directory, json_path, ValueError)


if __name__ == "__main__":
    unittest.main()
