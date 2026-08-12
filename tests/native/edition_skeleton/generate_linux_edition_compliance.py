#!/usr/bin/env python3
"""Generate preliminary Linux SBOM/NOTICE evidence from measured link closure."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import shutil
import subprocess
import sys
from collections import defaultdict
from typing import Any


EDITIONS = ("gaussian", "3d_tiles", "complete")
ROWS = {
    "editor": "linux_x86_64_editor_release",
    "template_debug": "linux_x86_64_template_debug",
    "template_release": "linux_x86_64_template_release",
}
TRIPLET = "x64-linux"


class ComplianceError(RuntimeError):
    pass


def load_json(path: pathlib.Path) -> dict[str, Any]:
    with path.open("r", encoding="utf-8") as stream:
        value = json.load(stream)
    if not isinstance(value, dict):
        raise ComplianceError(f"expected JSON object: {path}")
    return value


def write_json(path: pathlib.Path, payload: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
        newline="\n",
    )


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def copy_file(source: pathlib.Path, destination: pathlib.Path) -> dict[str, Any]:
    if not source.is_file():
        raise ComplianceError(f"license evidence is missing: {source}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, destination)
    return {
        "path": destination.as_posix(),
        "bytes": destination.stat().st_size,
        "sha256": sha256(destination),
    }


def parse_build_roots(values: list[str]) -> dict[str, pathlib.Path]:
    roots = {}
    for value in values:
        if "=" not in value:
            raise ComplianceError("--build-root must use target=path")
        target, raw_path = value.split("=", 1)
        if target not in ROWS or target in roots:
            raise ComplianceError(f"invalid or duplicate build target: {target}")
        root = pathlib.Path(raw_path).resolve()
        if not root.is_dir():
            raise ComplianceError(f"build root is missing: {root}")
        roots[target] = root
    if set(roots) != set(ROWS):
        raise ComplianceError("build roots must cover editor/debug/release")
    return roots


def build_directory(root: pathlib.Path, target: str, edition: str) -> pathlib.Path:
    result = root / f"build-{target}-{edition}"
    if not result.is_dir():
        raise ComplianceError(f"build directory is missing: {result}")
    return result


def parse_installed_owners(
    installed_root: pathlib.Path,
) -> tuple[dict[str, set[str]], dict[str, set[str]]]:
    info = installed_root / "vcpkg/info"
    if not info.is_dir():
        raise ComplianceError(f"vcpkg info directory is missing: {info}")
    file_owners: dict[str, set[str]] = defaultdict(set)
    library_owners: dict[str, set[str]] = defaultdict(set)
    for path in sorted(info.glob(f"*_{TRIPLET}.list")):
        package = path.name.split("_", 1)[0]
        for raw_line in path.read_text(
            encoding="utf-8", errors="replace"
        ).splitlines():
            normalized = raw_line.strip().replace("\\", "/").lower()
            if not normalized:
                continue
            file_owners[normalized].add(package)
            if normalized.endswith(".a"):
                library_owners[normalized.rsplit("/", 1)[-1]].add(package)
    return file_owners, library_owners


def run_ninja(build: pathlib.Path, tool: str, arguments: list[str]) -> str:
    completed = subprocess.run(
        ["ninja", "-C", str(build), "-t", tool, *arguments],
        capture_output=True,
        text=True,
        errors="replace",
    )
    if completed.returncode != 0:
        raise ComplianceError(
            f"ninja -t {tool} failed in {build}:\n"
            f"{completed.stdout}\n{completed.stderr}"
        )
    return completed.stdout


def measure_compiled_headers(
    build: pathlib.Path,
    target: str,
    file_owners: dict[str, set[str]],
) -> tuple[set[str], int, int]:
    inputs = run_ninja(build, "inputs", [target])
    objects = sorted(
        {
            line.strip()
            for line in inputs.splitlines()
            if line.strip().endswith(".o")
        }
    )
    if not objects:
        raise ComplianceError(f"no reachable objects found for {target}")
    ports: set[str] = set()
    header_count = 0
    for start in range(0, len(objects), 128):
        dependencies = run_ninja(build, "deps", objects[start : start + 128])
        for line in dependencies.splitlines():
            match = re.search(
                rf"(?i)(?:^|[/\\])({TRIPLET}[/\\]include[/\\].+?)\s*$",
                line,
            )
            if not match:
                continue
            header = match.group(1).replace("\\", "/").lower()
            owners = file_owners.get(header, set())
            if not owners:
                raise ComplianceError(f"unmapped installed header: {header}")
            ports.update(owners)
            header_count += 1
    return ports, len(objects), header_count


def measure_linked_ports(
    build: pathlib.Path,
    target: str,
    library_owners: dict[str, set[str]],
) -> tuple[set[str], list[dict[str, str]]]:
    build_ninja = (build / "build.ninja").read_text(
        encoding="utf-8", errors="replace"
    )
    line = next(
        (
            candidate
            for candidate in build_ninja.splitlines()
            if candidate.startswith(f"build {target}:")
        ),
        None,
    )
    if line is None:
        raise ComplianceError(f"final link target is absent: {target}")
    ports: set[str] = set()
    libraries = []
    for token in line.split():
        normalized = token.replace("\\", "/")
        if f"/{TRIPLET}/lib/" not in normalized or not normalized.endswith(".a"):
            continue
        basename = normalized.rsplit("/", 1)[-1].lower()
        owners = library_owners.get(basename, set())
        if len(owners) != 1:
            raise ComplianceError(
                f"static library owner is missing or ambiguous: {basename} "
                f"{sorted(owners)}"
            )
        owner = next(iter(owners))
        ports.add(owner)
        libraries.append({"library": basename, "port": owner})
    if not ports:
        raise ComplianceError(f"no vcpkg static libraries found for {target}")
    return ports, sorted(
        {tuple(record.items()) for record in libraries}
    )


def spdx_package(
    name: str,
    version: str,
    license_expression: str,
    comment: str,
) -> dict[str, Any]:
    identifier = "SPDXRef-" + re.sub(r"[^A-Za-z0-9.-]", "-", name)
    return {
        "SPDXID": identifier,
        "name": name,
        "versionInfo": version,
        "downloadLocation": "NOASSERTION",
        "filesAnalyzed": False,
        "licenseConcluded": "NOASSERTION",
        "licenseDeclared": license_expression,
        "copyrightText": "NOASSERTION",
        "comment": comment,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-root", action="append", required=True)
    parser.add_argument("--installed-root", type=pathlib.Path, required=True)
    parser.add_argument("--dependency-audit", type=pathlib.Path, required=True)
    parser.add_argument("--artifact-audit", type=pathlib.Path, required=True)
    parser.add_argument("--package-root", type=pathlib.Path, required=True)
    parser.add_argument("--windows-compliance", type=pathlib.Path, required=True)
    parser.add_argument("--output-root", type=pathlib.Path, required=True)
    parser.add_argument(
        "--gcc-copyright",
        type=pathlib.Path,
        default=pathlib.Path("/usr/share/doc/gcc-13-base/copyright"),
    )
    parser.add_argument(
        "--gpl-3",
        type=pathlib.Path,
        default=pathlib.Path("/usr/share/common-licenses/GPL-3"),
    )
    arguments = parser.parse_args()

    roots = parse_build_roots(arguments.build_root)
    installed_root = arguments.installed_root.resolve()
    dependency_audit = load_json(arguments.dependency_audit.resolve())
    artifact_audit = load_json(arguments.artifact_audit.resolve())
    windows_root = arguments.windows_compliance.resolve()
    windows_summary = load_json(windows_root / "summary.json")
    package_root = arguments.package_root.resolve()
    output_root = arguments.output_root.resolve()

    if (
        dependency_audit.get("result") != "PASS"
        or dependency_audit.get("clean_rebuild_abi_parity") is not True
        or dependency_audit["primary"].get("ktx_etc_unpack") != "OFF"
        or dependency_audit["primary"].get("patchelf_in_product_root") is not False
    ):
        raise ComplianceError("Linux dependency closure is not accepted")
    if artifact_audit.get("result") != "PASS":
        raise ComplianceError("Linux artifact/package audit is not accepted")
    if windows_summary.get("result") != "PASS":
        raise ComplianceError("approved source-license baseline is not accepted")
    if not package_root.is_dir():
        raise ComplianceError(f"package root is missing: {package_root}")

    packages = {
        package["name"]: package
        for package in dependency_audit["primary"]["packages"]
        if package["context"] == "target"
    }
    file_owners, library_owners = parse_installed_owners(installed_root)
    windows_rows = windows_summary["rows"]
    windows_actual = {
        (record["godot_cpp_target"], record["edition"]): set(
            record["actual_target_ports"]
        )
        for record in windows_rows
    }
    measurements = []
    edition_ports: dict[str, set[str]] = defaultdict(set)
    for target, row_id in ROWS.items():
        for edition in EDITIONS:
            build = build_directory(roots[target], target, edition)
            binary = f"gdspatial_{edition}.so"
            header_ports, object_count, header_count = measure_compiled_headers(
                build, binary, file_owners
            )
            linked_ports, libraries = measure_linked_ports(
                build, binary, library_owners
            )
            actual_ports = header_ports | linked_ports
            if actual_ports != windows_actual[(target, edition)]:
                raise ComplianceError(
                    f"Linux/Windows source closure differs for {target}/{edition}: "
                    f"linux={sorted(actual_ports)} "
                    f"windows={sorted(windows_actual[(target, edition)])}"
                )
            missing = actual_ports - set(packages)
            if missing:
                raise ComplianceError(
                    f"unapproved/missing Linux packages: {sorted(missing)}"
                )
            edition_ports[edition].update(actual_ports)
            measurements.append(
                {
                    "row": row_id,
                    "godot_cpp_target": target,
                    "edition": edition,
                    "reachable_object_count": object_count,
                    "compiled_header_reference_count": header_count,
                    "compiled_header_ports": sorted(header_ports),
                    "linked_ports": sorted(linked_ports),
                    "actual_target_ports": sorted(actual_ports),
                    "linked_port_libraries": [
                        dict(record) for record in libraries
                    ],
                    "result": "PASS",
                }
            )

    artifact_toolchain = artifact_audit.get("static_toolchain_runtime", {})
    if set(artifact_toolchain) != {"libstdc++", "libgcc"}:
        raise ComplianceError("static GCC runtime evidence is incomplete")

    output_records = {}
    for edition in EDITIONS:
        windows_manifest_path = windows_root / edition / "license-manifest.json"
        windows_manifest = load_json(windows_manifest_path)
        source_components = {
            component["name"]: component
            for component in windows_manifest["components"]
        }
        edition_output = output_root / edition
        if edition_output.exists():
            shutil.rmtree(edition_output)
        license_root = edition_output / "licenses"
        shutil.copytree(windows_root / edition / "licenses", license_root)

        components = []
        for direct in ("godot-cpp", "cesium-native"):
            component = dict(source_components[direct])
            component["license_provenance"] = (
                "exact DG-0 source archive; source-license set is platform neutral"
            )
            components.append(component)
        for name in sorted(edition_ports[edition]):
            installed = packages[name]
            source = source_components[name]
            component = {
                "name": name,
                "version": installed["version"],
                "port_version": installed["port_version"],
                "triplet": TRIPLET,
                "abi": installed["abi"],
                "license": source["license"],
                "features": installed["features"],
                "license_files": source["license_files"],
                "license_provenance": (
                    "exact DG-0 source version; copied approved source-license "
                    "set shared with the Windows closure"
                ),
                "closure_reason": {
                    "compiled_headers": any(
                        name in record["compiled_header_ports"]
                        for record in measurements
                        if record["edition"] == edition
                    ),
                    "static_link": any(
                        name in record["linked_ports"]
                        for record in measurements
                        if record["edition"] == edition
                    ),
                },
            }
            components.append(component)

        toolchain_license_files = [
            copy_file(
                arguments.gcc_copyright.resolve(),
                license_root / "gcc-runtime/copyright",
            ),
            copy_file(
                arguments.gpl_3.resolve(),
                license_root / "gcc-runtime/GPL-3",
            ),
        ]
        for license_record in toolchain_license_files:
            license_record["path"] = pathlib.Path(
                license_record["path"]
            ).relative_to(edition_output).as_posix()
        for runtime_name in ("libstdc++", "libgcc"):
            runtime = artifact_toolchain[runtime_name]
            components.append(
                {
                    "name": runtime_name,
                    "version": runtime["system_package_version"],
                    "license": runtime["license"],
                    "system_runtime": {
                        "package": runtime["system_package"],
                        "bytes": runtime["bytes"],
                        "sha256": runtime["sha256"],
                    },
                    "license_files": toolchain_license_files,
                    "closure_reason": "statically_linked_toolchain_runtime",
                }
            )

        manifest = {
            "schema_version": "gdspatial-preliminary-license-manifest-v1",
            "edition": edition,
            "status": "preliminary",
            "scope": "actual_linux_compiled_header_and_static_link_closure",
            "triplet": TRIPLET,
            "required_rows": list(ROWS.values()),
            "components": components,
            "excluded_build_host_tools": [
                {
                    "name": "patchelf",
                    "reason": "DG-0-approved build-host-only asset; not shipped",
                }
            ],
        }
        manifest_path = edition_output / "license-manifest.json"
        write_json(manifest_path, manifest)

        notice_lines = [
            f"GDSpatial {edition} Edition - Preliminary Linux Notices",
            "",
            "This evidence is generated from the measured Linux compile/link "
            "closure. It is not a final signed release notice.",
            "",
        ]
        for component in components:
            notice_lines.append(
                f"- {component['name']} {component['version']}: "
                f"{component['license']}"
            )
        notice_lines.extend(
            [
                "",
                "Exact license texts are retained under licenses/.",
                "patchelf is build-host-only and is not part of this product closure.",
                "",
            ]
        )
        notice_path = edition_output / "THIRD_PARTY_NOTICES.txt"
        notice_path.write_text(
            "\n".join(notice_lines), encoding="utf-8", newline="\n"
        )

        spdx_packages = [
            spdx_package(
                component["name"],
                str(component["version"]),
                component["license"],
                "Measured Linux static/compiled-header closure.",
            )
            for component in components
        ]
        document_id = "SPDXRef-DOCUMENT"
        spdx = {
            "spdxVersion": "SPDX-2.3",
            "dataLicense": "CC0-1.0",
            "SPDXID": document_id,
            "name": f"gdspatial-{edition}-linux-preliminary",
            "documentNamespace": (
                "https://gdspatial.invalid/spdx/preliminary/linux/" + edition
            ),
            "creationInfo": {
                "created": "2026-07-23T00:00:00Z",
                "creators": ["Tool: generate_linux_edition_compliance.py"],
            },
            "packages": spdx_packages,
            "relationships": [
                {
                    "spdxElementId": document_id,
                    "relationshipType": "DESCRIBES",
                    "relatedSpdxElement": package["SPDXID"],
                }
                for package in spdx_packages
            ],
        }
        spdx_path = edition_output / "sbom.spdx.json"
        write_json(spdx_path, spdx)
        output_records[edition] = {
            "actual_target_ports": sorted(edition_ports[edition]),
            "component_count": len(components),
            "license_manifest": {
                "path": manifest_path.relative_to(output_root).as_posix(),
                "bytes": manifest_path.stat().st_size,
                "sha256": sha256(manifest_path),
            },
            "notice": {
                "path": notice_path.relative_to(output_root).as_posix(),
                "bytes": notice_path.stat().st_size,
                "sha256": sha256(notice_path),
            },
            "spdx": {
                "path": spdx_path.relative_to(output_root).as_posix(),
                "bytes": spdx_path.stat().st_size,
                "sha256": sha256(spdx_path),
            },
        }

    summary = {
        "schema_version": "gdspatial-linux-edition-compliance-v1",
        "result": "PASS",
        "status": "preliminary",
        "scope": "linux_required_rows",
        "triplet": TRIPLET,
        "dg0_reconciliation": {
            "unapproved_inputs": [],
            "closure_drift": False,
            "clean_rebuild_abi_parity": True,
            "ktx_etc_unpack": False,
            "restricted_etc_decoder_compiled": False,
            "patchelf_shipped": False,
        },
        "rows": measurements,
        "editions": output_records,
        "artifact_audit_sha256": sha256(arguments.artifact_audit.resolve()),
        "dependency_audit_sha256": sha256(arguments.dependency_audit.resolve()),
        "limitations": [
            "This is preliminary measured closure evidence, not a signed release SBOM.",
            "Final Edition identity and installer/signing work remain separate gates.",
            "glibc and the ELF loader are dynamic system dependencies and are not shipped.",
        ],
    }
    summary_path = output_root / "summary.json"
    write_json(summary_path, summary)
    print(
        "[gdspatial-linux-compliance] PASS "
        f"({len(measurements)} row/Edition closures)"
    )
    print(f"[gdspatial-linux-compliance] Summary: {summary_path}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ComplianceError, OSError, KeyError) as error:
        print(f"[gdspatial-linux-compliance] FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
