#!/usr/bin/env python3
"""
UI MOCK ONLY - NOT QNX. Serves web/index.html with fake telemetry that imitates pitstopd,
so the dashboard can be developed before QNX SDP is installed. Never use it in the demo video.

    python host/mock/mock_server.py      ->  http://localhost:8090
"""
import json
import math
import random
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

WEB = Path(__file__).resolve().parents[2] / "web" / "index.html"
MC, MP, L, G, FMAX, DT = 1.0, 0.1, 0.5, 9.81, 30.0, 0.001
K = {
    "net": (0.4977, 1.4235, 28.3202, 7.1764, 0.0),
    "1.0": (0.9950, 2.3625, 33.4247, 8.4382, 0.0),
    "2.0": (18.3705, 17.0776, 95.3197, 24.2965, 7.0042),
}
BINS = {"balance_v1": "1.0", "balance_v2": "2.0", "v3_crash": "3.0-crash", "v3_slow": "3.0-slow",
        "v3_signflip": "3.0-signflip", "v3_timebomb": "3.0-timebomb"}


def deriv(s, f):
    x, xd, th, thd = s
    tot = MC + MP
    temp = (f + MP * L * thd * thd * math.sin(th)) / tot
    thdd = (G * math.sin(th) - math.cos(th) * temp) / (L * (4 / 3 - MP * math.cos(th) ** 2 / tot))
    return [xd, temp - MP * L * thdd * math.cos(th) / tot, thd, thdd]


def step(s, f):
    if abs(s[2]) > 0.785:
        f = 0.0
    d = deriv(s, max(-FMAX, min(FMAX, f)))
    s = [a + DT * b for a, b in zip(s, d)]
    s[3] += 4.0 * DT * random.gauss(0, 1)
    s[0] = max(-2.4, min(2.4, s[0]))
    s[2] = max(-1.93, min(1.93, s[2]))   # rod rests on the rail tray (cartpole_model.h CP_FLOOR)
    return s


class Ctl:
    def __init__(self, version, pid):
        self.v, self.pid, self.z, self.calls, self.inctl = version, pid, 0.0, 0, 0

    def __call__(self, s, incontrol=False):
        self.calls += 1
        self.inctl += incontrol
        base = self.v.split("-")[0]
        k = K.get(base, K["2.0"])
        if base == "3.0":
            k = K["2.0"]
        th, thd = s[2], s[3]
        if self.v.endswith("signflip"):
            th, thd = -th, -thd
        if self.v.endswith("crash") and self.calls >= 1500:
            raise RuntimeError("SIGSEGV")
        if self.v.endswith("slow") and self.calls % 200 == 0:
            raise TimeoutError
        if self.v.endswith("timebomb") and self.inctl > 4000:
            return FMAX
        x, xd = s[0], s[1]
        if k is K["2.0"]:   # same reference governor as balance_v2.h
            x, xd = max(-0.15, min(0.15, x)), max(-0.5, min(0.5, xd))
            self.z = max(-0.5, min(0.5, self.z + x * DT))
        return k[0] * x + k[1] * xd + k[2] * th + k[3] * thd + k[4] * self.z

    def info(self):
        return {"n": "balance", "v": self.v, "pid": self.pid, "calls": self.calls, "miss": 0,
                "lat": 18 + random.random() * 6, "latmax": 41.0}


