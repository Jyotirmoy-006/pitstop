#!/usr/bin/env python3
"""
End-to-end smoke test of the PitStop demo through the dashboard HTTP API.
Works against the real QNX target (telemd, default http://localhost:8080) or the UI mock.

    python host/smoke_test.py [base_url]

Runs 13 scenarios: API header check -> v2 upgrade -> sign-flip, crash, slow rejected -> time-bomb
rolled back -> kill -9 active -> drift rejected -> rogue (direct actuator access) refused and
rejected -> actuator truth -> kill -9 pitstopd itself (SLM restart) -> naive restart, and checks
each outcome from the telemetry stream.
"""
import json
import sys
import time
import urllib.error
import urllib.request

BASE = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else "http://localhost:8080"


def cmd(c):
    req = urllib.request.Request(BASE + "/api/cmd", data=c.encode(), headers={"X-PitStop": "1"}, method="POST")
    with urllib.request.urlopen(req, timeout=5) as r:
        return r.status


def frame():
    with urllib.request.urlopen(BASE + "/events", timeout=5) as r:
        while True:
            line = r.readline().decode()
            if line.startswith("data: "):
                return json.loads(line[6:])


def wait_for(pred, timeout, what):
    t0 = time.time()
    while time.time() - t0 < timeout:
        f = frame()
        if pred(f):
            return f
        time.sleep(0.2)
    raise AssertionError(f"timeout waiting for: {what}")


def idle(f):
    return f["ph"] == 0 and not f["cand"] and not f["watch"]


results = []


def step(name, fn):
    try:
        detail = fn()
        results.append((True, name, detail or ""))
    except Exception as e:  # noqa: BLE001
        results.append((False, name, str(e)))
    print(("PASS " if results[-1][0] else "FAIL ") + name + ("  " + results[-1][2] if results[-1][2] else ""),
          flush=True)


def t_baseline():
    f = wait_for(lambda f: f["act"] and idle(f), 30, "v1 active and pipeline idle")
    return f"active v{f['act']['v']}, tilt {f['th'] * 57.3:.2f} deg"


def t_upgrade():
    f0 = frame()
    cmd("deploy balance_v2")
    f = wait_for(lambda f: f["act"] and f["act"]["v"] == "2.0" and idle(f), 30, "v2 promoted + watch done")
    assert not f["fallen"], "robot fell"
    unc = f["unc"] - f0["unc"]          # KeyError (a failed step) if the counter is missing
    assert unc == 0, f"{unc} ticks without any controller"
    return (f"v2 active, standby v{f['sb']['v'] if f['sb'] else '-'}, 0 ticks without control, "
            f"{f['miss'] - f0['miss']} late answers covered by fallback")


def t_reject(bin_, label):
    def run():
        r0 = frame()["rej"]
        cmd(f"deploy {bin_}")
        f = wait_for(lambda f: f["rej"] > r0 and idle(f), 30, f"{label} rejected")
        assert f["act"]["v"] == "2.0" and not f["fallen"]
        return "rejected, v2 still in control"
    return run


def t_timebomb():
    rb0 = frame()["rb"]
    cmd("deploy v3_timebomb")
    f = wait_for(lambda f: f["rb"] > rb0 and idle(f), 40, "time-bomb rolled back")
    assert f["act"] and f["act"]["v"] == "2.0", "v2 not back in control"
    time.sleep(2)
    f = frame()
    assert not f["fallen"], "robot fell after rollback"
    return f"rolled back to v2, tilt now {f['th'] * 57.3:.2f} deg"


def t_kill():
    fo0 = frame()["fo"]
    cmd("deploy balance_v2")          # make sure a warm standby exists
    wait_for(lambda f: idle(f) and f["sb"], 30, "standby present")
    cmd("kill active")
    f = wait_for(lambda f: f["fo"] > fo0, 5, "failover")
    time.sleep(1)
    f = frame()
    assert not f["fallen"], "robot fell after kill"
    return f"failover done, in control: {f['act']['v'] if f['act'] else 'safety net'}"


