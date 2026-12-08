#!/usr/bin/env python3
"""
Plant-twin mismatch experiment (offline, host only).

The ghost lap screens a candidate on the NOMINAL twin (ghost_scenario.ghost_lap, unchanged).
Each candidate is then run on plants that differ from the twin, with a disturbance sequence the
ghost lap never uses. This asks: when the twin is wrong, does the ghost-lap verdict still hold,
and does the 12 deg guard (switch to the standby, balance v2.0) still catch what it misses?

"Fell" means tilt past 45 deg or the cart reaching the end of the track.
Settings below were fixed before the first run; the output is published as produced
(docs/evidence/mismatch.txt). Not a QNX measurement: this is the Python model of the plant.

    python host/sim/mismatch_check.py
"""
import math
import numpy as np
import design_and_check as d
import ghost_scenario as g

# ---- frozen experiment settings ----
SECONDS = 30.0
KICKS = ((2.0, 1.0), (9.0, -1.0), (21.0, 0.6))          # unseen: ghost lap uses 1/3/15 s, 0.8/1.2
WIND = (4.0, 10.0, -1.5)                                 # unseen: opposite direction, 1.5x stronger
GUARD_DEG = 12.0
SEEDS = (11, 12)
VARIANTS = {   # name: pole mass, half-length, cart mass, cart friction N s/m, sensor delay ticks, actuator gain, noise x
    "nominal (same as twin)": (0.10, 0.50, 1.0, 0.0, 0, 1.0, 1.0),
    "pole mass +20%":         (0.12, 0.50, 1.0, 0.0, 0, 1.0, 1.0),
    "pole mass -20%":         (0.08, 0.50, 1.0, 0.0, 0, 1.0, 1.0),
    "pole length +10%":       (0.10, 0.55, 1.0, 0.0, 0, 1.0, 1.0),
    "pole length -10%":       (0.10, 0.45, 1.0, 0.0, 0, 1.0, 1.0),
    "cart mass +20%":         (0.10, 0.50, 1.2, 0.0, 0, 1.0, 1.0),
    "cart friction 0.5":      (0.10, 0.50, 1.0, 0.5, 0, 1.0, 1.0),
    "sensor delay 3 ms":      (0.10, 0.50, 1.0, 0.0, 3, 1.0, 1.0),
    "actuator 70%":           (0.10, 0.50, 1.0, 0.0, 0, 0.7, 1.0),
    "sensor noise 2x":        (0.10, 0.50, 1.0, 0.0, 0, 1.0, 2.0),
    "combined":               (0.12, 0.55, 1.0, 0.5, 2, 0.8, 1.5),
}


def make_step(mp, l, mc, b):
    tot = mc + mp

    def deriv(x, xd, th, thd, f):
        sn, cs = math.sin(th), math.cos(th)
        temp = (f - b * xd + mp * l * thd * thd * sn) / tot
        thdd = (d.G * sn - cs * temp) / (l * (4.0 / 3.0 - mp * cs * cs / tot))
        return xd, temp - mp * l * thdd * cs / tot, thd, thdd

    def step(s, f, w):
        h = d.DT / d.SUB
        x, xd, th, thd = s
        for _ in range(d.SUB):
            k1 = deriv(x, xd, th, thd, f)
            k2 = deriv(x + .5 * h * k1[0], xd + .5 * h * k1[1], th + .5 * h * k1[2], thd + .5 * h * k1[3], f)
            k3 = deriv(x + .5 * h * k2[0], xd + .5 * h * k2[1], th + .5 * h * k2[2], thd + .5 * h * k2[3], f)
            k4 = deriv(x + h * k3[0], xd + h * k3[1], th + h * k3[2], thd + h * k3[3], f)
            x += h / 6 * (k1[0] + 2 * k2[0] + 2 * k3[0] + k4[0])
            xd += h / 6 * (k1[1] + 2 * k2[1] + 2 * k3[1] + k4[1])
            th += h / 6 * (k1[2] + 2 * k2[2] + 2 * k3[2] + k4[2])
            thd += h / 6 * (k1[3] + 2 * k2[3] + 2 * k3[3] + k4[3]) + w * h
        return [x, xd, th, thd]
    return step


