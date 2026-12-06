#!/usr/bin/env bash
# Fresh demo state, start the pit crew, then send each preset goal through the dashboard API.
# Usage: host/pitcrew/run_presets.sh [preset ...]     (default: centre gentle kicks)
# SPDX-License-Identifier: MIT
set -uo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO"
presets=("$@")
[ ${#presets[@]} -eq 0 ] && presets=(centre gentle kicks)

bash host/wsl/pitstop.sh deploy >/dev/null 2>&1 || { echo "deploy failed"; exit 1; }
sleep 13                                   # v1 through ghost lap + watch
bash host/wsl/pitstop.sh crew | tail -n 1
rc=0
for p in "${presets[@]}"; do
    echo "=================== preset:$p"
    timeout 520 python3 -u host/pitcrew/drive.py "preset:$p" 500 \
        | grep -E 'queued|attempt [0-9]/3|^result' | grep -v -E ' (thinking|sandbox|compiling) '
    [ "${PIPESTATUS[0]}" -eq 0 ] || rc=1
done
exit $rc
