#!/usr/bin/env python3
"""Tighten LDG tileset bounding volumes.

Reads every tile content's PLY splat coordinates, computes the true AABB,
rebuilds the tree bottom-up (tile = own content union children), and writes
a new tileSet.json with tight bounding volumes. Source splat files are never
modified. The original json is backed up as tileSet.json.bak.

PLY input is intentionally narrow: this utility accepts only binary,
little-endian PLY files whose scalar properties are 32-bit floats. The
point records are consumed in bounded chunks so that memory use is
independent of the number of vertices.

Usage:
    python tighten_bounds.py <tileset_dir> [--dry-run]
"""

from __future__ import annotations

import json
import math
import os
import shutil
import struct
import sys
import tempfile
from pathlib import Path, PurePosixPath
from urllib.parse import urlsplit


# Keep data reads bounded by the size of an individual chunk. The chunk is
# rounded down to a whole number of records below, so a record is never split
# across calls to ``read``.
_READ_CHUNK_BYTES = 1024 * 1024
_SUPPORTED_FLOAT_TYPES = {"float", "float32"}


class PlyError(ValueError):
    """Raised when a PLY cannot be safely interpreted by this utility."""


def _read_exact(stream, size):
    """Read exactly *size* bytes, returning fewer bytes only at EOF.

    ``BufferedReader.read`` normally fills the requested amount for regular
    files, but looping here also handles short reads from unusual file-like
    objects without accidentally treating a partial record as complete.
    """

    chunks = []
    remaining = size
    while remaining:
        chunk = stream.read(remaining)
        if not chunk:
            break
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)


def _parse_ply_header(stream):
    """Parse a PLY header and return ``(format, elements)``.

    ``elements`` preserves declaration order. Every property is required to
    be a scalar 32-bit float; list properties and other scalar types are
    rejected instead of being guessed at (guessing their width would make the
    record offsets—and therefore the AABB—unsafe).
    """

    first_line = stream.readline()
    if first_line.rstrip(b"\r\n") != b"ply":
        raise PlyError("PLY is missing the 'ply' magic header")

    format_name = None
    elements = []
    current_element = None
    saw_end_header = False

    while True:
        raw_line = stream.readline()
        if not raw_line:
            raise PlyError("PLY header is missing end_header")
        try:
            line = raw_line.decode("ascii").strip()
        except UnicodeDecodeError as exc:
            raise PlyError("PLY header is not ASCII") from exc
        if not line:
            continue

        parts = line.split()
        keyword = parts[0]
        if keyword == "end_header":
            if len(parts) != 1:
                raise PlyError("Malformed PLY end_header declaration")
            saw_end_header = True
            break
        if keyword in {"comment", "obj_info"}:
            continue
        if keyword == "format":
            if len(parts) != 3 or format_name is not None:
                raise PlyError("Malformed PLY format declaration")
            format_name = parts[1]
            if format_name != "binary_little_endian":
                raise PlyError(
                    "Unsupported PLY format: "
                    f"{format_name} (only binary_little_endian is supported)"
                )
            continue
        if keyword == "element":
            if len(parts) != 3:
                raise PlyError("Malformed PLY element declaration")
            try:
                count = int(parts[2], 10)
            except ValueError as exc:
                raise PlyError(
                    f"Invalid PLY element count: {parts[2]!r}"
                ) from exc
            if count < 0:
                raise PlyError("PLY element count cannot be negative")
            current_element = {
                "name": parts[1],
                "count": count,
                "properties": [],
            }
            elements.append(current_element)
            continue
        if keyword == "property":
            if current_element is None:
                raise PlyError("PLY property declared before an element")
            if len(parts) < 3:
                raise PlyError("Malformed PLY property declaration")
            # ``property list <count-type> <item-type> <name>`` has variable
            # width records and cannot be safely consumed by this tool.
            if parts[1] == "list":
                raise PlyError("Unsupported PLY property type: list")
            if len(parts) != 3:
                raise PlyError("Malformed PLY property declaration")
            prop_type = parts[1].lower()
            if prop_type not in _SUPPORTED_FLOAT_TYPES:
                raise PlyError(f"Unsupported PLY property type: {parts[1]}")
            current_element["properties"].append(parts[2])
            continue

        raise PlyError(f"Unsupported PLY header token: {keyword}")

    if not saw_end_header:  # Defensive; the loop returns only after seeing it.
        raise PlyError("PLY header is missing end_header")
    if format_name is None:
        raise PlyError("PLY header is missing a format declaration")
    if not elements:
        raise PlyError("PLY file does not contain any elements")
    return format_name, elements


