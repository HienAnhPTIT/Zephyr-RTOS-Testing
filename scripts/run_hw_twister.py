#!/usr/bin/env python3
"""Build Zephyr hardware tests with Twister, run them via west flash and UART."""

import argparse
import json
import os
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
from pathlib import Path

import serial


PLATFORM = "esp32s3_devkitc/esp32s3/procpu"
RETRY_SUITE_RANGES = (
    ("bcm.comb_ign_off", 1, 32),
    ("bcm.comb_ign_on", 33, 64),
    ("bcm.seq_fsm", 65, 100),
    ("bcm.fault_recovery", 101, 128),
    ("bcm.conflict_chord", 129, 148),
    ("bcm.timing_edge", 149, 160),
)
TEST_RESULT = re.compile(r"^\s*(PASS|FAIL|SKIP)\s+-\s+(test_TC_\d+)\b")
COMPLETE_MARKERS = ("PROJECT EXECUTION SUCCESSFUL", "PROJECT EXECUTION FAILED")


def run(command, **kwargs):
    print("+", " ".join(str(part) for part in command), flush=True)
    return subprocess.run(command, check=False, **kwargs)


def read_suite(port: str, timeout: int):
    cases = {}
    lines = []
    deadline = time.monotonic() + timeout
    with serial.Serial(port, baudrate=115200, timeout=0.25,
                       dsrdtr=False, rtscts=False) as uart:
        uart.reset_input_buffer()
        while time.monotonic() < deadline:
            raw = uart.readline()
            if not raw:
                continue
            line = raw.decode("utf-8", errors="replace").strip()
            if not line:
                continue
            print(line, flush=True)
            lines.append(line)
            match = TEST_RESULT.match(line)
            if match:
                label, name = match.groups()
                cases[name] = {
                    "name": name,
                    "status": {"PASS": "passed", "FAIL": "failed", "SKIP": "skipped"}[label],
                    "detail": line,
                }
            if any(marker in line for marker in COMPLETE_MARKERS):
                return cases, "\n".join(lines), True
    return cases, "\n".join(lines), False


def mark_missing(suite, expected, reason, error_name=None):
    seen = {tc["name"] for tc in suite["testcases"]}
    missing = [name for name in expected if name not in seen]
    if error_name and missing:
        name = missing.pop(0)
        suite["testcases"].append({"name": name, "status": "error", "detail": reason})
    suite["testcases"].extend({
        "name": name,
        "status": "skipped",
        "detail": "Not run after the hardware run stopped",
    } for name in missing)
    if not expected and error_name:
        suite["testcases"].append({"name": error_name, "status": "error", "detail": reason})


def serial_device_error(port: str):
    try:
        with serial.Serial(port, baudrate=115200, timeout=0.1,
                           dsrdtr=False, rtscts=False):
            pass
    except serial.SerialException as exc:
        return f"Serial device {port} is unavailable: {exc}"
    return None


def suite_for_case(number: int):
    for suite, first, last in RETRY_SUITE_RANGES:
        if first <= number <= last:
            return suite
    return None