def t_drift():
    """A controller with far too much integral action. The 3 s ghost lap used to pass it, and it
    only failed 7-11 s after taking control. The 24 s ghost lap (wind, hard kick, settle) must
    now reject it before it ever drives; if it ever got through, the 12 deg guard is the backstop."""
    f0 = frame()
    cmd("deploy v3_drift")
    f = wait_for(lambda f: f["rej"] > f0["rej"] or (f["act"] and f["act"]["v"] == "3.0-drift"), 40,
                 "v3 drift rejected or promoted")
    if f["rej"] > f0["rej"]:
        wait_for(idle, 10, "pipeline idle")
        f = frame()
        assert f["act"] and f["act"]["v"] != "3.0-drift" and not f["fallen"]
        return f"rejected in the 24 s ghost lap, before it ever drove; {f['act']['n']} v{f['act']['v']} in control"
    # it got through: the guard has to catch it
    wait_for(lambda f: f.get("gd", 0) > f0.get("gd", 0), 60, "guard trip")
    time.sleep(3)
    f = frame()
    assert not f["fallen"], "robot fell"
    assert f["act"] and f["act"]["v"] != "3.0-drift", "drift controller still in control"
    return f"passed the ghost lap but the guard caught it; {f['act']['n']} v{f['act']['v']} in control"

def t_lag():
    """v3 lag passes every test, then in service every 50th call takes 3 ms. Each late call is
    cut off by the high-resolution budget timer and covered by the standby in the same tick;
    after too many, the standby takes over for good."""
    fo0 = frame()["fo"]
    cmd("deploy v3_lag")
    wait_for(lambda f: f["act"] and f["act"]["v"] == "3.0-lag", 30, "v3 lag promoted")
    f = wait_for(lambda f: f["fo"] > fo0, 40, "failover")
    ev = [e["m"] for e in f.get("ev", []) if "too many deadlines" in e["m"] or "missed 3" in e["m"]]
    time.sleep(2)
    f = frame()
    assert not f["fallen"] and f["act"] and f["act"]["v"] == "2.0"
    worst = ev[-1].split("worst call ")[1].split(" us")[0] if ev else "?"
    return f"failed over to v2; worst call {worst} us against the 300 us budget"


def t_actuator_truth():
    """Ground truth from plantd: steps with the motor cut while PitStop was in charge."""
    f = frame()
    assert "pcut" in f and "pstale" in f, "telemetry is missing the actuator's counters"
    assert f["pcut"] == 0, f"actuator saw {f['pcut']} motor-cut steps under PitStop"
    return f"actuator: {f['pstale']} steps on a skipped update, {f['pcut']} motor-cut steps"


def t_timebomb_peak():
    """How far does the robot tilt before the time bomb is rolled back? (claim check)"""
    rb0 = frame()["rb"]
    cmd("deploy v3_timebomb")
    wait_for(lambda f: f["act"] and f["act"]["v"] == "3.0-timebomb", 30, "time bomb promoted")
    peak, t0 = 0.0, time.time()
    while time.time() - t0 < 12:
        f = frame()
        peak = max(peak, abs(f["th"]) * 57.3)
        if f["rb"] > rb0 and time.time() - t0 > 6:
            break
    f = wait_for(lambda f: f["rb"] > rb0 and idle(f), 20, "time-bomb rolled back")
    assert f["act"] and f["act"]["v"] == "2.0", "v2 not back in control"
    assert not frame()["fallen"], "robot fell"
    return f"rolled back to v2; peak tilt seen at 30 Hz {peak:.1f} deg (simulation: about 13 deg)"


def recent(f, prefix):
    return any(e["m"].startswith(prefix) for e in f.get("ev", []))


def t_header():
    """telemd refuses commands without the X-PitStop header (what another web site's page
    open in the same browser would send)."""
    req = urllib.request.Request(BASE + "/api/cmd", data=b"reset", method="POST")
    try:
        urllib.request.urlopen(req, timeout=5)
    except urllib.error.HTTPError as e:
        assert e.code == 403, f"got HTTP {e.code}"
        return "POST without X-PitStop: 403"
    raise AssertionError("command accepted without the header")


def t_rogue():
    """A controller that balances well but opens /dev/cartpole itself. Controllers run
    unprivileged and the actuator is root-only, so QNX refuses the open; plantd reports it and
    pitstopd rejects the candidate."""
    r0 = frame()["rej"]
    cmd("deploy v3_rogue")
    seen, seen_api, why_ok, t0, f = False, False, False, time.time(), None
    while time.time() - t0 < 40:
        f = frame()
        seen |= any(e["m"].startswith("SECURITY") and "cartpole" in e["m"] for e in f.get("ev", []))
        seen_api |= recent(f, "SECURITY: dashboard API")
        why_ok |= any("rogue" in e["m"] and "reach the motor around PitStop" in e["m"] for e in f.get("ev", []))
        if f["rej"] > r0 and idle(f):
            break
        time.sleep(0.2)
    assert f["rej"] > r0, "rogue controller was not rejected"
    assert seen, "no SECURITY event for the actuator"
    assert seen_api, "no SECURITY event for the dashboard API attempt"
    assert why_ok, "rejected, but not for the breach (e.g. for lateness)"
    assert f["safety"], "the rogue managed to switch the safety net off"
    assert f["act"] and f["act"]["v"] == "2.0" and not f["fallen"]
    return ("POST 'safety off' from the target refused by telemd, open of /dev/cartpole refused by QNX, "
            "candidate rejected, v2 still in control")


