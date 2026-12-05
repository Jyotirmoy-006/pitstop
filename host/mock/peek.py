#!/usr/bin/env python3
"""Print one telemetry frame and recent events. Usage: python host/mock/peek.py [base_url]"""
import json
import sys
import urllib.request

base = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else "http://localhost:8080"
with urllib.request.urlopen(base + "/events", timeout=5) as r:
    while True:
        line = r.readline().decode()
        if line.startswith("data: "):
            f = json.loads(line[6:])
            break
ev = f.pop("ev")
print(json.dumps({k: f[k] for k in ("tick", "th", "src", "ph", "pp", "watch", "act", "sb", "cand",
                                     "prom", "rej", "rb", "fo", "fallen")}, indent=1))
for e in ev:
    print(f'{e["t"]:9.3f} L{e["l"]} {e["m"]}')
