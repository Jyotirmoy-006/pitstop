#!/bin/sh
# On the QNX target: who is using the CPUs, and are any stray PitStop processes left?
echo "== processes: $(pidin -f a | wc -l) lines"
pidin -f anp | grep -E 'hog|balance|v3_|ai_' | head
echo "== CPU use, 1 s sample"
hogs -i 1 -s 1 2>/dev/null | head -12 || echo "(hogs not available)"
echo "== uptime"; uptime 2>/dev/null; pidin info | head -2
