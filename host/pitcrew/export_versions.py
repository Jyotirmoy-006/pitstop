#!/usr/bin/env python3
"""
Every controller the AI pit crew has written, one row each, for docs/evidence/ai_versions.csv:
version, model, attempt, goal, outcome, reason, whether the robot fell while it was measured,
and the code body the model wrote. The full records stay in qnx/ai_build/ (not in git).
    python3 host/pitcrew/export_versions.py
SPDX-License-Identifier: MIT
"""
import csv
import json
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
recs = sorted((json.loads(p.read_text()) for p in (ROOT / "qnx" / "ai_build").glob("ai_*.json")),
              key=lambda r: r["n"])
out = ROOT / "docs" / "evidence" / "ai_versions.csv"
with out.open("w", newline="", encoding="utf-8") as f:
    w = csv.writer(f)
    w.writerow(["version", "model", "attempt", "goal", "outcome", "reason", "fell_during_measurement",
                "llm_seconds", "code_body"])
    for r in recs:
        w.writerow([r["n"], r.get("model", ""), r.get("attempt", ""), r.get("goal", "")[:120],
                    r.get("outcome", ""), (r.get("reason") or "")[:200],
                    bool(r.get("metrics", {}).get("fallen")), r.get("llm_seconds", ""), r.get("body", "")])
c = Counter(r.get("outcome") for r in recs)
print(f"{len(recs)} versions -> {out.relative_to(ROOT)}: " + ", ".join(f"{v} {k}" for k, v in c.most_common()))
print("fell during a measurement:", sum(bool(r.get("metrics", {}).get("fallen")) for r in recs))
