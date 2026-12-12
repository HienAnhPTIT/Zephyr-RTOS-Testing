#!/usr/bin/env python3
"""Run each selected native_sim BCM testcase in its own Twister invocation."""

import argparse
import json
import re
import subprocess
import time
import xml.etree.ElementTree as ET
from pathlib import Path


SUITE_RANGES = (
    ("bcm.comb_ign_off", 1, 32),
    ("bcm.comb_ign_on", 33, 64),
    ("bcm.seq_fsm", 65, 100),
    ("bcm.fault_recovery", 101, 128),
    ("bcm.conflict_chord", 129, 148),
    ("bcm.timing_edge", 149, 160),
)
CASE_ID = re.compile(r"TC_0*(\d+)", re.IGNORECASE)


def suite_for_case(number):
    return next((name for name, first, last in SUITE_RANGES if first <= number <= last), None)


def report_status(report_path, number):
    if not report_path.is_file():
        return None
    data = json.loads(report_path.read_text(encoding="utf-8"))
    for suite in data.get("testsuites", []):
        for testcase in suite.get("testcases", []):
            identifier = testcase.get("identifier", testcase.get("name", ""))
            match = CASE_ID.search(identifier)
            if match and int(match.group(1)) == number:
                status = str(testcase.get("status", "error")).lower()
                if status in ("passed", "failed", "skipped", "error"):
                    return status
                return "error"
    return None


def write_reports(outdir, results):
    outdir.mkdir(parents=True, exist_ok=True)
    suites = {}
    for number, suite_name, status, detail in results:
        suite = suites.setdefault(suite_name, {"name": suite_name, "status": "passed", "testcases": []})
        suite["testcases"].append({
            "name": f"test_TC_{number:03d}", "status": status,
            **({"detail": detail} if detail else {}),
        })
        if status in ("failed", "error"):
            suite["status"] = "failed"

    (outdir / "twister.json").write_text(json.dumps({"testsuites": list(suites.values())}, indent=2) + "\n", encoding="utf-8")
    root = ET.Element("testsuites")
    total = failures = skipped = 0
    for suite in suites.values():
        cases = suite["testcases"]
        suite_failures = sum(tc["status"] in ("failed", "error") for tc in cases)
        suite_skipped = sum(tc["status"] == "skipped" for tc in cases)
        xml_suite = ET.SubElement(root, "testsuite", {
            "name": suite["name"], "tests": str(len(cases)),
            "failures": str(suite_failures), "errors": "0", "skipped": str(suite_skipped),
        })
        for tc in cases:
            xml_case = ET.SubElement(xml_suite, "testcase", {
                "classname": suite["name"], "name": tc["name"],
            })
            if tc["status"] in ("failed", "error"):
                failure = ET.SubElement(xml_case, "failure", {"message": tc.get("detail", tc["status"])})
                failure.text = tc.get("detail", tc["status"])
            elif tc["status"] == "skipped":
                ET.SubElement(xml_case, "skipped", {"message": tc.get("detail", "skipped")})
        total += len(cases)
        failures += suite_failures
        skipped += suite_skipped
    root.attrib.update({"tests": str(total), "failures": str(failures), "errors": "0", "skipped": str(skipped)})
    ET.indent(root, space="  ")
    report = outdir / "twister_report.xml"
    ET.ElementTree(root).write(report, encoding="utf-8", xml_declaration=True)
    ET.parse(report)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cases", required=True, help="Comma-separated IDs, e.g. TC_125,TC_126")
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args()
    numbers = sorted({int(match.group(1)) for match in CASE_ID.finditer(args.cases)})
    if not numbers:
        parser.error("--cases must contain at least one testcase ID")

    root = args.root.resolve()
    stamp = f"{time.strftime('%Y%m%d%H%M%S')}_{time.time_ns()}"
    results = []
    for number in numbers:
        suite = suite_for_case(number)
        if suite is None:
            results.append((number, "bcm.retry", "error", "No suite mapping for testcase ID"))
            continue
        case_name = f"TC_{number:03d}"
        case_out = Path("/tmp") / f"bcm_native_case_{stamp}_{number:03d}"
        cmd = [
            "west", "twister", "-j", "1", "--no-clean", "-T", str(root / "tests"),
            "-p", "native_sim/native/64", "-O", str(case_out),
            "-x", f"DTC_OVERLAY_FILE={root}/boards/native_sim.overlay",
            "-x", f"BCM_RETRY_CASES={case_name}",
            "-x", f"BCM_RETRY_CASE_ID={number}", "--tag", suite,
        ]
        print(f"\n=== Independent retry {case_name} ({suite}) ===", flush=True)
        print("+", " ".join(cmd), flush=True)
        detail = ""
        try:
            run = subprocess.run(cmd, cwd="/opt/toolchains", check=False, timeout=args.timeout)
            status = report_status(case_out / "twister.json", number)
            if status is None:
                status = "error"
                detail = f"Twister produced no result for {case_name} (exit {run.returncode})"
        except subprocess.TimeoutExpired:
            status = "error"
            detail = f"Twister timed out after {args.timeout}s for {case_name}"
        results.append((number, suite, status, detail))
        print(f"{case_name}: {status}; continuing with the next testcase", flush=True)

    write_reports(args.out.resolve(), results)
    failures = sum(status in ("failed", "error") for _, _, status, _ in results)
    print(f"Independent native_sim retry: {len(results)} cases, {failures} failed/errors", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