def read_ply_aabb(ply_path):
    """Stream-read a binary little-endian float PLY and return ``(min, max)``.

    All declared element records are consumed in bounded chunks. Only the
    vertex element contributes to the AABB, but all of its scalar values are
    validated as finite numbers so malformed data cannot silently produce an
    invalid bounding volume.
    """

    ply_path = os.fspath(ply_path)
    with open(ply_path, "rb") as stream:
        _format_name, elements = _parse_ply_header(stream)

        vertex_elements = [
            element for element in elements if element["name"] == "vertex"
        ]
        if len(vertex_elements) != 1:
            raise PlyError("PLY must contain exactly one vertex element")
        vertex_element = vertex_elements[0]
        vertex_properties = vertex_element["properties"]
        if not vertex_properties:
            raise PlyError("PLY vertex element has no properties")
        duplicate_properties = {
            name
            for name in vertex_properties
            if vertex_properties.count(name) > 1
        }
        if duplicate_properties:
            names = ", ".join(sorted(duplicate_properties))
            raise PlyError(f"PLY vertex properties are duplicated: {names}")
        try:
            ix = vertex_properties.index("x")
            iy = vertex_properties.index("y")
            iz = vertex_properties.index("z")
        except ValueError as exc:
            raise PlyError("PLY vertex element must define x, y, and z") from exc

        vertex_count = vertex_element["count"]
        if vertex_count <= 0:
            raise PlyError("PLY vertex element contains no vertices")

        min_values = [float("inf")] * 3
        max_values = [float("-inf")] * 3
        record_format = f"<{len(vertex_properties)}f"

        # Consume elements in their declaration order. This keeps the stream
        # position correct even when a producer includes an auxiliary element
        # before or after the vertices.
        for element in elements:
            property_count = len(element["properties"])
            element_record_size = property_count * 4
            if element["count"] == 0:
                continue
            if element_record_size == 0:
                raise PlyError(
                    f"PLY element {element['name']!r} has no properties"
                )
            records_per_chunk = max(
                1, _READ_CHUNK_BYTES // element_record_size
            )
            records_remaining = element["count"]
            while records_remaining:
                record_count = min(records_remaining, records_per_chunk)
                byte_count = record_count * element_record_size
                payload = _read_exact(stream, byte_count)
                if len(payload) != byte_count:
                    raise PlyError(
                        "PLY data is truncated while reading "
                        f"element {element['name']!r}"
                    )

                if element is vertex_element:
                    for values in struct.iter_unpack(record_format, payload):
                        if not all(math.isfinite(value) for value in values):
                            raise PlyError(
                                "PLY vertex data contains a non-finite value"
                            )
                        xyz = (values[ix], values[iy], values[iz])
                        for axis, value in enumerate(xyz):
                            if value < min_values[axis]:
                                min_values[axis] = value
                            if value > max_values[axis]:
                                max_values[axis] = value
                records_remaining -= record_count

        # The checks above guarantee finite values for every vertex record;
        # this also protects against an unexpected empty iterator if the parser
        # is changed in the future.
        if not all(math.isfinite(value) for value in (*min_values, *max_values)):
            raise PlyError("PLY vertex data contains no finite coordinates")
        return min_values, max_values


