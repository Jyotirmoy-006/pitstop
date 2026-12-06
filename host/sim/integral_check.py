#!/usr/bin/env python3
"""
How well does v1 + an integral of x hold the centre under a 1 N side wind?
Starts where v1 leaves the cart under wind (about -1 m) and reports the mean |x| over the window
pitcrew measures (seconds 5..15 after the new controller takes over).

    python host/sim/integral_check.py
"""
import math
import numpy as np
import design_and_check as d

K1 = np.array([0.9950, 2.3625, 33.4247, 8.4382])
rng = np.random.default_rng(3)


def trial(ki, seconds=15.0, x0=-1.0, start=5.0):
    s = np.array([x0, 0.0, 0.0, 0.0])
    z, xs, th_max = 0.0, [], 0.0
    for k in range(int(seconds / d.DT)):
        z = max(-5.0, min(5.0, z + s[0] * d.DT))
        u = float(np.clip(K1 @ s + ki * z, -d.FMAX, d.FMAX))
        s = d.step(s, u, 1.0, d.NOISE * rng.standard_normal())
        s[0] = max(-d.TRACK, min(d.TRACK, s[0]))
        if k * d.DT >= start:
            xs.append(abs(s[0]))
        th_max = max(th_max, abs(s[2]))
    return sum(xs) / len(xs), math.degrees(th_max)


if __name__ == "__main__":
    import sys
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 15.0
    start = float(sys.argv[2]) if len(sys.argv) > 2 else 5.0
    for ki in (0.05, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.8, 1.0, 2.0):
        mx, th = trial(ki, seconds, start=start)
        print(f"Ki={ki:4.2f}: mean |x| over {start:.0f}..{seconds:.0f} s = {mx:.3f} m   max tilt {th:5.2f} deg"
              f"   {'MEETS goal (<0.15 m)' if mx < 0.15 else ''}")
