import json
import sys
from pathlib import Path


def summarize_dir(outdir: Path):
    twister_json = outdir / "twister.json"
    if not twister_json.exists():
        return None
    data = json.loads(twister_json.read_text())
    passed = failed = skipped = 0
    failed_tags = []

    for suite in data.get("testsuites", []):
        short = suite["name"].split(".")[-1]
        tag = short if short.startswith("bcm.") else f"bcm.{short}"
        cases = suite.get("testcases", [])
        if cases:
            for tc in cases:
                st = tc.get("status", "").lower()
                if st == "passed":
                    passed += 1
                elif st in ("failed", "error"):
                    failed += 1
                    if tag not in failed_tags:
                        failed_tags.append(tag)
                elif st in ("skipped", "filtered"):
                    skipped += 1
        else:
            st = suite.get("status", "").lower()
            if st == "passed":
                passed += 1
            elif st in ("failed", "error"):
                failed += 1
                if tag not in failed_tags:
                    failed_tags.append(tag)
            elif st in ("skipped", "filtered"):
                skipped += 1

    return {
        "passed": passed,
        "failed": failed,
        "skipped": skipped,
        "total": passed + failed + skipped,
        "failed_tags": failed_tags,
    }


def main():
    mode = sys.argv[1]
    dirs = [Path(p) for p in sys.argv[2:]]

    if mode == "failed_tags":
        tags = []
        for d in dirs:
            res = summarize_dir(d)
            if res:
                for t in res["failed_tags"]:
                    if t not in tags:
                        tags.append(t)
        print(",".join(tags))
        return

    lines = [
        "| Target | PASS | FAIL | SKIP | TOTAL | Failed Tags |",
        "| :--- | :---: | :---: | :---: | :---: | :--- |",
    ]
    short_parts = []
    for d in dirs:
        res = summarize_dir(d)
        if not res:
            continue
        ftags = ",".join(res["failed_tags"]) if res["failed_tags"] else "-"
        lines.append(
            f"| `{d.name}` | {res['passed']} | {res['failed']} | {res['skipped']} | {res['total']} | `{ftags}` |"
        )
        short_parts.append(
            f"{d.name}: PASS={res['passed']} FAIL={res['failed']} SKIP={res['skipped']}"
        )

    summary_md = "\n".join(lines) + "\n"
    Path("summary_report.md").write_text(summary_md)
    Path("summary_line.txt").write_text(" | ".join(short_parts) if short_parts else "No results")
    print(summary_md)


if __name__ == "__main__":
    main()
