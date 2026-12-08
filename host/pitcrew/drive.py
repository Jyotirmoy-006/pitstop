#!/usr/bin/env python3
"""
End-to-end test of the AI pit crew through the dashboard API, exactly as a user clicks it:
queue a goal on telemd (QNX), let `pitcrew.py serve` pick it up, follow its status to the end.

    python3 host/pitcrew/drive.py preset:centre [timeout_s]
"""
import json
import sys
import time
import urllib.request

BASE = "http://127.0.0.1:8080"
goal = sys.argv[1] if len(sys.argv) > 1 else "preset:centre"
limit = float(sys.argv[2]) if len(sys.argv) > 2 else 400


def frame():
    with urllib.request.urlopen(BASE + "/events", timeout=5) as r:
        for raw in r:
            line = raw.decode()
            if line.startswith("data: "):
                return json.loads(line[6:])


f = frame()
if f["ai"]["host"] < 0 or f["ai"]["host"] > 6000:
    sys.exit("pit crew is not connected (host/wsl/pitstop.sh crew)")
urllib.request.urlopen(urllib.request.Request(BASE + "/api/ai/goal", data=goal.encode(), headers={"X-PitStop": "1"}, method="POST"))
print(f"queued: {goal}")
t0, last = time.time(), None
seen_busy = False
while time.time() - t0 < limit:
    a = frame()["ai"]
    key = (a["st"], a["at"], a["msg"])
    if key != last:
        last = key
        print(f"{time.time() - t0:6.1f}s  {a['st']:10s} attempt {a['at']}/{a['mx']}  {a['msg']}")
    if a["st"] not in ("idle", "done", "failed"):
        seen_busy = True
    if seen_busy and a["st"] in ("done", "failed"):
        print("result:", a["res"] or a["msg"])
        with urllib.request.urlopen(BASE + "/api/ai/code", timeout=5) as r:
            print("--- code on the dashboard ---\n" + r.read().decode())
        sys.exit(0 if a["st"] == "done" else 1)
    time.sleep(0.5)
sys.exit("timeout")