def t_guard():
    """v3 wear passes the ghost lap and the 5 s watch, then its tilt gains fade. Only the
    permanent 12 deg guard is left to catch it."""
    f0 = frame()
    cmd("deploy v3_wear")
    wait_for(lambda f: f["act"] and f["act"]["v"] == "3.0-wear", 30, "v3 wear promoted")
    f = wait_for(lambda f: f.get("gd", 0) > f0.get("gd", 0), 40, "guard trip")
    time.sleep(3)
    f = frame()
    assert not f["fallen"], "robot fell"
    assert f["act"] and f["act"]["v"] == "2.0", "v2 not back in control"
    return "promoted after a clean ghost lap and watch, faded in service, caught by the 12 deg guard; v2 in control"


def t_supervisor():
    """kill -9 pitstopd itself. QNX SLM restarts it; the new instance holds the robot with its
    safety net and redeploys the last good controller through the full pipeline. plantd's own
    count shows how long the motor was cut while no supervisor was running."""
    f0 = frame()
    cut0 = f0["pcutall"]
    cmd("crash")
    t0 = time.time()
    f = wait_for(lambda f: recent(f, "RECOVERED"), 20, "pitstopd restarted by SLM")
    back = time.time() - t0
    f = wait_for(lambda f: f["act"] and f["act"]["v"] == "2.0" and idle(f), 45,
                 "last good controller redeployed")
    cut = f["pcutall"] - cut0
    assert not f["fallen"], f"robot fell (motor cut for {cut} ms)"
    return (f"SLM restarted pitstopd (seen after {back:.1f} s); motor cut for {cut} ms meanwhile; "
            f"robot stayed up; v{f['act']['v']} redeployed through the ghost lap")


def t_plant_restart():
    """kill -9 plantd, the robot's driver. SLM restarts it (the simulated robot restarts
    upright, like rebooted hardware); pitstopd's live loop reconnects and keeps control."""
    cmd("crash plantd")
    f = wait_for(lambda f: recent(f, "robot connection lost; reconnected"), 20, "live loop reconnected")
    time.sleep(3)
    f = frame()
    assert not f["fallen"], "robot fell after the driver restart"
    assert f["act"], "no controller in charge"
    return f"SLM restarted plantd, live loop reconnected, v{f['act']['v']} still in control, robot up"


def t_naive():
    cmd("naive balance_v2")
    f = wait_for(lambda f: f["ph"] == 0 and f["gap"] > 0, 20, "naive restart complete")
    return f"uncontrolled gap {f['gap']:.0f} ms, fallen={bool(f['fallen'])}"


print(f"smoke test against {BASE}")
step("baseline: v1 balancing", t_baseline)
step("dashboard API refuses commands without the X-PitStop header", t_header)
step("upgrade v1 -> v2 with 0 ticks without control", t_upgrade)
step("v3 sign-flip rejected in ghost lap", t_reject("v3_signflip", "sign-flip"))
step("v3 crash rejected", t_reject("v3_crash", "crash"))
step("v3 slow rejected", t_reject("v3_slow", "slow"))
step("v3 time-bomb rolled back (and how far it tilted)", t_timebomb_peak)
step("kill -9 active -> same-tick failover", t_kill)
step("v3 slow drift caught (24 s ghost lap, guard as backstop)", t_drift)
step("v3 rogue: direct actuator access refused by QNX, rejected", t_rogue)
step("v3 wear: passes every test, fades in service, caught by the 12 deg guard", t_guard)
step("v3 lag: slow in service, standby covers each late tick, then takes over", t_lag)
step("actuator truth: no motor-cut steps under PitStop", t_actuator_truth)
step("kill -9 pitstopd itself -> SLM restart, last good redeployed", t_supervisor)
step("kill -9 plantd (the robot's driver) -> SLM restart, live loop reconnects", t_plant_restart)
step("naive restart baseline", t_naive)
try:
    cmd("reset")
except OSError:
    pass
ok = all(r[0] for r in results)
print("\nALL PASSED" if ok else "\nFAILURES")
sys.exit(0 if ok else 1)
