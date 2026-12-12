import csv
import json
import re
import sys
from pathlib import Path

def load_twister(outdir: Path):
    data = json.loads((outdir / "twister.json").read_text())
    suites = data.get("testsuites", [])
    by_tag = {}
    rtt = "N/A"
    for s in suites:
        name = s["name"].split(".")[-1]
        by_tag[f"bcm.{name}"] = (s["status"], float(s["execution_time"]))
    for log in outdir.rglob("handler.log"):
        m = re.search(r"METRIC\s+\S+\s+test=loopback_rtt_us\s+value=(\d+)",
                      log.read_text(errors="ignore"))
        if m:
            rtt = f"{m.group(1)} us"
    return by_tag, rtt

sim_map, sim_rtt = load_twister(Path(sys.argv[1]))
hw_map, hw_rtt = load_twister(Path(sys.argv[2]))

rows = [
    "| Tag | Bấm tay (pass/total, s) | native_sim (status, s) | ESP32-S3 TWAI (status, s) |",
    "| :--- | :--- | :--- | :--- |",
]
with open(sys.argv[3], newline="") as f:
    for r in csv.DictReader(f):
        tag = r["tag"]
        s_st, s_t = sim_map.get(tag, ("N/A", 0.0))
        h_st, h_t = hw_map.get(tag, ("N/A", 0.0))
        man = f"{r['manual_cases']}/{r['total_cases']} ({r['manual_seconds']}s)"
        rows.append(f"| `{tag}` | {man} | {s_st} ({s_t:.2f}s) | {h_st} ({h_t:.2f}s) |")

rows.append(f"\n- **CAN Loopback RTT (`0x120`, DLC=6):** `native_sim` = `{sim_rtt}` | `ESP32-S3` = `{hw_rtt}`")
report = "\n".join(rows) + "\n"
Path("comparison_report.md").write_text(report)
print(report)
