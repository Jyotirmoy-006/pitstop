#!/usr/bin/env python3
"""Tests for the pitcrew sandbox. Run: python3 host/pitcrew/test_sandbox.py"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from sandbox import SandboxError, check, extract_body  # noqa: E402

GOOD = {
    "plain LQR": "return 1.0f * s->x + 2.4f * s->xd + 33.4f * s->th + 8.4f * s->thd;",
    "integrator in mem": """
        mem[0] = clampf(mem[0] + s->x * dt, -0.5f, 0.5f);
        float k = 7.0f;
        return 18.4f * s->x + 17.1f * s->xd + 95.3f * s->th + 24.3f * s->thd + k * mem[0];""",
    "if/else + math": """
        float u = 30.0f * s->th + 8.0f * s->thd;
        if (fabsf(s->th) > 0.1f) {
            u = u * 1.2f;
        } else {
            u = fminf(u, F_MAX);
        }
        return u;""",
    "comma decl": "float a = s->x, b = s->th * 2.0f;\nreturn a + 30.0f * b;",
    "comments": "// gains from v1\nreturn /* tilt */ 33.0f * s->th + 8.0f * s->thd;",
}

BAD = {
    "loop": ("for (int i = 0; i < 3; i++) { } return 0.0f;", "'for'"),
    "while": ("while (1) { } return 0.0f;", "'while'"),
    "include": ("#include <stdio.h>\nreturn 0.0f;", "preprocessor"),
    "file io": ('fopen("x", "w"); return 0.0f;', "'fopen'"),
    "call": ("system(0); return 0.0f;", "'system'"),
    "pointer": ("float *p = mem; return *p;", "pointer declarations"),
    "mem alias": ("float a = 0.0f; return mem + a;", "'mem' may only be indexed"),
    "address": ("float a = 1.0f; float b = a & 1; return b;", "operator"),
    "write state": ("s->x = 0.0f; return 0.0f;", "read-only"),
    "dynamic index": ("int i = 3; return mem[i];", "constant"),
    "out of range": ("return mem[8];", "0..7"),
    "unknown name": ("return gain * s->th;", "'gain'"),
    "no return": ("float a = s->th;", "no return"),
    "static": ("static float z; return z;", "'static'"),
    "other field": ("return s->secret;", "only s->x"),
    "double": ("double d = 1.0; return d;", "'double'"),
    # attempts to escape the function body to file scope (balanced braces, nothing else forbidden)
    "escape to file scope": ("return 0.0f; } float g; {", "closes the function body"),
    "escape and redefine": ("return 0.0f; } float fabsf(float v) { return v; } float q() {", "closes the function body"),
}


def main():
    fails = 0
    for name, body in GOOD.items():
        try:
            check(body)
            print(f"ok    accept {name}")
        except SandboxError as e:
            fails += 1
            print(f"FAIL  accept {name}: {e}")
    for name, (body, why) in BAD.items():
        try:
            check(body)
            fails += 1
            print(f"FAIL  reject {name}: accepted")
        except SandboxError as e:
            if why in str(e):
                print(f"ok    reject {name}: {e}")
            else:
                fails += 1
                print(f"FAIL  reject {name}: wrong reason: {e}")

    # the real model output that tried to add file logging: several violations reported at once
    logging = """float force = 33.0f * s->th;
float log_data[] = {s->x, s->th};
FILE *log_file = fopen("/tmp/robot.log", "a");
for (int i = 0; i < 2; i++) { fprintf(log_file, "%f", log_data[i]); }
return force;"""
    try:
        check(logging)
        ok = False
        msg = "accepted"
    except SandboxError as e:
        msg = str(e)
        ok = msg.count(";") >= 2 and "more" in msg
    print(("ok   " if ok else "FAIL ") + f" reports several violations: {msg}")
    fails += not ok

    ans = "Here you go:\n```c\nfloat u = 33.0f * s->th;\n    return u;\n```\nThis works."
    body = extract_body(ans)
    ok = "float u" in body and "return u;" in body and "```" not in body
    print(("ok   " if ok else "FAIL ") + " extract from ```c block")
    fails += not ok
    full = "```c\nfloat ai_compute(const cp_state_t *s, float dt, float *mem) {\n    return 1.0f;\n}\n```"
    ok = extract_body(full).strip() == "return 1.0f;"
    print(("ok   " if ok else "FAIL ") + " extract from whole function")
    fails += not ok

    print("\nALL PASSED" if not fails else f"\n{fails} FAILED")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
