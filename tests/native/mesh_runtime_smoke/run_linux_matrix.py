"""Run the approved Mesh GLB/B3DM runtime matrix on Linux/WSLg."""

from __future__ import annotations

import argparse
import hashlib
import http.server
import json
import os
import pathlib
import platform
import re
import shutil
import socket
import ssl
import struct
import subprocess
import threading
import time
import urllib.parse
import zlib


PROFILE_SHA256 = "7b1a6792404be735136fdeefb4f8e7ea20ebba82262847f0e5a3645859b7f405"
MANIFEST_SHA256 = "9df3c418c2747329f4a30a785edbfdde4c65a96d3845f01ab8da5280191e482b"
RUNTIME_JSON = re.compile(r"^\[gdspatial-mesh-runtime\] JSON (\{.*\})\s*$", re.M)
FATAL_DIAGNOSTIC = re.compile(r"(?:SCRIPT ERROR|ERROR:|VUID-)", re.M)
RENDERING_DEVICE = re.compile(
    r"^Vulkan (?P<api>[0-9.]+) - (?P<method>.+?) - "
    r"Using Device #(?P<index>[0-9]+): (?P<vendor>.+?) - "
    r"(?P<name>.+?)\s*$",
    re.M,
)


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def write_json(path: pathlib.Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        json.dumps(value, indent=2, sort_keys=False) + "\n",
        encoding="utf-8",
        newline="\n",
    )


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    fixture_root: pathlib.Path

    def do_GET(self) -> None:  # noqa: N802 - stdlib handler API
        parsed = urllib.parse.urlsplit(self.path)
        if not parsed.path.startswith("/selection/"):
            self.send_error(404)
            return
        relative = urllib.parse.unquote(parsed.path[len("/selection/") :])
        candidate = (self.fixture_root / relative).resolve()
        try:
            candidate.relative_to(self.fixture_root)
        except ValueError:
            self.send_error(403)
            return
        if not candidate.is_file():
            self.send_error(404)
            return
        suffix = candidate.suffix.lower()
        content_type = {
            ".json": "application/json",
            ".glb": "model/gltf-binary",
            ".b3dm": "application/octet-stream",
            ".png": "image/png",
        }.get(suffix, "application/octet-stream")
        payload = candidate.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, _format: str, *_args: object) -> None:
        return