class Sim:
    def __init__(self):
        self.lock = threading.Lock()
        self.s = [0, 0, 0.02, 0]
        self.wind = 0.0
        self.tick = 0
        self.act = self.sb = self.cand = None
        self.ph, self.ph_t, self.watch_until = 0, 0, 0
        self.ghost, self.gk, self.gmax, self.gmiss = [0, 0, 0, 0], 0, 0.0, 0
        self.ev, self.prom, self.rej, self.rb, self.fo = [], 0, 0, 0, 0
        self.safety, self.load, self.pid, self.naive, self.gap = True, False, 4000, False, 0

    def log(self, level, msg):
        self.ev.append({"s": len(self.ev) + 1, "t": self.tick / 1000, "l": level, "m": msg})

    def command(self, c):
        p = c.split()
        with self.lock:
            if p[0] in ("deploy", "naive") and len(p) > 1 and p[1] in BINS:
                if self.cand:
                    return False
                self.pid += 7
                self.cand = Ctl(BINS[p[1]], self.pid)
                self.naive = p[0] == "naive"
                if self.naive:
                    self.act = self.sb = None
                    self.safety = False
                    self.log(2, f"NAIVE restart: old controller stopped, starting {p[1]} (no PitStop)")
                else:
                    self.log(0, f"deploy {p[1]}: spawned pid {self.pid}, old version stays in control")
                self.ph, self.ph_t = (5 if self.naive else 1), self.tick
            elif p[0] == "kick":
                self.s[3] += float(p[1])
                self.log(0, f"operator kicked the robot ({float(p[1]):.1f} rad/s)")
            elif p[0] == "wind":
                self.wind = float(p[1])
            elif p[0] == "reset":
                self.s = [0, 0, 0.02, 0]
            elif p[0] == "kill" and self.act:
                self.log(2, f"operator: kill -9 active (pid {self.act.pid})")
                self.act.pid = -1
            elif p[0] == "load":
                self.load = p[1] == "on"
            else:
                return False
            return True

    def reject(self, why):
        self.log(3, f"REJECTED balance v{self.cand.v}: {why}. Robot never noticed.")
        self.cand, self.ph = None, 0
        self.rej += 1

    def run_tick(self):
        with self.lock:
            self.tick += 1
            s, u, src = self.s, None, 0
            if self.act and self.act.pid == -1:
                self.log(3, f"balance v{self.act.v} DIED at tick {self.tick} -> "
                            f"{'standby' if self.sb else 'safety net'} took over in the same tick")
                self.act, self.sb = self.sb, None
                self.fo += 1
            if self.act:
                try:
                    u, src = self.act(s, True), 1
                except Exception:
                    self.log(3, f"balance v{self.act.v} DIED -> safety net")
                    self.act = None
            if u is None and self.safety:
                k = K["net"]
                u, src = k[0] * s[0] + k[1] * s[1] + k[2] * s[2] + k[3] * s[3], 3
            if self.tick < self.watch_until and abs(s[2]) > 0.1047:
                self.log(3, f"ROLLBACK: balance v{self.act.v} left the envelope (tilt {math.degrees(s[2]):.1f} deg)"
                            f" -> balance v{self.sb.v if self.sb else '?'} back in control at tick {self.tick}")
                self.act, self.sb, self.watch_until = self.sb, None, 0
                self.rb += 1
                self.ph = 0
            self.s = step(s, (u or 0.0) + self.wind)
            if self.sb:
                self.sb(self.s)
            self.pipeline()
            self.src = src
            self.u = u or 0.0

    def pipeline(self):
        el = self.tick - self.ph_t
        if self.ph == 1 and el > 1500:
            self.ph, self.ph_t, self.ghost, self.gk, self.gmax, self.gmiss = 2, self.tick, list(self.s), 0, 0, 0
            self.log(0, f"balance v{self.cand.v} ready -> GHOST LAP: driving a digital twin, kicks at 0.5 s and 1.5 s")
        elif self.ph == 2:
            try:
                uc = self.cand(self.ghost)
            except TimeoutError:
                uc, self.gmiss = 0.0, self.gmiss + 1
            except Exception:
                return self.reject(f"crashed during ghost lap at t={self.gk / 1000:.2f} s")
            if self.gk == 500:
                self.ghost[3] += 0.8
            if self.gk == 1500:
                self.ghost[3] -= 0.8
            self.ghost = step(self.ghost, uc)
            self.gk += 1
            self.gmax = max(self.gmax, abs(self.ghost[2]))
            if self.gmiss > 5:
                self.reject("missed 6 deadlines (budget 300 us, worst 3012 us)")
            elif abs(self.ghost[2]) > 0.2094:
                self.reject(f"ghost twin tipped to {math.degrees(self.ghost[2]):.1f} deg at t={self.gk / 1000:.2f} s")
            elif self.gk >= 3000:
                self.ph, self.ph_t = 3, self.tick
                self.cand.z = self.act.z if self.act else 0.0
                self.log(1, f"ghost lap PASSED (max tilt {math.degrees(self.gmax):.1f} deg, {self.gmiss} misses) -> SYNC")
        elif self.ph == 3 and el >= 200:
            old = f"balance v{self.act.v}" if self.act else "safety-net"
            self.sb, self.act, self.cand = self.act, self.cand, None
            self.ph, self.ph_t, self.watch_until = 4, self.tick, self.tick + 5001
            self.prom += 1
            self.log(1, f"PROMOTED balance v{self.act.v} at tick {self.tick + 1}, replacing {old}. Ticks without control so far: 0")
        elif self.ph == 4 and self.tick >= self.watch_until:
            self.ph, self.watch_until = 0, 0
            self.log(1, f"balance v{self.act.v} confirmed after 5 s watch")
        elif self.ph == 5 and el > 1500:
            self.act, self.cand, self.ph, self.safety = self.cand, None, 0, True
            fell = abs(self.s[2]) > 0.785
            self.log(3 if fell else 2, f"naive restart done: robot had NO controller for {el} ms"
                                       + (" -> it fell" if fell else ""))
            self.gap = el

    def frame(self, seen):
        with self.lock:
            s = self.s
            ph = self.ph
            pp = {1: (self.tick - self.ph_t) / 1500, 2: self.gk / 3000, 3: (self.tick - self.ph_t) / 200,
                  4: (self.tick - self.ph_t) / 5000, 5: (self.tick - self.ph_t) / 1500}.get(ph, 0)
            jit = (40 if self.load else 12) + random.random() * 8
            d = {"tick": self.tick, "t": self.tick / 1000, "x": s[0], "xd": s[1], "th": s[2], "thd": s[3],
                 "f": self.u, "fallen": int(abs(s[2]) > 0.785), "src": self.src, "jit": jit, "jitmax": jit + 9,
                 "lat": 18 + random.random() * 8, "p99": 31.0, "latmax": 44.0, "miss": 0, "fo": self.fo,
                 "rb": self.rb, "safety": int(self.safety), "watch": int(self.tick < self.watch_until),
                 "wp": max(0, 1 - (self.watch_until - self.tick) / 5000) if self.tick < self.watch_until else 0,
                 "act": self.act.info() if self.act else None, "sb": self.sb.info() if self.sb else None,
                 "ph": ph, "pp": pp, "cand": self.cand.info() if self.cand else None,
                 "ghost": {"on": int(ph == 2), "t": self.gk / 1000, "x": self.ghost[0], "th": self.ghost[2],
                           "f": 0, "max": math.degrees(self.gmax)},
                 "prom": self.prom, "rej": self.rej, "load": int(self.load), "gap": self.gap,
                 "ev": [e for e in self.ev if e["s"] > seen][-16:]}
            return d, len(self.ev)


SIM = Sim()


def physics():
    nxt = time.perf_counter()
    while True:
        for _ in range(10):
            SIM.run_tick()
        nxt += 0.01
        time.sleep(max(0, nxt - time.perf_counter()))


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path in ("/", "/index.html"):
            body = WEB.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            seen = max(0, len(SIM.ev) - 20)
            try:
                while True:
                    d, seen = SIM.frame(seen)
                    self.wfile.write(f"data: {json.dumps(d)}\n\n".encode())
                    self.wfile.flush()
                    time.sleep(0.033)
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                return
        else:
            self.send_error(404)

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        cmd = self.rfile.read(n).decode(errors="replace").strip()
        ok = SIM.command(cmd) if cmd else False
        self.send_response(200 if ok else 409)
        self.end_headers()
        self.wfile.write(b"ok\n" if ok else b"refused\n")


if __name__ == "__main__":
    SIM.log(0, "MOCK telemetry (not QNX) - UI development only")
    SIM.command("deploy balance_v1")
    threading.Thread(target=physics, daemon=True).start()
    print("UI mock (NOT QNX) on http://localhost:8090")
    ThreadingHTTPServer(("127.0.0.1", 8090), H).serve_forever()
