#!/usr/bin/env python3
"""
Offline design + validation for the PitStop demo plant (cart-pole "balancing robot").

1. Linearises the exact nonlinear model used by qnx/common/cartpole_model.h
2. Computes discrete LQR gains (1 kHz) for: safety-net, v1, v2 (v2 adds integral action)
3. Simulates every demo scenario and asserts the outcome the demo relies on.

Run:  python host/sim/design_and_check.py
The printed gains are pasted into the controller sources.
"""
import math
import sys
import numpy as np

# ---- plant parameters (must match qnx/common/cartpole_model.h) ----
MC, MP, L, G = 1.0, 0.1, 0.5, 9.81      # cart kg, pole kg, half-length m, gravity
FMAX = 30.0                              # actuator limit N
DT = 0.001                               # control period (1 kHz)
SUB = 4                                  # physics substeps per tick
FALL_RAD = math.radians(45.0)            # beyond this the robot has fallen
TRACK = 2.4                              # m


def deriv(s, f, wind):
    x, xd, th, thd = s
    tot = MC + MP
    sin, cos = math.sin(th), math.cos(th)
    ftot = f + wind
    temp = (ftot + MP * L * thd * thd * sin) / tot
    thdd = (G * sin - cos * temp) / (L * (4.0 / 3.0 - MP * cos * cos / tot))
    xdd = temp - MP * L * thdd * cos / tot
    return np.array([xd, xdd, thd, thdd])


def step(s, f, wind, noise):
    h = DT / SUB
    for _ in range(SUB):
        k1 = deriv(s, f, wind)
        k2 = deriv(s + 0.5 * h * k1, f, wind)
        k3 = deriv(s + 0.5 * h * k2, f, wind)
        k4 = deriv(s + h * k3, f, wind)
        s = s + (h / 6.0) * (k1 + 2 * k2 + 2 * k3 + k4)
        s[3] += noise * h
    return s


def linearise():
    A = np.zeros((4, 4))
    B = np.zeros((4, 1))
    e = 1e-6
    z = np.zeros(4)
    f0 = deriv(z, 0.0, 0.0)
    for i in range(4):
        d = np.zeros(4)
        d[i] = e
        A[:, i] = (deriv(z + d, 0.0, 0.0) - f0) / e
    B[:, 0] = (deriv(z, e, 0.0) - f0) / e
    return A, B


def c2d(A, B, dt):
    n = A.shape[0]
    M = np.zeros((n + 1, n + 1))
    M[:n, :n] = A * dt
    M[:n, n:] = B * dt
    E = np.eye(n + 1)
    term = np.eye(n + 1)
    for k in range(1, 30):
        term = term @ M / k
        E = E + term
    return E[:n, :n], E[:n, n:]


def dlqr(Ad, Bd, Q, R, iters=200000):
    P = Q.copy()
    for _ in range(iters):
        BtP = Bd.T @ P
        K = np.linalg.solve(R + BtP @ Bd, BtP @ Ad)
        Pn = Q + Ad.T @ P @ (Ad - Bd @ K)
        if np.max(np.abs(Pn - P)) < 1e-10:
            P = Pn
            break
        P = Pn
    return np.linalg.solve(R + Bd.T @ P @ Bd, Bd.T @ P @ Ad)


A, B = linearise()
Ad, Bd = c2d(A, B, DT)

K_net = dlqr(Ad, Bd, np.diag([0.5, 0.5, 20.0, 1.0]), np.array([[2.0]]))[0]
K_v1 = dlqr(Ad, Bd, np.diag([1.0, 1.0, 50.0, 2.0]), np.array([[1.0]]))[0]

# v2: augment with integral of cart position (rejects constant wind)
Aa = np.zeros((5, 5)); Aa[:4, :4] = Ad; Aa[4, 4] = 1.0; Aa[4, 0] = DT
Ba = np.zeros((5, 1)); Ba[:4, :] = Bd
K_v2 = dlqr(Aa, Ba, np.diag([20.0, 2.0, 200.0, 10.0, 10.0]), np.array([[0.2]]))[0]


# ---------------- controllers (mirror the C implementations) ----------------
class Lqr:
    def __init__(self, K):
        self.K = K

    def __call__(self, s, t):
        return float(np.clip(-self.K @ s, -FMAX, FMAX))


XCLAMP, VCLAMP, ZCLAMP = 0.15, 0.5, 0.5   # must match balance_v2.h


class LqrI:
    def __init__(self, K):
        self.K = K
        self.z = 0.0

    def __call__(self, s, t):
        # reference governor: act on at most XCLAMP of position error, so taking over a cart
        # that drifted far from centre does not cause a violent re-centering lurch
        e = s.copy()
        e[0] = max(-XCLAMP, min(XCLAMP, e[0]))
        e[1] = max(-VCLAMP, min(VCLAMP, e[1]))
        self.z += e[0] * DT
        self.z = max(-ZCLAMP, min(ZCLAMP, self.z))
        u = -(self.K[:4] @ e) - self.K[4] * self.z
        return float(np.clip(u, -FMAX, FMAX))


class SignFlip(Lqr):
    def __call__(self, s, t):
        return float(np.clip(+self.K @ s, -FMAX, FMAX))


NOISE = 4.0  # rad/s^2 std of angular disturbance (floor vibration); must match CP_NOISE in cartpole_model.h


