#!/usr/bin/env bash
# Capture reproducible evidence from the running QNX target into docs/evidence/.
# Usage: host/wsl/evidence.sh   (target must be up: host/wsl/pitstop.sh up)
# Take it on a freshly booted VM and a quiet host: see docs/RESULTS.md, caveats.
# SPDX-License-Identifier: MIT
set -uo pipefail
H="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$H/../.." && pwd)"
OUT="$REPO/docs/evidence"
mkdir -p "$OUT"
stamp() { echo "# $1, $(date -u '+%Y-%m-%d %H:%M UTC'), QNX 8.0 x86_64 in QEMU/KVM, VM $(bash "$H/pitstop.sh" ssh 'pidin info' 2>/dev/null | grep -o 'BootTime:.*' | head -1)"; }

bash "$H/pitstop.sh" ssh 'uname -a; pidin info' > "$OUT/target.txt" 2>&1
( cd "$REPO" && file build/x86_64/* ) > "$OUT/binaries.txt" 2>&1
{ stamp "host/smoke_test.py (via verify.sh)"; bash "$H/verify.sh" --no-build; } > "$OUT/smoke_test.txt" 2>&1
bash "$H/pitstop.sh" ssh 'cat /data/pitstop/pitstopd.log' > "$OUT/pitstopd_events.log" 2>&1
{ stamp "host/restart_test.py 6"; python3 "$REPO/host/restart_test.py" 6; } > "$OUT/restarts.txt" 2>&1
bash "$H/pitstop.sh" deploy > /dev/null 2>&1; sleep 16     # fresh demo for the timing runs
{ stamp "host/wsl/bench.sh 60"; bash "$H/bench.sh" 60; } > "$OUT/timing.txt" 2>&1
{ stamp "host/reality_qnx.py 60, v1 in control"; python3 "$REPO/host/reality_qnx.py" 60 2>&1 | tail -n 9; } > "$OUT/whole_tick.txt"
bash "$H/pitstop.sh" ssh 'cat /dev/pitstop; echo; pidin | grep -E "plantd|pitstopd|telemd|balance"' \
    > "$OUT/dev_pitstop.txt" 2>&1
python3 "$REPO/host/pitcrew/export_versions.py" > /dev/null
echo "evidence written to $OUT:"; ls -l "$OUT"
