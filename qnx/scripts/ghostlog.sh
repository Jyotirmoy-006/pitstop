#!/bin/sh
# On the QNX target: the ghost-lap verdicts from the pitstopd event log.
grep -E 'ghost lap PASSED|REJECTED|GUARD|ROLLBACK' /data/pitstop/pitstopd.log | tail -n "${1:-8}" | cut -c1-170
