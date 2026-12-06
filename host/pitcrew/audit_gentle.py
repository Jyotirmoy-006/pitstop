#!/usr/bin/env python3
"""Audit earlier 'gentle' successes: did the code really lower the rate gain, or was it 30 Hz luck?"""
import json
import re
from pathlib import Path

GEN = Path(__file__).resolve().parents[2] / "qnx" / "ai_build"
for p in sorted(GEN.glob("ai_*.json"), key=lambda p: int(p.stem[3:])):
    j = json.loads(p.read_text())
    if "gentler" not in j["goal"].lower() or j.get("outcome") != "promoted":
        continue
    m = re.findall(r"([\d.]+)f?\s*\*\s*s->thd", j["body"])
    gains = [float(g) for g in m]
    print(f"ai v{j['n']}: {j['reason']}")
    print(f"   rate-gain terms in the code: {gains or 'none'} (stock 8.4382)")
    print("   " + j["body"].strip().replace("\n", "\n   "))