def real_run(make, variant, seed, guard):
    mp, l, mc, b, delay, gain, nx = variant
    step = make_step(mp, l, mc, b)
    rng = np.random.default_rng(seed)
    s = [0.0, 0.0, 0.005, 0.0]
    ctrl, swapped, max_th = make(), None, 0.0
    hist = [list(s)] * (delay + 1)
    sens = np.array(g.NOISE) * nx
    for k in range(int(SECONDS / d.DT)):
        t = k * d.DT
        for kt, dv in KICKS:
            if k == int(round(kt / d.DT)):
                s[3] += dv
        hist = hist[1:] + [list(s)]
        seen = np.array(hist[0]) + rng.standard_normal(4) * sens
        if guard and swapped is None and abs(s[2]) > math.radians(GUARD_DEG):
            swapped, ctrl = t, g.v2()                     # standby takes over in the same tick
        u = gain * float(np.clip(ctrl(seen, t), -d.FMAX, d.FMAX))
        wind = WIND[2] if WIND[0] <= t < WIND[1] else 0.0
        s = step(s, u + wind, d.NOISE * nx * rng.standard_normal())
        s[0] = max(-d.TRACK, min(d.TRACK, s[0]))
        max_th = max(max_th, abs(s[2]))
        if abs(s[2]) > d.FALL_RAD or abs(s[0]) >= d.TRACK:
            why = "tipped over" if abs(s[2]) > d.FALL_RAD else "hit the end of the track"
            return dict(fell=True, at=t, max=math.degrees(max_th), swapped=swapped, why=why)
    return dict(fell=False, at=None, max=math.degrees(max_th), swapped=swapped, why="")


def main():
    print(__doc__.strip().split("\n\n")[0])
    print(f"\nunseen disturbances: kicks {KICKS}, wind {WIND[2]} N from {WIND[0]} to {WIND[1]} s; "
          f"{SECONDS:.0f} s per run; seeds {SEEDS}; guard {GUARD_DEG} deg -> balance v2.0\n")
    tally = dict(runs=0, accepted=0, acc_fell_noguard=0, acc_fell_guard=0, guard_trips=0,
                 rejected=0, rej_ok_noguard=0)
    per = {}
    for name, (make, _) in g.CASES.items():
        ghost = all(g.ghost_lap(make(), sd)[0] for sd in (1, 2, 3))
        role = " (built-in last-resort fallback, not a candidate)" if name == "safety net" else ""
        print(f"{name}{role}: ghost lap on the nominal twin -> {'PASS' if ghost else 'REJECT'}")
        per[name] = [ghost, 0, 0]
        for vname, v in VARIANTS.items():
            for sd in SEEDS:
                a = real_run(make, v, sd, guard=False)
                b = real_run(make, v, sd, guard=True) if ghost else None
                tally["runs"] += 1
                per[name][1] += 1
                per[name][2] += a["fell"]
                if ghost:
                    tally["accepted"] += 1
                    tally["acc_fell_noguard"] += a["fell"]
                    tally["acc_fell_guard"] += b["fell"]
                    tally["guard_trips"] += b["swapped"] is not None
                else:
                    tally["rejected"] += 1
                    tally["rej_ok_noguard"] += not a["fell"]
                r = "fell at %.1f s (%s)" % (a["at"], a["why"]) if a["fell"] else "stayed up"
                gtxt = ""
                if b is not None:
                    gtxt = "; with guard: " + ("fell" if b["fell"] else "up") + \
                           (" (guard tripped at %.1f s)" % b["swapped"] if b["swapped"] is not None else "")
                print(f"   {vname:24s} seed {sd}: max tilt {a['max']:5.1f} deg, {r}{gtxt}")
    print("\nper controller (11 plants x 2 seeds, no guard)")
    for name, (ghost, n, fell) in per.items():
        print(f"  {name:34s} ghost lap {'PASS  ' if ghost else 'REJECT'}  failed {fell}/{n}")
    t = tally
    print("\nsummary (controller x plant x seed runs, safety net included)")
    print(f"  passed the ghost lap: {t['accepted']} runs; fell on the mismatched plant without the guard: "
          f"{t['acc_fell_noguard']}; with the 12 deg guard: {t['acc_fell_guard']} "
          f"(guard tripped in {t['guard_trips']})")
    print(f"  rejected by the ghost lap: {t['rejected']} runs; of these, stayed up anyway (over-cautious "
          f"rejections): {t['rej_ok_noguard']}")


if __name__ == "__main__":
    main()
