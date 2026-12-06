#!/usr/bin/env python3
"""How long until a too-strong integral controller (passes ghost lap and watch) exceeds a hard tilt
limit? Also: peak tilt during naive-restart gaps the robot survives. python host/sim/drift_check.py"""
import math
import numpy as np
import reality_checks as rc  # noqa: F401  (prints its own report on import)

print("\n--- drift_check ---")
for ki in (4.0, 6.0, 8.0):
    times = []
    for _ in range(10):
        tr = rc.sim(rc.lqr_i(rc.K1, ki), 90.0)
        idx = np.where(np.abs(tr[:, 2]) > math.radians(12))[0]
        times.append(tr[idx[0], 0] if len(idx) else float("nan"))
    t = np.array(times)
    print(f"Ki={ki}: first exceeds 12 deg at {np.nanmean(t):.1f} s on average "
          f"(min {np.nanmin(t):.1f}, max {np.nanmax(t):.1f}; never in {np.isnan(t).sum()}/10)")

for gap_ms in (200, 500, 800):
    peaks = []
    for _ in range(10):
        tr = rc.sim(rc.lqr(rc.K1), 4.0, gap=(1.0, 1.0 + gap_ms / 1000))
        peaks.append(np.max(np.abs(tr[:, 2])) * 57.3)
    print(f"naive gap {gap_ms} ms: peak tilt {np.mean(peaks):.1f} deg on average (worst {np.max(peaks):.1f})")
