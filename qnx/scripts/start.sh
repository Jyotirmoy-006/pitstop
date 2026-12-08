#!/bin/sh
# Runs ON THE QNX TARGET. Starts the PitStop demo from /data/pitstop.
#   sh /data/pitstop/start.sh
# SPDX-License-Identifier: MIT
D=/data/pitstop

# our SLM instance first (only ours, by pid), so it doesn't restart what we stop next
[ -f "$D/slm.pid" ] && kill -9 "$(cat "$D/slm.pid")" >/dev/null 2>&1
rm -f "$D/slm.pid"
for p in hog telemd pitstopd plantd balance_v1 balance_v2 v3_crash v3_slow v3_signflip v3_timebomb v3_drift v3_rogue v3_wear v3_lag \
         $(cd "$D/bin" && ls ai_* 2>/dev/null); do
    slay -9 -f -Q "$p" >/dev/null 2>&1
done
sleep 1
rm -f "$D/last_good"                       # a fresh demo starts from balance v1

# CPU0: physics + live loop.  CPU1-2: controllers + shadow pipeline.  Everything else floats.
# telemd -d: demo mode, the dashboard may inject faults (kill, naive restart, CPU storm).
# telemd drops root after binding the port; pitstopd spawns every controller unprivileged.
SLM=""
for s in "$D/bin/slm" /usr/sbin/slm /proc/boot/slm; do [ -x "$s" ] && { SLM="$s"; break; }; done
if [ -n "$SLM" ]; then
    # QNX SLM starts plantd -> pitstopd -> telemd in order and restarts any of them that dies
    : > "$D/pitstopd.log"                  # pitstopd appends to it, across SLM restarts
    # -R 5/min: at most 5 restarts a minute (SLM's default is 2), so a crash loop still stops
    "$SLM" -v -R 5/min "$D/pitstop-slm.xml" >"$D/slm.log" 2>&1 &
    echo $! > "$D/slm.pid"
    for i in 1 2 3 4 5 6 7 8 9 10; do [ -e /dev/pitstop ] && break; sleep 1; done
    sleep 1
else
    echo "(no slm found: starting without restart supervision)"
    "$D/bin/plantd" -c 0x1 >"$D/plantd.log" 2>&1 &
    sleep 1
    "$D/bin/pitstopd" -b "$D/bin" -l 0x1 -m 0x6 >"$D/pitstopd.log" 2>&1 &
    sleep 1
    "$D/bin/telemd" -d -p 8080 -w "$D/www" >"$D/telemd.log" 2>&1 &
    sleep 1
fi

# first release goes through the same pipeline (safety net holds the robot meanwhile)
echo "deploy balance_v1 0" > /dev/pitstop

echo "PitStop running${SLM:+ under SLM}."
echo "  status : cat /dev/pitstop"
echo "  robot  : cat /dev/cartpole"
echo "  deploy : echo deploy balance_v2 > /dev/pitstop"
echo "  logs   : slog2info -b pitstopd   |   $D/*.log"
