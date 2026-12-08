#!/usr/bin/env python3
"""
AI pit crew for PitStop: a local language model writes a new controller for the live robot,
and PitStop on QNX decides whether it may drive.

    python3 host/pitcrew/pitcrew.py serve                 take goals from the dashboard
    python3 host/pitcrew/pitcrew.py run "hold the centre"  one goal from the command line
    python3 host/pitcrew/pitcrew.py run preset:centre
    python3 host/pitcrew/pitcrew.py presets

Pipeline per attempt (up to 3; every failure reason is fed back to the model):
    1. prompt the model with the controller in charge, the goal and the last failure
    2. sandbox: the body must be straight-line C with no loops, pointers, I/O or foreign calls
    3. compile with qcc for QNX 8.0
    4. copy to the target and `deploy` through /dev/pitstop: start-up, ghost lap on the digital
       twin, sync, promotion at a tick boundary, 5 s watch with automatic rollback
    5. for presets with a measurable goal: measure the live robot and check the goal

Runs on the development host (WSL2 Ubuntu). Python standard library only. The model is served by
Ollama on 127.0.0.1:11434. Nothing leaves the laptop.

SPDX-License-Identifier: MIT
"""
import argparse
import json
import os
import re
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from sandbox import SandboxError, check, extract_body  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
TEMPLATE = REPO / "qnx" / "controllers" / "ai_template.c"
GEN_DIR = REPO / "qnx" / "ai_build"
BIN_DIR = REPO / "build" / "x86_64"
SDP_ENV = Path(os.environ.get("QNX_SDP", Path.home() / "qnx800")) / "qnxsdp-env.sh"
TARGET = os.environ.get("PITSTOP_URL", "http://127.0.0.1:8080")
OLLAMA = os.environ.get("OLLAMA_URL", "http://127.0.0.1:11434")
SSH_KEY = Path.home() / ".ssh" / "id_ed25519"
SSH_OPTS = ["-i", str(SSH_KEY), "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
            "-o", "LogLevel=ERROR", "-P", "2222"]
MAX_ATTEMPTS = 3
CENTRE_GOAL_M = 0.3   # v1 sits ~1 m off centre in a 1 N wind; host/sim/integral_check.py

# ------------------------------------------------------------------ bodies of the stock controllers
STOCK_BODIES = {
    "1.0": "return 0.9950f * s->x + 2.3625f * s->xd + 33.4247f * s->th + 8.4382f * s->thd;",
    "2.0": """float x = clampf(s->x, -0.15f, 0.15f);
float xd = clampf(s->xd, -0.5f, 0.5f);
mem[0] = clampf(mem[0] + x * dt, -0.5f, 0.5f);
return 18.3705f * x + 17.0776f * xd + 95.3197f * s->th + 24.2965f * s->thd + 7.0042f * mem[0];""",
}

SYSTEM = """You write controller code for a balancing robot (a cart with an inverted pole) that runs on \
the QNX real-time OS at 1000 Hz. You modify the existing controller so it meets the engineer's goal.

You write ONLY the body of this C function:

    float ai_compute(const cp_state_t *s, float dt, float *mem)

Inputs:
  s->x    cart position in m (0 = centre of the track, + = right, track ends at +-2.4 m)
  s->xd   cart velocity in m/s
  s->th   pole angle from upright in rad (+ = leaning right)
  s->thd  pole angular velocity in rad/s
  dt      0.001 s
  mem[0] .. mem[7]  floats that keep their value between calls, start at 0 (integrators, filters)
Return: force on the cart in N (+ = push right). It is clipped to +-F_MAX (30 N).

Physics of this robot:
  - The pole falls toward the side it leans. To catch it the cart must move under it, so when the
    pole leans right (th > 0) the force must be positive. The angle and rate gains are POSITIVE.
  - To bring the cart back to the centre the position gain is also POSITIVE (the cart first tilts
    the pole toward the centre). The same holds for an integral of s->x.
  - Change gains gradually (at most a factor of 3) from the existing controller.

Control engineering notes (use the one that fits the goal):
  - A steady push (wind, slope) leaves a constant position error unless you add integral action:
        mem[0] = clampf(mem[0] + s->x * dt, -5.0f, 5.0f);
    and add  Ki * mem[0]  to the force. With the stock gains, Ki of about 0.2 to 0.4 holds the
    centre; 0.05 is too weak to matter and 0.8 or more makes the cart swing slowly and drift.
  - Less motor force after a push: the force jump right after a push is mostly (rate gain) x (push),
    so lower the s->thd gain. About 0.6x to 0.7x of the stock rate gain cuts the peak force by about
    a third; the pole leans further but stays up. The integral and position gains barely matter here.
  - Faster recovery after a push: raise the angle gain (s->th) AND the rate gain (s->thd) together,
    about 2x each. Raising only one of them, or by less than 1.5x, makes almost no difference.
  - Your code MUST differ from the current controller; copying it does not meet any goal.

Allowed C: float/int locals, + - * /, comparisons, if/else, ?:, return, mem[0]..mem[7], F_MAX and
only these functions: fabsf sinf cosf tanhf sqrtf fminf fmaxf copysignf clampf(v, lo, hi).
Forbidden: loops, pointers, other arrays, #include, other functions, any I/O, static variables.
At most 40 lines. Write float constants with an f suffix.

Answer with exactly one ```c code block containing only the function body, then one line that
starts with WHY: and explains the change in one plain sentence."""

