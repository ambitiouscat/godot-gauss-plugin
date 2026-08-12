#!/usr/bin/env python3
"""Generate the mesh-profile-v1 fixture set (task 1.2).

Every fixture is authored here rather than checked in as an opaque binary, so
its provenance is the script itself: first-party, no third-party asset, no
licence question, and reviewable as source.

Determinism is a hard requirement - the manifest records SHA-256 for each
fixture, so regenerating on another machine has to produce identical bytes.
That rules out PIL (its PNG encoder differs across versions) and even ordinary
zlib compression (deflate output is version-dependent). The PNG writer below
emits *stored* deflate blocks, which are valid, uncompressed, and byte-for-byte
under this script's control.

Positive fixtures must satisfy every Required rule in the profile. Negative
fixtures each violate exactly one rule, so a failure identifies its cause; a
fixture that broke two rules at once would pass a detector that only caught the
other one.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import struct
import zlib

PROFILE_REVISION = "mesh-profile-v1"
LICENCE = "first-party, authored by generate_fixtures.py, no third-party content"

# --- deterministic PNG ----------------------------------------------------


def _stored_deflate(payload: bytes) -> bytes:
    """zlib stream using stored (uncompressed) blocks only.

    Deterministic across zlib versions, which compressed output is not.
    """
    out = bytearray(b"\x78\x01")  # zlib header, default window, no preset dict
    position = 0
    while True:
        block = payload[position : position + 65535]
        position += len(block)
        final = 1 if position >= len(payload) else 0
        out.append(final)  # BFINAL, BTYPE=00 (stored)
        out += struct.pack("<HH", len(block), len(block) ^ 0xFFFF)
        out += block
        if final:
            break
    out += struct.pack(">I", zlib.adler32(payload) & 0xFFFFFFFF)
    return bytes(out)


def _png_chunk(tag: bytes, data: bytes) -> bytes:
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    )


def write_png(width: int, height: int, rgb: tuple[int, int, int]) -> bytes:
    raw = bytearray()
    for _ in range(height):
        raw.append(0)  # filter type 0 (None) for every scanline
        raw += bytes(rgb) * width
    return (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + _png_chunk(b"IDAT", _stored_deflate(bytes(raw)))
        + _png_chunk(b"IEND", b"")
    )


# --- GLB assembly ---------------------------------------------------------


def pad4(payload: bytes, filler: bytes) -> bytes:
    remainder = len(payload) % 4
    return payload if remainder == 0 else payload + filler * (4 - remainder)


def build_glb(gltf: dict, binary: bytes, *, trailing_chunk: bytes | None = None) -> bytes:
    json_chunk = pad4(json.dumps(gltf, separators=(",", ":"), sort_keys=True).encode("utf-8"), b" ")
    body = struct.pack("<I", len(json_chunk)) + b"JSON" + json_chunk
    if binary:
        bin_chunk = pad4(binary, b"\x00")
        body += struct.pack("<I", len(bin_chunk)) + b"BIN\x00" + bin_chunk
    if trailing_chunk is not None:
        body += struct.pack("<I", len(trailing_chunk)) + b"XTRA" + pad4(trailing_chunk, b"\x00")
    return b"glTF" + struct.pack("<II", 2, 12 + len(body)) + body


def build_b3dm(
    glb: bytes,
    *,
    feature_table: dict | None = None,
    magic: bytes = b"b3dm",
    version: int = 1,
) -> bytes:
    feature_table = feature_table if feature_table is not None else {"BATCH_LENGTH": 0}
    ft_json = pad4(json.dumps(feature_table, separators=(",", ":"), sort_keys=True).encode("utf-8"), b" ")
    header_length = 28
    total = header_length + len(ft_json) + len(glb)
    header = magic + struct.pack(
        "<IIIIII", version, total, len(ft_json), 0, 0, 0
    )
    return header + ft_json + glb


# --- geometry helpers -----------------------------------------------------

TRIANGLE_POSITIONS = [
    (0.0, 0.0, 0.0),
    (1.0, 0.0, 0.0),
    (0.0, 1.0, 0.0),
]
QUAD_POSITIONS = [
    (-1.0, -1.0, 0.0),
    (1.0, -1.0, 0.0),
    (1.0, 1.0, 0.0),
    (-1.0, 1.0, 0.0),
]
QUAD_NORMALS = [(0.0, 0.0, 1.0)] * 4
QUAD_UVS = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]


def pack_vec3(values) -> bytes:
    return b"".join(struct.pack("<fff", *v) for v in values)


def pack_vec2(values) -> bytes:
    return b"".join(struct.pack("<ff", *v) for v in values)


def pack_u16(values) -> bytes:
    return b"".join(struct.pack("<H", v) for v in values)


def bounds_of(positions) -> tuple[list[float], list[float]]:
    xs = [p[0] for p in positions]
    ys = [p[1] for p in positions]
    zs = [p[2] for p in positions]
    return [min(xs), min(ys), min(zs)], [max(xs), max(ys), max(zs)]


def minimal_triangle_gltf() -> tuple[dict, bytes]:
    positions = pack_vec3(TRIANGLE_POSITIONS)
    indices = pack_u16([0, 1, 2])
    indices_offset = len(positions)
    binary = positions + indices
    low, high = bounds_of(TRIANGLE_POSITIONS)
    gltf = {
        "asset": {"version": "2.0", "generator": "gdspatial mesh-profile-v1 fixtures"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}],
        "meshes": [
            {"primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "mode": 4}]}
        ],
        "accessors": [
            {
                "bufferView": 0,
                "componentType": 5126,
                "count": 3,
                "type": "VEC3",
                "min": low,
                "max": high,
            },
            {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"},
        ],
        "bufferViews": [
            {"buffer": 0, "byteOffset": 0, "byteLength": len(positions), "target": 34962},
            {
                "buffer": 0,
                "byteOffset": indices_offset,
                "byteLength": len(indices),
                "target": 34963,
            },
        ],
        "buffers": [{"byteLength": len(binary)}],
    }
    return gltf, binary


def textured_quad_gltf() -> tuple[dict, bytes]:
    positions = pack_vec3(QUAD_POSITIONS)
    normals = pack_vec3(QUAD_NORMALS)
    uvs = pack_vec2(QUAD_UVS)
    indices = pack_u16([0, 1, 2, 0, 2, 3])
    png = write_png(4, 4, (204, 102, 51))

    segments = []
    offset = 0
    for payload in (positions, normals, uvs, indices, png):
        segments.append((offset, len(payload)))
        offset += len(payload)
        # every bufferView start stays 4-aligned
        padding = (4 - (offset % 4)) % 4
        offset += padding
    binary = b""
    for payload in (positions, normals, uvs, indices, png):
        binary += payload
        binary += b"\x00" * ((4 - (len(binary) % 4)) % 4)

    low, high = bounds_of(QUAD_POSITIONS)
    gltf = {
        "asset": {"version": "2.0", "generator": "gdspatial mesh-profile-v1 fixtures"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [
            {
                "mesh": 0,
                "translation": [2.0, 0.5, -3.0],
                "rotation": [0.0, 0.0, 0.0, 1.0],
                "scale": [1.0, 2.0, 1.0],
            }
        ],
        "meshes": [
            {
                "primitives": [
                    {
                        "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                        "indices": 3,
                        "material": 0,
                        "mode": 4,
                    }
                ]
            }
        ],
        "materials": [
            {
                "pbrMetallicRoughness": {
                    "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                    "baseColorTexture": {"index": 0, "texCoord": 0},
                    "metallicFactor": 0.0,
                    "roughnessFactor": 0.8,
                },
                "alphaMode": "OPAQUE",
                "doubleSided": False,
            }
        ],
        "textures": [{"sampler": 0, "source": 0}],
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "images": [{"bufferView": 4, "mimeType": "image/png"}],
        "accessors": [
            {
                "bufferView": 0,
                "componentType": 5126,
                "count": 4,
                "type": "VEC3",
                "min": low,
                "max": high,
            },
            {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": 6, "type": "SCALAR"},
        ],
        "bufferViews": [
            {"buffer": 0, "byteOffset": segments[0][0], "byteLength": segments[0][1], "target": 34962},
            {"buffer": 0, "byteOffset": segments[1][0], "byteLength": segments[1][1], "target": 34962},
            {"buffer": 0, "byteOffset": segments[2][0], "byteLength": segments[2][1], "target": 34962},
            {"buffer": 0, "byteOffset": segments[3][0], "byteLength": segments[3][1], "target": 34963},
            {"buffer": 0, "byteOffset": segments[4][0], "byteLength": segments[4][1]},
        ],
        "buffers": [{"byteLength": len(binary)}],
    }
    return gltf, binary


# --- fixture table --------------------------------------------------------


def build_fixtures() -> list[dict]:
    fixtures: list[dict] = []

    def add(name, category, data, expectation):
        entry = {"name": name, "category": category, "bytes": data}
        entry.update(expectation)
        fixtures.append(entry)

    # ---- positive ----
    gltf, binary = minimal_triangle_gltf()
    low, high = bounds_of(TRIANGLE_POSITIONS)
    add(
        "positive/minimal_triangle.glb",
        "positive",
        build_glb(gltf, binary),
        {
            "description": "Smallest conformant GLB: one indexed triangle, POSITION only, default material.",
            "expected_result": "ACCEPTED",
            "expected_counts": {"nodes": 1, "meshes": 1, "primitives": 1, "vertices": 3, "triangles": 1, "materials": 0, "textures": 0},
            "expected_transform": "identity",
            "expected_bounds_local": {"min": low, "max": high},
            "expected_material": "profile default (baseColorFactor 1,1,1,1; metallic 1.0; roughness 1.0)",
        },
    )

    gltf, binary = textured_quad_gltf()
    low, high = bounds_of(QUAD_POSITIONS)
    add(
        "positive/textured_quad.glb",
        "positive",
        build_glb(gltf, binary),
        {
            "description": "Exercises the Required surface: NORMAL, TEXCOORD_0, an embedded PNG baseColorTexture, a sampler, and a non-uniform node TRS.",
            "expected_result": "ACCEPTED",
            "expected_counts": {"nodes": 1, "meshes": 1, "primitives": 1, "vertices": 4, "triangles": 2, "materials": 1, "textures": 1},
            "expected_transform": {"translation": [2.0, 0.5, -3.0], "rotation": [0.0, 0.0, 0.0, 1.0], "scale": [1.0, 2.0, 1.0]},
            "expected_bounds_local": {"min": low, "max": high},
            "expected_bounds_after_node_transform": {"min": [1.0, -1.5, -3.0], "max": [3.0, 2.5, -3.0]},
            "expected_material": {"baseColorFactor": [1.0, 1.0, 1.0, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.8, "alphaMode": "OPAQUE", "doubleSided": False},
            "expected_texture": {"mimeType": "image/png", "width": 4, "height": 4, "rgb": [204, 102, 51], "color_space": "srgb"},
        },
    )

    gltf, binary = minimal_triangle_gltf()
    low, high = bounds_of(TRIANGLE_POSITIONS)
    add(
        "positive/minimal.b3dm",
        "positive",
        build_b3dm(build_glb(gltf, binary), feature_table={"BATCH_LENGTH": 0, "RTC_CENTER": [100.0, 200.0, 300.0]}),
        {
            "description": "Smallest conformant B3DM: version 1 header, BATCH_LENGTH and a permitted RTC_CENTER, wrapping the minimal triangle GLB.",
            "expected_result": "ACCEPTED",
            "expected_counts": {"nodes": 1, "meshes": 1, "primitives": 1, "vertices": 3, "triangles": 1, "materials": 0, "textures": 0},
            "expected_transform": {
                "gltf_y_up_to_3d_tiles_z_up": "[x,y,z] -> [x,-z,y]",
                "rtc_center": [100.0, 200.0, 300.0],
            },
            "expected_bounds_local": {"min": low, "max": high},
            "expected_bounds_after_profile_axis": {
                "min": [0.0, 0.0, 0.0],
                "max": [1.0, 0.0, 1.0],
            },
            "expected_bounds_after_rtc": {
                "min": [100.0, 200.0, 300.0],
                "max": [101.0, 200.0, 301.0],
            },
        },
    )

    # ---- negative: one rule violated per fixture ----
    def negative(name, mutate, expected_category, description, *, b3dm=False, **kwargs):
        gltf_local, binary_local = minimal_triangle_gltf()
        payload = mutate(gltf_local, binary_local)
        if isinstance(payload, bytes):
            data = payload
        else:
            gltf_local, binary_local = payload
            data = build_glb(gltf_local, binary_local)
        if b3dm:
            data = build_b3dm(data, **kwargs)
        add(name, "negative", data, {
            "description": description,
            "expected_result": "REJECTED",
            "expected_failure_category": expected_category,
            "rule_violated_count": 1,
        })

    def with_change(**changes):
        def mutate(gltf_local, binary_local):
            gltf_local.update(changes)
            return gltf_local, binary_local
        return mutate

    excluded_required_extensions = [
        "KHR_draco_mesh_compression",
        "EXT_meshopt_compression",
        "KHR_mesh_quantization",
        "KHR_texture_basisu",
        "EXT_texture_webp",
        "KHR_texture_transform",
        "KHR_materials_emissive_strength",
        "KHR_materials_ior",
        "KHR_materials_transmission",
        "KHR_materials_volume",
        "KHR_materials_clearcoat",
        "KHR_materials_sheen",
        "KHR_materials_specular",
        "KHR_lights_punctual",
        "EXT_mesh_gpu_instancing",
        "KHR_materials_variants",
        "KHR_xmp_json_ld",
        "EXT_structural_metadata",
        "EXT_mesh_features",
        "EXT_instance_features",
        "3DTILES_implicit_tiling",
        "3DTILES_multiple_contents",
        "3DTILES_metadata",
    ]
    for extension in excluded_required_extensions:
        safe_name = extension.lower().replace("3dtiles_", "3dtiles_")
        negative(
            f"negative/required_extension_{safe_name}.glb",
            with_change(extensionsRequired=[extension], extensionsUsed=[extension]),
            "UNSUPPORTED_PROFILE",
            (
                f"Declares excluded feature {extension} as extensionsRequired; "
                "the whole tile must fail with no partial primitive."
            ),
        )
        fixtures[-1]["excluded_feature"] = extension

    def mode_strip(gltf_local, binary_local):
        gltf_local["meshes"][0]["primitives"][0]["mode"] = 5
        return gltf_local, binary_local

    negative("negative/primitive_mode_triangle_strip.glb", mode_strip, "UNSUPPORTED_PROFILE",
             "TRIANGLE_STRIP is outside the profile's single Required primitive mode.")

    def no_indices(gltf_local, binary_local):
        del gltf_local["meshes"][0]["primitives"][0]["indices"]
        return gltf_local, binary_local

    negative("negative/non_indexed_primitive.glb", no_indices, "UNSUPPORTED_PROFILE",
             "The profile requires indexed primitives.")

    def index_out_of_range(gltf_local, binary_local):
        positions = pack_vec3(TRIANGLE_POSITIONS)
        bad = pack_u16([0, 1, 7])  # only 3 vertices exist
        return gltf_local, positions + bad

    negative("negative/index_out_of_range.glb", index_out_of_range, "ACCESSOR_OUT_OF_RANGE",
             "An index references vertex 7 of a 3-vertex accessor; must fail rather than clamp.")

    def texcoord_one(gltf_local, binary_local):
        gltf_local["materials"] = [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0, "texCoord": 1}}}]
        gltf_local["textures"] = [{"source": 0}]
        gltf_local["images"] = [{"uri": "tex.png"}]
        gltf_local["meshes"][0]["primitives"][0]["material"] = 0
        return gltf_local, binary_local

    negative("negative/texcoord_index_one.glb", texcoord_one, "UNSUPPORTED_PROFILE",
             "A texture references TEXCOORD_1; only set 0 is in the profile.")

    def has_animation(gltf_local, binary_local):
        gltf_local["animations"] = [{"channels": [], "samplers": []}]
        return gltf_local, binary_local

    negative("negative/animation_present.glb", has_animation, "UNSUPPORTED_PROFILE",
             "Animations are rejected, not ignored - bind-pose rendering would be partial silent success.")

    def has_skin(gltf_local, binary_local):
        gltf_local["skins"] = [{"joints": [0]}]
        gltf_local["nodes"][0]["skin"] = 0
        return gltf_local, binary_local

    negative("negative/skin_present.glb", has_skin, "UNSUPPORTED_PROFILE",
             "Skins are rejected for the same reason as animations.")

    def has_morph(gltf_local, binary_local):
        gltf_local["meshes"][0]["primitives"][0]["targets"] = [{"POSITION": 0}]
        return gltf_local, binary_local

    negative("negative/morph_targets.glb", has_morph, "UNSUPPORTED_PROFILE",
             "Morph targets are outside the profile.")

    def sparse_accessor(gltf_local, binary_local):
        gltf_local["accessors"][0]["sparse"] = {
            "count": 1,
            "indices": {"bufferView": 1, "componentType": 5123},
            "values": {"bufferView": 0},
        }
        return gltf_local, binary_local

    negative("negative/sparse_accessor.glb", sparse_accessor, "UNSUPPORTED_PROFILE",
             "Sparse accessors are outside the profile.")

    def multiple_scenes(gltf_local, binary_local):
        gltf_local["scenes"] = [{"nodes": [0]}, {"nodes": [0]}]
        return gltf_local, binary_local

    negative("negative/multiple_scenes.glb", multiple_scenes, "UNSUPPORTED_PROFILE",
             "Exactly one scene is permitted.")

    def material_extension(gltf_local, binary_local):
        gltf_local["extensionsUsed"] = ["KHR_materials_variants"]
        gltf_local["materials"] = [{"extensions": {"KHR_materials_variants": {"mappings": []}}}]
        gltf_local["meshes"][0]["primitives"][0]["material"] = 0
        return gltf_local, binary_local

    negative("negative/material_extension.glb", material_extension, "UNSUPPORTED_PROFILE",
             "KHR_materials_variants is Rejected; it changes rendered meaning so it cannot be ignored.")

    def webp_texture(gltf_local, binary_local):
        gltf_local["materials"] = [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0, "texCoord": 0}}}]
        gltf_local["textures"] = [{"source": 0}]
        gltf_local["images"] = [{"uri": "tex.webp", "mimeType": "image/webp"}]
        gltf_local["meshes"][0]["primitives"][0]["material"] = 0
        return gltf_local, binary_local

    negative("negative/texture_mime_webp.glb", webp_texture, "UNSUPPORTED_PROFILE",
             "image/webp is a Deferred codec; only PNG and JPEG are Required.")

    def absolute_uri(gltf_local, binary_local):
        gltf_local["images"] = [{"uri": "https://example.invalid/tex.png"}]
        gltf_local["textures"] = [{"source": 0}]
        gltf_local["materials"] = [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0, "texCoord": 0}}}]
        gltf_local["meshes"][0]["primitives"][0]["material"] = 0
        return gltf_local, binary_local

    negative("negative/dependency_absolute_uri.glb", absolute_uri, "DEPENDENCY_ESCAPED_ROOT",
             "A scheme-qualified dependency URI; the adapter never opens its own transport.")

    def traversal_uri(gltf_local, binary_local):
        gltf_local["images"] = [{"uri": "../../../etc/passwd"}]
        gltf_local["textures"] = [{"source": 0}]
        gltf_local["materials"] = [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0, "texCoord": 0}}}]
        gltf_local["meshes"][0]["primitives"][0]["material"] = 0
        return gltf_local, binary_local

    negative("negative/dependency_parent_traversal.glb", traversal_uri, "DEPENDENCY_ESCAPED_ROOT",
             "A relative URI that escapes the tileset root after normalization.")

    def bad_asset_version(gltf_local, binary_local):
        gltf_local["asset"] = {"version": "2.0", "minVersion": "2.1"}
        return gltf_local, binary_local

    negative("negative/asset_min_version_too_high.glb", bad_asset_version, "UNSUPPORTED_PROFILE",
             "asset.minVersion above 2.0 must fail rather than be attempted.")

    # container-level negatives
    gltf, binary = minimal_triangle_gltf()
    add("negative/glb_trailing_chunk.glb", "negative",
        build_glb(gltf, binary, trailing_chunk=b"\x00\x01\x02\x03"),
        {"description": "An unrecognised third chunk after BIN; trailing chunks are rejected.",
         "expected_result": "REJECTED", "expected_failure_category": "MALFORMED_CONTAINER",
         "rule_violated_count": 1})

    for excluded_magic in (b"i3dm", b"pnts", b"cmpt"):
        magic_name = excluded_magic.decode("ascii")
        add(f"negative/b3dm_bad_magic_{magic_name}.b3dm", "negative",
            build_b3dm(build_glb(*minimal_triangle_gltf()), magic=excluded_magic),
            {"description": f"Container magic {magic_name}; only b3dm is in the profile.",
             "expected_result": "REJECTED", "expected_failure_category": "UNSUPPORTED_PROFILE",
             "rule_violated_count": 1, "excluded_feature": magic_name})

    add("negative/b3dm_version_two.b3dm", "negative",
        build_b3dm(build_glb(*minimal_triangle_gltf()), version=2),
        {"description": "B3DM header version 2; only version 1 is accepted.",
         "expected_result": "REJECTED", "expected_failure_category": "UNSUPPORTED_PROFILE",
         "rule_violated_count": 1})

    rejected_feature_table_values = {
        "POSITION": [0, 0, 0],
        "POSITION_QUANTIZED": [0, 0, 0],
        "NORMAL_UP": [0, 0, 1],
        "NORMAL_RIGHT": [1, 0, 0],
    }
    for key, value in rejected_feature_table_values.items():
        add(f"negative/b3dm_rejected_feature_table_{key.lower()}.b3dm", "negative",
            build_b3dm(build_glb(*minimal_triangle_gltf()),
                       feature_table={"BATCH_LENGTH": 0, key: value}),
            {"description": f"{key} in the feature table is a Rejected key.",
             "expected_result": "REJECTED", "expected_failure_category": "UNSUPPORTED_PROFILE",
             "rule_violated_count": 1,
             "excluded_feature": f"b3dm.feature_table.{key}"})

    separate_gltf = json.dumps(
        minimal_triangle_gltf()[0], separators=(",", ":"), sort_keys=True
    ).encode("utf-8")
    add("negative/separate_json.gltf", "negative", separate_gltf,
        {"description": "Separate JSON glTF is outside the self-contained GLB/B3DM profile.",
         "expected_result": "REJECTED", "expected_failure_category": "UNSUPPORTED_PROFILE",
         "rule_violated_count": 1, "excluded_feature": "gltf_separate_json"})

    truncated = build_glb(*minimal_triangle_gltf())[:-16]
    add("negative/glb_truncated.glb", "negative", truncated,
        {"description": "GLB truncated inside the BIN chunk; declared length exceeds the file.",
         "expected_result": "REJECTED", "expected_failure_category": "MALFORMED_CONTAINER",
         "rule_violated_count": 1})

    return fixtures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-root", type=pathlib.Path, required=True)
    arguments = parser.parse_args()

    root = arguments.output_root
    fixtures = build_fixtures()
    entries = []
    for fixture in fixtures:
        target = root / fixture["name"]
        target.parent.mkdir(parents=True, exist_ok=True)
        data = fixture.pop("bytes")
        target.write_bytes(data)
        entry = dict(fixture)
        entry["sha256"] = hashlib.sha256(data).hexdigest()
        entry["byte_size"] = len(data)
        entry["licence"] = LICENCE
        entries.append(entry)

    manifest = {
        "schema_version": "gdspatial-mesh-profile-fixture-manifest-v1",
        "profile_revision": PROFILE_REVISION,
        "status": "candidate_pending_dg6m_approval",
        "change_id": "add-mesh-glb-b3dm-adapter",
        "task": "1.2",
        "generator": "tests/fixtures/mesh-profile-v1/generate_fixtures.py",
        "determinism": (
            "Regenerating with the same script yields byte-identical files: the PNG"
            " writer emits stored deflate blocks and all JSON is serialised with"
            " sorted keys and no whitespace."
        ),
        "rendered_goldens": {
            "status": "PENDING_ADAPTER",
            "reason": (
                "A rendered golden requires the Mesh adapter, whose implementation is"
                " blocked until DG-6M passes. Analytic expectations - counts, bounds,"
                " transforms and material values - are recorded now and are sufficient"
                " to review the profile; the image goldens are produced in section 5."
            ),
            "tolerance_source": "native/contracts/mesh-profile-v1.candidate.json fixture_tolerances.rendered_golden",
        },
        "counts": {
            "total": len(entries),
            "positive": sum(1 for e in entries if e["category"] == "positive"),
            "negative": sum(1 for e in entries if e["category"] == "negative"),
        },
        "fixtures": entries,
    }
    (root / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    print(
        f"[mesh-fixtures] wrote {len(entries)} fixtures "
        f"({manifest['counts']['positive']} positive, {manifest['counts']['negative']} negative) to {root}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
