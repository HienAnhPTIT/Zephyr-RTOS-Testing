#!/usr/bin/env python3
"""Select failed/skipped test cases and merge retry results with a prior report."""

import argparse
import copy
import json
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path


CASE_RE = re.compile(r"(?:test_)?TC_0*(\d+)\b", re.IGNORECASE)
RETRYABLE = {"failed", "error", "skipped", "filtered"}


def case_id(testcase):
    for field in ("name", "identifier"):
        match = CASE_RE.search(str(testcase.get(field, "")))
        if match:
            return int(match.group(1))
    return None


def suites(data):
    return data.get("testsuites", [])


def read_report(path):
    path = Path(path)
    if path.suffix.lower() != ".xml":
        return json.loads(path.read_text(encoding="utf-8"))

    root = ET.parse(path).getroot()
    xml_suites = [root] if root.tag == "testsuite" else root.findall("testsuite")
    data = {"testsuites": []}
    for xml_suite in xml_suites:
        suite = {"name": xml_suite.get("name", "bcm"), "testcases": []}
        for xml_case in xml_suite.findall("testcase"):
            if xml_case.find("failure") is not None:
                status_node = xml_case.find("failure")
                status = "failed"
            elif xml_case.find("error") is not None:
                status_node = xml_case.find("error")
                status = "error"
            elif xml_case.find("skipped") is not None:
                status_node = xml_case.find("skipped")
                status = "skipped"
            else:
                status_node = None
                status = "passed"
            testcase = {"name": xml_case.get("name", ""), "status": status}
            if status_node is not None:
                detail = status_node.get("message") or status_node.text
                if detail:
                    testcase["detail"] = detail
            suite["testcases"].append(testcase)
        data["testsuites"].append(suite)
    return data


def case_map(data):
    found = {}
    for suite in suites(data):
        for testcase in suite.get("testcases", []):
            number = case_id(testcase)
            if number is not None:
                found[number] = (suite, testcase)
    return found


def normalized_status(value):
    value = str(value or "error").lower()
    if value in ("passed", "pass", "success"):
        return "passed"
    if value in ("skipped", "skip", "filtered", "not_run"):
        return "skipped"
    if value in ("failed", "failure"):
        return "failed"
    return "error"


def select(path):
    data = read_report(path)
    cases = case_map(data)
    selected = sorted(
        number for number, (_, testcase) in cases.items()
        if normalized_status(testcase.get("status")) in RETRYABLE
    )
    print(",".join(f"TC_{number:03d}" for number in selected))


def write_junit(path, data):
    root = ET.Element("testsuites")
    total = failures = errors = skipped = 0
    for suite in suites(data):
        cases = suite.get("testcases", [])
        test_count = len([tc for tc in cases if case_id(tc) is not None])
        suite_failures = suite_errors = suite_skipped = 0
        xml_suite = ET.SubElement(root, "testsuite", {
            "name": str(suite.get("name", "bcm")), "tests": str(test_count),
            "failures": "0", "errors": "0", "skipped": "0",
        })
        for testcase in cases:
            number = case_id(testcase)
            if number is None:
                continue
            status = normalized_status(testcase.get("status"))
            name = f"test_TC_{number:03d}"
            node = ET.SubElement(xml_suite, "testcase", {
                "classname": str(suite.get("name", "bcm")), "name": name,
            })
            detail = str(testcase.get("detail", testcase.get("reason", "")))
            if status in ("failed", "error"):
                suite_failures += 1
                failure = ET.SubElement(node, "failure", {"message": detail or status})
                failure.text = detail or status
            elif status == "skipped":
                suite_skipped += 1
                ET.SubElement(node, "skipped", {"message": detail or "skipped"})
        xml_suite.set("failures", str(suite_failures))
        xml_suite.set("errors", str(suite_errors))
        xml_suite.set("skipped", str(suite_skipped))
        total += test_count
        failures += suite_failures
        errors += suite_errors
        skipped += suite_skipped
    root.attrib.update({"tests": str(total), "failures": str(failures),
                        "errors": str(errors), "skipped": str(skipped)})
    ET.indent(root, space="  ")
    path.parent.mkdir(parents=True, exist_ok=True)
    ET.ElementTree(root).write(path, encoding="utf-8", xml_declaration=True)
    ET.parse(path)


def merge(previous_path, current_path, selected_path, output_dir):
    previous = read_report(previous_path)
    current = read_report(current_path)
    selected_text = Path(selected_path).read_text(encoding="utf-8").strip()
    selected = {int(m.group(1)) for m in CASE_RE.finditer(selected_text)}
    current_cases = case_map(current)
    merged = copy.deepcopy(previous)
    merged_cases = case_map(merged)
    retryable_from_artifact = {
        number for number, (_, testcase) in merged_cases.items()
        if normalized_status(testcase.get("status")) in RETRYABLE
    }
    retryable_from_selection = {int(m.group(1)) for m in CASE_RE.finditer(selected_text)}
    selected = retryable_from_artifact | retryable_from_selection
    missing = sorted(selected - set(current_cases))

    for number in selected:
        if number not in merged_cases:
            continue
        if number in current_cases:
            _, current_tc = current_cases[number]
            status = normalized_status(current_tc.get("status"))
            old_tc = merged_cases[number][1]
            old_tc["status"] = status
            for field in ("detail", "reason", "execution_time"):
                if field in current_tc:
                    old_tc[field] = current_tc[field]
        else:
            merged_cases[number][1]["status"] = "error"
            merged_cases[number][1]["detail"] = "Retry did not produce a result for this case"

    for suite in suites(merged):
        statuses = [normalized_status(tc.get("status")) for tc in suite.get("testcases", [])]
        if statuses:
            suite["status"] = "failed" if any(s in ("failed", "error") for s in statuses) else "passed"

    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / "twister.json").write_text(json.dumps(merged, indent=2) + "\n", encoding="utf-8")
    write_junit(out / "twister_report.xml", merged)
    result = case_map(merged)
    counts = {status: 0 for status in ("passed", "failed", "error", "skipped")}
    for _, testcase in result.values():
        counts[normalized_status(testcase.get("status"))] += 1
    print("Merged retry: " + ", ".join(f"{key}={value}" for key, value in counts.items()))
    print("Merged testcase IDs: " + ", ".join(f"TC_{number:03d}" for number in sorted(selected)))
    if missing:
        print("Retry produced no result for: " + ", ".join(f"TC_{n:03d}" for n in missing), file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    select_parser = sub.add_parser("select")
    select_parser.add_argument("report")
    merge_parser = sub.add_parser("merge")
    merge_parser.add_argument("previous")
    merge_parser.add_argument("current")
    merge_parser.add_argument("selected")
    merge_parser.add_argument("output_dir")
    args = parser.parse_args()
    if args.command == "select":
        select(args.report)
    else:
        merge(args.previous, args.current, args.selected, args.output_dir)


if __name__ == "__main__":
    main()