PRESETS = {
    "centre": {
        "text": "Keep the cart at the centre of the track even when a steady side wind pushes it.",
        "setup": ["wind 1.0"],
        "check": "centre",
    },
    "gentle": {
        "text": "Be gentler on the motor: when the robot gets a push, react with clearly less peak "
                "force than now, while staying balanced.",
        "setup": ["wind 0"],
        "check": "gentle",
    },
    "kicks": {
        "text": "Recover faster from kicks: bring the pole back upright more quickly after a push.",
        "setup": ["wind 0"],
        "check": "kicks",
    },
}


def log(msg):
    print(time.strftime("%H:%M:%S"), msg, flush=True)


# ------------------------------------------------------------------ talking to the QNX target
class Target:
    """HTTP client for telemd on the QNX target, with a background telemetry reader."""

    def __init__(self, base=TARGET):
        self.base = base.rstrip("/")
        self.lock = threading.Lock()
        self.last = None
        self.events = []          # all events seen since start, in order
        self.frames = []          # (host_time, frame) ring for measurements
        threading.Thread(target=self._reader, daemon=True).start()
        threading.Thread(target=self._heartbeat, daemon=True).start()

    def _heartbeat(self):
        """Empty status post every 2 s so the dashboard knows the pit crew is alive during long
        steps (model loading, measurements). It carries no fields, so it changes nothing else."""
        while True:
            try:
                self._post("/api/ai/status", "")
            except Exception:  # noqa: BLE001
                pass
            time.sleep(2)

    def _reader(self):
        while True:
            try:
                with urllib.request.urlopen(self.base + "/events", timeout=10) as r:
                    for raw in r:
                        line = raw.decode(errors="replace")
                        if not line.startswith("data: "):
                            continue
                        f = json.loads(line[6:])
                        with self.lock:
                            self.last = f
                            self.events.extend(f.get("ev", []))
                            self.frames.append((time.time(), f))
                            if len(self.frames) > 3000:
                                del self.frames[:1000]
            except Exception:  # noqa: BLE001 - reconnect on anything
                time.sleep(1)

    def frame(self, timeout=10):
        t0 = time.time()
        while time.time() - t0 < timeout:
            with self.lock:
                if self.last is not None:
                    return self.last
            time.sleep(0.1)
        raise RuntimeError(f"no telemetry from {self.base} (is the QNX target running?)")

    def _post(self, path, body):
        req = urllib.request.Request(self.base + path, data=body.encode(), headers={"X-PitStop": "1"}, method="POST")
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, r.read().decode(errors="replace")
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode(errors="replace")

    def cmd(self, line):
        return self._post("/api/cmd", line)

    def note(self, level, text):
        clean = re.sub(r"[^\x20-\x7e]", " ", text)[:90]
        self.cmd(f"note {level} {clean}")

    def status(self, **kv):
        lines = []
        for k, v in kv.items():
            v = re.sub(r"[^\x20-\x7e]", " ", str(v))[:190]
            lines.append(f"{k}={v}")
        self._post("/api/ai/status", "\n".join(lines))

    def code(self, text):
        text = re.sub(r"[^\x20-\x7e\n\t]", " ", text)[:8000]
        self._post("/api/ai/code", text)

    def next_goal(self):
        try:
            with urllib.request.urlopen(self.base + "/api/ai/next", timeout=10) as r:
                if r.status == 200:
                    return r.read().decode(errors="replace").strip()
        except Exception:  # noqa: BLE001
            pass
        return None

    def events_since(self, idx):
        with self.lock:
            return self.events[idx:], len(self.events)

    def mark(self):
        with self.lock:
            return len(self.events)

    def wait_idle(self, timeout=60):
        t0 = time.time()
        while time.time() - t0 < timeout:
            f = self.frame()
            if f["ph"] == 0 and not f["cand"] and not f["watch"]:
                return f
            time.sleep(0.3)
        raise RuntimeError("PitStop stayed busy with another upgrade")

    def kick_response(self, dv=0.8, seconds=4.0, repeats=2, band_deg=2.0):
        """Standard push test: kick the pole (0.8 rad/s, the size the ghost lap already proves
        safe), then measure the peak motor force and the time until the pole is back within
        band_deg for good. Averaged over `repeats` kicks. Same test as host/sim/kick_check.py."""
        runs = []
        for _ in range(repeats):
            time.sleep(1.0)
            t_kick = time.time()
            self.cmd(f"kick {dv}")
            time.sleep(seconds)
            with self.lock:
                fr = [(t - t_kick, f) for (t, f) in self.frames if t >= t_kick]
            if not fr:
                raise RuntimeError("no telemetry during kick test")
            out = [dt for dt, f in fr if abs(f["th"]) * 57.29578 > band_deg]
            runs.append({
                # fpk is pitstopd's 1 kHz peak over the last second; sampling the 30 Hz frames
                # instead under-reads the peak by ~9% on average (host/sim/reality_checks.py)
                "peak_force": max(f.get("fpk", abs(f["f"])) for _, f in fr),
                "recovery_s": max(out) if out else 0.0,
                "max_tilt_deg": max(abs(f["th"]) for _, f in fr) * 57.29578,
                "fallen": any(f["fallen"] for _, f in fr),
            })
            if runs[-1]["fallen"]:
                break
        n = len(runs)
        return {
            "peak_force": sum(r["peak_force"] for r in runs) / n,
            "recovery_s": sum(r["recovery_s"] for r in runs) / n,
            "max_tilt_deg": max(r["max_tilt_deg"] for r in runs),
            "fallen": any(r["fallen"] for r in runs),
        }

    def measure(self, seconds, settle_fraction=0.5):
        """Sample the live robot. mean_abs_x uses only the part after settle_fraction."""
        t0 = time.time()
        time.sleep(seconds)
        with self.lock:
            fr = [f for (t, f) in self.frames if t >= t0]
        if not fr:
            raise RuntimeError("no telemetry during measurement")
        tail = fr[int(len(fr) * settle_fraction):]
        return {
            "mean_abs_x": sum(abs(f["x"]) for f in tail) / len(tail),
            "peak_force": max(abs(f["f"]) for f in fr),
            "max_tilt_deg": max(abs(f["th"]) for f in fr) * 57.29578,
            "fallen": any(f["fallen"] for f in fr),
        }


