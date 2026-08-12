#!/usr/bin/env python3

"""Small self-generated fixture tests for the hierarchical chunk prototype."""

from __future__ import annotations

import hashlib
import inspect
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import prototype_chunk_builder as builder  # noqa: E402


def _manifest_strings(value: object) -> list[str]:
    if isinstance(value, str):
        return [value]
    if isinstance(value, dict):
        strings: list[str] = []
        for key, item in value.items():
            strings.extend(_manifest_strings(key))
            strings.extend(_manifest_strings(item))
        return strings
    if isinstance(value, list):
        strings = []
        for item in value:
            strings.extend(_manifest_strings(item))
        return strings
    return []


def _write_fixture(path: Path, count: int = 37) -> bytes:
    header = (
        "ply\n"
        "format binary_little_endian 1.0\n"
        f"element vertex {count}\n"
        "property float x\n"
        "property float y\n"
        "property float z\n"
        "property float nx\n"
        "property float ny\n"
        "property float nz\n"
        "property float f_dc_0\n"
        "property float f_dc_1\n"
        "property float f_dc_2\n"
        "property float opacity\n"
        "property float scale_0\n"
        "property float scale_1\n"
        "property float scale_2\n"
        "property float rot_0\n"
        "property float rot_1\n"
        "property float rot_2\n"
        "property float rot_3\n"
        "end_header\n"
    ).encode("ascii")
    records = np.zeros((count, 17), dtype="<f4")
    for index in range(count):
        # Deliberately non-grid positions exercise Morton ties and chunking.
        records[index, 0:3] = (index % 5, (index * 7) % 11, index * 0.125)
        records[index, 6:9] = (0.1 + index, 0.2 + index, 0.3 + index)
        records[index, 9] = 0.1 + 0.01 * index
        records[index, 10:13] = (1.0 + index * 0.01, 1.5, 2.0)
        records[index, 13:17] = (0.0, 0.0, 0.0, 1.0)
    data = header + records.tobytes(order="C")
    path.write_bytes(data)
    return data


