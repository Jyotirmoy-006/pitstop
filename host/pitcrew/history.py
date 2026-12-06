#!/usr/bin/env python3
"""Show what the AI pit crew tried: python3 host/pitcrew/history.py [count]"""
import json
import sys
from pathlib import Path

GEN = Path(__file__).resolve().parents[2] / "qnx" / "ai_build"
count = int(sys.argv[1]) if len(sys.argv) > 1 else 5
files = sorted(GEN.glob("ai_*.json"), key=lambda p: int(p.stem.split("_")[1]))[-count:]
for p in files:
    j = json.loads(p.read_text())
    print(f"=== ai v{j['n']}  attempt {j['attempt']}  model {j['model']}  ({j.get('llm_seconds', '?')} s)")
    print(f"    goal    : {j['goal']}")
    print(f"    outcome : {j.get('outcome')}: {j.get('reason', '')}")
    if j.get("metrics"):
        print(f"    metrics : {j['metrics']}")
    print(f"    why     : {j.get('why', '')}")
    print("    code    :")
    for line in j["body"].splitlines():
        print("      " + line)