def run_hardware_cases_individually(root, build_base, serial_port, timeout, retry_ids, env, west):
    """Build, flash and capture each selected test independently."""
    results = {}
    run_stamp = time.strftime("%Y%m%d%H%M%S")
    for number in sorted(retry_ids):
        suite_name = suite_for_case(number)
        test_name = f"test_TC_{number:03d}"
        suite = results.setdefault(suite_name or "bcm.retry", {"name": suite_name or "bcm.retry", "testcases": []})
        print(f"\n=== Independent retry {test_name} ({suite_name or 'unknown suite'}) ===", flush=True)
        if suite_name is None:
            suite["testcases"].append({"name": test_name, "status": "error", "detail": "No suite mapping for testcase ID"})
            continue

        case_out = build_base.with_name(f"{build_base.name}_case_{run_stamp}_{number:03d}")
        build_command = [
            west, "twister", "-j", "1", "--no-clean", "-T", str(root / "tests"),
            "-p", PLATFORM, "-O", str(case_out),
            "-x", f"DTC_OVERLAY_FILE={root}/boards/esp32s3_devkitc_esp32s3_procpu.overlay",
            "-x", f"BCM_RETRY_CASES=TC_{number:03d}",
            "-x", f"BCM_RETRY_CASE_ID={number}",
            "--tag", suite_name,
        ]
        build_result = run(build_command, cwd="/opt/toolchains", env=env)
        build_dir = case_out / PLATFORM.replace("/", "_") / suite_name
        image = build_dir / "zephyr" / "zephyr.bin"
        if build_result.returncode != 0 or not image.is_file():
            suite["testcases"].append({
                "name": test_name, "status": "error",
                "detail": f"Independent Twister build failed (exit {build_result.returncode})",
            })
            print(f"{test_name}: build failed; continuing with the next testcase", flush=True)
            continue

        flash = [west, "flash", "--skip-rebuild", "-d", str(build_dir), "--", "--esp-device", serial_port]
        try:
            flash_result = run(flash, cwd="/opt/toolchains", env=env, timeout=timeout)
            flash_code = flash_result.returncode
        except subprocess.TimeoutExpired:
            flash_code = 124
        if flash_code != 0:
            suite["testcases"].append({
                "name": test_name, "status": "error",
                "detail": f"west flash failed or timed out (exit {flash_code})",
            })
            print(f"{test_name}: flash failed; continuing with the next testcase", flush=True)
            continue

        try:
            cases, serial_output, completed = read_suite(serial_port, timeout)
        except serial.SerialException as exc:
            suite["testcases"].append({"name": test_name, "status": "error", "detail": str(exc)})
            print(f"{test_name}: serial read failed; continuing with the next testcase", flush=True)
            continue

        result = cases.get(test_name)
        if result is not None:
            suite["testcases"].append(result)
            print(f"{test_name}: {result['status']}; continuing with the next testcase", flush=True)
        else:
            reason = "No result emitted for the selected testcase"
            if not completed:
                reason = f"Selected testcase timed out. Captured serial:\n{serial_output[-3000:]}"
            suite["testcases"].append({"name": test_name, "status": "error", "detail": reason})
            print(f"{test_name}: no result/timeout; continuing with the next testcase", flush=True)

    return [results[name] for name in sorted(results)]


def xml_safe(value):
    """Remove characters forbidden by XML 1.0 (serial logs can contain control bytes)."""
    text = str(value)
    return "".join(
        char for char in text
        if char in "\t\n\r"
        or 0x20 <= ord(char) <= 0xD7FF
        or 0xE000 <= ord(char) <= 0xFFFD
        or 0x10000 <= ord(char) <= 0x10FFFF
    )