# ------------------------------------------------------------------ the language model
def ollama_generate(model, system, prompt, temperature, on_text):
    body = {"model": model, "system": system, "prompt": prompt, "stream": True,
            "options": {"temperature": temperature, "num_predict": 700, "num_ctx": 4096}}
    req = urllib.request.Request(OLLAMA + "/api/generate", data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"})
    text = ""
    with urllib.request.urlopen(req, timeout=600) as r:
        for raw in r:
            part = json.loads(raw)
            text += part.get("response", "")
            on_text(text)
            if part.get("done"):
                break
    return text


def describe(check_kind, m):
    """Plain-language measurement of the live robot for the prompt."""
    if not check_kind or not m:
        return ""
    if check_kind == "centre":
        return (f"MEASURED ON THE LIVE ROBOT with this controller and a 1 N side wind: the cart sits "
                f"{m['mean_abs_x']:.2f} m from the centre on average. GOAL NOT MET (needs < {CENTRE_GOAL_M} m).")
    if check_kind == "gentle":
        return (f"MEASURED ON THE LIVE ROBOT with this controller: after a standard push the motor peaks "
                f"at {m['peak_force']:.2f} N. GOAL NOT MET (needs at least 20% less).")
    return (f"MEASURED ON THE LIVE ROBOT with this controller: after a standard push the pole is back "
            f"within 2 deg after {m['recovery_s']:.2f} s. GOAL NOT MET (needs at least 20% faster).")


def build_prompt(base_body, goal, feedback, measured=""):
    p = ["CURRENT CONTROLLER (in control of the robot now, keeps it balanced):", "```c", base_body, "```"]
    if measured:
        p += [measured]
    p += ["", f"GOAL: {goal}"]
    if feedback:
        p += ["", "YOUR PREVIOUS ATTEMPT FAILED. What PitStop on QNX reported:", feedback,
              "Fix the problem. Keep what was right."]
    p += ["", "Write the new function body."]
    return "\n".join(p)


# ------------------------------------------------------------------ build and deploy
def same_logic(a, b):
    """True if two bodies compute the same thing up to whitespace, comments, temporaries and an
    output clamp (the shell clamps to +-F_MAX anyway)."""
    def norm(src):
        src = re.sub(r"//[^\n]*|/\*.*?\*/", "", src, flags=re.DOTALL)
        src = re.sub(r"\s+", "", src)
        # 'float u = EXPR; u = clampf(u,-F_MAX,F_MAX); return u;'  ->  'return EXPR;'
        m = re.fullmatch(r"float(\w+)=([^;]+);(?:\1=clampf\(\1,-F_MAX,F_MAX\);)?return\1;", src)
        if m:
            src = f"return{m.group(2)};"
        m = re.fullmatch(r"returnclampf\((.+),-F_MAX,F_MAX\);", src)
        if m:
            src = f"return{m.group(1)};"
        return src
    return norm(a) == norm(b)


def next_index():
    GEN_DIR.mkdir(parents=True, exist_ok=True)
    nums = [int(m.group(1)) for p in GEN_DIR.glob("ai_*.c") if (m := re.fullmatch(r"ai_(\d+)\.c", p.name))]
    return max(nums, default=0) + 1


def render(n, body, goal, model, attempt):
    src = TEMPLATE.read_text()
    src = (src.replace("@@BODY@@", body).replace("@@GOAL@@", goal.replace("*/", "* /"))
              .replace("@@MODEL@@", model).replace("@@ATTEMPT@@", str(attempt))
              .replace("@@VERSION@@", str(n)))
    path = GEN_DIR / f"ai_{n}.c"
    path.write_text(src)
    return path


def compile_qnx(src, out):
    cmd = (f"source '{SDP_ENV}' >/dev/null && qcc -Vgcc_ntox86_64 -O2 -std=gnu11 -Wall -Wextra "
           f"-Werror=implicit-function-declaration -o '{out}' '{src}' '{REPO}/qnx/libpitctl/pitctl.c' -lm")
    r = subprocess.run(["bash", "-c", cmd], capture_output=True, text=True, timeout=120)
    errs = [ln for ln in (r.stdout + r.stderr).splitlines() if "error" in ln]
    return r.returncode == 0, "\n".join(errs[:6])


def copy_to_target(binary):
    r = subprocess.run(["scp", *SSH_OPTS, str(binary), "root@127.0.0.1:/data/pitstop/bin/"],
                       capture_output=True, text=True, timeout=60)
    if r.returncode != 0:
        raise RuntimeError("scp failed: " + r.stderr.strip()[:200])


def watch_outcome(tgt, mark, n, timeout=45):
    """Follow the QNX event log for ai v<n>. Returns (outcome, detail)."""
    tag_v, tag_bin = f"ai v{n}", f"ai_{n}"
    idx, t0, promoted = mark, time.time(), False
    while time.time() - t0 < timeout:
        evs, idx = tgt.events_since(idx)
        for e in evs:
            m = e["m"]
            if tag_v not in m and tag_bin not in m:
                continue
            if "REJECTED" in m:
                return "rejected", m.split(": ", 1)[-1].replace(". Robot never noticed.", "")
            if "ROLLBACK" in m:
                return "rolled back", m.split(": ", 1)[-1]
            if "DIED" in m or "missed 3 deadlines" in m:
                return "failed live", m
            if "PROMOTED" in m:
                promoted = True
            if promoted and "confirmed" in m:
                return "promoted", m
        time.sleep(0.2)
    return "timeout", "no verdict from PitStop in time"


# ------------------------------------------------------------------ one goal
def run_goal(tgt, goal_in, fast_model, strong_model=""):
    """Attempts 1..N-1 use the fast model; the last attempt escalates to the strong model if set."""
    model = fast_model
    preset = None
    key = goal_in[7:] if goal_in.startswith("preset:") else None
    if key in PRESETS:
        preset = PRESETS[key]
        goal = preset["text"]
    else:
        goal = goal_in
    log(f"goal: {goal}")
    tgt.status(state="starting", goal=goal, model=model, attempt=0, max=MAX_ATTEMPTS, msg="",
               name="", result="")
    tgt.note("info", f"goal received: {goal[:70]}")
    tgt.code("")

    f = tgt.wait_idle()
    baseline = None
    if preset:
        for c in preset["setup"]:
            tgt.cmd(c)
        if preset["check"] == "centre":
            tgt.status(state="measuring", msg="measuring the controller in charge (8 s baseline)")
            baseline = tgt.measure(8, 0.5)
        elif preset["check"]:
            tgt.status(state="measuring", msg="letting the robot settle, then one standard kick (baseline)")
            time.sleep(6)       # setup (e.g. wind off) must settle before the baseline means anything
            baseline = tgt.kick_response()
        if baseline:
            log(f"baseline: {baseline}")
    prev_metrics = baseline
    f = tgt.frame()
    active = f["act"]
    base_ver = active["v"] if active else "1.0"
    base_body = STOCK_BODIES.get(base_ver)
    if base_body is None and active and active["n"] == "ai":
        meta = GEN_DIR / f"ai_{base_ver}.json"
        base_body = json.loads(meta.read_text())["body"] if meta.exists() else None
    if base_body is None:
        base_body = STOCK_BODIES["1.0"]
    base_label = f"{active['n']} v{base_ver}" if active else "safety net"

    feedback = ""
    for attempt in range(1, MAX_ATTEMPTS + 1):
        if attempt == MAX_ATTEMPTS and strong_model and strong_model != fast_model:
            model = strong_model
            tgt.note("info", f"escalating the last attempt to the stronger model {model}")
        tgt.status(model=model)
        n = next_index()
        rec = {"n": n, "goal": goal, "model": model, "attempt": attempt, "base": base_label,
               "feedback_in": feedback}
        # ---- 1. model
        tgt.status(state="thinking", attempt=attempt, name=f"ai v{n}",
                   msg=f"{model} is writing a controller (based on {base_label})")
        log(f"attempt {attempt}: asking {model}")
        last_push = [0.0]

        def stream(text):
            if time.time() - last_push[0] > 0.4:
                tgt.code(text)
                last_push[0] = time.time()

        t0 = time.time()
        try:
            measured = describe(preset["check"] if preset else None, prev_metrics)
            answer = ollama_generate(model, SYSTEM, build_prompt(base_body, goal, feedback, measured),
                                     0.3 + 0.15 * (attempt - 1), stream)
        except Exception as e:  # noqa: BLE001
            tgt.status(state="failed", msg=f"language model unavailable: {e}")
            tgt.note("bad", f"language model unavailable ({model})")
            return False
        rec["llm_seconds"] = round(time.time() - t0, 1)
        rec["answer"] = answer
        why = re.search(r"WHY:\s*(.+)", answer)
        rec["why"] = why.group(1).strip()[:180] if why else ""
        body = extract_body(answer)
        rec["body"] = body
        tgt.code(body + ("\n\n// model's own explanation (not trusted; PitStop measures instead):\n// "
                         + rec["why"] if rec["why"] else ""))

        def fail(stage, reason):
            nonlocal feedback
            rec.update(outcome=stage, reason=reason)
            (GEN_DIR / f"ai_{n}.json").write_text(json.dumps(rec, indent=1))
            feedback = (f"Stage '{stage}': {reason}\nYour code was:\n```c\n{body}\n```")
            log(f"attempt {attempt}: {stage}: {reason}")
            tgt.status(state="retrying" if attempt < MAX_ATTEMPTS else "failed",
                       msg=f"attempt {attempt}: {stage}: {reason}"[:190])
            tgt.note("warn", f"ai v{n} {stage}: {reason}"[:90])

        # ---- 2. sandbox
        tgt.status(state="sandbox", msg="checking the model output: no loops, pointers, I/O or foreign calls")
        try:
            check(body)
        except SandboxError as e:
            render(n, "    return 0.0f; /* sandbox rejected the model output */", goal, model, attempt)
            fail("sandbox rejected", str(e))
            continue
        if same_logic(body, base_body):
            render(n, "    return 0.0f; /* model output identical to the current controller */",
                   goal, model, attempt)
            fail("no change", "the code is the same as the current controller, so it cannot meet "
                              "the goal. Change the control law.")
            continue
        # ---- 3. compile for QNX
        tgt.status(state="compiling", msg=f"qcc -Vgcc_ntox86_64 ai_{n}.c (QNX SDP 8.0)")
        src = render(n, body, goal, model, attempt)
        BIN_DIR.mkdir(parents=True, exist_ok=True)
        ok, errs = compile_qnx(src, BIN_DIR / f"ai_{n}")
        if not ok:
            fail("compile error", errs or "qcc failed")
            continue
        # ---- 4. deploy through PitStop
        tgt.status(state="deploying", msg=f"ai v{n} -> ghost lap on the digital twin")
        copy_to_target(BIN_DIR / f"ai_{n}")
        tgt.wait_idle()
        mark = tgt.mark()
        tgt.cmd(f"deploy ai_{n} 300")
        outcome, detail = watch_outcome(tgt, mark, n)
        if outcome != "promoted":
            fail(outcome, detail)
            continue
        # ---- 5. goal check on the live robot
        result = "promoted: passed ghost lap, hand-over and 5 s watch"
        if preset and preset["check"]:
            tgt.status(state="measuring", msg=f"ai v{n} in control; measuring the goal on the live robot")
            m = tgt.measure(20, 0.4) if preset["check"] == "centre" else tgt.kick_response()
            rec["metrics"] = m
            log(f"metrics: {m}")
            if preset["check"] == "centre":
                good = m["mean_abs_x"] < CENTRE_GOAL_M and not m["fallen"]
                result = (f"mean |x| {m['mean_abs_x']:.3f} m with 1 N side wind (goal < {CENTRE_GOAL_M} m; "
                          f"before this version {prev_metrics['mean_abs_x']:.3f} m)")
            elif preset["check"] == "gentle":
                limit = 0.8 * baseline["peak_force"]
                good = m["peak_force"] <= limit and not m["fallen"]
                result = (f"peak force after a standard kick {m['peak_force']:.2f} N (goal <= {limit:.2f} N; "
                          f"before this version {prev_metrics['peak_force']:.2f} N)")
            else:
                limit = 0.8 * baseline["recovery_s"]
                good = m["recovery_s"] <= limit and not m["fallen"]
                took = (f"back within 2 deg {m['recovery_s']:.2f} s after a standard kick"
                        if m["recovery_s"] > 0 else
                        f"the pole never left the 2 deg band after a standard kick (max {m['max_tilt_deg']:.1f} deg)")
                result = (f"{took} (goal <= {limit:.2f} s; before this version "
                          f"{prev_metrics['recovery_s']:.2f} s)")
            if not good:
                fail("goal not met", f"ai v{n} is safe and in control, but {result}")
                base_body, base_label, prev_metrics = body, f"ai v{n}", m
                continue
        rec.update(outcome="promoted", reason=result)
        (GEN_DIR / f"ai_{n}.json").write_text(json.dumps(rec, indent=1))
        tgt.status(state="done", msg=f"ai v{n} drives the robot", result=result)
        tgt.note("good", f"ai v{n} in control. {result}"[:90])
        log(f"SUCCESS ai v{n}: {result}")
        return True

    tgt.status(state="failed", msg=f"gave up after {MAX_ATTEMPTS} attempts; {base_label} stays in control")
    tgt.note("warn", f"gave up after {MAX_ATTEMPTS} attempts; robot was never at risk")
    return False


# ------------------------------------------------------------------ CLI
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=["serve", "run", "presets"])
    ap.add_argument("goal", nargs="?", default="")
    ap.add_argument("--model", default=os.environ.get("PITCREW_MODEL", "qwen2.5-coder:3b"),
                    help="fast model for the first attempts")
    ap.add_argument("--strong-model", default=os.environ.get("PITCREW_STRONG_MODEL", "qwen2.5-coder:7b"),
                    help="model for the last attempt; '' to disable escalation")
    a = ap.parse_args()

    if a.mode == "presets":
        for k, p in PRESETS.items():
            print(f"preset:{k:7s} {p['text']}")
        return 0
    tgt = Target()
    tgt.frame()
    if a.mode == "run":
        if not a.goal:
            ap.error("run needs a goal")
        return 0 if run_goal(tgt, a.goal, a.model, a.strong_model) else 1
    log(f"pit crew ready: models {a.model} -> {a.strong_model or '(no escalation)'}, target {TARGET}. "
        "Waiting for goals from the dashboard.")
    tgt.status(state="idle", model=a.model, msg="ready", attempt=0, max=MAX_ATTEMPTS)
    while True:
        g = tgt.next_goal()
        if g:
            try:
                run_goal(tgt, g, a.model, a.strong_model)
            except Exception as e:  # noqa: BLE001 - keep serving
                log(f"error: {e}")
                tgt.status(state="failed", msg=f"pit crew error: {e}"[:190])
        else:
            time.sleep(1)


if __name__ == "__main__":
    sys.exit(main())
