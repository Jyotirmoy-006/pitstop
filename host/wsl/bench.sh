#!/usr/bin/env bash
# Timing evidence on the QNX target: idle vs. CPU storm. Usage: host/wsl/bench.sh [seconds]
# SPDX-License-Identifier: MIT
set -uo pipefail
H="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$H/../.." && pwd)"
S="${1:-60}"
U=http://127.0.0.1:8080
post() { python3 -c "import urllib.request,sys; urllib.request.urlopen(urllib.request.Request('$U/api/cmd', data=sys.argv[1].encode(), headers={'X-PitStop': '1'}, method='POST'), timeout=5)" "$1"; }

post "reset"; post "deploy balance_v2"; sleep 12      # known state: v2 active, watch finished
python3 "$REPO/host/measure.py" "$S" "$U" --label "IDLE, v2 in control"
post "load on"; sleep 3
python3 "$REPO/host/measure.py" "$S" "$U" --label "CPU STORM: one spinning thread per core at prio 9"
post "load off"
