#!/usr/bin/env python3
"""
Sample the live telemetry stream from the QNX target and print timing statistics.

    python3 host/measure.py [seconds] [base_url] [--label text]

Reports, over the sampling window: live-loop timer jitter, controller MsgSend round trip,
deadline misses and ticks without any controller (all counted on the QNX target itself).
Jitter / latency figures are the target's own 1000-tick window maxima, sampled at ~30 Hz,
so a spike between two samples can still show up in the window max we read next.
"""
import json
import sys
import time
import urllib.request

args = [a for a in sys.argv[1:] if not a.startswith("--")]
label = ""
if "--label" in sys.argv:
    label = sys.argv[sys.argv.index("--label") + 1]
    args = [a for a in args if a != label]
secs = float(args[0]) if args else 30.0
base = (args[1] if len(args) > 1 else "http://127.0.0.1:8080").rstrip("/")

frames = []
t_end = time.time() + secs
with urllib.request.urlopen(base + "/events", timeout=10) as r:
    while time.time() < t_end:
        line = r.readline().decode()
        if line.startswith("data: "):
            frames.append(json.loads(line[6:]))

first, last = frames[0], frames[-1]
ticks = last["tick"] - first["tick"]
guest_s = last["t"] - first["t"]
jit_max = max(f["jitmax"] for f in frames)
lat_p99 = max(f["p99"] for f in frames)
lat_max = max(f["latmax"] for f in frames)
tilt = max(abs(f["th"]) for f in frames) * 57.29578
print(f"[{label or 'measurement'}] {secs:.0f} s, {ticks} ticks, {len(frames)} frames")
print(f"  guest clock: {guest_s:.2f} s elapsed -> loop ran at {ticks / guest_s:.1f} Hz (target 1000)")
print(f"  timer jitter |period-1ms| since start    : p50 {last.get('jp50', 0):.0f}  p99 {last.get('jp99', 0):.0f}"
      f"  p99.9 {last.get('jp999', 0):.0f}  max {last.get('jall', 0):.0f} us")
print(f"  ticks off by >0.5 ms either way, since start: {last.get('stalls', 0)}")
print(f"  timer jitter, worst 1000-tick window max : {jit_max:8.1f} us")
print(f"  controller MsgSend p99 / max             : {lat_p99:8.1f} / {lat_max:.1f} us (budget 300)")
print(f"  live deadline misses (delta)             : {last['miss'] - first['miss']}")
print(f"  ticks without any controller (delta)     : {last.get('unc', 0) - first.get('unc', 0)}")
print(f"  max |tilt|                               : {tilt:8.2f} deg, fallen={bool(last['fallen'])}")
