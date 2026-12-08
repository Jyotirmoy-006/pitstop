/*
 * client.c - a 1 kHz real-time loop that calls the server with a time budget.
 *   client <server_pid> <chid> [budget_us] [seconds]
 * Runs at SCHED_FIFO priority 50. Every 1 ms it sends one request, armed with TimerTimeout,
 * and reports how many calls timed out and how long the worst one held the loop.
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

typedef struct { uint16_t type; uint16_t pad; uint32_t n; } req_t;
typedef struct { uint32_t n; } rep_t;
#define REQ_TYPE 0x5101

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: client <server_pid> <chid> [budget_us] [seconds]\n");
        return 1;
    }
    pid_t pid = atoi(argv[1]);
    int chid = atoi(argv[2]);
    unsigned budget_us = argc > 3 ? (unsigned)atoi(argv[3]) : 300;
    unsigned secs = argc > 4 ? (unsigned)atoi(argv[4]) : 5;

    /* step 3: the caller's priority. The server will inherit it for each call. */
    struct sched_param sp = { .sched_priority = 50 };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    /* step 2: connect to the server's channel (by pid and channel id) */
    int coid = ConnectAttach(0, pid, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("ConnectAttach");
        return 1;
    }
    const double cps = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    unsigned ok = 0, timeouts = 0, over = 0;
    double worst_us = 0;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);

    for (unsigned n = 1; n <= secs * 1000; n++) {
        next.tv_nsec += 1000000;                        /* 1 kHz */
        if (next.tv_nsec >= 1000000000) {
            next.tv_nsec -= 1000000000;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

        req_t q = { REQ_TYPE, 0, n };
        rep_t r;
        /* step 4: a budget for the very next blocking kernel call, whether the server is
         * slow to receive (SEND-blocked) or slow to answer (REPLY-blocked) */
        uint64_t to = (uint64_t)budget_us * 1000;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
        uint64_t c0 = ClockCycles();
        int rc = MsgSend(coid, &q, sizeof(q), &r, sizeof(r));
        double us = (double)(ClockCycles() - c0) * 1e6 / cps;

        if (us > worst_us) worst_us = us;
        if (us > budget_us + 100) over++;               /* held the loop past its budget */
        if (rc == -1 && errno == ETIMEDOUT) timeouts++; /* a real loop uses a fallback here */
        else if (rc == -1) { perror("MsgSend"); return 1; }
        else ok++;
    }
    printf("client: %u calls, %u answered, %u timed out, worst call %.0f us, "
           "%u calls held the loop past the %u us budget\n",
           secs * 1000, ok, timeouts, worst_us, over, budget_us);
    return 0;
}
