#!/usr/bin/env bash
# Repeatable evaluation of the AI pit crew on the QNX target, final configuration.
# Each run starts from a fresh demo (v1 in control) and sends one preset through the dashboard API.
#   host/pitcrew/evaluate.sh [repeats]    -> docs/evidence/ai_eval.txt
# SPDX-License-Identifier: MIT
set -uo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO"
N="${1:-3}"
OUT="$REPO/docs/evidence/ai_eval.txt"
first=$(( $(ls qnx/ai_build/ai_*.c 2>/dev/null | sed 's/.*ai_\([0-9]*\)\.c/\1/' | sort -n | tail -1) + 1 ))

{
echo "AI pit crew evaluation, $(date -u '+%Y-%m-%d %H:%M UTC')"
echo "target: QNX 8.0 x86_64 in QEMU/KVM; models: fast qwen2.5-coder:3b, last attempt qwen2.5-coder:7b"
echo "each run: fresh demo (balance v1.0 in control), one preset goal, up to 3 attempts"
echo
} > "$OUT"

for p in centre gentle kicks; do
    for i in $(seq 1 "$N"); do
        bash host/wsl/pitstop.sh deploy >/dev/null 2>&1
        sleep 13
        bash host/wsl/pitstop.sh crew >/dev/null
        res="$(timeout 600 python3 -u host/pitcrew/drive.py "preset:$p" 580 2>&1)"
        rc=$?
        att="$(echo "$res" | grep -oE 'attempt [0-9]/3' | tail -1)"
        line="$(echo "$res" | grep '^result:' | tail -1)"
        status=$([ $rc -eq 0 ] && echo "MET   " || echo "missed")
        printf '%-7s run %d: %s  %-12s %s\n' "$p" "$i" "$status" "$att" "${line#result: }" | tee -a "$OUT"
    done
done

echo >> "$OUT"
echo "Every controller written during this evaluation (from ai v$first):" >> "$OUT"
python3 - "$first" >> "$OUT" <<'EOF'
import json, sys
from collections import Counter
from pathlib import Path
first = int(sys.argv[1])
gen = Path("qnx/ai_build")
recs = [json.loads(p.read_text()) for p in gen.glob("ai_*.json") if int(p.stem[3:]) >= first]
c = Counter(r.get("outcome") for r in recs)
print(f"  {len(recs)} versions: " + ", ".join(f"{v} {k}" for k, v in c.most_common()))
print(f"  robot fell during a goal measurement: {sum(1 for r in recs if r.get('metrics', {}).get('fallen'))}")
EOF
python3 host/pitcrew/stats.py | tail -2 >> "$OUT"
echo; cat "$OUT"