class PrototypeChunkBuilderTests(unittest.TestCase):
    def test_default_chunk_limit_matches_page_upload_slice(self) -> None:
        self.assertEqual(
            inspect.signature(builder.build_chunks)
            .parameters["max_chunk_splats"]
            .default,
            65_536,
        )
        parser = builder._build_parser()
        parsed = parser.parse_args(("source.ply", "output"))
        self.assertEqual(parsed.max_chunk_splats, 65_536)
        self.assertIn("default: 65536", " ".join(parser.format_help().split()))

    def test_graphdeco_activation_and_wxyz_rotation(self) -> None:
        records = np.zeros((1, 17), dtype="<f4")
        records[0, 0:3] = (1.0, 2.0, 3.0)
        records[0, 6:9] = (0.25, 0.5, 0.75)
        # Raw Graphdeco domains: sigmoid(-2), exp(log([1, 2, 3])).
        records[0, 9] = -2.0
        records[0, 10:13] = np.log(np.array((1.0, 2.0, 3.0), dtype=np.float32))
        # Raw PLY rotation is wxyz.  This is a 90-degree Z rotation; using
        # it as xyzw would incorrectly rotate around X instead.
        half_sqrt = np.float32(np.sqrt(0.5))
        records[0, 13:17] = (half_sqrt, 0.0, 0.0, half_sqrt)

        compact = builder._compact_base(records, np.zeros(3, dtype=np.float64))

        self.assertAlmostEqual(float(compact[0, 10]), 1.0 / (1.0 + np.exp(2.0)), places=6)
        np.testing.assert_allclose(
            compact[0, 4:10],
            np.array((4.0, 0.0, 0.0, 1.0, 0.0, 9.0), dtype=np.float32),
            rtol=2.0e-6,
            atol=2.0e-6,
        )
        np.testing.assert_array_equal(compact[0, 12:15], records[0, 6:9])

        huge_covariance = records.copy()
        huge_covariance[0, 10] = 80.0
        with self.assertRaises(builder.ChunkBuilderError):
            builder._compact_base(huge_covariance, np.zeros(3, dtype=np.float64))

    def test_exp_overflow_fails_closed_and_cleans_partial_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "fixture.ply"
            _write_fixture(source, count=1)
            data = bytearray(source.read_bytes())
            header_end = data.index(b"end_header\n") + len(b"end_header\n")
            # The eleventh float is scale_0.  It is finite in the source but
            # overflows the float32 exp used by the native Graphdeco decoder.
            struct.pack_into("<f", data, header_end + 10 * 4, 100.0)
            source.write_bytes(data)

            output = root / "overflow"
            with self.assertRaises(builder.ChunkBuilderError):
                builder.build_chunks(source, output, max_chunk_splats=1)
            self.assertTrue(output.is_dir())
            self.assertEqual(list(output.iterdir()), [])

    def test_reproducible_ranges_and_nested_lods(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "fixture.ply"
            source_bytes = _write_fixture(source)
            source_hash_before = hashlib.sha256(source_bytes).hexdigest()

            first_dir = root / "first"
            second_dir = root / "second"
            first = builder.build_chunks(source, first_dir, max_chunk_splats=9)
            second = builder.build_chunks(source, second_dir, max_chunk_splats=9)
            first_payload = first.payload_path.read_bytes()
            second_payload = second.payload_path.read_bytes()
            first_manifest = json.loads(first.manifest_path.read_text(encoding="utf-8"))
            second_manifest = json.loads(second.manifest_path.read_text(encoding="utf-8"))

            self.assertEqual(first_manifest, second_manifest)
            self.assertEqual(
                first.manifest_path.read_bytes(), second.manifest_path.read_bytes()
            )
            self.assertEqual(hashlib.sha256(first_payload).hexdigest(), hashlib.sha256(second_payload).hexdigest())
            self.assertEqual(first_manifest["source"]["sha256"], source_hash_before)
            self.assertEqual(hashlib.sha256(source.read_bytes()).hexdigest(), source_hash_before)
            self.assertEqual(first_manifest["payload"]["sha256"], hashlib.sha256(first_payload).hexdigest())
            self.assertEqual(first_manifest["payload"]["bytes"], len(first_payload))
            self.assertEqual(first_manifest["source"]["relative_uri"], "fixture.ply")
            self.assertEqual(first_manifest["payload"]["relative_uri"], first.payload_path.name)
            self.assertEqual(
                first_manifest["payload"]["artifact_id"],
                second_manifest["payload"]["artifact_id"],
            )
            self.assertRegex(
                first_manifest["payload"]["artifact_id"],
                r"^gdgs\.gaussian\.payload-artifact\.v1-[0-9a-f]{64}$",
            )

            manifest_text = _manifest_strings(first_manifest)
            for absolute_path in (str(source), str(first_dir), str(second_dir)):
                self.assertNotIn(absolute_path, manifest_text)
            for value in manifest_text:
                self.assertFalse(Path(value).is_absolute(), value)

            ranges: list[tuple[int, int]] = []
            for chunk in first_manifest["chunks"]:
                self.assertLessEqual(chunk["count"], 9)
                lod_counts = []
                object_errors = []
                world_min = np.asarray(chunk["world_aabb_min"], dtype=np.float64)
                world_max = np.asarray(chunk["world_aabb_max"], dtype=np.float64)
                world_diagonal = float(np.linalg.norm(world_max - world_min))
                for lod in chunk["lods"]:
                    lod_counts.append(lod["count"])
                    object_error = lod["object_error"]
                    object_errors.append(object_error)
                    self.assertTrue(np.isfinite(object_error))
                    self.assertGreaterEqual(object_error, 0.0)
                    expected_error = (
                        0.0
                        if lod["count"] == chunk["count"]
                        else world_diagonal / float(np.cbrt(lod["count"]))
                    )
                    self.assertAlmostEqual(object_error, expected_error, places=12)
                    self.assertEqual(lod["offset"] % 64, 0)
                    self.assertEqual(lod["length"] % 64, 0)
                    self.assertEqual(lod["length"], lod["delta_count"] * 64)
                    ranges.append((lod["offset"], lod["offset"] + lod["length"]))
                self.assertEqual(lod_counts, sorted(lod_counts))
                self.assertEqual(lod_counts[-1], chunk["count"])
                self.assertEqual(object_errors[-1], 0.0)
                self.assertEqual(object_errors, sorted(object_errors, reverse=True))
                self.assertTrue(chunk["lods"][0]["protected"])
                self.assertTrue(chunk["lods"][1]["protected"])
                self.assertFalse(chunk["lods"][-1]["protected"])

            non_empty_ranges = sorted((start, end) for start, end in ranges if end > start)
            for (_, previous_end), (next_start, _) in zip(non_empty_ranges, non_empty_ranges[1:]):
                self.assertLessEqual(previous_end, next_start)

    def test_rejects_wrong_profile_and_existing_outputs(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "fixture.ply"
            _write_fixture(source, count=3)
            data = bytearray(source.read_bytes())
            data[data.index(b"binary_little_endian")] = ord("a")
            source.write_bytes(data)
            with self.assertRaises(builder.ChunkBuilderError):
                builder.parse_legacy_ply(source)

            _write_fixture(source, count=3)
            output = root / "out"
            builder.build_chunks(source, output, max_chunk_splats=2)
            with self.assertRaises(builder.ChunkBuilderError):
                builder.build_chunks(source, output, max_chunk_splats=2)


if __name__ == "__main__":
    unittest.main()
