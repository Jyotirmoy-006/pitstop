#!/bin/sh
# On the QNX target: start and stop the CPU storm, then confirm no hog is left behind.
echo "load on" > /dev/pitstop; sleep 2
echo "during storm: $(pidin -f anp | grep -c hog) hog thread lines"
pidin -f anp | grep hog | head -3
echo "load off" > /dev/pitstop; sleep 2
echo "after load off: $(pidin -f anp | grep -c hog) hog thread lines (want 0)"
grep -E "CPU storm" /data/pitstop/pitstopd.log | tail -2
