#!/usr/bin/env python3
"""Build a deterministic, range-addressable hierarchical Gaussian payload.

This is an offline prototype for the hierarchical chunk-streaming change.  It
intentionally has no dependency on the Godot plugin: the input is the locked
Legacy LDG binary-little-endian PLY profile and the output is a raw sequence of
``gdspatial.gaussian.base.f32x16.v1`` compact records plus a source-bound JSON
manifest.

The payload contains each chunk in coarse-to-fine order.  A level's manifest
range is the newly added delta, while ``count`` is the cumulative nested
subset count.  Consequently a client can request the 1% range first and then
extend it to 5%, 25%, 50%, or 100% without rewriting an earlier range.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
import sys
from typing import Any, Iterable

import numpy as np


PROPERTY_NAMES: tuple[str, ...] = (
    "x",
    "y",
    "z",
    "nx",
    "ny",
    "nz",
    "f_dc_0",
    "f_dc_1",
    "f_dc_2",
    "opacity",
    "scale_0",
    "scale_1",
    "scale_2",
    "rot_0",
    "rot_1",
    "rot_2",
    "rot_3",
)
RECORD_FLOATS = len(PROPERTY_NAMES)
RECORD_BYTES = RECORD_FLOATS * 4
COMPACT_FLOATS = 16
COMPACT_BYTES = COMPACT_FLOATS * 4
LAYOUT_IDENTITY = "gdspatial.gaussian.base.f32x16.v1"
SCHEMA_VERSION = "gdspatial.gaussian.hierarchical_chunk_manifest.v1"
LOD_LEVELS: tuple[tuple[str, float], ...] = (
    ("1%", 0.01),
    ("5%", 0.05),
    ("25%", 0.25),
    ("50%", 0.50),
    ("100%", 1.00),
)
MAX_HEADER_BYTES = 1024 * 1024
MORTON_BITS = 21


class ChunkBuilderError(ValueError):
    """Raised when a source or output violates the prototype contract."""


@dataclass(frozen=True)
class ParsedPly:
    source_path: Path
    source_bytes: bytes
    header_bytes: int
    records: np.ndarray
    source_sha256: str


@dataclass(frozen=True)
class BuildResult:
    manifest_path: Path
    payload_path: Path
    manifest: dict[str, Any]


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _relative_uri(path: Path) -> str:
    """Return the source/output basename used by the sidecar contract.

    The prototype emits sibling artifacts, so a basename is sufficient and
    keeps the manifest independent of the machine-specific source/output
    roots.  Normalize the separator as well: manifests are package metadata,
    not Windows path records.
    """

    return path.name.replace("\\", "/")


def _payload_artifact_id(
    *,
    source_sha256: str,
    payload_sha256: str,
    payload_bytes: int,
    chunk_count: int,
) -> str:
    """Derive a stable payload identity from immutable content metadata.

    The identity deliberately excludes source and output paths.  Including
    the source hash and frozen layout/schema makes the ID an identity of this
    particular packaged artifact, while the complete payload hash binds the
    actual immutable bytes.
    """

    identity = {
        "identity_version": "gdgs.gaussian.payload-artifact.v1",
        "schema_version": SCHEMA_VERSION,
        "layout_identity": LAYOUT_IDENTITY,
        "source_sha256": source_sha256,
        "payload_sha256": payload_sha256,
        "payload_bytes": payload_bytes,
        "chunk_count": chunk_count,
    }
    canonical = json.dumps(
        identity,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    ).encode("utf-8")
    return "gdgs.gaussian.payload-artifact.v1-" + _sha256_bytes(canonical)


def _header_end(data: bytes) -> int:
    marker = b"end_header"
    marker_start = data.find(marker)
    if marker_start < 0:
        raise ChunkBuilderError("PLY header is missing end_header")
    marker_end = marker_start + len(marker)
    newline_end = data.find(b"\n", marker_end)
    if newline_end < 0:
        raise ChunkBuilderError("PLY end_header is not newline terminated")
    # A token after end_header on the same line would make the header
    # ambiguous, so accept only optional CR before LF.
    if data[marker_end:newline_end].replace(b"\r", b""):
        raise ChunkBuilderError("PLY end_header has trailing tokens")
    return newline_end + 1


def _parse_header(data: bytes) -> tuple[int, int]:
    if len(data) > MAX_HEADER_BYTES:
        # This is only a header bound; the body may be arbitrarily large.
        probe = data[:MAX_HEADER_BYTES]
        if b"end_header" not in probe:
            raise ChunkBuilderError("PLY header exceeds the configured bound")
    header_end = _header_end(data)
    if header_end > MAX_HEADER_BYTES:
        raise ChunkBuilderError("PLY header exceeds the configured bound")
    try:
        text = data[:header_end].decode("ascii")
    except UnicodeDecodeError as error:
        raise ChunkBuilderError("PLY header is not ASCII") from error

    lines = [line.rstrip("\r") for line in text.split("\n")]
    if not lines or lines[0] != "ply":
        raise ChunkBuilderError("PLY magic mismatch")
    if lines[-1] != "":
        raise ChunkBuilderError("PLY header is not line terminated")

    format_seen = False
    vertex_count: int | None = None
    property_names: list[str] = []
    current_element: str | None = None
    end_header_seen = False
    for line in lines[1:-1]:
        if not line:
            continue
        parts = line.split()
        keyword = parts[0]
        if keyword in {"comment", "obj_info"}:
            continue
        if keyword == "format":
            if format_seen or len(parts) != 3:
                raise ChunkBuilderError("malformed or duplicate PLY format")
            if parts[1] != "binary_little_endian" or parts[2] != "1.0":
                raise ChunkBuilderError("only binary_little_endian PLY 1.0 is supported")
            format_seen = True
            continue
        if keyword == "element":
            if len(parts) != 3 or current_element is not None:
                raise ChunkBuilderError("PLY must contain one vertex element")
            if parts[1] != "vertex":
                raise ChunkBuilderError("PLY contains an unsupported element")
            try:
                vertex_count = int(parts[2], 10)
            except ValueError as error:
                raise ChunkBuilderError("PLY vertex count is not an integer") from error
            if vertex_count <= 0:
                raise ChunkBuilderError("PLY vertex count must be positive")
            current_element = "vertex"
            continue
        if keyword == "property":
            if current_element != "vertex" or len(parts) != 3:
                raise ChunkBuilderError("PLY vertex property declaration is malformed")
            if parts[1] != "float":
                raise ChunkBuilderError("Legacy LDG properties must be float")
            property_names.append(parts[2])
            continue
        if keyword == "end_header":
            end_header_seen = True
            continue
        raise ChunkBuilderError(f"unsupported PLY header token: {keyword}")

    if not format_seen or current_element != "vertex" or vertex_count is None:
        raise ChunkBuilderError("PLY header is missing format or vertex element")
    if not end_header_seen:
        raise ChunkBuilderError("PLY header is missing end_header")
    if tuple(property_names) != PROPERTY_NAMES:
        raise ChunkBuilderError(
            "Legacy LDG PLY must contain the exact 17-float property profile"
        )
    return header_end, vertex_count


def parse_legacy_ply(source_path: Path) -> ParsedPly:
    """Strictly decode the current Legacy LDG 17-float binary PLY profile."""

    source_path = Path(source_path)
    if not source_path.is_file():
        raise ChunkBuilderError(f"source PLY does not exist: {source_path}")
    data = source_path.read_bytes()
    header_bytes, point_count = _parse_header(data)
    payload_bytes = point_count * RECORD_BYTES
    expected_bytes = header_bytes + payload_bytes
    if len(data) != expected_bytes:
        if len(data) < expected_bytes:
            raise ChunkBuilderError("PLY payload is truncated")
        raise ChunkBuilderError("PLY payload has trailing bytes")
    records = np.frombuffer(
        data,
        dtype=np.dtype("<f4"),
        count=point_count * RECORD_FLOATS,
        offset=header_bytes,
    ).reshape((point_count, RECORD_FLOATS))
    if not bool(np.isfinite(records).all()):
        raise ChunkBuilderError("PLY contains a non-finite float")
    quaternion = records[:, 13:17].astype(np.float64, copy=False)
    quaternion_norm = np.sqrt(np.sum(quaternion * quaternion, axis=1))
    if not bool(np.isfinite(quaternion_norm).all()) or bool(
        np.any(quaternion_norm <= 1.0e-12)
    ):
        raise ChunkBuilderError("PLY contains a zero or invalid quaternion")
    return ParsedPly(
        source_path=source_path,
        source_bytes=data,
        header_bytes=header_bytes,
        records=records,
        source_sha256=_sha256_bytes(data),
    )


def _morton_order(positions: np.ndarray) -> np.ndarray:
    """Return a stable 3D Morton order for finite float64 positions."""

    minimum = positions.min(axis=0)
    maximum = positions.max(axis=0)
    extent = maximum - minimum
    scale = np.zeros(3, dtype=np.float64)
    non_degenerate = extent > 0.0
    scale[non_degenerate] = ((1 << MORTON_BITS) - 1) / extent[non_degenerate]
    quantized = np.zeros_like(positions, dtype=np.uint32)
    quantized[:, non_degenerate] = np.rint(
        (positions[:, non_degenerate] - minimum[non_degenerate])
        * scale[non_degenerate]
    ).astype(np.uint32)
    quantized = np.clip(quantized, 0, (1 << MORTON_BITS) - 1)

    codes = np.zeros(positions.shape[0], dtype=np.uint64)
    for bit in range(MORTON_BITS):
        shift = 3 * bit
        codes |= ((quantized[:, 0].astype(np.uint64) >> bit) & 1) << shift
        codes |= ((quantized[:, 1].astype(np.uint64) >> bit) & 1) << (shift + 1)
        codes |= ((quantized[:, 2].astype(np.uint64) >> bit) & 1) << (shift + 2)
    return np.argsort(codes, kind="stable")


def _van_der_corput_order(count: int) -> np.ndarray:
    """Return a deterministic low-discrepancy order over [0, count)."""

    if count <= 0:
        return np.empty(0, dtype=np.int64)
    bits = max(1, (count - 1).bit_length())
    indices = np.arange(count, dtype=np.uint64)
    reversed_bits = np.zeros(count, dtype=np.uint64)
    for bit in range(bits):
        reversed_bits = (reversed_bits << 1) | ((indices >> bit) & 1)
    return np.argsort(reversed_bits, kind="stable").astype(np.int64, copy=False)


def _compact_base(records: np.ndarray, center: np.ndarray) -> np.ndarray:
    """Convert source records into the exact 16-word compact base layout."""

    positions = records[:, 0:3].astype(np.float64, copy=False)
    local_positions = positions - center
    # Graphdeco stores opacity and scale in their activated source domains as
    # logits/log-scales.  Match graphdeco_ply_decode_base.cpp exactly here:
    # use a branch-stable float32 sigmoid and float32 exp, then reject any
    # non-finite/non-positive activation before producing a payload.
    opacity_logits = records[:, 9].astype(np.float32, copy=False)
    linear_opacity = np.empty_like(opacity_logits)
    non_negative = opacity_logits >= 0.0
    with np.errstate(over="ignore", invalid="ignore", divide="ignore"):
        linear_opacity[non_negative] = 1.0 / (
            1.0 + np.exp(-opacity_logits[non_negative])
        )
        negative_exponential = np.exp(opacity_logits[~non_negative])
        linear_opacity[~non_negative] = negative_exponential / (
            1.0 + negative_exponential
        )
    if not bool(np.isfinite(linear_opacity).all()):
        raise ChunkBuilderError("opacity activation produced a non-finite value")

    scale_logits = records[:, 10:13].astype(np.float32, copy=False)
    with np.errstate(over="ignore", invalid="ignore"):
        activated_scales = np.exp(scale_logits)
    if not bool(np.isfinite(activated_scales).all()) or bool(
        np.any(activated_scales <= 0.0)
    ):
        raise ChunkBuilderError(
            "scale activation produced a non-finite or non-positive value"
        )
    scales = activated_scales.astype(np.float64, copy=False)

    # Graphdeco's raw PLY order is wxyz (rot_0=w, rot_1=x, rot_2=y,
    # rot_3=z), while the rotation matrix uses the canonical x/y/z/w names.
    # Normalize in double precision as the native decoder does.
    quaternion = records[:, 13:17].astype(np.float64, copy=False)
    quaternion_norm = np.sqrt(np.sum(quaternion * quaternion, axis=1))
    if not bool(np.isfinite(quaternion_norm).all()) or bool(
        np.any(quaternion_norm <= 1.0e-12)
    ):
        raise ChunkBuilderError("rotation quaternion has zero or invalid length")
    quaternion = quaternion / quaternion_norm[:, None]
    qw, qx, qy, qz = quaternion.T

    rotation = np.empty((records.shape[0], 3, 3), dtype=np.float64)
    rotation[:, 0, 0] = 1.0 - 2.0 * (qy * qy + qz * qz)
    rotation[:, 0, 1] = 2.0 * (qx * qy - qz * qw)
    rotation[:, 0, 2] = 2.0 * (qx * qz + qy * qw)
    rotation[:, 1, 0] = 2.0 * (qx * qy + qz * qw)
    rotation[:, 1, 1] = 1.0 - 2.0 * (qx * qx + qz * qz)
    rotation[:, 1, 2] = 2.0 * (qy * qz - qx * qw)
    rotation[:, 2, 0] = 2.0 * (qx * qz - qy * qw)
    rotation[:, 2, 1] = 2.0 * (qy * qz + qx * qw)
    rotation[:, 2, 2] = 1.0 - 2.0 * (qx * qx + qy * qy)
    scale_squared = scales * scales
    covariance = np.einsum(
        "nra,na,nca->nrc",
        rotation,
        scale_squared,
        rotation,
        optimize=False,
    )

    output = np.zeros((records.shape[0], COMPACT_FLOATS), dtype=np.float32)
    output[:, 0:3] = local_positions.astype(np.float32)
    with np.errstate(over="ignore", invalid="ignore"):
        output[:, 4] = covariance[:, 0, 0].astype(np.float32)
        output[:, 5] = covariance[:, 0, 1].astype(np.float32)
        output[:, 6] = covariance[:, 0, 2].astype(np.float32)
        output[:, 7] = covariance[:, 1, 1].astype(np.float32)
        output[:, 8] = covariance[:, 1, 2].astype(np.float32)
        output[:, 9] = covariance[:, 2, 2].astype(np.float32)
    output[:, 10] = linear_opacity
    output[:, 12:15] = records[:, 6:9]
    if not bool(np.isfinite(output).all()):
        raise ChunkBuilderError("compact conversion produced a non-finite value")
    return output


def _json_float_vector(vector: Iterable[float]) -> list[float]:
    values = [float(value) for value in vector]
    if not all(math.isfinite(value) for value in values):
        raise ChunkBuilderError("manifest vector contains a non-finite value")
    return values


def _density(count: int, extent: np.ndarray) -> float:
    safe_extent = np.maximum(extent.astype(np.float64), 1.0e-12)
    volume = float(np.prod(safe_extent, dtype=np.float64))
    if not math.isfinite(volume) or volume <= 0.0:
        return 0.0
    result = count / volume
    return float(result) if math.isfinite(result) else 0.0


def _object_error(world_diagonal: float, cumulative_count: int, full_count: int) -> float:
    """Return the deterministic world/object-space error for one LOD."""

    if cumulative_count >= full_count:
        return 0.0
    value = world_diagonal / float(np.cbrt(float(cumulative_count)))
    if not math.isfinite(value) or value < 0.0:
        raise ChunkBuilderError("LOD object_error is non-finite or negative")
    return float(value)


def _lod_count(point_count: int, fraction: float) -> int:
    return min(point_count, max(1, int(math.ceil(point_count * fraction))))


def _output_paths(source_path: Path, output_dir: Path) -> tuple[Path, Path]:
    stem = source_path.stem
    return (
        output_dir / f"{stem}.gaussian.chunks.bin",
        output_dir / f"{stem}.gaussian.chunks.manifest.json",
    )


def build_chunks(
    source_path: Path,
    output_dir: Path,
    *,
    max_chunk_splats: int = 65_536,
    overwrite: bool = False,
) -> BuildResult:
    """Build payload and manifest; refuse existing outputs by default."""

    if max_chunk_splats <= 0:
        raise ChunkBuilderError("--max-chunk-splats must be positive")
    parsed = parse_legacy_ply(Path(source_path))
    output_dir = Path(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    payload_path, manifest_path = _output_paths(parsed.source_path, output_dir)
    if not overwrite and (payload_path.exists() or manifest_path.exists()):
        raise ChunkBuilderError(
            "refusing to overwrite existing output; pass --overwrite explicitly"
        )
    if overwrite:
        # The CLI only exposes this as an explicit opt-in.  The normal path is
        # exclusive creation, which makes accidental replacement impossible.
        if payload_path.exists():
            payload_path.unlink()
        if manifest_path.exists():
            manifest_path.unlink()

    records = parsed.records
    positions = records[:, 0:3].astype(np.float64, copy=False)
    ordered_indices = _morton_order(positions)
    chunk_count = int(math.ceil(records.shape[0] / max_chunk_splats))
    chunks: list[dict[str, Any]] = []
    payload_hash = hashlib.sha256()
    payload_offset = 0

    try:
        with payload_path.open("xb") as payload_stream:
            for chunk_id in range(chunk_count):
                start = chunk_id * max_chunk_splats
                end = min(records.shape[0], start + max_chunk_splats)
                chunk_indices = ordered_indices[start:end]
                chunk_records = records[chunk_indices]
                chunk_positions = positions[chunk_indices]
                center = chunk_positions.sum(axis=0, dtype=np.float64) / len(chunk_indices)
                local_positions = chunk_positions - center
                aabb_min = local_positions.min(axis=0)
                aabb_max = local_positions.max(axis=0)
                world_min = chunk_positions.min(axis=0)
                world_max = chunk_positions.max(axis=0)
                density = _density(len(chunk_indices), world_max - world_min)
                world_diagonal = float(np.linalg.norm(world_max - world_min))
                if not math.isfinite(world_diagonal) or world_diagonal < 0.0:
                    raise ChunkBuilderError("chunk world AABB diagonal is invalid")

                priority_order = _van_der_corput_order(len(chunk_indices))
                priority_records = chunk_records[priority_order]
                base_records = _compact_base(priority_records, center)
                level_entries: list[dict[str, Any]] = []
                previous_count = 0
                for level_name, fraction in LOD_LEVELS:
                    cumulative_count = _lod_count(len(chunk_indices), fraction)
                    delta = base_records[previous_count:cumulative_count]
                    delta_bytes = delta.tobytes(order="C")
                    if len(delta_bytes) % COMPACT_BYTES != 0:
                        raise ChunkBuilderError("compact payload range is not 64-byte aligned")
                    level_offset = payload_offset
                    level_length = len(delta_bytes)
                    level_hash = _sha256_bytes(delta_bytes)
                    payload_stream.write(delta_bytes)
                    payload_hash.update(delta_bytes)
                    payload_offset += level_length
                    level_entries.append(
                        {
                            "name": level_name,
                            "fraction": fraction,
                            "count": cumulative_count,
                            "object_error": _object_error(
                                world_diagonal,
                                cumulative_count,
                                len(chunk_indices),
                            ),
                            "delta_count": cumulative_count - previous_count,
                            "offset": level_offset,
                            "length": level_length,
                            "sha256": level_hash,
                            "protected": fraction <= 0.05,
                        }
                    )
                    previous_count = cumulative_count
                chunks.append(
                    {
                        "id": chunk_id,
                        "count": len(chunk_indices),
                        "source_center": _json_float_vector(center),
                        "aabb_min": _json_float_vector(aabb_min),
                        "aabb_max": _json_float_vector(aabb_max),
                        "world_aabb_min": _json_float_vector(world_min),
                        "world_aabb_max": _json_float_vector(world_max),
                        "density": density,
                        "protected": True,
                        "lods": level_entries,
                    }
                )
    except Exception:
        if payload_path.exists():
            payload_path.unlink()
        raise

    payload_digest = payload_hash.hexdigest()
    payload_artifact_id = _payload_artifact_id(
        source_sha256=parsed.source_sha256,
        payload_sha256=payload_digest,
        payload_bytes=payload_offset,
        chunk_count=chunk_count,
    )
    manifest: dict[str, Any] = {
        "schema_version": SCHEMA_VERSION,
        "layout_identity": LAYOUT_IDENTITY,
        "record_bytes": COMPACT_BYTES,
        "ordering": "position_morton_then_van_der_corput_priority",
        "lod_semantics": "nested_cumulative_count_with_delta_ranges",
        "source": {
            "relative_uri": _relative_uri(parsed.source_path),
            "path": parsed.source_path.name,
            "sha256": parsed.source_sha256,
            "bytes": len(parsed.source_bytes),
            "header_bytes": parsed.header_bytes,
            "format": "binary_little_endian",
            "ply_version": "1.0",
            "point_count": int(records.shape[0]),
            "record_stride_bytes": RECORD_BYTES,
            "property_names": list(PROPERTY_NAMES),
        },
        "payload": {
            "artifact_id": payload_artifact_id,
            "relative_uri": _relative_uri(payload_path),
            "path": payload_path.name,
            "sha256": payload_digest,
            "bytes": payload_offset,
            "range_alignment_bytes": COMPACT_BYTES,
            "chunk_count": chunk_count,
        },
        "chunks": chunks,
    }
    manifest_text = json.dumps(
        manifest,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    ) + "\n"
    try:
        with manifest_path.open("x", encoding="utf-8", newline="\n") as manifest_stream:
            manifest_stream.write(manifest_text)
    except Exception:
        if manifest_path.exists():
            manifest_path.unlink()
        if payload_path.exists():
            payload_path.unlink()
        raise
    return BuildResult(manifest_path, payload_path, manifest)


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Legacy LDG binary PLY source")
    parser.add_argument("output_dir", type=Path, help="new or existing output directory")
    parser.add_argument(
        "--max-chunk-splats",
        type=int,
        default=65_536,
        help="maximum source splats per spatial chunk (default: 65536)",
    )
    parser.add_argument(
        "--overwrite",
        action="store_true",
        help="explicitly replace this builder's two output files",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        result = build_chunks(
            args.source,
            args.output_dir,
            max_chunk_splats=args.max_chunk_splats,
            overwrite=args.overwrite,
        )
    except (ChunkBuilderError, OSError, ValueError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2
    print(result.manifest_path)
    print(result.payload_path)
    print(result.manifest["payload"]["sha256"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
