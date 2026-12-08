#!/usr/bin/env python3
"""
Repeat kill -9 on pitstopd (the supervisor) and on plantd (the robot's driver) and record, from
plantd's own counters, how long the motor was cut and whether the robot stayed up. QNX SLM
restarts both. Writes a raw log for docs/evidence/restarts.txt.
    python3 host/restart_test.py [runs] [base_url]
SPDX-License-Identifier: MIT
"""
import json
import sys
import time
import urllib.request

RUNS = int(sys.argv[1]) if len(sys.argv) > 1 else 6
BASE = (sys.argv[2] if len(sys.argv) > 2 else "http://127.0.0.1:8080").rstrip("/")


def cmd(c):
    r = urllib.request.Request(BASE + "/api/cmd", data=c.encode(), headers={"X-PitStop": "1"}, method="POST")
    try:
        urllib.request.urlopen(r, timeout=5)
    except OSError:
        pass        # the process that answers may be the one being killed


def frame():
    for _ in range(50):
        try:
            with urllib.request.urlopen(BASE + "/events", timeout=5) as r:
                for raw in r:
                    line = raw.decode()
                    if line.startswith("data: "):
                        return json.loads(line[6:])
        except OSError:
            time.sleep(0.2)
    raise RuntimeError("no telemetry")


def idle(f):
    return f["act"] and f["ph"] == 0 and not f["cand"] and not f["watch"]


def wait_idle(timeout=60):
    t0 = time.time()
    while time.time() - t0 < timeout:
        f = frame()
        if idle(f):
            return f
        time.sleep(0.5)
    raise RuntimeError("pipeline not idle")


print("restart test, %s, %d runs each; 'cut' = physics steps (ms) with the motor cut, counted by plantd"
      % (time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime()), RUNS))
for what, command, marker in (("pitstopd", "crash", "RECOVERED"),
                              ("plantd", "crash plantd", "reconnected")):
    cuts, falls = [], 0
    for run in range(1, RUNS + 1):
        f0 = wait_idle()
        cut0 = f0["pcutall"]
        seen = {(e["s"], e["t"]) for e in f0.get("ev", [])}     # only events after the kill count
        t0 = time.time()
        cmd(command)
        peak, back, f = 0.0, None, f0
        while time.time() - t0 < 6:
            f = frame()
            peak = max(peak, abs(f["th"]) * 57.3)
            # a restarted pitstopd starts its tick counter again; a reconnect leaves an event
            restarted = f["tick"] < f0["tick"]
            reconnected = any(marker in e["m"] and (e["s"], e["t"]) not in seen for e in f.get("ev", []))
            if back is None and (restarted if what == "pitstopd" else reconnected):
                back = time.time() - t0
        cut = f["pcutall"] - cut0 if what == "pitstopd" else None   # plantd's counters restart with it
        falls += bool(f["fallen"])
        if cut is not None:
            cuts.append(cut)
        print("kill -9 %-8s run %d: back after %s, motor cut %s, peak tilt %.1f deg (30 Hz), fallen %s"
              % (what, run, "%.1f s" % back if back is not None else "?",
                 "%d ms" % cut if cut is not None else "n/a (new plantd)", peak, bool(f["fallen"])), flush=True)
        if f["fallen"]:
            cmd("reset")
        time.sleep(15)     # SLM allows 5 restarts a minute (start.sh: -R 5/min)
    print("kill -9 %s: %d runs, %d falls%s" % (what, RUNS, falls,
          ", motor cut per run (ms): %s" % cuts if cuts else ""))
