#!/usr/bin/env python3
"""Resolve a pinned vcpkg snapshot without downloading or building packages.

This is a DG-0 review helper, not a replacement for vcpkg. It resolves the
manifest/default-feature/platform graph from immutable port metadata so the
candidate can be reviewed before product targets fetch, compile, or link it.
The resulting graph must later be reconciled with the approved vcpkg build.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
from collections import deque
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any


TOKEN_PATTERN = re.compile(r"[A-Za-z0-9_-]+|[!&|()]")
VERSION_FIELDS = ("version", "version-semver", "version-date", "version-string")


class PlatformExpression:
    def __init__(self, expression: str | None, environment: set[str]) -> None:
        self.expression = expression or ""
        self.environment = environment
        self.tokens = TOKEN_PATTERN.findall(self.expression)
        self.position = 0

    def evaluate(self) -> bool:
        if not self.expression:
            return True
        value = self._parse_or()
        if self.position != len(self.tokens):
            raise ValueError(
                f"Unsupported platform expression tail in {self.expression!r}: "
                f"{self.tokens[self.position:]}"
            )
        return value

    def _parse_or(self) -> bool:
        value = self._parse_and()
        while self._peek("|"):
            self.position += 1
            right = self._parse_and()
            value = value or right
        return value

    def _parse_and(self) -> bool:
        value = self._parse_unary()
        while self._peek("&"):
            self.position += 1
            right = self._parse_unary()
            value = value and right
        return value

    def _parse_unary(self) -> bool:
        if self._peek("!"):
            self.position += 1
            return not self._parse_unary()
        if self._peek("("):
            self.position += 1
            value = self._parse_or()
            self._require(")")
            return value
        if self.position >= len(self.tokens):
            raise ValueError(f"Unexpected end of platform expression {self.expression!r}")
        identifier = self.tokens[self.position]
        self.position += 1
        return identifier in self.environment

    def _peek(self, token: str) -> bool:
        return self.position < len(self.tokens) and self.tokens[self.position] == token

    def _require(self, token: str) -> None:
        if not self._peek(token):
            raise ValueError(f"Expected {token!r} in platform expression {self.expression!r}")
        self.position += 1


def platform_matches(expression: str | None, environment: set[str]) -> bool:
    return PlatformExpression(expression, environment).evaluate()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def version_of(manifest: dict[str, Any]) -> str:
    for field_name in VERSION_FIELDS:
        if field_name in manifest:
            return str(manifest[field_name])
    raise ValueError(f"Port {manifest.get('name', '<unknown>')} has no supported version field")


def enabled_feature_names(raw_features: list[Any], environment: set[str]) -> set[str]:
    enabled: set[str] = set()
    for raw_feature in raw_features:
        if isinstance(raw_feature, str):
            enabled.add(raw_feature)
        elif platform_matches(raw_feature.get("platform"), environment):
            enabled.add(str(raw_feature["name"]))
    return enabled


@dataclass
class DependencyRequest:
    name: str
    defaults: bool
    features: set[str]
    host: bool
    enabled: bool


def parse_dependency(raw_dependency: Any, environment: set[str]) -> DependencyRequest:
    if isinstance(raw_dependency, str):
        return DependencyRequest(raw_dependency, True, set(), False, True)
    return DependencyRequest(
        name=str(raw_dependency["name"]),
        defaults=bool(raw_dependency.get("default-features", True)),
        features=enabled_feature_names(raw_dependency.get("features", []), environment),
        host=bool(raw_dependency.get("host", False)),
        enabled=platform_matches(raw_dependency.get("platform"), environment),
    )


@dataclass
class PortState:
    name: str
    context: str
    defaults: bool = False
    requested_features: set[str] = field(default_factory=set)
    origins: set[str] = field(default_factory=set)
    active_features: set[str] = field(default_factory=set)
    metadata: dict[str, Any] = field(default_factory=dict)


class SnapshotResolver:
    def __init__(self, registry_ports: Path, overlay_ports: Path) -> None:
        self.registry_ports = registry_ports
        self.overlay_ports = overlay_ports

    def _port_directory(self, name: str) -> tuple[Path, str]:
        overlay_directory = self.overlay_ports / name
        if (overlay_directory / "vcpkg.json").is_file():
            return overlay_directory, "overlay"
        baseline_directory = self.registry_ports / name
        if not (baseline_directory / "vcpkg.json").is_file():
            raise FileNotFoundError(f"Port metadata not found for {name!r}")
        return baseline_directory, "baseline"

    def _load_port(self, name: str) -> tuple[dict[str, Any], dict[str, Any]]:
        port_directory, source = self._port_directory(name)
        manifest_path = port_directory / "vcpkg.json"
        portfile_path = port_directory / "portfile.cmake"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        provenance = {
            "source": source,
            "manifest_sha256": sha256_file(manifest_path),
            "portfile_sha256": sha256_file(portfile_path) if portfile_path.is_file() else None,
        }
        return manifest, provenance

    def resolve(
        self,
        root_manifest: dict[str, Any],
        target_environment: set[str],
        host_environment: set[str],
    ) -> dict[str, Any]:
        states: dict[tuple[str, str], PortState] = {}
        queue: deque[tuple[str, str]] = deque()
        processed: dict[tuple[str, str], tuple[bool, tuple[str, ...]]] = {}

        def request(
            name: str,
            context: str,
            defaults: bool,
            features: set[str],
            origin: str,
        ) -> None:
            key = (name, context)
            state = states.setdefault(key, PortState(name=name, context=context))
            before = (state.defaults, tuple(sorted(state.requested_features)))
            state.defaults = state.defaults or defaults
            state.requested_features.update(features)
            state.origins.add(origin)
            after = (state.defaults, tuple(sorted(state.requested_features)))
            if before != after:
                queue.append(key)

        for raw_dependency in root_manifest["dependencies"]:
            dependency = parse_dependency(raw_dependency, target_environment)
            if dependency.enabled:
                request(
                    dependency.name,
                    "target",
                    dependency.defaults,
                    dependency.features,
                    "root",
                )

        while queue:
            key = queue.popleft()
            state = states[key]
            signature = (state.defaults, tuple(sorted(state.requested_features)))
            if processed.get(key) == signature:
                continue
            processed[key] = signature

            environment = target_environment if state.context == "target" else host_environment
            port_manifest, provenance = self._load_port(state.name)
            active_features = set(state.requested_features)
            if state.defaults:
                active_features.update(
                    enabled_feature_names(port_manifest.get("default-features", []), environment)
                )
            state.active_features = active_features
            state.metadata = {
                "version": version_of(port_manifest),
                "port_version": int(port_manifest.get("port-version", 0)),
                "license": port_manifest.get("license"),
                "supported": platform_matches(port_manifest.get("supports"), environment),
                **provenance,
            }

            dependency_groups: list[tuple[str, list[Any]]] = [
                ("core", port_manifest.get("dependencies", []))
            ]
            for feature_name in sorted(active_features):
                feature = port_manifest.get("features", {}).get(feature_name)
                if feature is None:
                    raise ValueError(f"Unknown feature {state.name}:{feature_name}")
                if not platform_matches(feature.get("supports"), environment):
                    raise ValueError(
                        f"Unsupported requested feature {state.name}:{feature_name} for "
                        f"{sorted(environment)}"
                    )
                dependency_groups.append(
                    (feature_name, feature.get("dependencies", []))
                )

            for feature_name, raw_dependencies in dependency_groups:
                for raw_dependency in raw_dependencies:
                    dependency = parse_dependency(raw_dependency, environment)
                    if not dependency.enabled:
                        continue
                    dependency_context = "host" if dependency.host else state.context
                    request(
                        dependency.name,
                        dependency_context,
                        dependency.defaults,
                        dependency.features,
                        f"{state.name}:{feature_name}",
                    )

        ports: list[dict[str, Any]] = []
        for key in sorted(states):
            state = states[key]
            ports.append(
                {
                    "name": state.name,
                    "context": state.context,
                    **state.metadata,
                    "features": sorted(state.active_features),
                    "origins": sorted(state.origins),
                    "package_abi": None,
                }
            )

        return {
            "port_count": len(ports),
            "target_port_count": sum(port["context"] == "target" for port in ports),
            "host_port_count": sum(port["context"] == "host" for port in ports),
            "ports": ports,
        }


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--registry-root", type=Path, required=True)
    parser.add_argument("--registry-archive", type=Path, required=True)
    parser.add_argument("--overlay-ports", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    root_manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    resolver = SnapshotResolver(args.registry_root / "ports", args.overlay_ports)

    targets = {
        "windows_x86_64_static": resolver.resolve(
            root_manifest,
            {"windows", "x64", "native", "static"},
            {"windows", "x64", "native", "static"},
        ),
        "linux_x86_64_static": resolver.resolve(
            root_manifest,
            {"linux", "x64", "native", "static"},
            {"linux", "x64", "native", "static"},
        ),
    }

    expected_features = {
        "windows_x86_64_static": {
            "blend2d": ["jit"],
            "cpp-httplib": ["brotli"],
            "curl": ["non-http", "ssl", "sspi"],
            "spdlog": ["fmt", "tz-offset"],
        },
        "linux_x86_64_static": {
            "blend2d": ["jit"],
            "cpp-httplib": ["brotli"],
            "curl": ["non-http", "openssl", "ssl"],
            "spdlog": ["fmt", "tz-offset"],
        },
    }
    for target_name, closure in targets.items():
        if closure["port_count"] != 36:
            raise ValueError(f"Unexpected {target_name} closure size: {closure['port_count']}")
        if closure["target_port_count"] != 33 or closure["host_port_count"] != 3:
            raise ValueError(f"Unexpected {target_name} target/host split")
        ports_by_name = {
            port["name"]: port for port in closure["ports"] if port["context"] == "target"
        }
        if ports_by_name["ktx"]["source"] != "overlay":
            raise ValueError(f"{target_name} did not select the Cesium KTX overlay")
        for port_name, features in expected_features[target_name].items():
            if ports_by_name[port_name]["features"] != features:
                raise ValueError(
                    f"Unexpected {target_name} features for {port_name}: "
                    f"{ports_by_name[port_name]['features']}"
                )
        if any(not port["supported"] for port in closure["ports"]):
            raise ValueError(f"{target_name} contains an unsupported port")

    archive_size = args.registry_archive.stat().st_size
    output = {
        "schema_version": "gdgs-vcpkg-metadata-closure-v1",
        "status": "candidate_metadata_only",
        "production_approved": False,
        "package_abis_available": False,
        "inputs": {
            "manifest_sha256": sha256_file(args.manifest),
            "registry_commit": "56bb2411609227288b70117ead2c47585ba07713",
            "registry_archive_bytes": archive_size,
            "registry_archive_sha256": sha256_file(args.registry_archive),
            "overlay_ktx_manifest_sha256": sha256_file(
                args.overlay_ports / "ktx" / "vcpkg.json"
            ),
            "overlay_ktx_portfile_sha256": sha256_file(
                args.overlay_ports / "ktx" / "portfile.cmake"
            ),
        },
        "targets": targets,
        "license_review_required": [
            {
                "name": "ktx",
                "reason": "The Cesium overlay declares license=null and installs an upstream license bundle.",
            },
            {
                "name": "libmorton",
                "reason": "The pinned baseline port has no SPDX license expression.",
            },
        ],
        "limitations": [
            "This statically resolves immutable vcpkg metadata; it does not compute vcpkg package ABIs.",
            "Every port source archive and license file still needs an approved offline asset mirror.",
            "The approved build output must be reconciled against this graph before DG-2B can pass.",
        ],
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", encoding="utf-8", newline="\n") as stream:
        stream.write(json.dumps(output, indent=2, ensure_ascii=False) + "\n")
    print(
        "[gdgs-edition] vcpkg metadata closure PASS "
        "(36 ports per target; 33 target + 3 host)"
    )
    print(f"[gdgs-edition] Output: {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
