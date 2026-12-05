#!/usr/bin/env bash
# Capture reproducible evidence from the running QNX target into docs/evidence/.
# Usage: host/wsl/evidence.sh   (target must be up: host/wsl/pitstop.sh up)
# SPDX-License-Identifier: MIT
set -uo pipefail
H="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$H/../.." && pwd)"
OUT="$REPO/docs/evidence"
mkdir -p "$OUT"

bash "$H/pitstop.sh" ssh 'uname -a; pidin info' > "$OUT/target.txt" 2>&1
file "$REPO"/build/x86_64/* > "$OUT/binaries.txt" 2>&1
bash "$H/verify.sh" --no-build > "$OUT/smoke_test.txt" 2>&1
bash "$H/pitstop.sh" ssh 'cat /data/pitstop/pitstopd.log' > "$OUT/pitstopd_events.log" 2>&1
bash "$H/bench.sh" 60 > "$OUT/timing.txt" 2>&1
bash "$H/pitstop.sh" ssh 'cat /dev/pitstop; echo; pidin | grep -E "plantd|pitstopd|telemd|balance"' \
    > "$OUT/dev_pitstop.txt" 2>&1
echo "evidence written to $OUT:"; ls -l "$OUT"
