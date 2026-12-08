#!/usr/bin/env python3
"""
Record the dashboard's telemetry stream from the QNX target during a scripted demo, for the
static replay on the project site (site/dashboard). Every frame is exactly what telemd sent.
    python3 host/replay/record_telemetry.py [base_url] [out.json]
"""
import json
import sys
import threading
import time
import urllib.request

BASE = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else "http://127.0.0.1:8080"
OUT = sys.argv[2] if len(sys.argv) > 2 else "site/dashboard/replay.json"

frames, marks, stop = [], [], threading.Event()
t0 = time.time()


def reader():
    with urllib.request.urlopen(BASE + "/events", timeout=10) as r:
        for raw in r:
            if stop.is_set():
                return
            line = raw.decode()
            if line.startswith("data: "):
                frames.append([round(time.time() - t0, 3), line[6:].strip()])


def cmd(c):
    req = urllib.request.Request(BASE + "/api/cmd", data=c.encode(), headers={"X-PitStop": "1"}, method="POST")
    try:
        urllib.request.urlopen(req, timeout=5)
    except OSError:
        pass            # "crash" kills pitstopd before it answers
    marks.append([round(time.time() - t0, 3), c])
    print("%6.1f  %s" % (time.time() - t0, c), flush=True)


th = threading.Thread(target=reader, daemon=True)
th.start()
SCRIPT = [
    (3, "deploy balance_v2"), (18, "deploy v3_crash"), (11, "deploy v3_rogue"), (10, "deploy v3_timebomb"),
    (16, "load on"), (4, "kick 0.8"), (4, "kick -0.8"), (4, "load off"), (3, "deploy balance_v2"),
    (17, "kill active"), (6, "deploy v3_wear"), (26, "crash"), (20, "crash plantd"), (6, "naive balance_v2"),
    (7, None),
]
for wait, c in SCRIPT:
    time.sleep(wait)
    if c:
        cmd(c)
stop.set()
time.sleep(0.5)
json.dump({"source": "telemd /events on QNX 8.0 (QEMU x86_64), recorded " +
           time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime()), "marks": marks, "frames": frames},
          open(OUT, "w"), separators=(",", ":"))
print("frames:", len(frames), "->", OUT)