def aabb_to_box_array(mn, mx):
    """Convert min/max AABB to 3D Tiles box array.
    [cx, cy, cz, hx_x, hx_y, hx_z, hy_x, hy_y, hy_z, hz_x, hz_y, hz_z]
    """
    cx = (mn[0] + mx[0]) * 0.5
    cy = (mn[1] + mx[1]) * 0.5
    cz = (mn[2] + mx[2]) * 0.5
    hx = (mx[0] - mn[0]) * 0.5
    hy = (mx[1] - mn[1]) * 0.5
    hz = (mx[2] - mn[2]) * 0.5
    return [cx, cy, cz, hx, 0, 0, 0, hy, 0, 0, 0, hz]


def union_aabb(mn_a, mx_a, mn_b, mx_b):
    """Union of two AABBs."""
    mn = [min(mn_a[i], mn_b[i]) for i in range(3)]
    mx = [max(mx_a[i], mx_b[i]) for i in range(3)]
    return mn, mx


def _create_backup(json_path):
    """Create an exclusive ``.bak`` copy, refusing an existing backup."""

    bak_path = f"{json_path}.bak"
    try:
        # ``xb`` makes the no-overwrite guarantee atomic with respect to
        # another invocation that races this one.
        with open(json_path, "rb") as source, open(bak_path, "xb") as backup:
            shutil.copyfileobj(source, backup)
            backup.flush()
            try:
                os.fsync(backup.fileno())
            except OSError:
                # Some filesystems do not expose fsync for ordinary files;
                # the exclusive create still provides the important safety
                # guarantee.
                pass
    except FileExistsError as exc:
        raise FileExistsError(
            f"Backup already exists: {bak_path}; refusing to overwrite it"
        ) from exc
    except Exception:
        # Do not leave a partial backup behind if opening/copying fails.
        try:
            os.unlink(bak_path)
        except FileNotFoundError:
            pass
        raise
    return bak_path


def _write_json_atomic(json_path, data):
    """Write *data* to *json_path* through a same-directory temp file."""

    directory = os.path.dirname(os.path.abspath(json_path))
    basename = os.path.basename(json_path)
    original_mode = None
    try:
        original_mode = os.stat(json_path).st_mode & 0o777
    except OSError:
        pass

    fd, temporary_path = tempfile.mkstemp(
        prefix=f".{basename}.", suffix=".tmp", dir=directory
    )
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as stream:
            json.dump(data, stream, indent=2, ensure_ascii=False)
            stream.write("\n")
            stream.flush()
            try:
                os.fsync(stream.fileno())
            except OSError:
                pass
        if original_mode is not None:
            os.chmod(temporary_path, original_mode)
        os.replace(temporary_path, json_path)
    except Exception:
        try:
            os.unlink(temporary_path)
        except FileNotFoundError:
            pass
        raise


def _resolve_content_path(tileset_dir, uri):
    """Resolve one local content URI without permitting a directory escape."""

    if not isinstance(uri, str) or not uri or "\x00" in uri:
        raise ValueError("content.uri must be a non-empty local path")
    if "\\" in uri:
        raise ValueError("content.uri must use URI '/' separators")
    parsed = urlsplit(uri)
    if parsed.scheme or parsed.netloc or parsed.query or parsed.fragment:
        raise ValueError(
            "content.uri must not contain a scheme, authority, query, or fragment"
        )
    relative = PurePosixPath(parsed.path)
    if relative.is_absolute() or any(part == ".." for part in relative.parts):
        raise ValueError("content.uri must stay inside the tileset directory")

    base = Path(tileset_dir).resolve(strict=True)
    candidate = (base / Path(*relative.parts)).resolve(strict=True)
    try:
        candidate.relative_to(base)
    except ValueError as exc:
        raise ValueError(
            "content.uri resolves outside the tileset directory"
        ) from exc
    if not candidate.is_file():
        raise FileNotFoundError(f"PLY content is not a file: {candidate}")
    return candidate


