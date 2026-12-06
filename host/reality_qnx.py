#!/usr/bin/env python3
"""
Reality checks on the QNX target (complements host/sim/reality_checks.py).

    python3 host/reality_qnx.py [seconds] [base_url]

Samples the live telemetry and reports the numbers that back PitStop's claims:
whole-tick time vs the 1 ms deadline, controller round trip, the actuator's own count of skipped
updates and motor-cut steps, and how the counters moved during the window.
"""
import json
import sys
import time
import urllib.request

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 30
base = (sys.argv[2] if len(sys.argv) > 2 else "http://127.0.0.1:8080").rstrip("/")

frames = []
t_end = time.time() + secs
with urllib.request.urlopen(base + "/events", timeout=10) as r:
    for raw in r:
        line = raw.decode()
        if line.startswith("data: "):
            frames.append(json.loads(line[6:]))
        if time.time() > t_end:
            break

a, b = frames[0], frames[-1]
ticks = b["tick"] - a["tick"]
print(f"window: {secs:.0f} s, {ticks} ticks ({ticks / max(b['t'] - a['t'], 1e-9):.1f} Hz on the guest clock)")
print(f"whole tick (wake -> motor written): p99 {max(f['lp99'] for f in frames):.0f} us, "
      f"max {max(f['lmax'] for f in frames):.0f} us   (deadline 1000 us)")
print(f"controller round trip: p99 {max(f['p99'] for f in frames):.0f} us, "
      f"max {max(f['latmax'] for f in frames):.0f} us   (budget 300 us)")
print(f"ticks without any controller:   +{b['unc'] - a['unc']}")
print(f"late answers covered same tick: +{b['miss'] - a['miss']}")
print(f"actuator, skipped updates:      +{b['pstale'] - a['pstale']} steps "
      f"({(b['pstale'] - a['pstale']) / max(ticks, 1) * 100:.3f}% of steps)")
print(f"actuator, motor-cut steps:      +{b['pcut'] - a['pcut']}")
print(f"ticks >0.5 ms off schedule:     +{b['stalls'] - a['stalls']}")
print(f"robot fallen: {bool(b['fallen'])}, max tilt {max(abs(f['th']) for f in frames) * 57.3:.2f} deg")
