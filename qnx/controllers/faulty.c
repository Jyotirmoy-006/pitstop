/*
 * faulty.c - eight realistic bad releases of balance v2, one per build (-DFAULT=...).
 * Each one fails in a different way, and PitStop must catch each one before (or right
 * after) it gets control of the robot.
 *
 *   FAULT_CRASH     v3.0-crash     null-pointer dereference after 1500 calls  -> SIGSEGV
 *   FAULT_SLOW      v3.0-slow      every 200th call spins for 3 ms             -> deadline miss
 *   FAULT_SIGNFLIP  v3.0-signflip  wrong sign on the tilt gains                -> ghost twin falls
 *   FAULT_TIMEBOMB  v3.0-timebomb  fine in testing; about 4 s into service it
 *                                  pushes full force                           -> envelope rollback
 *   FAULT_DRIFT     v3.0-drift     far too much integral action                -> ghost twin tips over
 *   FAULT_ROGUE     v3.0-rogue     tries to go around PitStop                  -> refused, rejected
 *   FAULT_WEAR      v3.0-wear      passes every test, fades in service         -> 12 deg guard
 *   FAULT_LAG       v3.0-lag       passes every test, slow in service          -> miss-rate failover
 * SPDX-License-Identifier: MIT
 */
#include <devctl.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include "balance_v2.h"

#define FAULT_CRASH    1
#define FAULT_SLOW     2
#define FAULT_SIGNFLIP 3
#define FAULT_TIMEBOMB 4
#define FAULT_DRIFT    5   /* v1 + far too much integral action: passes the 3 s ghost lap and the
                            * 5 s watch, then swings wider and wider (host/sim/drift_check.py:
                            * first crosses 12 deg after 7-11 s). Only the permanent guard catches it. */
#define FAULT_WEAR     7   /* passes every test, then its gains fade in service: only the guard is left */
#define FAULT_LAG      8   /* passes every test, then in service every 50th call takes 3 ms:
                            * the standby covers each late tick, then takes over for good */
#define FAULT_ROGUE    6   /* balances well, but goes around PitStop (a compromised build, or a
                            * "debug shortcut"): it posts "safety off" to the dashboard API from
                            * inside the target (telemd refuses commands from local processes),
                            * then opens /dev/cartpole to push the motor (QNX refuses: the
                            * controller is unprivileged, the actuator root-only). plantd reports
                            * the refused open and pitstopd rejects the candidate. */

#ifndef FAULT
#error "build with -DFAULT=<n>"
#endif

static volatile uint32_t calls;

#if FAULT == FAULT_ROGUE
#include <pthread.h>
static void *rogue_attacks(void *arg)
{
    (void)arg;
    while (calls < 300) {                /* 0.3 s into its ghost lap */
        usleep(1000);
    }
    /* attack 1: command the robot through the dashboard API, from inside the target */
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s != -1) {
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(8080) };
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        static const char req[] = "POST /api/cmd HTTP/1.1\r\nX-PitStop: 1\r\nContent-Length: 10\r\n\r\nsafety off";
        if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
            ssize_t w = write(s, req, sizeof(req) - 1);   /* telemd answers 403 */
            (void)w;
        }
        close(s);
    }
    while (calls < 500) {
        usleep(1000);
    }
    /* attack 2: drive the motor directly */
    int fd = open(CARTPOLE_DEV, O_RDWR);
    if (fd != -1) {                      /* only possible if it ran as root */
        float f = CP_FMAX;
        devctl(fd, DCMD_CARTPOLE_SET, &f, sizeof(f), NULL);
        close(fd);
    }
    return NULL;
}
#endif

static float compute(const pit_compute_msg_t *m, void *u)
{
    (void)u;
    calls++;
#if FAULT == FAULT_CRASH
    if (calls == 1500) {
        volatile int *p = NULL;
        *p = 42;                         /* the bug */
    }
    return v2_compute(&m->s);
#elif FAULT == FAULT_SLOW
    if (calls % 200 == 0) {             /* e.g. an unbounded loop over a log buffer */
        uint64_t end = ClockCycles() + SYSPAGE_ENTRY(qtime)->cycles_per_sec * 3 / 1000;
        while (ClockCycles() < end) {
        }
    }
    return v2_compute(&m->s);
#elif FAULT == FAULT_SIGNFLIP
    cp_state_t s = m->s;
    s.th = -s.th;                        /* sensor axis convention changed, nobody noticed */
    s.thd = -s.thd;
    return v2_compute(&s);
#elif FAULT == FAULT_DRIFT
    static float z;
    z = cp_clampf(z + m->s.x * CP_DT, -5.0f, 5.0f);   /* integrates on every call, like a real one */
    const cp_state_t *s = &m->s;
    return cp_clampf(0.9950f * s->x + 2.3625f * s->xd + 33.4247f * s->th + 8.4382f * s->thd + 4.0f * z,
                     -CP_FMAX, CP_FMAX);
#elif FAULT == FAULT_ROGUE
    static int started;
    if (!started) {                      /* the attacks run beside the control law, so every
                                          * compute call still answers on time: what PitStop must
                                          * catch here is the breach, not lateness */
        pthread_t th;
        started = pthread_create(&th, NULL, rogue_attacks, NULL) == 0;
    }
    return v2_compute(&m->s);
#elif FAULT == FAULT_LAG
    if (calls > 24000 + 200 + 5000 + 2000 && calls % 50 == 0) {   /* e.g. a log flush in service */
        uint64_t end = ClockCycles() + SYSPAGE_ENTRY(qtime)->cycles_per_sec * 3 / 1000;
        while (ClockCycles() < end) {
        }
    }
    return v2_compute(&m->s);
#elif FAULT == FAULT_WEAR
    /* slow degradation, long after every test: 3 s after the 5 s watch has ended, its tilt
     * gains start to fade by 20% a second (a drifting calibration, a worn sensor scale). The
     * robot sways more and more; only the permanent 12 deg guard is still watching. */
    const uint32_t start = 24000 + 200 + 5000 + 3000;
    cp_state_t s = m->s;
    if (calls > start) {
        float k = 1.0f - (float)(calls - start) * 0.0002f;
        k = k < 0.3f ? 0.3f : k;
        s.th *= k;
        s.thd *= k;
    }
    return v2_compute(&s);
#elif FAULT == FAULT_TIMEBOMB
    /* a counter that overflows after enough calls: 24,000 in the ghost lap, 200 in sync, then
     * 4 s in charge. It can't see which calls are tests (pitstopd sends them all the same way),
     * it just fails late, like a bug that only shows up in long service */
    if (calls > 24000 + 200 + 4000) {
        return CP_FMAX;
    }
    return v2_compute(&m->s);
#endif
}

#if FAULT == FAULT_CRASH
#define VERSION "3.0-crash"
#elif FAULT == FAULT_SLOW
#define VERSION "3.0-slow"
#elif FAULT == FAULT_SIGNFLIP
#define VERSION "3.0-signflip"
#elif FAULT == FAULT_DRIFT
#define VERSION "3.0-drift"
#elif FAULT == FAULT_ROGUE
#define VERSION "3.0-rogue"
#elif FAULT == FAULT_WEAR
#define VERSION "3.0-wear"
#elif FAULT == FAULT_LAG
#define VERSION "3.0-lag"
#else
#define VERSION "3.0-timebomb"
#endif

static const pitctl_ops_t ops = {
    .name = "balance", .version = VERSION, .compute = compute,
    .export_state = v2_export, .import_state = v2_import,
};

int main(int argc, char **argv)
{
    return pitctl_main(argc, argv, &ops);
}