def process_tree(node, tileset_dir, stats, is_root=False):
    """Return the union of this tile's content and descendant AABBs.

    A 3D Tiles node may carry content and children at the same time. Its
    bounding volume must contain both the coarse content rendered before
    refinement and every descendant. The legacy root's intentionally empty
    content URI is the only content placeholder that is ignored. The root's
    original bounding volume is preserved.
    """
    children = node.get("children", [])
    content = node.get("content")
    uri = content.get("uri") if isinstance(content, dict) else None
    own_mn = None
    own_mx = None
    if isinstance(uri, str) and uri:
        ply_path = _resolve_content_path(tileset_dir, uri)
        own_mn, own_mx = read_ply_aabb(ply_path)
        old_box = node.get("boundingVolume", {}).get("box", [])
        old_half_extent = max(
            math.sqrt(sum(old_box[index + axis] ** 2 for axis in range(3)))
            for index in (3, 6, 9)
        ) if old_box else 0
        new_half_extent = max(
            (own_mx[axis] - own_mn[axis]) * 0.5
            for axis in range(3)
        )
        stats["contents"] = stats.get("contents", 0) + 1
        if not children:
            stats["leaves"] += 1
        stats["old_max_half"] = max(
            stats["old_max_half"], old_half_extent
        )
        stats["new_max_half"] = max(
            stats["new_max_half"], new_half_extent
        )
    elif content is not None and not (is_root and uri == ""):
        # Preserve the prior fail-closed behavior for malformed non-root
        # content instead of silently deriving a children-only volume.
        _resolve_content_path(tileset_dir, uri)

    union_mn = own_mn
    union_mx = own_mx
    for child in children:
        child_mn, child_mx = process_tree(child, tileset_dir, stats)
        if child_mn is None:
            continue
        if union_mn is None:
            union_mn, union_mx = child_mn, child_mx
        else:
            union_mn, union_mx = union_aabb(
                union_mn, union_mx, child_mn, child_mx)

    if union_mn is None:
        return None, None
    if children:
        stats["internal"] += 1
    if not is_root:
        node["boundingVolume"] = {
            "box": aabb_to_box_array(union_mn, union_mx)}
    return union_mn, union_mx


def main(argv=None):
    """Run the command-line utility, returning a process-style status code."""

    args = list(sys.argv[1:] if argv is None else argv)
    if not args:
        print("Usage: tighten_bounds.py <tileset_dir> [--dry-run]")
        return 1
    tileset_dir = args[0]
    dry_run = "--dry-run" in args[1:]
    json_path = os.path.join(tileset_dir, "tileSet.json")
    if not os.path.exists(json_path):
        print(f"ERROR: {json_path} not found")
        return 1
    print(f"Reading: {json_path}")
    with open(json_path, "r", encoding="utf-8") as f:
        data = json.load(f)
    stats = {"contents": 0, "leaves": 0, "internal": 0,
             "old_max_half": 0, "new_max_half": 0}
    process_tree(data["root"], tileset_dir, stats, is_root=True)
    print(f"  Content PLYs:     {stats['contents']}")
    print(f"  Leaves processed: {stats['leaves']}")
    print(f"  Internal nodes:   {stats['internal']}")
    print(f"  Old max half-extent: {stats['old_max_half']:.1f} m")
    print(f"  New max half-extent: {stats['new_max_half']:.1f} m")
    if dry_run:
        print("  [dry-run] Not writing.")
        return 0
    # Back up the original before replacing it. An existing backup is an
    # explicit refusal, so a repeated run cannot silently destroy the first
    # recoverable source copy.
    bak = _create_backup(json_path)
    print(f"  Backup: {bak}")
    _write_json_atomic(json_path, data)
    print(f"  Written: {json_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