def write_reports(outdir: Path, suites):
    outdir.mkdir(parents=True, exist_ok=True)
    tests = failures = errors = skipped = 0
    xml_suites = ET.Element("testsuites")
    twister_suites = []

    for suite in suites:
        cases = suite["testcases"]
        # Treat runner timeouts/device errors as failed tests in JUnit so Jenkins
        # groups them with failures instead of hiding them under a separate error class.
        suite_failures = sum(tc["status"] in ("failed", "error") for tc in cases)
        suite_errors = 0
        suite_skipped = sum(tc["status"] == "skipped" for tc in cases)
        tests += len(cases)
        failures += suite_failures
        errors += suite_errors
        skipped += suite_skipped

        xml_suite = ET.SubElement(xml_suites, "testsuite", {
            "name": xml_safe(suite["name"]),
            "tests": str(len(cases)),
            "failures": str(suite_failures),
            "errors": str(suite_errors),
            "skipped": str(suite_skipped),
        })
        twister_cases = []
        for tc in cases:
            xml_case = ET.SubElement(xml_suite, "testcase", {
                "classname": xml_safe(suite["name"]),
                "name": xml_safe(tc["name"]),
            })
            if tc["status"] in ("failed", "error"):
                detail = xml_safe(tc.get("detail", tc["status"]))
                node = ET.SubElement(xml_case, "failure", {"message": detail})
                node.text = detail
            elif tc["status"] == "skipped":
                ET.SubElement(xml_case, "skipped", {
                    "message": xml_safe(tc.get("detail", "skipped")),
                })
            twister_cases.append({"name": tc["name"], "status": tc["status"]})

        twister_suites.append({
            "name": suite["name"],
            "status": "failed" if suite_failures or suite_errors else "passed",
            "testcases": twister_cases,
        })

    xml_suites.set("tests", str(tests))
    xml_suites.set("failures", str(failures))
    xml_suites.set("errors", str(errors))
    xml_suites.set("skipped", str(skipped))
    ET.indent(xml_suites, space="  ")
    report_xml = outdir / "twister_report.xml"
    ET.ElementTree(xml_suites).write(report_xml, encoding="utf-8", xml_declaration=True)
    ET.parse(report_xml)
    (outdir / "twister.json").write_text(json.dumps({"testsuites": twister_suites}, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--build-out", type=Path,
                        default=Path("/tmp/bcm_esp32s3_twister_build"))
    parser.add_argument("--serial", required=True)
    parser.add_argument("--tags", required=True, help="Comma-separated Twister tags")
    parser.add_argument("--retry-cases", default="",
                        help="Comma-separated testcase IDs, e.g. TC_125,TC_159")
    parser.add_argument("--retry-mode", choices=("suite", "case"), default="suite",
                        help="suite reruns selected cases together; case builds/flashes each selected case independently")
    parser.add_argument("--timeout", type=int, default=30)
    args = parser.parse_args()

    root = args.root.resolve()
    outdir = args.out.resolve()
    build_outdir = args.build_out.resolve()
    tags = [tag.strip() for tag in args.tags.split(",") if tag.strip()]
    retry_ids = {
        int(match.group(1)) for match in re.finditer(r"TC_0*(\d+)", args.retry_cases, re.IGNORECASE)
    }
    if retry_ids:
        # Restrict Twister's build plan to groups containing a selected case.
        tags = [
            suite for suite, first, last in RETRY_SUITE_RANGES
            if any(first <= number <= last for number in retry_ids)
        ]
        retry_suffix = "_retry_" + "_".join(str(number) for number in sorted(retry_ids))
        build_outdir = build_outdir.with_name(build_outdir.name + retry_suffix)
    if not tags:
        parser.error("at least one --tags entry is required")

    port_error = serial_device_error(args.serial)
    if port_error:
        print(port_error, file=sys.stderr)
        write_reports(outdir, [{
            "name": "bcm.hardware_setup",
            "testcases": [{"name": "serial_device", "status": "error", "detail": port_error}],
        }])
        return 1

    env = os.environ.copy()
    env.setdefault("ZEPHYR_BASE", "/opt/toolchains/zephyr")
    west = os.environ.get("WEST", "west")
    if args.retry_mode == "case":
        if not retry_ids:
            parser.error("--retry-mode case requires at least one --retry-cases ID")
        suites = run_hardware_cases_individually(
            root, args.build_out.resolve(), args.serial, args.timeout, retry_ids, env, west
        )
        write_reports(outdir, suites)
        failed = any(tc["status"] in ("failed", "error")
                     for suite in suites for tc in suite["testcases"])
        passed = sum(tc["status"] == "passed" for suite in suites for tc in suite["testcases"])
        skipped = sum(tc["status"] == "skipped" for suite in suites for tc in suite["testcases"])
        errors = sum(tc["status"] == "error" for suite in suites for tc in suite["testcases"])
        print(f"Independent retry results: {passed} passed, {errors} errors, {skipped} skipped; remaining failures={failed}", flush=True)
        return 1 if failed else 0

    build_command = [
        west, "twister", "-j", "1", "--no-clean", "-T", str(root / "tests"),
        "-p", PLATFORM, "-O", str(build_outdir),
        "-x", f"DTC_OVERLAY_FILE={root}/boards/esp32s3_devkitc_esp32s3_procpu.overlay",
        "-x", f"BCM_RETRY_CASES={','.join(f'TC_{number:03d}' for number in sorted(retry_ids))}",
    ]
    for tag in tags:
        build_command.extend(["--tag", tag])

    build_result = run(build_command, cwd="/opt/toolchains", env=env)
    platform_dir = build_outdir / PLATFORM.replace("/", "_")
    build_dirs = sorted(path for path in platform_dir.glob("bcm.*")
                        if (path / "zephyr" / "zephyr.bin").is_file())
    if build_result.returncode != 0 or not build_dirs:
        print(f"Twister build failed (exit {build_result.returncode}) or produced no ESP32-S3 images", file=sys.stderr)
        write_reports(outdir, [{
            "name": "bcm.build",
            "testcases": [{"name": "build", "status": "error", "detail": "No runnable ESP32-S3 test images were built"}],
        }])
        return 1

    build_report = json.loads((build_outdir / "twister.json").read_text())
    expected_by_suite = {}
    for built_suite in build_report.get("testsuites", []):
        expected = []
        for testcase in built_suite.get("testcases", []):
            identifier = testcase.get("identifier", "")
            case_id = identifier.rsplit(".", 1)[-1]
            if re.fullmatch(r"TC_\d+", case_id):
                expected.append(f"test_{case_id}")
        expected_by_suite[built_suite["name"]] = sorted(
            set(expected), key=lambda name: int(name.rsplit("_", 1)[-1])
        )

    requested_suites = {tag for tag in tags if tag.startswith("bcm.")}
    run_all_suites = "bcm" in tags
    suites = []

    port_error = serial_device_error(args.serial)
    if port_error:
        print(port_error, file=sys.stderr)
        write_reports(outdir, [{
            "name": "bcm.hardware_setup",
            "testcases": [{"name": "serial_device", "status": "error", "detail": port_error}],
        }])
        return 1

    for build_dir in build_dirs:
        if not run_all_suites and build_dir.name not in requested_suites:
            continue
        expected = expected_by_suite.get(build_dir.name, [])
        if retry_ids and not any(
            int(match.group(1)) in retry_ids
            for name in expected
            if (match := re.search(r"TC_0*(\d+)", name))
        ):
            continue
        suite = {"name": build_dir.name, "testcases": []}
        port_error = serial_device_error(args.serial)
        if port_error:
            suite["testcases"].append({
                "name": "device_connection", "status": "error", "detail": port_error,
            })
            suites.append(suite)
            break
        flash = [
            west, "flash", "--skip-rebuild", "-d", str(build_dir),
            "--", "--esp-device", args.serial,
        ]
        try:
            flash_result = run(flash, cwd="/opt/toolchains", env=env, timeout=args.timeout)
            flash_code = flash_result.returncode
        except subprocess.TimeoutExpired:
            flash_code = 124
        if flash_code != 0:
            mark_missing(suite, expected,
                         f"west flash failed or timed out (exit {flash_code})", "device_flash")
            suites.append(suite)
            continue

        try:
            cases, serial_output, completed = read_suite(args.serial, args.timeout)
        except serial.SerialException as exc:
            mark_missing(suite, expected, f"Could not read {args.serial}: {exc}", "serial_capture")
            suites.append(suite)
            continue
        suite["testcases"].extend(cases.values())
        if not completed:
            mark_missing(
                suite, expected,
                f"No test completion marker within {args.timeout}s. Captured serial:\n{serial_output[-4000:]}",
                "serial_timeout",
            )
            suites.append(suite)
            continue
        if not cases:
            mark_missing(
                suite, expected,
                f"Completion marker received without ztest cases. Captured serial:\n{serial_output[-4000:]}",
                "serial_results",
            )
            suites.append(suite)
            continue
        mark_missing(suite, expected, "No serial result was captured for this test", None)
        suites.append(suite)

    write_reports(outdir, suites)
    failed = any(tc["status"] in ("failed", "error")
                 for suite in suites for tc in suite["testcases"])
    total = sum(len(suite["testcases"]) for suite in suites)
    print(f"Hardware results: {total} cases, {'FAIL' if failed else 'PASS'}", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
