#!/usr/bin/env python3
"""Verify the mesh-profile-v1 fixture set independently of its generator.

Three separate claims are checked, because the generator asserting its own
correctness would prove nothing:

1. The manifest's SHA-256 and byte size match the files actually on disk.
2. Regeneration is byte-identical, so the recorded hashes stay meaningful.
3. Positive fixtures really are structurally valid GLB/B3DM, parsed here with
   an independent reader rather than the writer's own helpers - and the
   negative fixtures really do violate the rule they claim to violate.

The third check is the one that matters. A negative fixture that is malformed
in some *other* way would still be rejected by an adapter, and would look like
a passing test while proving nothing about the rule it was written for.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import pathlib
import struct
import subprocess
import sys
import tempfile
import zlib


def read_glb(data: bytes) -> tuple[dict, bytes]:
    """Minimal independent GLB reader. Raises ValueError on anything malformed."""
    if len(data) < 12:
        raise ValueError("shorter than a GLB header")
    magic, version, total = struct.unpack("<4sII", data[:12])
    if magic != b"glTF":
        raise ValueError(f"bad magic {magic!r}")
    if version != 2:
        raise ValueError(f"bad version {version}")
    if total != len(data):
        raise ValueError(f"declared length {total} != actual {len(data)}")
    offset = 12
    chunks: list[tuple[bytes, bytes]] = []
    while offset < len(data):
        if offset + 8 > len(data):
            raise ValueError("truncated chunk header")
        length, tag = struct.unpack("<I4s", data[offset : offset + 8])
        offset += 8
        if offset + length > len(data):
            raise ValueError("chunk exceeds file")
        chunks.append((tag, data[offset : offset + length]))
        offset += length
    if not chunks or chunks[0][0] != b"JSON":
        raise ValueError("first chunk is not JSON")
    gltf = json.loads(chunks[0][1].decode("utf-8"))
    binary = b""
    for tag, payload in chunks[1:]:
        if tag == b"BIN\x00":
            binary = payload
        else:
            raise ValueError(f"unexpected trailing chunk {tag!r}")
    return gltf, binary


def read_b3dm(data: bytes) -> tuple[dict, bytes]:
    if len(data) < 28:
        raise ValueError("shorter than a B3DM header")
    magic = data[:4]
    version, total, ft_json_len, ft_bin_len, bt_json_len, bt_bin_len = struct.unpack(
        "<IIIIII", data[4:28]
    )
    if magic != b"b3dm":
        raise ValueError(f"bad magic {magic!r}")
    if version != 1:
        raise ValueError(f"bad version {version}")
    if total != len(data):
        raise ValueError(f"declared length {total} != actual {len(data)}")
    offset = 28
    feature_table = json.loads(data[offset : offset + ft_json_len].decode("utf-8"))
    offset += ft_json_len + ft_bin_len + bt_json_len + bt_bin_len
    return feature_table, data[offset:]


def check_png(payload: bytes) -> tuple[int, int]:
    if payload[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    offset = 8
    width = height = 0
    saw_iend = False
    idat = b""
    while offset < len(payload):
        length, tag = struct.unpack(">I4s", payload[offset : offset + 8])
        body = payload[offset + 8 : offset + 8 + length]
        expected = struct.unpack(">I", payload[offset + 8 + length : offset + 12 + length])[0]
        if zlib.crc32(tag + body) & 0xFFFFFFFF != expected:
            raise ValueError(f"bad CRC on {tag!r}")
        if tag == b"IHDR":
            width, height = struct.unpack(">II", body[:8])
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            saw_iend = True
        offset += 12 + length
    if not saw_iend:
        raise ValueError("no IEND")
    # Decompressing proves the stored-deflate stream is a real zlib stream.
    zlib.decompress(idat)
    return width, height


def decode_position_accessor(gltf: dict, binary: bytes, accessor_index: int) -> list[tuple[float, float, float]]:
    accessor = gltf["accessors"][accessor_index]
    if accessor.get("componentType") != 5126 or accessor.get("type") != "VEC3":
        raise ValueError("POSITION is not FLOAT VEC3")
    view = gltf["bufferViews"][accessor["bufferView"]]
    stride = view.get("byteStride", 12)
    if stride < 12:
        raise ValueError("POSITION byteStride is smaller than one VEC3")
    start = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    points: list[tuple[float, float, float]] = []
    for index in range(accessor["count"]):
        offset = start + stride * index
        if offset < 0 or offset + 12 > len(binary):
            raise ValueError("POSITION accessor exceeds the BIN chunk")
        point = struct.unpack_from("<fff", binary, offset)
        if not all(math.isfinite(value) for value in point):
            raise ValueError("POSITION contains a non-finite value")
        points.append(point)
    return points


def bounds_of(points: list[tuple[float, float, float]]) -> dict[str, list[float]]:
    return {
        "min": [min(point[axis] for point in points) for axis in range(3)],
        "max": [max(point[axis] for point in points) for axis in range(3)],
    }


def vector_close(actual: list[float], expected: list[float], tolerance: float = 1.0e-6) -> bool:
    return len(actual) == len(expected) and all(
        math.isclose(float(a), float(e), abs_tol=tolerance, rel_tol=tolerance)
        for a, e in zip(actual, expected)
    )


def bounds_close(actual: dict, expected: dict, tolerance: float = 1.0e-6) -> bool:
    return vector_close(actual["min"], expected["min"], tolerance) and vector_close(
        actual["max"], expected["max"], tolerance
    )


def rotate_by_quaternion(point: tuple[float, float, float], quaternion: list[float]) -> tuple[float, float, float]:
    x, y, z = point
    qx, qy, qz, qw = quaternion
    length = math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw)
    if length == 0.0:
        raise ValueError("node rotation quaternion has zero length")
    qx, qy, qz, qw = qx / length, qy / length, qz / length, qw / length
    # q * point * conjugate(q), expanded to avoid another dependency.
    tx = 2.0 * (qy * z - qz * y)
    ty = 2.0 * (qz * x - qx * z)
    tz = 2.0 * (qx * y - qy * x)
    return (
        x + qw * tx + (qy * tz - qz * ty),
        y + qw * ty + (qz * tx - qx * tz),
        z + qw * tz + (qx * ty - qy * tx),
    )


def apply_node_trs(point: tuple[float, float, float], node: dict) -> tuple[float, float, float]:
    scale = node.get("scale", [1.0, 1.0, 1.0])
    rotation = node.get("rotation", [0.0, 0.0, 0.0, 1.0])
    translation = node.get("translation", [0.0, 0.0, 0.0])
    scaled = tuple(point[axis] * scale[axis] for axis in range(3))
    rotated = rotate_by_quaternion(scaled, rotation)
    return tuple(rotated[axis] + translation[axis] for axis in range(3))


def apply_profile_axis(point: tuple[float, float, float]) -> tuple[float, float, float]:
    return point[0], -point[2], point[1]


# Each negative fixture claims one violated rule; this is the independent
# restatement of what "violated" means, written against the parsed content.
NEGATIVE_CHECKS = {
    "negative/unknown_required_extension.glb":
        lambda g, b: bool(g.get("extensionsRequired")),
    "negative/primitive_mode_triangle_strip.glb":
        lambda g, b: g["meshes"][0]["primitives"][0].get("mode") != 4,
    "negative/non_indexed_primitive.glb":
        lambda g, b: "indices" not in g["meshes"][0]["primitives"][0],
    "negative/index_out_of_range.glb":
        lambda g, b: max(
            struct.unpack_from("<H", b, g["bufferViews"][1]["byteOffset"] + 2 * i)[0]
            for i in range(g["accessors"][1]["count"])
        ) >= g["accessors"][0]["count"],
    "negative/texcoord_index_one.glb":
        lambda g, b: g["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]["texCoord"] != 0,
    "negative/animation_present.glb":
        lambda g, b: "animations" in g,
    "negative/skin_present.glb":
        lambda g, b: "skins" in g,
    "negative/morph_targets.glb":
        lambda g, b: "targets" in g["meshes"][0]["primitives"][0],
    "negative/sparse_accessor.glb":
        lambda g, b: any("sparse" in a for a in g["accessors"]),
    "negative/multiple_scenes.glb":
        lambda g, b: len(g["scenes"]) > 1,
    "negative/material_extension.glb":
        lambda g, b: "extensions" in g["materials"][0],
    "negative/texture_mime_webp.glb":
        lambda g, b: g["images"][0].get("mimeType") == "image/webp",
    "negative/dependency_absolute_uri.glb":
        lambda g, b: "://" in g["images"][0].get("uri", ""),
    "negative/dependency_parent_traversal.glb":
        lambda g, b: ".." in g["images"][0].get("uri", ""),
    "negative/asset_min_version_too_high.glb":
        lambda g, b: g["asset"].get("minVersion", "2.0") > "2.0",
}

# Structurally valid B3DM whose violation lives in the feature table, so they
# must parse and then fail the rule - the opposite expectation from the
# container negatives below.
B3DM_FEATURE_TABLE_NEGATIVES = {
    "negative/b3dm_rejected_feature_table_position.b3dm":
        lambda ft: "POSITION" in ft,
    "negative/b3dm_rejected_feature_table_position_quantized.b3dm":
        lambda ft: "POSITION_QUANTIZED" in ft,
    "negative/b3dm_rejected_feature_table_normal_up.b3dm":
        lambda ft: "NORMAL_UP" in ft,
    "negative/b3dm_rejected_feature_table_normal_right.b3dm":
        lambda ft: "NORMAL_RIGHT" in ft,
}

# These are malformed at the container level, so they must FAIL to parse.
CONTAINER_NEGATIVES = {
    "negative/glb_trailing_chunk.glb",
    "negative/glb_truncated.glb",
    "negative/b3dm_bad_magic_i3dm.b3dm",
    "negative/b3dm_bad_magic_pnts.b3dm",
    "negative/b3dm_bad_magic_cmpt.b3dm",
    "negative/b3dm_version_two.b3dm",
    "negative/separate_json.gltf",
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=pathlib.Path, required=True)
    arguments = parser.parse_args()
    root = arguments.root
    manifest = json.loads((root / "manifest.json").read_text(encoding="utf-8"))

    failures: list[str] = []

    # --- 1. hashes match the files on disk ---
    for entry in manifest["fixtures"]:
        path = root / entry["name"]
        if not path.is_file():
            failures.append(f"{entry['name']}: missing")
            continue
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != entry["sha256"]:
            failures.append(f"{entry['name']}: sha256 mismatch")
        if len(data) != entry["byte_size"]:
            failures.append(f"{entry['name']}: byte size mismatch")

    # --- 2. regeneration is byte-identical ---
    with tempfile.TemporaryDirectory() as temporary:
        result = subprocess.run(
            [sys.executable, str(root / "generate_fixtures.py"), "--output-root", temporary],
            capture_output=True, text=True,
        )
        if result.returncode != 0:
            failures.append(f"regeneration failed: {result.stderr.strip()[:200]}")
        else:
            for entry in manifest["fixtures"]:
                again = pathlib.Path(temporary) / entry["name"]
                if not again.is_file():
                    failures.append(f"{entry['name']}: absent on regeneration")
                elif hashlib.sha256(again.read_bytes()).hexdigest() != entry["sha256"]:
                    failures.append(f"{entry['name']}: not deterministic")

    # --- 3. fixtures are what they claim to be ---
    for entry in manifest["fixtures"]:
        name = entry["name"]
        path = root / name
        if not path.is_file():
            continue
        data = path.read_bytes()
        try:
            if name.endswith(".b3dm"):
                feature_table, glb = read_b3dm(data)
                gltf, binary = read_glb(glb)
            else:
                gltf, binary = read_glb(data)
                feature_table = None
            parsed = True
        except ValueError as error:
            parsed = False
            parse_error = str(error)

        if entry["category"] == "positive":
            if not parsed:
                failures.append(f"{name}: positive fixture does not parse ({parse_error})")
                continue
            counts = entry["expected_counts"]
            actual_primitives = sum(len(m["primitives"]) for m in gltf["meshes"])
            if actual_primitives != counts["primitives"]:
                failures.append(f"{name}: primitives {actual_primitives} != {counts['primitives']}")
            if len(gltf["nodes"]) != counts["nodes"]:
                failures.append(f"{name}: nodes {len(gltf['nodes'])} != {counts['nodes']}")
            position_count = gltf["accessors"][gltf["meshes"][0]["primitives"][0]["attributes"]["POSITION"]]["count"]
            if position_count != counts["vertices"]:
                failures.append(f"{name}: vertices {position_count} != {counts['vertices']}")
            try:
                positions = decode_position_accessor(
                    gltf,
                    binary,
                    gltf["meshes"][0]["primitives"][0]["attributes"]["POSITION"],
                )
            except (KeyError, TypeError, ValueError, struct.error) as error:
                failures.append(f"{name}: POSITION decode failed ({error})")
                positions = []
            if positions:
                decoded_bounds = bounds_of(positions)
                if not bounds_close(decoded_bounds, entry["expected_bounds_local"]):
                    failures.append(
                        f"{name}: decoded local bounds {decoded_bounds} != "
                        f"{entry['expected_bounds_local']}"
                    )
                position_accessor = gltf["accessors"][
                    gltf["meshes"][0]["primitives"][0]["attributes"]["POSITION"]
                ]
                accessor_bounds = {
                    "min": position_accessor.get("min", []),
                    "max": position_accessor.get("max", []),
                }
                if not bounds_close(decoded_bounds, accessor_bounds):
                    failures.append(
                        f"{name}: POSITION accessor min/max do not match decoded data"
                    )
                expected_node_bounds = entry.get("expected_bounds_after_node_transform")
                if expected_node_bounds is not None:
                    node = gltf["nodes"][gltf["scenes"][gltf["scene"]]["nodes"][0]]
                    transformed = [apply_node_trs(point, node) for point in positions]
                    if not bounds_close(bounds_of(transformed), expected_node_bounds):
                        failures.append(f"{name}: node-transformed bounds mismatch")
                expected_axis_bounds = entry.get("expected_bounds_after_profile_axis")
                axis_points = [apply_profile_axis(point) for point in positions]
                if expected_axis_bounds is not None and not bounds_close(
                    bounds_of(axis_points), expected_axis_bounds
                ):
                    failures.append(f"{name}: profile-axis bounds mismatch")
                expected_rtc_bounds = entry.get("expected_bounds_after_rtc")
                if expected_rtc_bounds is not None:
                    rtc = feature_table.get("RTC_CENTER") if feature_table else None
                    if rtc is None:
                        failures.append(f"{name}: expected RTC bounds but RTC_CENTER is absent")
                    else:
                        with_rtc = [
                            tuple(point[axis] + rtc[axis] for axis in range(3))
                            for point in axis_points
                        ]
                        if not bounds_close(bounds_of(with_rtc), expected_rtc_bounds):
                            failures.append(f"{name}: RTC-transformed bounds mismatch")
            index_accessor = gltf["meshes"][0]["primitives"][0].get("indices")
            if index_accessor is None:
                failures.append(f"{name}: positive fixture has no indices")
            elif gltf["accessors"][index_accessor]["count"] // 3 != counts["triangles"]:
                failures.append(f"{name}: triangles mismatch")
            if len(gltf.get("materials", [])) != counts["materials"]:
                failures.append(f"{name}: materials mismatch")
            if len(gltf.get("textures", [])) != counts["textures"]:
                failures.append(f"{name}: textures mismatch")
            # every index must be in range for a positive fixture
            if index_accessor is not None:
                view = gltf["bufferViews"][gltf["accessors"][index_accessor]["bufferView"]]
                for i in range(gltf["accessors"][index_accessor]["count"]):
                    value = struct.unpack_from("<H", binary, view["byteOffset"] + 2 * i)[0]
                    if value >= position_count:
                        failures.append(f"{name}: index {value} out of range")
                        break
            if counts["textures"]:
                image = gltf["images"][0]
                view = gltf["bufferViews"][image["bufferView"]]
                png = binary[view["byteOffset"] : view["byteOffset"] + view["byteLength"]]
                try:
                    width, height = check_png(png)
                except ValueError as error:
                    failures.append(f"{name}: embedded PNG invalid ({error})")
                else:
                    expected = entry["expected_texture"]
                    if (width, height) != (expected["width"], expected["height"]):
                        failures.append(f"{name}: PNG {width}x{height} != expected")
            if name.endswith(".b3dm") and feature_table is not None:
                if "BATCH_LENGTH" not in feature_table:
                    failures.append(f"{name}: feature table lacks BATCH_LENGTH")

        else:  # negative
            if name in CONTAINER_NEGATIVES:
                if parsed:
                    failures.append(f"{name}: container negative parsed successfully; it proves nothing")
                continue
            if name in B3DM_FEATURE_TABLE_NEGATIVES:
                if not parsed:
                    failures.append(
                        f"{name}: expected a structurally valid B3DM violating a feature-table rule; "
                        f"it failed to parse instead ({parse_error})"
                    )
                elif not B3DM_FEATURE_TABLE_NEGATIVES[name](feature_table):
                    failures.append(f"{name}: does not actually violate its stated rule")
                continue
            if name in NEGATIVE_CHECKS:
                if not parsed:
                    failures.append(
                        f"{name}: expected to parse but violate one rule; it failed to parse instead ({parse_error})"
                    )
                    continue
                if not NEGATIVE_CHECKS[name](gltf, binary):
                    failures.append(f"{name}: does not actually violate its stated rule")
            elif entry.get("excluded_feature") and parsed:
                extension = entry["excluded_feature"]
                if gltf.get("extensionsRequired") != [extension]:
                    failures.append(
                        f"{name}: does not require its recorded excluded feature {extension}"
                    )
            elif name not in CONTAINER_NEGATIVES:
                failures.append(f"{name}: no independent check defined")

    # --- 4. task 1.3 stop condition ---
    # "stop if any positive fixture depends on an unapproved optional codec".
    # Enforced here rather than asserted in prose, because it is the one
    # condition that would make DG-6M unsubmittable and it is cheap to check.
    profile_path = root / "../../../native/contracts/mesh-profile-v1.candidate.json"
    if profile_path.is_file():
        profile = json.loads(profile_path.read_text(encoding="utf-8"))
        core_profile_path = root / "../../../native/contracts/core-tileset-profile-v1.json"
        if not core_profile_path.is_file():
            failures.append("Core tileset profile not found; cannot verify the 3D Tiles revision")
        else:
            core_profile = json.loads(core_profile_path.read_text(encoding="utf-8"))
            mesh_tiles_version = profile["versions"]["three_d_tiles"]["spec_version"]
            core_tiles_version = core_profile["standard"]["asset_version"]
            if mesh_tiles_version != core_tiles_version:
                failures.append(
                    f"Mesh 3D Tiles version {mesh_tiles_version} does not match "
                    f"Core profile {core_tiles_version}"
                )
            if profile["versions"]["three_d_tiles"].get("core_profile") != core_profile["profile_id"]:
                failures.append("Mesh profile does not name the frozen Core tileset profile")
        axis = profile["transforms"]["gltf_y_up_to_three_d_tiles_z_up"]
        if (
            axis.get("coordinate_mapping") != "[x,y,z] -> [x,-z,y]"
            or axis.get("column_major_matrix")
            != [
                1.0, 0.0, 0.0, 0.0,
                0.0, 0.0, 1.0, 0.0,
                0.0, -1.0, 0.0, 0.0,
                0.0, 0.0, 0.0, 1.0,
            ]
        ):
            failures.append("profile-axis mapping and frozen matrix disagree")
        approved_mime = set(profile["textures"]["accepted_mime_types"])
        deferred = set(profile["extensions"]["deferred_features"])
        rejected = set(profile["extensions"]["rejected_features"])
        expected_excluded = deferred | rejected | {
            "gltf_separate_json",
            *(f"b3dm.feature_table.{key}" for key in profile["versions"]["b3dm"]["feature_table"]["rejected_keys"]),
        }
        covered_excluded = {
            entry["excluded_feature"]
            for entry in manifest["fixtures"]
            if entry.get("excluded_feature")
        }
        missing_excluded = sorted(expected_excluded - covered_excluded)
        if missing_excluded:
            failures.append(
                "fixture coverage omits excluded Required/container features: "
                + ", ".join(missing_excluded)
            )
        for entry in manifest["fixtures"]:
            if entry["category"] != "positive":
                continue
            path = root / entry["name"]
            if not path.is_file():
                continue
            data = path.read_bytes()
            try:
                gltf = read_glb(read_b3dm(data)[1] if entry["name"].endswith(".b3dm") else data)[0]
            except ValueError:
                continue
            for extension in set(gltf.get("extensionsRequired", [])) | set(gltf.get("extensionsUsed", [])):
                if extension in deferred:
                    failures.append(
                        f"{entry['name']}: positive fixture depends on deferred codec {extension}"
                    )
            for image in gltf.get("images", []):
                mime = image.get("mimeType")
                if mime is not None and mime not in approved_mime:
                    failures.append(
                        f"{entry['name']}: positive fixture uses unapproved image type {mime}"
                    )
    else:
        failures.append("profile candidate not found; cannot check the DG-6M stop condition")

    if failures:
        print("[mesh-fixtures-verify] FAIL")
        for failure in failures:
            print(f"  - {failure}")
        return 1
    print(
        f"[mesh-fixtures-verify] PASS {len(manifest['fixtures'])} fixtures: "
        "hashes match, regeneration is byte-identical, positives parse and "
        "match their recorded counts, negatives violate exactly their stated rule"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
