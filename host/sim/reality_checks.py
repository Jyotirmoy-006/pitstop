#!/usr/bin/env python3
"""
Reality checks on PitStop's claims, using the same plant model, noise and controllers as QNX.

  1. Naive restart: how long a gap without control does the robot survive?
  2. Slow failures: can a controller pass the 3 s ghost lap and the 5 s watch, then fall later?
  3. Goal measurement: how much does sampling telemetry at ~30 Hz under-read the peak motor force?
  4. Time bomb: how far does the robot tilt before the envelope rollback catches it?

    python host/sim/reality_checks.py
"""
import math
import numpy as np
import design_and_check as d

K1 = np.array([0.9950, 2.3625, 33.4247, 8.4382])
K2 = d.K_v2
rng = np.random.default_rng(11)


def sim(ctrl, seconds, s0=(0, 0, 0.005, 0), wind=0.0, kicks=(), hold_ms=20, gap=None):
    """ctrl(s, t) -> force or None. gap=(t0, t1): no commands; plant holds the last one hold_ms."""
    s = np.array(s0, dtype=float)
    last_u, last_t = 0.0, 0.0
    trace = []
    for i in range(int(seconds / d.DT)):
        t = i * d.DT
        for kt, dv in kicks:
            if abs(t - kt) < d.DT / 2:
                s[3] += dv
        u = None if (gap and gap[0] <= t < gap[1]) else ctrl(s, t)
        if u is not None:
            last_u, last_t = u, t
        applied = last_u if (t - last_t) * 1000 <= hold_ms else 0.0
        if abs(s[2]) > d.FALL_RAD:
            applied = 0.0
        s = d.step(s, applied + wind, 0.0, d.NOISE * rng.standard_normal())
        s[0] = max(-d.TRACK, min(d.TRACK, s[0]))
        trace.append((t, s[0], s[2], applied))
    return np.array(trace)


def lqr(k):
    return lambda s, t: float(np.clip(k @ s, -d.FMAX, d.FMAX))


def lqr_i(k, ki):
    z = [0.0]

    def c(s, t):
        z[0] = max(-5.0, min(5.0, z[0] + s[0] * d.DT))
        return float(np.clip(k @ s + ki * z[0], -d.FMAX, d.FMAX))
    return c


def fell(tr):
    idx = np.where(np.abs(tr[:, 2]) > d.FALL_RAD)[0]
    return None if len(idx) == 0 else tr[idx[0], 0]


print("1. Naive restart: robot survives a gap of ... (v1 in control, 20 ms command hold, 20 trials each)")
for gap_ms in (50, 100, 150, 200, 300, 500, 800, 1500):
    falls = 0
    for _ in range(20):
        tr = sim(lqr(K1), 4.0, gap=(1.0, 1.0 + gap_ms / 1000))
        falls += fell(tr) is not None
    print(f"   gap {gap_ms:5d} ms: fell in {falls:2d}/20")

print("\n2. Slow failures: v1 + integral gain Ki, no wind. Passes a 3 s ghost lap (< 12 deg)? "
      "Inside 6 deg during the 5 s watch? Falls later?")
for ki in (0.5, 2.0, 4.0, 8.0):
    g = sim(lqr_i(K1, ki), 3.0, kicks=((0.5, 0.8), (1.5, -0.8)))
    ghost_ok = np.max(np.abs(g[:, 2])) < math.radians(12)
    tr = sim(lqr_i(K1, ki), 60.0)
    w = tr[(tr[:, 0] >= 0.2) & (tr[:, 0] < 5.2)]
    watch_ok = np.max(np.abs(w[:, 2])) < math.radians(6)
    late = fell(tr)
    peak_after = np.max(np.abs(tr[tr[:, 0] >= 5.2][:, 2])) * 57.3
    print(f"   Ki={ki:4.1f}: ghost {'PASS' if ghost_ok else 'fail'}, watch {'PASS' if watch_ok else 'fail'}, "
          f"after watch: max tilt {peak_after:5.1f} deg, {'FELL at %.1f s' % late if late else 'stayed up'}")

print("\n3. Peak motor force after a 0.8 rad/s kick: true 1 kHz peak vs. sampled every 33 ms (30 Hz)")
errs = []
for trial in range(30):
    tr = sim(lqr(K1), 3.0, kicks=((1.0, 0.8),))
    true_peak = np.max(np.abs(tr[:, 3]))
    off = rng.integers(0, 33)
    sampled = np.max(np.abs(tr[off::33, 3]))
    errs.append(1 - sampled / true_peak)
errs = np.array(errs)
print(f"   30 Hz sampling under-reads the peak by {errs.mean() * 100:.0f}% on average "
      f"(worst {errs.max() * 100:.0f}%, best {errs.min() * 100:.0f}%)")

print("\n4. Time bomb (v2, full 30 N push 4 s after taking control), rollback to v2 at 6 deg:")
peaks, rec = [], []
for _ in range(20):
    state = {"rolled": None}
    base = lqr_i(K2[:4].copy() * 0 + K2[:4], 0)

    v2 = d.LqrI(K2)

    def ctrl(s, t, v2=v2, st=state):
        if st["rolled"] is None and t >= 4.0 and abs(s[2]) > math.radians(6):
            st["rolled"] = t
        if t >= 4.0 and st["rolled"] is None:
            return d.FMAX
        return v2(s, t)
    tr = sim(ctrl, 8.0)
    peaks.append(np.max(np.abs(tr[tr[:, 0] >= 4.0][:, 2])) * 57.3)
    rec.append(state["rolled"] - 4.0 if state["rolled"] else float("nan"))
print(f"   bad push detected after {np.nanmean(rec) * 1000:.0f} ms on average; peak tilt "
      f"{np.mean(peaks):.1f} deg (worst {np.max(peaks):.1f} deg); robot fell in "
      f"{sum(p > 45 for p in peaks)}/20 runs")
