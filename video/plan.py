# Build the edit: when every narration line plays, which scene is on screen, and which part of
# the real QNX recording each demo clip shows (and at what speed).
#   python video/plan.py  -> video/build/plan.json + plan.js (read by scenes.html)
# SPDX-License-Identifier: MIT
import bisect, json, os

HERE = os.path.dirname(os.path.abspath(__file__))
B = os.path.join(HERE, "build")
nar = json.load(open(os.path.join(HERE, "narration.json"), encoding="utf-8"))
dur = json.load(open(os.path.join(B, "voice", "durations.json")))

# page rectangles in the 1920x1216 recording: x, y, w, h
FULL = [0, 0, 1920, 1216]
TOP = [16, 64, 1888, 730]
CELL = [30, 100, 1380, 690]
RIGHT = [1150, 64, 760, 1150]
BOTTOM = [16, 896, 1888, 316]
CELLRACK = [16, 64, 1888, 1150]

# clip: source recording, start/end (s), zoom path, caption, tag. For the main recording the
# range is relative to a click mark ("m"), so a new recording is cut the same way.
CLIPS = {
    "intro":    dict(src="rec", m="deploy_v1", a=8.64, b=12.84, zoom=[FULL, CELL], cap="Live on QNX 8.0 · balance v1.0 in control", tag="real recording"),
    "deploy":   dict(src="rec", m="deploy_v2", a=-0.26, b=13.44, zoom=[TOP, TOP], cap="deploy v2.0 → start-up → ghost lap → sync → swap → watch", tag=""),
    "crash":    dict(src="rec", m="v3_crash", a=-0.29, b=4.31, zoom=[TOP, RIGHT], cap="v3 crash · stops answering on the twin · rejected, robot never noticed", tag=""),
    "drift":    dict(src="rec", m="v3_drift", a=-0.32, b=5.18, zoom=[TOP, CELL], cap="v3 drift · twin tips to 12° in the ghost lap · rejected", tag=""),
    "rogue":    dict(src="rec", m="v3_rogue", a=-0.3, b=4.7, zoom=[TOP, RIGHT], cap="v3 rogue opens /dev/cartpole itself · QNX refuses (actuator is root-only) · rejected", tag=""),
    "timebomb": dict(src="rec", m="v3_timebomb", a=-0.38, b=13.82, zoom=[TOP, CELL], cap="v3 time-bomb · passes the ghost lap, then leaves the ±6° envelope · rolled back", tag=""),
    "storm":    dict(src="rec", m="storm_on", a=-0.19, b=12.81, zoom=[FULL, TOP], cap="CPU storm on every core + kicks · the 1 kHz loop runs above it · robot stays up", tag=""),
    "kill":     dict(src="rec", m="kill_active", a=-0.46, b=4.64, zoom=[TOP, RIGHT], cap="kill -9 the active controller · standby takes over in the same tick", tag=""),
    "supervisor": dict(src="rec", m="crash_pitstopd", a=-0.4, b=7.0, zoom=[TOP, CELL], cap="kill -9 pitstopd itself · QNX SLM restarts it · safety net holds the robot · last good controller redeployed", tag=""),
    "naive":    dict(src="rec", m="naive", a=-0.94, b=3.27, zoom=[TOP, CELL], cap="usual restart, no PitStop · 1.5 s without a controller · robot down", tag="baseline"),
    "ai":       dict(src="rec_ai", a=21.0, b=128.0, zoom=[BOTTOM, BOTTOM], cap="AI pit crew · local model → sandbox → qcc → ghost lap → measured on the robot", tag=""),
    "ai_end":   dict(src="rec_ai", a=128.0, b=160.0, zoom=[BOTTOM, CELLRACK], cap="ai v80 meets the goal: mean |x| 1.05 m → 0.06 m in a 1 N side wind", tag=""),
}


def resolve(c, marks):
    """absolute source times for a clip given relative to a click mark"""
    if "m" not in c:
        return c
    t = [m["t"] for m in marks[c["src"]] if m["name"] == c["m"]]
    assert t, "mark %s not in the %s recording" % (c["m"], c["src"])
    return dict(c, a=round(t[0] + c["a"], 3), b=round(t[0] + c["b"], 3))


NICE = [1, 1.5, 2, 3, 4, 6, 8, 10, 12, 16]

GAP_LINE, GAP_SCENE, LEAD = 0.2, 0.5, 0.45


def main():
    marks = {d: json.load(open(os.path.join(B, d, "marks.json")))["marks"] for d in ("rec", "rec_ai")}
    t = 0.8
    lines, scenes = [], []
    prev_scene = None
    for ln in nar["lines"]:
        d = dur[ln["id"]]
        key = ln["scene"] + ":" + ln.get("clip", "")
        new_scene = key != prev_scene if ln["scene"] == "demo" else ln["scene"] != (prev_scene or "").split(":")[0]
        if prev_scene is not None:
            t += GAP_SCENE if new_scene else GAP_LINE
        clip = None
        slot = d
        if ln["scene"] == "demo":
            c = resolve(CLIPS[ln["clip"]], marks)
            slot = max(d + 0.15, 3.2)
            clip = dict(c, name=ln["clip"])
        if new_scene or prev_scene is None:
            scenes.append({"scene": ln["scene"], "start": round(max(0, t - LEAD), 3), "clip": clip})
        lines.append({"id": ln["id"], "scene": ln["scene"], "step": ln.get("step"), "text": ln["text"],
                      "start": round(t, 3), "dur": d})
        t += slot if clip else d
        prev_scene = key if ln["scene"] == "demo" else ln["scene"]
    end = round(t + 1.9, 3)
    for i, s in enumerate(scenes):
        s["end"] = scenes[i + 1]["start"] if i + 1 < len(scenes) else end
        if s["clip"]:
            c = s["clip"]
            # play the whole source range in the scene; never slower than real time (then the
            # last frame holds), so a speed-up is the only change and it is labelled on screen
            c["speed"] = round(max(1.0, (c["b"] - c["a"]) / (s["end"] - s["start"])), 2)
            c["a2"], c["b2"] = c["a"], c["b"]
    # clicks (from the recorder's log) that fall inside a clip, in output time
    for s in scenes:
        c = s["clip"]
        if not c:
            continue
        c["clicks"] = []
        for m in marks[c["src"]]:
            if m["box"] and c["a2"] <= m["t"] <= c["b2"]:
                x, y, w, h = m["box"]
                c["clicks"].append({"t": round(s["start"] + (m["t"] - c["a2"]) / c["speed"], 3),
                                    "x": x + w / 2, "y": y + h / 2})
    plan = {"fps": 30, "end": end, "lines": lines, "scenes": scenes}
    json.dump(plan, open(os.path.join(B, "plan.json"), "w"), indent=1)
    open(os.path.join(B, "plan.js"), "w").write("window.PLAN = " + json.dumps(plan) + ";\n")
    fr = {d: [round(x, 4) for x in json.load(open(os.path.join(B, d, "frames.json")))] for d in ("rec", "rec_ai")}
    open(os.path.join(B, "frames.js"), "w").write("window.FRAMES = " + json.dumps(fr) + ";\n")
    for s in scenes:
        c = s["clip"]
        print("%6.1f-%6.1f  %-9s %s" % (s["start"], s["end"], s["scene"],
              ("%s %.1f-%.1f x%g" % (c["name"], c["a2"], c["b2"], c["speed"])) if c else ""))
    print("total %.1f s" % end)


if __name__ == "__main__":
    main()
