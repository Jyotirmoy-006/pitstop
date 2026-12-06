#!/usr/bin/env python3
"""
The extended ghost lap, offline. Mirrors pitstopd.c ghost_step() so the scenario can be checked
against every controller before it goes onto QNX.

Scenario (twin time, 24 s; pitstopd runs it at 4x real time, about 6 s on the wall clock):
   1.0 s  kick +0.8 rad/s          3.0 s  kick -0.8 rad/s
   5-13 s steady side wind 1.0 N   15.0 s kick +1.2 rad/s (1.5x)
  16-24 s quiet: is any oscillation growing?
Candidate sees the state with sensor noise (angle 0.1 deg, rate 0.6 deg/s, position 1 mm).
Rejected if: tilt > 12 deg, cart past +-2.2 m (end stop), or tilt RMS grows from 16-20 s to
20-24 s by more than 1.5x while above 1.5 deg.

    python host/sim/ghost_scenario.py
"""
import math
import numpy as np
import design_and_check as d

LEN, WIND_ON, WIND_OFF = 24.0, 5.0, 13.0
KICKS = ((1.0, 0.8), (3.0, -0.8), (15.0, 1.2))
NOISE = (0.001, 0.0, 0.00175, 0.0105)          # std of x, xd, th, thd seen by the candidate
K1 = np.array([0.9950, 2.3625, 33.4247, 8.4382])


def ghost_lap(ctrl, seed=3):
    rng = np.random.default_rng(seed)
    s = np.array([0.0, 0.0, 0.005, 0.0])
    ss1 = ss2 = 0.0
    n1 = n2 = 0
    max_th = 0.0
    for k in range(int(LEN / d.DT)):
        t = k * d.DT
        for kt, dv in KICKS:
            if k == int(round(kt / d.DT)):
                s[3] += dv
        seen = s + rng.standard_normal(4) * NOISE
        u = float(np.clip(ctrl(seen, t), -d.FMAX, d.FMAX))
        wind = 1.0 if WIND_ON <= t < WIND_OFF else 0.0
        s = d.step(s, u, wind, d.NOISE * rng.standard_normal())
        s[0] = max(-d.TRACK, min(d.TRACK, s[0]))
        th = abs(s[2])
        max_th = max(max_th, th)
        if th > math.radians(12):
            return False, f"tipped to {math.degrees(th):.1f} deg at t={t:.2f} s"
        if abs(s[0]) > 2.2:
            return False, f"ran into the end stop at t={t:.2f} s"
        if 16 <= t < 20:
            ss1 += th * th; n1 += 1
        elif t >= 20:
            ss2 += th * th; n2 += 1
    r1, r2 = math.degrees(math.sqrt(ss1 / n1)), math.degrees(math.sqrt(ss2 / n2))
    if r2 > 1.5 * r1 and r2 > 1.5:
        return False, f"oscillation growing ({r1:.1f} -> {r2:.1f} deg rms)"
    return True, f"max tilt {math.degrees(max_th):.1f} deg, settle rms {r2:.2f} deg"


def lin(k):
    return lambda s, t: float(k @ s)


def lin_i(k, ki):
    z = [0.0]

    def c(s, t):
        z[0] = max(-5.0, min(5.0, z[0] + s[0] * d.DT))
        return float(k @ s + ki * z[0])
    return c


def v2():
    c = d.LqrI(d.K_v2)
    return lambda s, t: c(s, t)


CASES = {
    "balance v1.0": (lambda: lin(K1), True),
    "balance v2.0": (v2, True),
    "safety net": (lambda: lin(-d.K_net), True),          # design gains use u = -K s
    "v3 sign-flip": (lambda: lin(K1 * [1, 1, -1, -1]), False),
    "v3 drift (Ki=4)": (lambda: lin_i(K1, 4.0), False),
    "AI centre (Ki=0.2)": (lambda: lin_i(K1, 0.2), True),
    "AI gentle (rate x0.7)": (lambda: lin(K1 * [1, 1, 1, 0.7]), True),
    "AI gentle (rate x0.47, angle 25)": (lambda: lin(np.array([0.995, 2.3625, 25.0, 4.0])), False),
    "AI kicks (angle+rate x2)": (lambda: lin(K1 * [2, 1.5, 2, 2]), True),
}

if __name__ == "__main__":
    print(f"{'controller':34s} {'expected':9s} result")
    ok_all = True
    for name, (make, should_pass) in CASES.items():
        results = [ghost_lap(make(), seed) for seed in (1, 2, 3)]
        passed = sum(r[0] for r in results)
        ok = (passed == 3) if should_pass else (passed == 0)
        ok_all &= ok
        print(f"{name:34s} {'pass' if should_pass else 'reject':9s} {passed}/3 passed   "
              f"{'' if ok else 'UNEXPECTED  '}{results[0][1]}")
    print("\nscenario behaves as intended" if ok_all else "\nSCENARIO NEEDS WORK")
