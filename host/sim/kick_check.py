#!/usr/bin/env python3
"""
Which gain changes make the robot gentler / faster after a push? Same plant and noise as QNX.
Measures, after a 0.8 rad/s kick, the peak motor force and the time until the pole is back
within 2 deg and stays there for 0.3 s. Averages 6 kicks per controller.

    python host/sim/kick_check.py
"""
import math
import numpy as np
import design_and_check as d

BASE = np.array([0.9950, 2.3625, 33.4247, 8.4382])


def response(k, kick=0.8, repeats=6, seed=5):
    rng = np.random.default_rng(seed)
    peaks, recs, tilts, fell = [], [], [], False
    for _ in range(repeats):
        s = np.array([0.0, 0.0, 0.0, 0.0])
        for _ in range(1000):                       # 1 s settle
            s = d.step(s, float(np.clip(k @ s, -d.FMAX, d.FMAX)), 0.0, d.NOISE * rng.standard_normal())
        s[3] += kick
        peak, last_out, below, tmax = 0.0, 0.0, 0.0, 0.0
        for i in range(4000):
            u = float(np.clip(k @ s, -d.FMAX, d.FMAX))
            peak = max(peak, abs(u))
            s = d.step(s, u, 0.0, d.NOISE * rng.standard_normal())
            th = abs(math.degrees(s[2]))
            tmax = max(tmax, th)
            if th > 2.0:
                last_out, below = i * d.DT, 0.0
            else:
                below += d.DT
            if abs(s[2]) > d.FALL_RAD:
                fell = True
                break
        peaks.append(peak)
        recs.append(last_out)
        tilts.append(tmax)
    return float(np.mean(peaks)), float(np.mean(recs)), float(np.mean(tilts)), fell


if __name__ == "__main__":
    variants = {
        "stock v1": BASE,
        "rate gain x0.7": BASE * [1, 1, 1, 0.7],
        "rate gain x0.6": BASE * [1, 1, 1, 0.6],
        "rate x0.7, angle x0.9": BASE * [1, 1, 0.9, 0.7],
        "rate x0.5": BASE * [1, 1, 1, 0.5],
        "pos+vel gains x0.5": BASE * [0.5, 0.5, 1, 1],
        "rate x1.5": BASE * [1, 1, 1, 1.5],
        "angle x1.3, rate x1.5": BASE * [1, 1, 1.3, 1.5],
        "angle x1.5, rate x2": BASE * [1, 1, 1.5, 2.0],
        "angle x2, rate x2": BASE * [1, 1, 2.0, 2.0],
    }
    print(f"{'controller':24s} {'peak force N':>12s} {'back <2deg s':>13s} {'max tilt':>9s}")
    for name, k in variants.items():
        p, r, t, fell = response(np.array(k))
        print(f"{name:24s} {p:12.2f} {r:13.2f} {t:8.2f}°{'  FELL' if fell else ''}")