def create_https_server(
    run_root: pathlib.Path, fixture_root: pathlib.Path
) -> tuple[http.server.ThreadingHTTPServer, threading.Thread, str, pathlib.Path]:
    certificate = run_root / "loopback-ca.pem"
    private_key = run_root / "loopback-ca.key"
    openssl_config = run_root / "openssl.cnf"
    openssl_config.write_text(
        """[req]
distinguished_name=dn
x509_extensions=v3
prompt=no
[dn]
CN=127.0.0.1
[v3]
subjectAltName=IP:127.0.0.1,DNS:localhost
basicConstraints=critical,CA:TRUE
keyUsage=critical,digitalSignature,keyCertSign
extendedKeyUsage=serverAuth
""",
        encoding="utf-8",
        newline="\n",
    )
    subprocess.run(
        [
            "openssl",
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-days",
            "1",
            "-keyout",
            str(private_key),
            "-out",
            str(certificate),
            "-config",
            str(openssl_config),
            "-extensions",
            "v3",
        ],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    handler = type(
        "BoundFixtureHandler",
        (FixtureHandler,),
        {"fixture_root": fixture_root.resolve()},
    )
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, private_key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host, port = server.server_address
    return server, thread, f"https://{host}:{port}", certificate


def paeth(left: int, up: int, upper_left: int) -> int:
    estimate = left + up - upper_left
    left_distance = abs(estimate - left)
    up_distance = abs(estimate - up)
    upper_left_distance = abs(estimate - upper_left)
    if left_distance <= up_distance and left_distance <= upper_left_distance:
        return left
    if up_distance <= upper_left_distance:
        return up
    return upper_left


def decode_png(path: pathlib.Path) -> tuple[int, int, list[tuple[int, int, int, int]]]:
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise RuntimeError(f"not a PNG: {path}")
    offset = 8
    width = height = color_type = bit_depth = -1
    compressed = bytearray()
    while offset < len(data):
        length = struct.unpack_from(">I", data, offset)[0]
        chunk_type = data[offset + 4 : offset + 8]
        chunk = data[offset + 8 : offset + 8 + length]
        offset += 12 + length
        if chunk_type == b"IHDR":
            width, height, bit_depth, color_type, compression, filtering, interlace = (
                struct.unpack(">IIBBBBB", chunk)
            )
            if (
                bit_depth != 8
                or color_type not in (2, 6)
                or compression != 0
                or filtering != 0
                or interlace != 0
            ):
                raise RuntimeError(f"unsupported PNG encoding: {path}")
        elif chunk_type == b"IDAT":
            compressed.extend(chunk)
        elif chunk_type == b"IEND":
            break
    channels = 4 if color_type == 6 else 3
    stride = width * channels
    raw = zlib.decompress(bytes(compressed))
    expected = height * (stride + 1)
    if len(raw) != expected:
        raise RuntimeError(f"unexpected PNG payload size: {path}")
    rows: list[bytes] = []
    cursor = 0
    prior = bytes(stride)
    for _row in range(height):
        filter_type = raw[cursor]
        cursor += 1
        scanline = bytearray(raw[cursor : cursor + stride])
        cursor += stride
        for index in range(stride):
            left = scanline[index - channels] if index >= channels else 0
            up = prior[index]
            upper_left = prior[index - channels] if index >= channels else 0
            if filter_type == 1:
                scanline[index] = (scanline[index] + left) & 0xFF
            elif filter_type == 2:
                scanline[index] = (scanline[index] + up) & 0xFF
            elif filter_type == 3:
                scanline[index] = (scanline[index] + ((left + up) // 2)) & 0xFF
            elif filter_type == 4:
                scanline[index] = (
                    scanline[index] + paeth(left, up, upper_left)
                ) & 0xFF
            elif filter_type != 0:
                raise RuntimeError(f"unsupported PNG filter: {filter_type}")
        prior = bytes(scanline)
        rows.append(prior)
    pixels: list[tuple[int, int, int, int]] = []
    for row in rows:
        for index in range(0, len(row), channels):
            if channels == 4:
                pixels.append(tuple(row[index : index + 4]))  # type: ignore[arg-type]
            else:
                pixels.append((*row[index : index + 3], 255))
    return width, height, pixels


def compare_png(reference: pathlib.Path, actual: pathlib.Path) -> dict[str, object]:
    left_width, left_height, left = decode_png(reference)
    right_width, right_height, right = decode_png(actual)
    if (left_width, left_height) != (right_width, right_height):
        return {"result": "FAIL", "reason": "dimensions"}
    failed = 0
    max_delta = 0.0
    for first, second in zip(left, right):
        pixel_failed = False
        for left_channel, right_channel in zip(first, second):
            delta = abs((left_channel / 255.0) ** 2.2 - (right_channel / 255.0) ** 2.2)
            max_delta = max(max_delta, delta)
            pixel_failed = pixel_failed or delta > 2.0 / 255.0
        failed += int(pixel_failed)
    ratio = failed / len(left) if left else 1.0
    return {
        "result": "PASS" if ratio <= 0.002 else "FAIL",
        "width": left_width,
        "height": left_height,
        "failed_pixels": failed,
        "failed_pixel_ratio": ratio,
        "max_linear_channel_delta": max_delta,
        "tolerance_max_channel_delta": 2.0 / 255.0,
        "tolerance_max_failing_pixel_ratio": 0.002,
    }


def foreground(path: pathlib.Path) -> dict[str, object]:
    width, height, pixels = decode_png(path)
    background = pixels[0]
    count = 0
    min_x, min_y, max_x, max_y = width, height, -1, -1
    foreground_rgb_sum = [0, 0, 0]
    for offset, pixel in enumerate(pixels):
        if max(abs(pixel[index] - background[index]) for index in range(3)) <= 2:
            continue
        x, y = offset % width, offset // width
        count += 1
        min_x, min_y = min(min_x, x), min(min_y, y)
        max_x, max_y = max(max_x, x), max(max_y, y)
        for channel in range(3):
            foreground_rgb_sum[channel] += pixel[channel]
    return {
        "foreground_pixels": count,
        "min_x": min_x,
        "min_y": min_y,
        "max_x": max_x,
        "max_y": max_y,
        "background_rgba": list(background),
        "foreground_rgb_sum": foreground_rgb_sum,
    }


def compare_foreground_golden(
    path: pathlib.Path, expected: dict[str, object]
) -> dict[str, object]:
    actual = foreground(path)
    pixel_delta = abs(
        int(actual["foreground_pixels"]) - int(expected["foreground_pixels"])
    )
    bound_delta = max(
        abs(int(actual[key]) - int(expected[key]))
        for key in ("min_x", "min_y", "max_x", "max_y")
    )
    actual_background = actual["background_rgba"]
    expected_background = expected["background_rgba"]
    if not isinstance(actual_background, list) or not isinstance(
        expected_background, list
    ):
        raise RuntimeError("rendered golden background signature is malformed")
    background_delta = max(
        abs(int(left) - int(right))
        for left, right in zip(actual_background, expected_background)
    )
    foreground_rgb_sum_delta = max(
        abs(int(left) - int(right))
        for left, right in zip(
            actual["foreground_rgb_sum"], expected["foreground_rgb_sum"]
        )
    )
    passed = (
        pixel_delta <= int(expected["max_foreground_pixel_delta"])
        and bound_delta <= int(expected["max_bound_delta"])
        and background_delta <= int(expected["max_background_channel_delta"])
        and foreground_rgb_sum_delta
        <= int(expected["max_foreground_rgb_sum_delta"])
    )
    return {
        "result": "PASS" if passed else "FAIL",
        **actual,
        "expected_foreground_pixels": int(expected["foreground_pixels"]),
        "foreground_pixel_delta": pixel_delta,
        "max_foreground_pixel_delta": int(
            expected["max_foreground_pixel_delta"]
        ),
        "maximum_bound_delta": bound_delta,
        "max_bound_delta": int(expected["max_bound_delta"]),
        "maximum_background_channel_delta": background_delta,
        "max_background_channel_delta": int(
            expected["max_background_channel_delta"]
        ),
        "expected_foreground_rgb_sum": expected["foreground_rgb_sum"],
        "maximum_foreground_rgb_sum_delta": foreground_rgb_sum_delta,
        "max_foreground_rgb_sum_delta": int(
            expected["max_foreground_rgb_sum_delta"]
        ),
    }


def run() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository-root", required=True, type=pathlib.Path)
    parser.add_argument("--godot", required=True, type=pathlib.Path)
    parser.add_argument("--extension", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    parser.add_argument("--churn", required=True, type=int)
    args = parser.parse_args()

    repository_root = args.repository_root.resolve()
    godot = args.godot.resolve()
    extension = args.extension.resolve()
    output = args.output.resolve()
    for required in (godot, extension):
        if not required.is_file():
            raise SystemExit(f"required input is missing: {required}")
    script_root = pathlib.Path(__file__).resolve().parent
    golden_path = script_root / "rendered-golden-signatures-v1.json"
    rendered_golden = json.loads(golden_path.read_text(encoding="utf-8"))
    if (
        rendered_golden.get("profile_sha256") != PROFILE_SHA256
        or rendered_golden.get("approved_fixture_manifest_sha256")
        != MANIFEST_SHA256
    ):
        raise RuntimeError("rendered golden is not bound to the approved profile")
    run_root = output / f"run-{os.getpid()}"
    project = run_root / "project"
    generated = run_root / "generated-fixtures"
    images = run_root / "images"
    shutil.copytree(script_root / "project", project)
    (project / "bin").mkdir()
    for tag in ("editor", "debug", "release"):
        shutil.copy2(
            extension,
            project / "bin" / f"gdspatial_complete.linux.{tag}.x86_64.so",
        )
    generated.mkdir(parents=True)
    images.mkdir(parents=True)
    subprocess.run(
        [
            "python3",
            str(script_root / "generate_runtime_fixtures.py"),
            "--repository-root",
            str(repository_root),
            "--output",
            str(generated),
        ],
        check=True,
    )
    shutil.copytree(generated, project / "fixtures")
    godot_cache = project / ".godot"
    godot_cache.mkdir()
    (godot_cache / ".gdignore").write_text("", encoding="utf-8")
    (godot_cache / "extension_list.cfg").write_text(
        "res://gdspatial.gdextension\n", encoding="utf-8"
    )

    pck = run_root / "nested-mesh-fixtures.pck"
    pck_environment = os.environ.copy()
    pck_environment["GDSPATIAL_MESH_PCK_OUTPUT"] = str(pck)
    pck_environment["GDSPATIAL_MESH_PCK_SOURCE"] = str(generated)
    pck_process = subprocess.run(
        [
            str(godot),
            "--headless",
            "--path",
            str(project),
            "--audio-driver",
            "Dummy",
            "--script",
            "res://pack_builder.gd",
        ],
        env=pck_environment,
        text=True,
        capture_output=True,
        timeout=120,
    )
    (run_root / "pck-builder.stdout.log").write_text(
        pck_process.stdout, encoding="utf-8"
    )
    (run_root / "pck-builder.stderr.log").write_text(
        pck_process.stderr, encoding="utf-8"
    )
    if (
        pck_process.returncode != 0
        or not pck.is_file()
        or "[gdspatial-mesh-pck-builder] PASS" not in pck_process.stdout
    ):
        raise RuntimeError("nested Mesh PCK creation failed")

    server, server_thread, https_origin, certificate = create_https_server(
        run_root, generated
    )
    results: list[dict[str, object]] = []
    rendering_device: dict[str, object] | None = None

    def probe(
        probe_id: str,
        mode: str,
        source: str,
        target: str,
        screenshot: pathlib.Path | None = None,
        pack: pathlib.Path | None = None,
        iterations: int = 0,
    ) -> None:
        nonlocal rendering_device
        probe_root = run_root / probe_id
        probe_root.mkdir()
        environment = os.environ.copy()
        environment.update(
            {
                "GDSPATIAL_MESH_RUNTIME_MODE": mode,
                "GDSPATIAL_MESH_RUNTIME_SOURCE": source,
                "GDSPATIAL_MESH_RUNTIME_TARGET": target,
                "GDSPATIAL_MESH_RUNTIME_SCREENSHOT": (
                    str(screenshot) if screenshot else ""
                ),
                "GDSPATIAL_MESH_RUNTIME_PCK": str(pack) if pack else "",
                "GDSPATIAL_MESH_RUNTIME_ITERATIONS": (
                    str(iterations) if iterations else ""
                ),
                "GDSPATIAL_MESH_RUNTIME_CA_BUNDLE": str(certificate),
            }
        )
        started = time.monotonic()
        process = subprocess.run(
            [
                str(godot),
                "--path",
                str(project),
                "--audio-driver",
                "Dummy",
                "--rendering-driver",
                "vulkan",
                "--rendering-method",
                "forward_plus",
                "--gpu-validation",
                "--quit-after",
                "60000",
            ],
            env=environment,
            text=True,
            capture_output=True,
            timeout=180,
        )
        elapsed_ms = round((time.monotonic() - started) * 1000)
        stdout_path = probe_root / "godot.stdout.log"
        stderr_path = probe_root / "godot.stderr.log"
        stdout_path.write_text(process.stdout, encoding="utf-8")
        stderr_path.write_text(process.stderr, encoding="utf-8")
        match = RUNTIME_JSON.search(process.stdout)
        payload = json.loads(match.group(1)) if match else None
        device_match = RENDERING_DEVICE.search(process.stdout)
        if device_match:
            observed_device: dict[str, object] = {
                "api": "Vulkan",
                "api_version": device_match.group("api"),
                "rendering_method": device_match.group("method"),
                "device_index": int(device_match.group("index")),
                "vendor": device_match.group("vendor").strip(),
                "name": device_match.group("name").strip(),
            }
            if rendering_device is None:
                rendering_device = observed_device
            elif (
                rendering_device["name"] != observed_device["name"]
                or rendering_device["device_index"]
                != observed_device["device_index"]
            ):
                raise RuntimeError(
                    "Mesh runtime probes changed Vulkan devices within one matrix"
                )
        fatal_count = len(FATAL_DIAGNOSTIC.findall(process.stdout + process.stderr))
        passed = (
            process.returncode == 0
            and "[gdspatial-mesh-runtime] PASS" in process.stdout
            and isinstance(payload, dict)
            and bool(payload.get("passed"))
            and fatal_count == 0
        )
        results.append(
            {
                "id": probe_id,
                "result": "PASS" if passed else "FAIL",
                "mode": mode,
                "source": source,
                "exit_code": process.returncode,
                "elapsed_ms": elapsed_ms,
                "fatal_diagnostics": fatal_count,
                "payload": payload,
                "stdout_sha256": sha256(stdout_path),
                "stderr_sha256": sha256(stderr_path),
            }
        )
        if not passed:
            print(process.stdout[-12000:])
            print(process.stderr[-12000:])
            raise RuntimeError(f"Mesh runtime probe failed: {probe_id}")
        print(f"[gdspatial-mesh-linux] PASS {probe_id} ({elapsed_ms} ms)")

    comparisons: dict[str, object] = {}
    try:
        local_glb = images / "local-glb.png"
        local_b3dm = images / "local-b3dm.png"
        local_relative = images / "local-relative.png"
        pck_glb = images / "pck-glb.png"
        pck_b3dm = images / "pck-b3dm.png"
        pck_relative = images / "pck-relative.png"
        https_glb = images / "https-glb.png"
        https_b3dm = images / "https-b3dm.png"
        https_relative = images / "https-relative.png"
        rebase = images / "rebase"
        probe("local-glb", "basic", "res://fixtures/glb/tileset.json", "0,0.33,-0.33", local_glb)
        probe("local-b3dm", "basic", "res://fixtures/b3dm/tileset.json", "200,100,-300", local_b3dm)
        probe("local-relative", "basic", "res://fixtures/relative/tileset.json", "3,2,-0.5", local_relative)
        probe("pck-glb", "basic", "res://mounted-mesh/glb/tileset.json", "0,0.33,-0.33", pck_glb, pck)
        probe("pck-b3dm", "basic", "res://mounted-mesh/b3dm/tileset.json", "200,100,-300", pck_b3dm, pck)
        probe("pck-relative", "basic", "res://mounted-mesh/relative/tileset.json", "3,2,-0.5", pck_relative, pck)
        probe("https-glb", "basic", f"{https_origin}/selection/glb/tileset.json", "0,0.33,-0.33", https_glb)
        probe("https-b3dm", "basic", f"{https_origin}/selection/b3dm/tileset.json", "200,100,-300", https_b3dm)
        probe("https-relative", "basic", f"{https_origin}/selection/relative/tileset.json", "3,2,-0.5", https_relative)
        probe("rebase", "rebase", "res://fixtures/relative/tileset.json", "3,2,-0.5", rebase)
        probe("fallback-add", "fallback", "res://fixtures/fallback-add/tileset.json", "0,0.33,-0.33")
        probe("fallback-replace", "fallback", "res://fixtures/fallback-replace/tileset.json", "0,0.33,-0.33")
        probe("cancellation", "cancellation", "res://fixtures/glb/tileset.json", "0,0.33,-0.33")
        probe("failed-dependency", "failure", "res://fixtures/failed-dependency/tileset.json", "3,2,-0.5")
        probe("cache-sharing", "cache", "res://fixtures/glb/tileset.json", "0,0.33,-0.33")
        probe("churn-glb", "churn", "res://fixtures/glb/tileset.json", "0,0.33,-0.33", iterations=args.churn)
        probe("churn-b3dm", "churn", "res://fixtures/b3dm/tileset.json", "200,100,-300", iterations=args.churn)

        pairs = {
            "pck_glb": (local_glb, pck_glb),
            "https_glb": (local_glb, https_glb),
            "pck_b3dm": (local_b3dm, pck_b3dm),
            "https_b3dm": (local_b3dm, https_b3dm),
            "pck_relative": (local_relative, pck_relative),
            "https_relative": (local_relative, https_relative),
            "rebase": (
                pathlib.Path(str(rebase) + ".before.png"),
                pathlib.Path(str(rebase) + ".after.png"),
            ),
        }
        for name, pair in pairs.items():
            comparisons[name] = compare_png(*pair)
            if comparisons[name]["result"] != "PASS":  # type: ignore[index]
                raise RuntimeError(f"rendered golden comparison failed: {name}")
        signatures = rendered_golden["signatures"]
        for name, path, signature_name in (
            ("foreground_glb", local_glb, "glb"),
            ("foreground_b3dm", local_b3dm, "b3dm"),
            ("foreground_relative", local_relative, "relative"),
        ):
            comparisons[name] = compare_foreground_golden(
                path, signatures[signature_name]
            )
            if comparisons[name]["result"] != "PASS":  # type: ignore[index]
                raise RuntimeError(f"rendered golden comparison failed: {name}")
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join(timeout=5)

    fixture_hashes = {
        str(path.relative_to(generated)): sha256(path)
        for path in sorted(generated.rglob("*"))
        if path.is_file()
    }
    cpu_model = "unknown"
    cpu_info = pathlib.Path("/proc/cpuinfo")
    if cpu_info.is_file():
        match = re.search(r"^model name\s*:\s*(.+)$", cpu_info.read_text(), re.M)
        if match:
            cpu_model = match.group(1)
    if rendering_device is None:
        raise RuntimeError(
            "no Vulkan rendering-device identity was observed in Mesh probe logs"
        )
    summary = {
        "schema": "gdspatial-mesh-runtime-matrix-v1",
        "result": "PASS",
        "change": "add-mesh-glb-b3dm-adapter",
        "profile": "gdspatial.mesh.profile.v1",
        "profile_sha256": PROFILE_SHA256,
        "approved_fixture_manifest_sha256": MANIFEST_SHA256,
        "khr_spz_dg6": "NOT_APPROVED_NOT_IN_SCOPE",
        "dg9_status": "ENGINEERING_HOST_MEASUREMENT_ONLY_NO_APPROVED_THRESHOLDS",
        "hardware": {
            "os": platform.platform(),
            "kernel": platform.release(),
            "cpu": cpu_model,
            "logical_processors": os.cpu_count(),
            "wsl_interop": "WSL_INTEROP" in os.environ,
            "display": os.environ.get("DISPLAY", ""),
            "wayland_display": os.environ.get("WAYLAND_DISPLAY", ""),
            "rendering_device": rendering_device,
        },
        "godot_executable_sha256": sha256(godot),
        "extension_sha256": sha256(extension),
        "nested_pck": {"bytes": pck.stat().st_size, "sha256": sha256(pck)},
        "churn_iterations_per_container": args.churn,
        "probes": results,
        "rendered_golden_comparisons": comparisons,
        "runtime_fixture_sha256": fixture_hashes,
    }
    summary_path = output / "matrix-summary.json"
    write_json(summary_path, summary)
    print(
        f"[gdspatial-mesh-linux] PASS probes={len(results)} "
        f"churn={args.churn}/container"
    )
    print(f"[gdspatial-mesh-linux] Summary: {summary_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(run())
