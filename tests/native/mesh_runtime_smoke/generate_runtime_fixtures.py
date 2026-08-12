"""Generate runtime-only Mesh fixtures without changing the approved DG-6M set."""

from __future__ import annotations

import argparse
import importlib.util
import json
import pathlib
import shutil


def load_profile_generator(repository_root: pathlib.Path):
    source = (
        repository_root
        / "tests"
        / "fixtures"
        / "mesh-profile-v1"
        / "generate_fixtures.py"
    )
    spec = importlib.util.spec_from_file_location(
        "gdspatial_mesh_profile_fixture_generator", source
    )
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load fixture generator: {source}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def write_json(path: pathlib.Path, value: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        json.dumps(value, separators=(",", ":"), sort_keys=True) + "\n",
        encoding="utf-8",
        newline="\n",
    )


def tileset(
    content_uri: str,
    *,
    center: list[float] | None = None,
    geometric_error: float = 0.0,
    refine: str | None = None,
    children: list[dict] | None = None,
) -> dict:
    center = center or [0.0, 0.0, 0.0]
    root = {
        "boundingVolume": {
            "box": [
                center[0],
                center[1],
                center[2],
                20.0,
                0.0,
                0.0,
                0.0,
                20.0,
                0.0,
                0.0,
                0.0,
                20.0,
            ]
        },
        "content": {"uri": content_uri},
        "geometricError": geometric_error,
        "transform": [
            1,
            0,
            0,
            0,
            0,
            1,
            0,
            0,
            0,
            0,
            1,
            0,
            6378137,
            0,
            0,
            1,
        ],
    }
    if refine is not None:
        root["refine"] = refine
    if children:
        root["children"] = children
    return {
        "asset": {"version": "1.1"},
        "geometricError": geometric_error,
        "root": root,
    }


def fallback_tileset(refine: str) -> dict:
    child = {
        "boundingVolume": {
            "box": [0, 0, 0, 10, 0, 0, 0, 10, 0, 0, 0, 10]
        },
        "content": {"uri": "child.glb"},
        "geometricError": 0,
        "transform": [
            1,
            0,
            0,
            0,
            0,
            1,
            0,
            0,
            0,
            0,
            1,
            0,
            0,
            100,
            0,
            1,
        ],
    }
    result = tileset(
        "parent.glb",
        geometric_error=1.0,
        refine=refine,
        children=[child],
    )
    result["root"]["boundingVolume"]["box"] = [
        0,
        50,
        0,
        20,
        0,
        0,
        0,
        60,
        0,
        0,
        0,
        20,
    ]
    return result


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository-root", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()

    repository_root = args.repository_root.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    approved = (
        repository_root
        / "tests"
        / "fixtures"
        / "mesh-profile-v1"
        / "positive"
    )
    generator = load_profile_generator(repository_root)

    for directory in ("glb", "b3dm", "relative", "fallback-add", "fallback-replace"):
        (output / directory).mkdir(parents=True, exist_ok=True)

    shutil.copyfile(
        approved / "minimal_triangle.glb", output / "glb" / "minimal_triangle.glb"
    )
    write_json(output / "glb" / "tileset.json", tileset("minimal_triangle.glb"))

    shutil.copyfile(approved / "minimal.b3dm", output / "b3dm" / "minimal.b3dm")
    write_json(
        output / "b3dm" / "tileset.json",
        tileset("minimal.b3dm", center=[100.0, 200.0, 300.0]),
    )

    gltf, binary = generator.textured_quad_gltf()
    gltf["images"][0] = {
        "uri": "textures/albedo.png",
        "mimeType": "image/png",
    }
    relative_glb = generator.build_glb(gltf, binary)
    relative_root = output / "relative"
    (relative_root / "textures").mkdir(parents=True, exist_ok=True)
    (relative_root / "relative_textured.glb").write_bytes(relative_glb)
    (relative_root / "textures" / "albedo.png").write_bytes(
        generator.write_png(4, 4, (204, 102, 51))
    )
    write_json(
        relative_root / "tileset.json",
        tileset("relative_textured.glb"),
    )

    for refine in ("add", "replace"):
        destination = output / f"fallback-{refine}"
        shutil.copyfile(
            approved / "minimal_triangle.glb", destination / "parent.glb"
        )
        (destination / "child.glb").write_bytes(relative_glb)
        (destination / "textures").mkdir(parents=True, exist_ok=True)
        shutil.copyfile(
            relative_root / "textures" / "albedo.png",
            destination / "textures" / "albedo.png",
        )
        write_json(
            destination / "tileset.json",
            fallback_tileset(refine.upper()),
        )

    failed = output / "failed-dependency"
    failed.mkdir(parents=True, exist_ok=True)
    (failed / "relative_textured.glb").write_bytes(relative_glb)
    write_json(failed / "tileset.json", tileset("relative_textured.glb"))

    manifest = {
        "schema": "gdspatial-mesh-runtime-fixtures-v1",
        "approved_fixture_set_unchanged": True,
        "relative_dependency": "relative/textures/albedo.png",
        "sources": [
            "glb/tileset.json",
            "b3dm/tileset.json",
            "relative/tileset.json",
            "fallback-add/tileset.json",
            "fallback-replace/tileset.json",
            "failed-dependency/tileset.json",
        ],
    }
    write_json(output / "runtime-manifest.json", manifest)


if __name__ == "__main__":
    main()
