#!/bin/sh
# Runs ON THE QNX TARGET, in the directory with server and client. Every experiment of the
# codelab, one after another, with a label in front of each result.
#   sh run_all.sh | tee output.txt
# SPDX-License-Identifier: MIT
start_server() {            # $1: server options. Sets SP (pid) and CHID.
    ./server $1 > server.out 2>&1 &
    SP=$!
    sleep 1
    cat server.out
    CHID=$(sed -n 's/.*chid \([0-9]*\).*/\1/p' server.out)
}

echo "### clock tick on this target"
pidin syspage=qtime | grep nsec_inc

echo; echo "### A. server without _NTO_CHF_UNBLOCK, 300 us budget (TimerTimeout)"
start_server ""
./client $SP $CHID 300 5 &
CP=$!; sleep 2
echo "--- pidin while the client runs:"
pidin -p $SP -F "%a %b %N %p %J"
wait $CP

echo; echo "### B. same server, 2000 us budget (TimerTimeout)"
./client $SP $CHID 2000 5

echo; echo "### C. same server, 300 us budget, high-resolution timer (step 7)"
./client $SP $CHID 300 5 precise
kill $SP

echo; echo "### D. server WITH _NTO_CHF_UNBLOCK (-u), 300 us budget (TimerTimeout)"
start_server "-u"
./client $SP $CHID 300 5
kill $SP
