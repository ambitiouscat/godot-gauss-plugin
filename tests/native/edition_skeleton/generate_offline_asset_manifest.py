#!/usr/bin/env python3
"""Generate the pre-approval vcpkg source and build-tool asset manifest.

The generator reads only an immutable registry snapshot and the selected
Cesium overlay. It never downloads or builds a product dependency. The output
is therefore a DG-0 candidate inventory, not an approved production lock or a
replacement for the post-build vcpkg ABI/SBOM reconciliation.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path
from typing import Any


VERSION_FIELDS = ("version", "version-semver", "version-date", "version-string")
KEYWORDS = {
    "DEPS",
    "DIRECT",
    "FILENAME",
    "HEAD_REF",
    "NAME",
    "PATCHES",
    "PROVIDES",
    "REF",
    "REPO",
    "SHA512",
    "URL",
    "URLS",
    "USE_TARBALL_API",
    "FILE_DISAMBIGUATOR",
}


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_json(path: Path) -> dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


def version_of(manifest: dict[str, Any]) -> str:
    for field_name in VERSION_FIELDS:
        if field_name in manifest:
            return str(manifest[field_name])
    raise ValueError(f"Port {manifest.get('name', '<unknown>')} has no version")


def strip_cmake_comments(text: str) -> str:
    return "\n".join(line.split("#", 1)[0] for line in text.splitlines())


def extract_calls(text: str, function_name: str) -> list[str]:
    calls: list[str] = []
    pattern = re.compile(rf"\b{re.escape(function_name)}\s*\(")
    position = 0
    while match := pattern.search(text, position):
        start = match.end()
        depth = 1
        quote = False
        escaped = False
        index = start
        while index < len(text) and depth:
            character = text[index]
            if escaped:
                escaped = False
            elif character == "\\" and quote:
                escaped = True
            elif character == '"':
                quote = not quote
            elif not quote and character == "(":
                depth += 1
            elif not quote and character == ")":
                depth -= 1
            index += 1
        if depth:
            raise ValueError(f"Unterminated {function_name} call")
        calls.append(text[start : index - 1])
        position = index
    return calls


def cmake_tokens(body: str) -> list[str]:
    cleaned = strip_cmake_comments(body)
    return [
        token[1:-1] if token.startswith('"') and token.endswith('"') else token
        for token in re.findall(r'"(?:\\.|[^"\\])*"|[^\s()]+', cleaned)
    ]


def scalar_after(tokens: list[str], keyword: str) -> str | None:
    try:
        position = tokens.index(keyword)
    except ValueError:
        return None
    if position + 1 >= len(tokens):
        return None
    return tokens[position + 1]


def list_after(tokens: list[str], keyword: str) -> list[str]:
    try:
        position = tokens.index(keyword) + 1
    except ValueError:
        return []
    values: list[str] = []
    while position < len(tokens) and tokens[position] not in KEYWORDS:
        values.append(tokens[position])
        position += 1
    return values


def resolve_expression(expression: str, version: str, port_name: str) -> str:
    resolved = expression.replace("${VERSION}", version)
    if "${curl_version}" in resolved:
        resolved = resolved.replace("${curl_version}", f"curl-{version.replace('.', '_')}")
    if "${SQLITE_VERSION}" in resolved:
        components = [int(component) for component in version.split(".")]
        components += [0] * (4 - len(components))
        sqlite_version = (
            f"{components[0]}{components[1]:02d}{components[2]:02d}{components[3]:02d}"
        )
        resolved = resolved.replace("${SQLITE_VERSION}", sqlite_version)
    if "${" in resolved:
        raise ValueError(f"Unresolved expression for {port_name}: {expression}")
    return resolved


def source_license_paths(portfile: str) -> list[str]:
    paths = set()
    for candidate in re.findall(r'"\$\{SOURCE_PATH\}/([^"\n]+)"', portfile):
        lowered = candidate.lower()
        if any(marker in lowered for marker in ("license", "copying", "copyright", "notice")):
            paths.add(candidate)
    if 'file(GLOB LICENSE_FILES "${SOURCE_PATH}/LICENSES/*")' in portfile:
        paths.add("LICENSES/*")
    return sorted(paths)


def local_port_assets(port_directory: Path) -> list[dict[str, Any]]:
    assets: list[dict[str, Any]] = []
    for path in sorted(port_directory.rglob("*")):
        if not path.is_file() or path.name in {"portfile.cmake", "vcpkg.json"}:
            continue
        assets.append(
            {
                "path": path.relative_to(port_directory).as_posix(),
                "bytes": path.stat().st_size,
                "sha256": sha256_file(path),
                "covered_by_registry_or_overlay_archive": True,
            }
        )
    return assets


def github_source_asset(
    port_name: str,
    version: str,
    call: str,
    mirror_root: str,
) -> dict[str, Any]:
    tokens = cmake_tokens(call)
    repository = scalar_after(tokens, "REPO")
    reference = scalar_after(tokens, "REF")
    sha512 = scalar_after(tokens, "SHA512")
    if not repository or not reference or not sha512:
        raise ValueError(f"Incomplete vcpkg_from_github call for {port_name}")
    reference = resolve_expression(reference, version, port_name)
    sanitized_reference = reference.replace("/", "_-")
    organization, repository_name = repository.split("/", 1)
    disambiguator = scalar_after(tokens, "FILE_DISAMBIGUATOR")
    filename = f"{organization}-{repository_name}-{sanitized_reference}"
    if disambiguator:
        filename += f"-{disambiguator}"
    filename += ".tar.gz"
    return {
        "kind": "github_source_archive",
        "port": port_name,
        "repository": repository,
        "reference": reference,
        "url": f"https://github.com/{repository}/archive/{reference}.tar.gz",
        "filename": filename,
        "sha512": sha512.lower(),
        "offline_mirror_path": f"{mirror_root}/downloads/{filename}",
        "mirror_state": "planned_pending_dg0",
    }


def distfile_source_asset(
    port_name: str,
    version: str,
    call: str,
    mirror_root: str,
) -> dict[str, Any]:
    tokens = cmake_tokens(call)
    urls = list_after(tokens, "URLS")
    filename = scalar_after(tokens, "FILENAME")
    sha512 = scalar_after(tokens, "SHA512")
    if not urls or not filename or not sha512:
        raise ValueError(f"Incomplete vcpkg_download_distfile call for {port_name}")
    resolved_urls = [resolve_expression(url, version, port_name) for url in urls]
    filename = resolve_expression(filename, version, port_name)
    return {
        "kind": "distfile_source_archive",
        "port": port_name,
        "urls": resolved_urls,
        "filename": filename,
        "sha512": sha512.lower(),
        "offline_mirror_path": f"{mirror_root}/downloads/{filename}",
        "mirror_state": "planned_pending_dg0",
    }


def msys_package_name(url: str) -> str:
    filename = url.rsplit("/", 1)[-1]
    match = re.match(r"^(.*)-[^-]+-[^-]+-[^-]+\.pkg\.tar\.(?:xz|zst)$", filename)
    if not match:
        raise ValueError(f"Cannot derive MSYS package name from {url}")
    return match.group(1)


def ktx_direct_msys_packages(ktx_portfile: str) -> list[dict[str, Any]]:
    calls = extract_calls(ktx_portfile, "vcpkg_acquire_msys")
    if len(calls) != 1:
        raise ValueError("Expected exactly one KTX vcpkg_acquire_msys call")
    tokens = cmake_tokens(calls[0])
    values = list_after(tokens, "DIRECT_PACKAGES")
    if len(values) % 2:
        raise ValueError("KTX DIRECT_PACKAGES must contain URL/SHA512 pairs")
    return [
        {
            "name": msys_package_name(values[index]),
            "url": values[index],
            "sha512": values[index + 1].lower(),
            "filename": values[index].rsplit("/", 1)[-1],
            "dependencies": [],
        }
        for index in range(0, len(values), 2)
    ]


def resolve_ktx_msys_assets(
    msys_script: Path,
    ktx_portfile: str,
    mirror_root: str,
) -> list[dict[str, Any]]:
    text = msys_script.read_text(encoding="utf-8")
    declarations: dict[str, dict[str, Any]] = {}
    providers: dict[str, str] = {}
    for call in extract_calls(text, "z_vcpkg_acquire_msys_declare_package"):
        tokens = cmake_tokens(call)
        url = scalar_after(tokens, "URL")
        sha512 = scalar_after(tokens, "SHA512")
        if not url or not sha512 or "${" in url:
            continue
        if "msys2-runtime-3.4-" in url:
            continue
        name = scalar_after(tokens, "NAME") or msys_package_name(url)
        declaration = {
            "name": name,
            "url": url,
            "sha512": sha512.lower(),
            "filename": url.rsplit("/", 1)[-1],
            "dependencies": list_after(tokens, "DEPS"),
        }
        declarations[name] = declaration
        for provided_name in list_after(tokens, "PROVIDES"):
            providers[provided_name] = name

    for direct in ktx_direct_msys_packages(ktx_portfile):
        declarations[direct["name"]] = direct

    requested = [
        "util-linux",
        "dos2unix",
        "bash",
        "coreutils",
        "file",
        "gawk",
        "grep",
        "gzip",
        "diffutils",
        "make",
        "pkgconf",
        "sed",
        "msys2-runtime",
    ]
    resolved: dict[str, dict[str, Any]] = {}
    backlog = list(requested)
    while backlog:
        requested_name = backlog.pop(0)
        name = providers.get(requested_name, requested_name)
        if name in resolved:
            continue
        declaration = declarations.get(name)
        if declaration is None:
            raise ValueError(f"Unknown KTX MSYS package {requested_name!r}")
        resolved[name] = declaration
        backlog.extend(declaration["dependencies"])

    return [
        {
            "kind": "windows_build_tool_package",
            "owner": "ktx",
            "name": item["name"],
            "url": item["url"],
            "filename": (
                item["filename"]
                if item["name"] in {"util-linux", "dos2unix"}
                else f"msys2-{item['filename']}"
            ),
            "sha512": item["sha512"],
            "dependencies": sorted(item["dependencies"]),
            "offline_mirror_path": (
                f"{mirror_root}/downloads/"
                + (
                    item["filename"]
                    if item["name"] in {"util-linux", "dos2unix"}
                    else f"msys2-{item['filename']}"
                )
            ),
            "mirror_state": "planned_pending_dg0",
            "product_sbom_scope": False,
        }
        for item in sorted(resolved.values(), key=lambda value: value["name"])
    ]


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("--closure", type=Path, required=True)
    parser.add_argument("--registry-root", type=Path, required=True)
    parser.add_argument("--overlay-ports", type=Path, required=True)
    parser.add_argument("--license-review", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    closure = load_json(args.closure)
    license_review = load_json(args.license_review)
    mirror_root = (
        "../gaussian-reference/_mirrors/gdgs-production/"
        "56bb2411609227288b70117ead2c47585ba07713"
    )
    target_membership: dict[str, list[str]] = {}
    for target_name, target in closure["targets"].items():
        for port in target["ports"]:
            target_membership.setdefault(port["name"], []).append(target_name)

    source_assets: list[dict[str, Any]] = []
    ports: list[dict[str, Any]] = []
    ktx_portfile = ""
    for port_name in sorted(target_membership):
        overlay_directory = args.overlay_ports / port_name
        if (overlay_directory / "vcpkg.json").is_file():
            port_directory = overlay_directory
            port_source = "overlay"
        else:
            port_directory = args.registry_root / "ports" / port_name
            port_source = "baseline"
        manifest_path = port_directory / "vcpkg.json"
        portfile_path = port_directory / "portfile.cmake"
        manifest = load_json(manifest_path)
        version = version_of(manifest)
        portfile = portfile_path.read_text(encoding="utf-8") if portfile_path.is_file() else ""
        if port_name == "ktx":
            ktx_portfile = portfile

        github_calls = extract_calls(portfile, "vcpkg_from_github")
        distfile_calls = extract_calls(portfile, "vcpkg_download_distfile")
        if github_calls and distfile_calls:
            raise ValueError(f"Mixed source helper types are unsupported for {port_name}")
        if len(github_calls) > 1 or len(distfile_calls) > 1:
            raise ValueError(f"Multiple source archives are unsupported for {port_name}")
        asset: dict[str, Any] | None = None
        if github_calls:
            asset = github_source_asset(port_name, version, github_calls[0], mirror_root)
        elif distfile_calls:
            asset = distfile_source_asset(port_name, version, distfile_calls[0], mirror_root)
        if asset:
            asset["targets"] = sorted(target_membership[port_name])
            source_assets.append(asset)

        license_expression = manifest.get("license")
        if port_name == "ktx":
            license_expression = "mixed; see third-party-license-review.candidate.json"
        elif port_name == "libmorton":
            license_expression = "MIT (verified from exact v0.2.12 LICENSE)"
        ports.append(
            {
                "name": port_name,
                "version": version,
                "contexts": sorted(
                    {
                        port["context"]
                        for target in closure["targets"].values()
                        for port in target["ports"]
                        if port["name"] == port_name
                    }
                ),
                "targets": sorted(target_membership[port_name]),
                "metadata_source": port_source,
                "manifest_sha256": sha256_file(manifest_path),
                "portfile_sha256": sha256_file(portfile_path) if portfile_path.is_file() else None,
                "license_expression_or_review": license_expression,
                "declared_source_license_paths": source_license_paths(portfile),
                "local_port_assets": local_port_assets(port_directory),
                "source_asset_filename": asset["filename"] if asset else None,
            }
        )

    if len(source_assets) != 33:
        raise ValueError(f"Expected 33 product source archives, found {len(source_assets)}")
    if not ktx_portfile:
        raise ValueError("KTX overlay was not selected")
    build_tool_assets = resolve_ktx_msys_assets(
        args.registry_root / "scripts" / "cmake" / "vcpkg_acquire_msys.cmake",
        ktx_portfile,
        mirror_root,
    )

    output = {
        "schema_version": "gdgs-offline-asset-manifest-candidate-v1",
        "status": "candidate_pending_dg0",
        "production_approved": False,
        "fetch_build_link_authorized": False,
        "offline_mirror": {
            "root": mirror_root,
            "state": "planned_not_populated",
            "vcpkg_downloads_subdirectory": "downloads",
        },
        "inputs": {
            "closure_path": "native/dependencies/vcpkg-metadata-closure.candidate.json",
            "closure_sha256": sha256_file(args.closure),
            "registry_commit": "56bb2411609227288b70117ead2c47585ba07713",
            "license_review_path": "native/dependencies/third-party-license-review.candidate.json",
            "license_review_sha256": sha256_file(args.license_review),
        },
        "counts": {
            "ports": len(ports),
            "product_source_archives": len(source_assets),
            "metadata_only_host_ports": sum(
                port["source_asset_filename"] is None for port in ports
            ),
            "windows_build_tool_packages": len(build_tool_assets),
        },
        "ports": ports,
        "product_source_assets": sorted(source_assets, key=lambda asset: asset["port"]),
        "build_tool_assets": build_tool_assets,
        "license_policy": license_review["policy"],
        "limitations": [
            "The mirror paths are planned and empty until explicit DG-0 approval.",
            "Host-provided CMake, Ninja, compiler, SDK, pkg-config, and NASM identities must be frozen during the approved build.",
            "Actual package ABIs, linked-file license closure, NOTICE set, and binary cache hashes are unavailable before the approved build.",
            "Build-only MSYS packages are retained for offline reproducibility but are outside the shipped product SBOM.",
        ],
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", encoding="utf-8", newline="\n") as stream:
        stream.write(json.dumps(output, indent=2, ensure_ascii=False) + "\n")
    print(
        "[gdgs-edition] Offline asset candidate PASS "
        f"({len(ports)} ports, {len(source_assets)} sources, "
        f"{len(build_tool_assets)} Windows build-tool packages)"
    )
    print(f"[gdgs-edition] Output: {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
