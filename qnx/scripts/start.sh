#!/bin/sh
# Runs ON THE QNX TARGET. Starts the PitStop demo from /data/pitstop.
#   sh /data/pitstop/start.sh
# SPDX-License-Identifier: MIT
D=/data/pitstop

for p in hog telemd pitstopd plantd balance_v1 balance_v2 v3_crash v3_slow v3_signflip v3_timebomb v3_drift \
         $(cd "$D/bin" && ls ai_* 2>/dev/null); do
    slay -9 -f -Q "$p" >/dev/null 2>&1
done
sleep 1

# CPU0: physics + live loop.  CPU1-2: controllers + shadow pipeline.  Everything else floats.
"$D/bin/plantd" -c 0x1 >"$D/plantd.log" 2>&1 &
sleep 1
"$D/bin/pitstopd" -b "$D/bin" -l 0x1 -m 0x6 >"$D/pitstopd.log" 2>&1 &
sleep 1
"$D/bin/telemd" -p 8080 -w "$D/www" >"$D/telemd.log" 2>&1 &
sleep 1

# first release goes through the same pipeline (safety net holds the robot meanwhile)
echo "deploy balance_v1 0" > /dev/pitstop

echo "PitStop running."
echo "  status : cat /dev/pitstop"
echo "  robot  : cat /dev/cartpole"
echo "  deploy : echo deploy balance_v2 > /dev/pitstop"
echo "  logs   : slog2info -b pitstopd   |   $D/*.log"