def run(ctrl_schedule, seconds, s0=None, wind=0.0, kicks=(), noise=NOISE, seed=1,
        envelope_rollback=None):
    """ctrl_schedule: list of (t_start, controller or None). None = no controller (zero force).
    envelope_rollback: (t_from, ctrl_fallback, deg) -> switch to fallback when |th|>deg after t_from."""
    rng = np.random.default_rng(seed)
    s = np.array(s0 if s0 is not None else [0.0, 0.0, math.radians(1.0), 0.0])
    n = int(seconds / DT)
    max_th = 0.0
    fell_at = None
    rolled_at = None
    sched = sorted(ctrl_schedule, key=lambda c: c[0])
    for k in range(n):
        t = k * DT
        ctrl = None
        for ts, c in sched:
            if t >= ts:
                ctrl = c
        if envelope_rollback and rolled_at is None:
            t_from, fb, deg = envelope_rollback
            if t >= t_from and abs(s[2]) > math.radians(deg):
                rolled_at = t
        if rolled_at is not None:
            ctrl = envelope_rollback[1]
        for kt, dv in kicks:
            if abs(t - kt) < DT / 2:
                s[3] += dv
        u = 0.0 if (ctrl is None or fell_at is not None) else ctrl(s, t)
        s = step(s, u, wind, noise * rng.standard_normal())
        if abs(s[2]) > FALL_RAD and fell_at is None:
            fell_at = t
        max_th = max(max_th, abs(s[2]))
        s[0] = max(-TRACK, min(TRACK, s[0]))
    return dict(fell_at=fell_at, max_th_deg=math.degrees(max_th), final=s, rolled_at=rolled_at)


class TimeBomb(LqrI):
    def __init__(self, K, t_bomb):
        super().__init__(K)
        self.t_bomb = t_bomb

    def __call__(self, s, t):
        return FMAX if t >= self.t_bomb else super().__call__(s, t)


def check(name, cond, detail):
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}: {detail}")
    return cond


def fmt(v):
    return ", ".join(f"{x:.4f}" for x in v)


GHOST_KICKS = ((0.5, 0.8), (1.5, -0.8))


def main():
    print("Linearised A:\n", np.round(A, 4))
    print("B:", np.round(B.T, 4))
    print("K_net =", fmt(K_net))
    print("K_v1  =", fmt(K_v1))
    print("K_v2  =", fmt(K_v2))

    ok = True
    print("\nScenario checks")

    r = run([(0, Lqr(K_net))], 10, kicks=((2, 0.8),))
    ok &= check("safety net holds + survives kick", r["fell_at"] is None, f"max tilt {r['max_th_deg']:.2f} deg")

    r = run([(0, Lqr(K_v1))], 3, kicks=GHOST_KICKS)
    ok &= check("v1 passes ghost lap", r["fell_at"] is None and r["max_th_deg"] < 12, f"max tilt {r['max_th_deg']:.2f} deg")

    r = run([(0, LqrI(K_v2))], 3, kicks=GHOST_KICKS)
    ok &= check("v2 passes ghost lap", r["fell_at"] is None and r["max_th_deg"] < 12, f"max tilt {r['max_th_deg']:.2f} deg")

    r1 = run([(0, Lqr(K_v1))], 20, wind=1.0)
    r2 = run([(0, LqrI(K_v2))], 20, wind=1.0)
    ok &= check("wind: v1 drifts off centre, v2 holds centre",
                abs(r1["final"][0]) > 0.3 and abs(r2["final"][0]) < 0.05,
                f"v1 x={r1['final'][0]:.3f} m, v2 x={r2['final'][0]:.3f} m")

    r = run([(0, SignFlip(K_v2[:4]))], 3, kicks=GHOST_KICKS)
    ok &= check("sign-flip candidate fails ghost lap", r["fell_at"] is not None, f"fell at t={r['fell_at']}")

    # naive restart: v1 in control, killed at t=2, v2 needs 1.5 s init -> uncontrolled gap
    r = run([(0, Lqr(K_v1)), (2.0, None), (3.5, LqrI(K_v2))], 6)
    ok &= check("naive restart (1.5 s gap) drops the robot", r["fell_at"] is not None, f"fell at t={r['fell_at']}")

    # pitstop: v1 -> v2 at a tick boundary, no gap
    r = run([(0, Lqr(K_v1)), (2.0, LqrI(K_v2))], 6, kicks=((4, 0.8),))
    ok &= check("pitstop hand-off v1->v2 is seamless", r["fell_at"] is None, f"max tilt {r['max_th_deg']:.2f} deg")

    # v1 let the cart drift far from centre; v2 takes over / runs a ghost lap from there
    for x0 in (0.8, -1.5):
        r = run([(0, LqrI(K_v2))], 6, s0=[x0, 0.0, 0.0, 0.0], kicks=GHOST_KICKS)
        ok &= check(f"v2 from x={x0:+.1f} m: ghost lap stays < 12 deg", r["fell_at"] is None and r["max_th_deg"] < 12,
                    f"max tilt {r['max_th_deg']:.2f} deg, final x {r['final'][0]:+.3f} m")
        r = run([(0, LqrI(K_v2))], 8, s0=[x0, 0.0, 0.0, 0.0])
        ok &= check(f"v2 takeover from x={x0:+.1f} m stays inside 6 deg envelope", r["max_th_deg"] < 6,
                    f"max tilt {r['max_th_deg']:.2f} deg, final x {r['final'][0]:+.3f} m")

    # time bomb after promotion, envelope rollback to v2 standby at 6 deg
    v2 = LqrI(K_v2)
    r = run([(0, v2), (1.0, TimeBomb(K_v2, 5.0))], 9, envelope_rollback=(1.0, v2, 6.0))
    ok &= check("time-bomb caught by envelope, rollback recovers", r["fell_at"] is None and r["rolled_at"] is not None,
                f"rollback at t={r['rolled_at']}, max tilt {r['max_th_deg']:.2f} deg")

    print("\nALL CHECKS PASSED" if ok else "\nSOME CHECKS FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
