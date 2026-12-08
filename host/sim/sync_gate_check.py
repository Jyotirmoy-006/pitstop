#!/usr/bin/env python3
"""
Should sync reject a candidate whose answers differ from the controller in charge?
(The tempting gate: "shadow the robot until the answers match".) This script says no.

During sync (pitstopd.c, PH_SYNC) the candidate has taken over the old version's state and
answers on live data. pitstopd reports the mean |u_cand - u_live| over the last 50 ms
(SYNC_TAIL_MS) in the PROMOTED event. Here we measure what that gap is for legitimate
upgrades and for a broken one, over many random starts (noise, kicks, wind):

  - legitimate upgrades differ by several newtons (other gains are the point of an upgrade),
  - a release with a constant 4-5 N bias left in from bench testing differs by about as much,
    and passes the ghost lap: this plant tolerates the bump.

So an equality limit would either reject the demo's own v1 -> v2 upgrade and the AI's
successful controllers, or let the biased one through. Sync therefore gates on what it can
judge on live data (crash, more than 2 late answers, state hand-over) and reports the gap.
    python host/sim/sync_gate_check.py
"""
import numpy as np
import design_and_check as d
import ghost_scenario as g

TAIL = 50          # ms, as SYNC_TAIL_MS
K1 = g.K1


class V2:
    """balance_v2.h: LQR + clamped integral, with a reference governor."""
    K = np.array([18.3705, 17.0776, 95.3197, 24.2965])

    def __init__(self, scale=1.0, ki=7.0042, trim=0.0):
        self.z, self.scale, self.ki, self.trim = 0.0, scale, ki, trim

    def __call__(self, s, t=0.0):
        x = np.clip(s[0], -0.15, 0.15)
        xd = np.clip(s[1], -0.5, 0.5)
        self.z = float(np.clip(self.z + x * d.DT, -0.5, 0.5))
        f = self.scale * (self.K @ np.array([x, xd, s[2], s[3]])) + self.ki * self.z + self.trim
        return float(np.clip(f, -d.FMAX, d.FMAX))


def v1(s, t=0.0):
    return float(np.clip(K1 @ s, -d.FMAX, d.FMAX))


def worst_gap(make_live, make_cand, runs=40, seed=1):
    """Live controller on the plant (noise, a random kick, maybe wind) for 6 s, then a 200 ms
    sync: the candidate gets the state hand-over and answers on the same sensor data."""
    rng = np.random.default_rng(seed)
    worst = 0.0
    for _ in range(runs):
        live, cand = make_live(), make_cand()
        s = np.array([rng.normal(0, 0.05), 0.0, rng.normal(0, 0.01), 0.0])
        wind = rng.choice([0.0, 1.0, -1.0])
        kick_at = rng.integers(0, 6000)
        gaps = []
        for k in range(6200):
            if k == kick_at:
                s[3] += rng.choice([-0.8, 0.8])
            seen = s + rng.standard_normal(4) * g.NOISE
            u = live(seen)
            if k == 6000 and hasattr(live, "z") and hasattr(cand, "z"):
                cand.z = live.z                       # the state hand-over
            if k >= 6000:
                uc = cand(seen)
                if k >= 6200 - TAIL:
                    gaps.append(abs(uc - u))
            s = d.step(s, u, wind, d.NOISE * rng.standard_normal())
            s[0] = max(-d.TRACK, min(d.TRACK, s[0]))
        worst = max(worst, float(np.mean(gaps)))
    return worst


def main():
    pairs = [
        ("v1 -> v2 (the demo upgrade)", lambda: v1, lambda: V2()),
        ("v2 -> v2 (redeploy)", lambda: V2(), lambda: V2()),
        ("v2 -> gains x2 (AI 'recover faster')", lambda: V2(), lambda: V2(scale=2.0)),
        ("v2 -> gains x0.6 (AI 'gentle')", lambda: V2(), lambda: V2(scale=0.6)),
        ("v2 -> Ki x3 (AI 'hold centre')", lambda: V2(), lambda: V2(ki=21.0)),
    ]
    print(f"worst mean |u_cand - u_live| over the last {TAIL} ms of sync, 40 random starts:")
    for name, ml, mc in pairs:
        print(f"  legitimate  {name:40s} {worst_gap(ml, mc):5.2f} N")
    for trim in (4.0, 5.0):
        passed, why = g.ghost_lap(V2(trim=trim))
        w = worst_gap(lambda: V2(), lambda: V2(trim=trim))
        print(f"  biased      v2 + {trim:.0f} N trim{'':27s} {w:5.2f} N   ghost lap "
              f"{'passes' if passed else 'fails'} ({why})")


if __name__ == "__main__":
    main()
