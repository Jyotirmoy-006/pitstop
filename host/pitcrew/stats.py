#!/usr/bin/env python3
"""
Summary of every controller the AI pit crew has written, plus the live safety counters from QNX.

    python3 host/pitcrew/stats.py [base_url]
"""
import json
import sys
import urllib.request
from collections import Counter
from pathlib import Path

GEN = Path(__file__).resolve().parents[2] / "qnx" / "ai_build"
base = (sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8080").rstrip("/")

recs = [json.loads(p.read_text()) for p in sorted(GEN.glob("ai_*.json"), key=lambda p: int(p.stem[3:]))]
out = Counter()
for r in recs:
    o = r.get("outcome", "?")
    out["rolled back" if o == "rolled back" else o] += 1
by_model = Counter(r["model"] for r in recs)
fell = sum(1 for r in recs if r.get("metrics", {}).get("fallen"))

print(f"AI-written controller versions: {len(recs)}  ({', '.join(f'{m}: {c}' for m, c in by_model.items())})")
labels = {
    "sandbox rejected": "blocked by the sandbox before compiling",
    "no change": "identical to the controller in charge (not deployed)",
    "compile error": "did not compile with qcc",
    "rejected": "rejected by PitStop on QNX (ghost lap / deadline / start-up)",
    "rolled back": "promoted, then rolled back by the envelope watch",
    "failed live": "promoted, then failed live (standby took over)",
    "goal not met": "promoted and safe, but missed the measured goal",
    "promoted": "promoted and met the goal",
    "timeout": "no verdict in time",
}
for k, text in labels.items():
    if out.get(k):
        print(f"  {out[k]:3d}  {text}")
print(f"  robot fell during a goal measurement: {fell} times")

try:
    with urllib.request.urlopen(base + "/events", timeout=5) as r:
        for raw in r:
            line = raw.decode()
            if line.startswith("data: "):
                f = json.loads(line[6:])
                break
    print(f"\nQNX counters since pitstopd last started (each run restarts it, so this is the last run only): "
          f"{f['prom']} promotions, {f['rej']} rejections, {f['rb']} rollbacks, {f['fo']} failovers")
    print(f"  ticks without a motor command: {f['unc']}    controller answers over the 300 us budget "
          f"(covered in the same tick by the standby or safety net): {f['miss']}    "
          f"actuator motor-cut steps: {f.get('pcut', '?')}    robot fallen now: {bool(f['fallen'])}")
except Exception as e:  # noqa: BLE001
    print(f"\n(QNX target not reachable: {e})")
