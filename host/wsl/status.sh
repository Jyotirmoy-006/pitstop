#!/usr/bin/env bash
# Show PitStop state on the QNX target. SPDX-License-Identifier: MIT
H="$(cd "$(dirname "$0")" && pwd)"
bash "$H/pitstop.sh" ssh 'echo "== /dev/pitstop"; cat /dev/pitstop; echo "== /dev/cartpole"; cat /dev/cartpole; echo "== logs"; tail -n 20 /data/pitstop/pitstopd.log; echo "-- plantd"; tail -n 5 /data/pitstop/plantd.log; echo "-- telemd"; tail -n 5 /data/pitstop/telemd.log; echo "== processes"; pidin -p plantd 2>&1 | head -3; pidin | grep -E "plantd|pitstopd|telemd|balance" | head'
