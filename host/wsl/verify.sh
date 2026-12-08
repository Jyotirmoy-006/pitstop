#!/usr/bin/env bash
# Build, deploy to the running QNX target, run the 16-scenario test, print the target's event log.
# Usage: host/wsl/verify.sh [--no-build]
# SPDX-License-Identifier: MIT
set -uo pipefail
H="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$H/../.." && pwd)"

if [ "${1:-}" != "--no-build" ]; then
    bash "$H/pitstop.sh" build 2>&1 | grep -E '(error|warning):' && { echo "BUILD PROBLEMS"; exit 1; }
fi
if ! out="$(bash "$H/pitstop.sh" deploy 2>&1)"; then echo "deploy failed:"; echo "$out" | tail -5; exit 1; fi
sleep 14                       # v1 goes through ghost lap + promotion
python3 -u "$REPO/host/smoke_test.py" http://127.0.0.1:8080
rc=$?
echo
echo "=== QNX event log (selected) ==="
bash "$H/pitstop.sh" ssh "grep -E 'REJECTED|ROLLBACK|GUARD|PROMOTED|DIED|naive|confirmed' /data/pitstop/pitstopd.log"
exit $rc
