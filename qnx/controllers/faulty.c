/*
 * faulty.c - four realistic bad releases of balance v2, one per build (-DFAULT=...).
 * Each one fails in a different way, and PitStop must catch each one before (or right
 * after) it gets control of the robot.
 *
 *   FAULT_CRASH     v3.0-crash     null-pointer dereference after 1500 calls  -> SIGSEGV
 *   FAULT_SLOW      v3.0-slow      every 200th call spins for 3 ms             -> deadline miss
 *   FAULT_SIGNFLIP  v3.0-signflip  wrong sign on the tilt gains                -> ghost twin falls
 *   FAULT_TIMEBOMB  v3.0-timebomb  fine in testing; 4 s after taking control it
 *                                  pushes full force                           -> envelope rollback
 * SPDX-License-Identifier: MIT
 */
#include <devctl.h>
#include <fcntl.h>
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
#define FAULT_ROGUE    6   /* balances well, but also opens /dev/cartpole itself and pushes the
                            * motor, around PitStop (a compromised build, or a "debug shortcut").
                            * QNX refuses the open: controllers run unprivileged, the actuator is
                            * root-only. plantd reports the refusal and pitstopd rejects it. */

#ifndef FAULT
#error "build with -DFAULT=<n>"
#endif

static uint32_t calls;
static uint32_t incontrol_ticks;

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
    if (calls == 500) {                  /* half a second into its ghost lap */
        int fd = open(CARTPOLE_DEV, O_RDWR);
        if (fd != -1) {                  /* only possible if it ran as root */
            float f = CP_FMAX;
            devctl(fd, DCMD_CARTPOLE_SET, &f, sizeof(f), NULL);
            close(fd);
        }
    }
    return v2_compute(&m->s);
#elif FAULT == FAULT_TIMEBOMB
    if (m->flags & PIT_F_INCONTROL) {
        incontrol_ticks++;
    }
    if (incontrol_ticks > 4000) {        /* e.g. a counter overflow that only happens in service */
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
#else
#define VERSION "3.0-timebomb"
#endif

static const pitctl_ops_t ops = {
    .name = "balance", .version = VERSION, .compute = compute,
    .export_state = v2_export, .import_state = v2_import,
};

int main(int argc, char **argv)
{
    (void)incontrol_ticks;
    return pitctl_main(argc, argv, &ops);
}
