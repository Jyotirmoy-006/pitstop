#!/usr/bin/env python3
"""Unit tests for pitcrew helpers that need no target or model. Run: python3 host/pitcrew/test_pitcrew.py"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import pitcrew  # noqa: E402
from sandbox import check  # noqa: E402

V1 = pitcrew.STOCK_BODIES["1.0"]
fails = 0


def expect(name, cond):
    global fails
    fails += not cond
    print(("ok    " if cond else "FAIL  ") + name)


# the "no change" detector must see through the rewrites small models typically make
expect("identical text is no change", pitcrew.same_logic(V1, V1))
expect("temp var + clamp is no change", pitcrew.same_logic(
    "float force = 0.9950f * s->x + 2.3625f * s->xd + 33.4247f * s->th + 8.4382f * s->thd;\n"
    "force = clampf(force, -F_MAX, F_MAX);\nreturn force;", V1))
expect("comments and spacing are no change", pitcrew.same_logic(
    "// same\nreturn 0.9950f*s->x + 2.3625f*s->xd + 33.4247f*s->th + 8.4382f*s->thd; /* x */", V1))
expect("clamped return is no change", pitcrew.same_logic(
    "return clampf(0.9950f * s->x + 2.3625f * s->xd + 33.4247f * s->th + 8.4382f * s->thd, -F_MAX, F_MAX);", V1))
expect("a changed gain is a change", not pitcrew.same_logic(V1.replace("0.9950f", "0.9990f"), V1))
expect("added integral is a change", not pitcrew.same_logic(
    "mem[0] = clampf(mem[0] + s->x * dt, -5.0f, 5.0f);\n" + V1.replace(";", " + 0.2f * mem[0];"), V1))

# the stock bodies given to the model as a starting point must pass the sandbox themselves
for ver, body in pitcrew.STOCK_BODIES.items():
    try:
        check(body)
        expect(f"stock body v{ver} passes the sandbox", True)
    except Exception as e:  # noqa: BLE001
        expect(f"stock body v{ver} passes the sandbox: {e}", False)

# the template renders into compilable-looking C with every placeholder replaced
src = pitcrew.TEMPLATE.read_text()
for ph in ("@@BODY@@", "@@GOAL@@", "@@MODEL@@", "@@ATTEMPT@@", "@@VERSION@@"):
    expect(f"template has {ph}", ph in src)

prompt = pitcrew.build_prompt(V1, "hold the centre", "Stage 'rejected': ghost twin tipped",
                              pitcrew.describe("centre", {"mean_abs_x": 0.9}))
expect("prompt carries the measurement", "0.90 m" in prompt and "GOAL NOT MET" in prompt)
expect("prompt carries the failure feedback", "ghost twin tipped" in prompt)

print("\nALL PASSED" if not fails else f"\n{fails} FAILED")
sys.exit(1 if fails else 0)
