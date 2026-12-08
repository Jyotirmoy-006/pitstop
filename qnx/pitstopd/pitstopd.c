/*
 * pitstopd - change the controller of a running robot between two 1 kHz control ticks.
 *
 * Threads
 *   live    (prio 60)  1 kHz timer pulse -> read /dev/cartpole -> MsgSend(active, 300 us budget, enforced at the 1 ms clock tick)
 *                      -> write force. Fails over to the warm standby, then to a built-in
 *                      safety-net LQR, inside the same tick. Rolls back during the watch window
 *                      if the robot leaves its envelope.
 *   shadow  (prio 30)  runs the upgrade pipeline: spawn -> ghost lap (candidate drives a digital
 *                      twin through a scripted test) -> sync (state import + live data) ->
 *                      promote at a tick boundary -> watch. Keeps the standby warm.
 *                      Because QNX servers inherit the sender's priority, everything a
 *                      candidate computes runs at prio 30 and can never delay the live loop.
 *   main               resource manager for /dev/pitstop: cat for status, echo for commands.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <devctl.h>
#include <sys/iofunc.h>      /* must precede dispatch.h so RESMGR_OCB_T is iofunc_ocb_t */
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>
#include <sys/stat.h>

#include "../common/cartpole_model.h"
#include "../common/pitstop_proto.h"
#include "../common/pitstop_telem.h"
#include "../common/rtutil.h"

extern char **environ;

/* ------------------------------------------------------------------ tuning */
#define LIVE_PRIO        60
#define SHADOW_PRIO      30
#define CTL_BASE_PRIO    10     /* controllers idle here; they inherit the caller's prio */
#define HOG_PRIO         9      /* just below the default priority (10) of sshd and shells, so
                                 * the target stays reachable during the storm; the live loop
                                 * (60) and controllers it calls are far above either way */
#define BUDGET_US        300    /* compute budget per call                               */
#define GHOST_LEN_S      24.0f      /* twin time of the scripted test (kicks, wind, hard kick, settle) */
#define GHOST_SPEED      4          /* twin steps per pass: runs at 4x real time, ~6 s on the wall */
#define GHOST_END_M      2.2f       /* twin cart beyond this hits the end stop: reject */
#define SYNC_MS          200
#define WATCH_MS         5000
#define REG_TIMEOUT_MS   8000
#define ENVELOPE_RAD     0.10472f   /* 6 deg: leaving this during watch triggers rollback */
#define GUARD_GRACE      2000       /* ticks after a change of controller before the guard arms */
#define GUARD_RAD        0.20944f   /* 12 deg: permanent hard limit, also after the watch ends.
                                     * A standard 0.8 rad/s push peaks at 4-7 deg, so only an
                                     * unstable controller (or repeated hard pushes) gets here. */
#define GHOST_MAX_RAD    0.20944f   /* 12 deg: ghost lap fails above this                 */
#define GHOST_MAX_MISSES 5
#define SYNC_MAX_MISSES  2
#define LIVE_MISS_LIMIT  100    /* live_miss_score at which the active controller is replaced */
#define SYNC_TAIL_MS     50     /* reported, not gated: mean |u_cand - u_live| over the last 50 ms.
                                * Legitimate upgrades differ by up to ~7 N there (other gains),
                                * so equality is no safety test: host/sim/sync_gate_check.py  */
#define NSLOTS           8
#define DETACH_DELAY     20     /* ticks between kill and ConnectDetach (live may hold coid) */
#define LAT_WIN          1000
#define LAT_BIN_US       2.0f
#define LAT_BINS         501        /* 2 us bins up to 1 ms (the whole tick deadline) */
#define JH_BIN_US        5.0f   /* cumulative timer-jitter histogram: 0..5 ms in 5 us bins */
#define JH_BINS          1001

typedef struct {
    int used;
    pid_t pid;
    int coid;               /* -1 until the controller registered */
    int doomed;
    uint64_t doom_tick;
    char bin[48];
    char name[24];
    char version[24];
    uint32_t calls, misses;
    uint32_t live_consec_miss;  /* consecutive live misses (live thread only) */
    uint32_t live_miss_score;   /* +10 per live miss, -1 per answer in time: a controller late
                                 * on more than 1 in 10 calls reaches the limit (live thread) */
    float lat_last_us, lat_max_us;
} ctl_t;

static struct {
    pthread_mutex_t lock;          /* protects everything below; PI mutex, short sections only */
    ctl_t slot[NSLOTS];
    ctl_t *active, *standby, *cand;
    int phase;
    uint64_t phase_tick;           /* tick at which the phase began */
    int safety_on;
    uint64_t watch_until;          /* live thread: rollback window end tick */
    uint32_t rollbacks, failovers, guards;
    uint64_t guard_from;           /* guard armed from this tick on (grace after a takeover) */
    pid_t hog_pid;
    unsigned init_ms_default;
    uint64_t naive_t0;
} g = { .safety_on = 1 };

static pit_telem_t *T;
static pthread_mutex_t ev_lock;
static slog2_buffer_t slog_buf;
static int slog_ok;
static int plant_fd = -1;
static char bindir[512] = "/data/pitstop/bin";
static unsigned ctl_cpu_mask = 0x6, live_cpu_mask = 0x1;
static uint64_t cps;
static volatile uint64_t cur_tick;
static float now_t;
static volatile uint32_t sec_seq;       /* bumped by the live thread when plantd refused an open */
static volatile int32_t sec_pid;        /* ... and who it refused */

/* live -> shadow mailbox */
static pthread_mutex_t mb_lock;
static pthread_cond_t mb_cond = PTHREAD_COND_INITIALIZER;
static struct { uint64_t tick; float t; cp_state_t s; float u; } mb;

/* resmgr -> shadow command queue */
#define CMDQ 16
static pthread_mutex_t cq_lock;
static char cq[CMDQ][96];
static unsigned cq_head, cq_tail;

/* ------------------------------------------------------------------ events */
static void ev(int level, const char *fmt, ...)
{
    char text[112];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&ev_lock);
    uint64_t n = T->ev_head + 1;
    telem_event_t *e = &T->ev[(n - 1) % TELEM_EVENTS];
    e->seq = 0;
    __sync_synchronize();
    e->t = now_t;
    e->level = level;
    memcpy(e->text, text, sizeof(e->text));
    __sync_synchronize();
    e->seq = n;
    T->ev_head = n;
    pthread_mutex_unlock(&ev_lock);

    if (slog_ok) {
        slog2f(slog_buf, 0, level >= EV_WARN ? SLOG2_WARNING : SLOG2_INFO, "%s", text);
    }
    /* no printf here: ev() is called from the 1 kHz thread and a serial console can block
     * for milliseconds. log_thread prints at low priority instead. */
}

static void *log_thread(void *arg)
{
    (void)arg;
    uint64_t printed = 0;
    for (;;) {
        usleep(50000);
        uint64_t head = T->ev_head;
        if (head - printed > TELEM_EVENTS) {
            printed = head - TELEM_EVENTS;
        }
        while (printed < head) {
            telem_event_t e = T->ev[printed % TELEM_EVENTS];
            if (e.seq == printed + 1) {
                printf("[%9.3f] %s\n", e.t, e.text);
            }
            printed++;
        }
        fflush(stdout);
    }
    return NULL;
}

/* ------------------------------------------------------------------ helpers */
static inline uint64_t ms_to_ticks(unsigned ms) { return ms; }   /* 1 tick = 1 ms */

static int ctl_call(ctl_t *c, uint16_t flags, float t, const cp_state_t *s, float *force, float *lat_us)
{
    pit_compute_msg_t m;
    pit_compute_reply_t r = { .status = -1, .force = NAN };
    /* Every call looks the same to the controller, whatever it is for (ghost lap, sync, in
     * control, standby): no mode flag, the supervisor's wall clock, a per-controller counter.
     * Otherwise a controller could behave well only while it is being tested. */
    (void)flags;
    (void)t;
    m.type = PIT_MSG_COMPUTE;
    m.flags = 0;
    m.seq = c->calls;
    m.t = now_t;
    m.s = *s;
    uint64_t c0 = ClockCycles();
    /* TimerTimeout arms a timeout for the very next blocking kernel call, the MsgSend. QNX 8
     * fires it at the next 1 ms clock tick, so a hung call is cut off within about 1.2 ms
     * (measured: docs/CODELAB.md). */
    uint64_t to = (uint64_t)BUDGET_US * 1000ULL;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    long rc = MsgSend(c->coid, &m, sizeof(m), &r, sizeof(r));
    int err = errno;
    float us = rt_cyc_to_us(ClockCycles() - c0, cps);
    *lat_us = us;
    c->calls++;
    c->lat_last_us = us;
    if (us > c->lat_max_us) {
        c->lat_max_us = us;
    }
    if (rc == -1) {
        if (err == ETIMEDOUT) {
            c->misses++;
        }
        return err;
    }
    if (r.status != 0 || !isfinite(r.force)) {
        return EIO;
    }
    *force = r.force;
    return 0;
}

static int ctl_export(ctl_t *c, pit_blob_t *out)
{
    pit_export_msg_t m = { PIT_MSG_EXPORT, 0 };
    pit_export_reply_t r;
    uint64_t to = 2000000ULL;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    if (MsgSend(c->coid, &m, sizeof(m), &r, sizeof(r)) == -1) {
        return errno;
    }
    *out = r.blob;
    return 0;
}

static int ctl_import(ctl_t *c, const pit_blob_t *in, int32_t *result)
{
    pit_import_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = PIT_MSG_IMPORT;
    m.blob = *in;
    uint64_t to = 2000000ULL;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    if (MsgSend(c->coid, &m, sizeof(m), result, sizeof(*result)) == -1) {
        return errno;
    }
    return 0;
}

static float safety_net(const cp_state_t *s)
{
    /* K_net from host/sim/design_and_check.py: conservative, always available */
    float f = 0.4977f * s->x + 1.4235f * s->xd + 28.3202f * s->th + 7.1764f * s->thd;
    return cp_clampf(f, -CP_FMAX, CP_FMAX);
}

static void ctl_to_telem(const ctl_t *c, telem_ctl_t *t)
{
    memcpy(t->name, c->name, sizeof(t->name));
    memcpy(t->version, c->version, sizeof(t->version));
    t->pid = c->pid;
    t->calls = c->calls;
    t->misses = c->misses;
    t->lat_last_us = c->lat_last_us;
    t->lat_max_us = c->lat_max_us;
}

static const char *ctl_label(const ctl_t *c, char *buf, size_t n)
{
    if (c == NULL) {
        snprintf(buf, n, "safety-net");
    } else if (c->name[0]) {
        snprintf(buf, n, "%s v%s", c->name, c->version);
    } else {
        snprintf(buf, n, "%s (pid %d)", c->bin, (int)c->pid);
    }
    return buf;
}

/* Mark for death. Caller holds g.lock. The shadow thread kills and later detaches. */
static void doom_locked(ctl_t *c)
{
    if (c && c->used && !c->doomed) {
        c->doomed = 1;
        c->doom_tick = cur_tick;
        if (c->pid > 0) {
            kill(c->pid, SIGKILL);
        }
    }
}

/* The live loop must never block on the robot: each devctl() gets a kernel timeout
 * (TimerTimeout on the send and the reply), like the controller calls do. devctl() returns
 * an error number, not -1. */
#define PLANT_TIMEOUT_NS 500000ULL

static int plant_get(cp_status_t *st)
{
    uint64_t to = PLANT_TIMEOUT_NS;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    return devctl(plant_fd, DCMD_CARTPOLE_GET, st, sizeof(*st), NULL) == EOK ? 0 : -1;
}

static int plant_set(float f)
{
    uint64_t to = PLANT_TIMEOUT_NS;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    return devctl(plant_fd, DCMD_CARTPOLE_SET, &f, sizeof(f), NULL) == EOK ? 0 : -1;
}

/* ------------------------------------------------------------------ live thread */
static void *live_thread(void *arg)
{
    (void)arg;
    rt_pin(live_cpu_mask);
    int chid = rt_periodic_pulse(1000000ULL, LIVE_PRIO, _PULSE_CODE_MINAVAIL, NULL);
    if (chid == -1) {
        perror("pitstopd: timer");
        exit(EXIT_FAILURE);
    }

    static uint16_t lat_win[LAT_WIN];
    static uint32_t lat_hist[LAT_BINS];
    static float jit_win[LAT_WIN];
    unsigned wi = 0;
    lat_hist[0] = LAT_WIN;
    float p99 = 0, latmax = 0, jitmax = 0;
    uint64_t last_ns = 0;
    uint32_t misses_total = 0;
    uint32_t uncontrolled = 0;
    static uint32_t jh[JH_BINS];
    uint64_t jh_n = 0;
    uint32_t stalls = 0;
    float jp50 = 0, jp99 = 0, jp999 = 0, jmax_all = 0;
    uint64_t prev_stale = 0, prev_cut = 0, plant_stale = 0, plant_cut = 0;
    int have_prev_plant = 0, prev_safety = 1;
    uint32_t prev_denied = 0, plant_fails = 0;
    static float fwin[LAT_WIN];
    float fpeak = 0;
    static uint16_t busy_win[LAT_WIN];
    static uint32_t busy_hist[LAT_BINS];
    static float bwin[LAT_WIN];
    busy_hist[0] = LAT_WIN;
    float lp99 = 0, lmax = 0;
    uint64_t t0_ns = rt_now_ns();

    for (;;) {
        if (rt_timer_wait(chid) == -1) {
            continue;
        }
        uint64_t c_wake = ClockCycles();
        uint64_t now_ns = rt_now_ns();
        float jitter = last_ns ? fabsf((float)(now_ns - last_ns) / 1000.0f - 1000.0f) : 0.0f;
        last_ns = now_ns;
        uint64_t tick = ++cur_tick;
        float t = (float)((now_ns - t0_ns) / 1e9);
        now_t = t;

        cp_status_t st;
        if (plant_get(&st) == -1) {
            if (prev_safety) {
                uncontrolled++;     /* no sensor reading -> no command written this tick */
            }
            /* 50 failed reads in a row: plantd was probably restarted (SLM), so our connection
             * is to a process that no longer exists. Reconnect to the new one. */
            if (++plant_fails % 50 == 0) {
                int nfd = open(CARTPOLE_DEV, O_RDWR);
                if (nfd != -1) {
                    int old = plant_fd;
                    plant_fd = nfd;
                    close(old);
                    ev(EV_WARN, "robot connection lost; reconnected to " CARTPOLE_DEV " after %u failed reads",
                       plant_fails);
                    plant_fails = 0;
                    have_prev_plant = 0;    /* the new plantd's counters start from zero */
                }
            }
            continue;
        }
        plant_fails = 0;
        if (have_prev_plant && st.denied_opens != prev_denied) {
            sec_pid = st.denied_pid;            /* the shadow thread names and removes it */
            __sync_synchronize();
            sec_seq++;
        }
        prev_denied = st.denied_opens;

        /* ---- snapshot roles at the tick boundary: promotions/rollbacks are atomic here ---- */
        pthread_mutex_lock(&g.lock);
        ctl_t *a = (g.active && !g.active->doomed && g.active->coid >= 0) ? g.active : NULL;
        ctl_t *sb = (g.standby && !g.standby->doomed && g.standby->coid >= 0) ? g.standby : NULL;
        int safety = g.safety_on;
        int watching = (tick < g.watch_until);
        pthread_mutex_unlock(&g.lock);

        float u = NAN, lat = 0.0f;
        int src = SRC_NONE;
        char lb[64];

        if (a) {
            int rc = ctl_call(a, PIT_F_LIVE | PIT_F_INCONTROL, t, &st.s, &u, &lat);
            if (rc == 0) {
                src = SRC_ACTIVE;
                a->live_consec_miss = 0;
                if (a->live_miss_score) {
                    a->live_miss_score--;
                }
            } else {
                u = NAN;            /* this tick: standby or safety net answers instead */
                if (rc == ETIMEDOUT) {
                    misses_total++;
                    a->live_consec_miss++;
                    a->live_miss_score += 10;
                }
                int dead = (rc != ETIMEDOUT && rc != EINTR);
                if (dead || a->live_consec_miss >= 3 || a->live_miss_score >= LIVE_MISS_LIMIT) {
                    /* same tick failover: standby first, else safety net */
                    pthread_mutex_lock(&g.lock);
                    g.guard_from = cur_tick + GUARD_GRACE;
                    if (g.active == a) {
                        g.active = sb;
                        g.standby = NULL;
                        g.watch_until = 0;
                        g.failovers++;
                        doom_locked(a);
                    }
                    pthread_mutex_unlock(&g.lock);
                    ev(EV_BAD, "%s %s at tick %llu (worst call %.0f us, budget %d us) -> %s took over in the same tick",
                       ctl_label(a, lb, sizeof(lb)), dead ? "DIED" : a->live_consec_miss >= 3 ? "missed 3 deadlines" : "missed too many deadlines",
                       (unsigned long long)tick, a->lat_max_us, BUDGET_US, sb ? "standby" : "safety net");
                    if (sb && ctl_call(sb, PIT_F_LIVE | PIT_F_INCONTROL, t, &st.s, &u, &lat) == 0) {
                        src = SRC_STANDBY;
                    }
                } else if (sb && ctl_call(sb, PIT_F_LIVE | PIT_F_INCONTROL, t, &st.s, &u, &lat) == 0) {
                    src = SRC_STANDBY;   /* single late answer: standby covers this tick */
                }
            }
        }
        if (!isfinite(u) && safety) {
            u = safety_net(&st.s);
            src = SRC_SAFETY;
        }

        /* ---- runtime assurance, two layers, both acting in this tick:
         *   watch : for 5 s after a promotion, leaving the +-6 deg envelope rolls back
         *   guard : at all times, crossing the 12 deg hard limit hands over to the standby
         *           (a slow instability can pass the ghost lap and the watch, then grow) ---- */
        int roll = watching && src == SRC_ACTIVE && fabsf(st.s.th) > ENVELOPE_RAD;
        /* the guard holds off for GUARD_GRACE ticks after any change of controller: one that has
         * just taken over a tilted robot (after a rollback the pole keeps leaning to ~13 deg while
         * it recovers) must not be blamed for the state it inherited. It also stays quiet once the
         * robot is already down (e.g. after a naive restart): no controller can be blamed for that */
        int guard = !watching && src == SRC_ACTIVE && tick >= g.guard_from && !st.fallen &&
                    fabsf(st.s.th) > GUARD_RAD;
        if (roll || guard) {
            pthread_mutex_lock(&g.lock);
            if (g.active != a) {
                /* the roles changed since this tick's snapshot (the shadow thread promoted or
                 * removed a controller): don't blame whoever is active now for a's tilt */
                pthread_mutex_unlock(&g.lock);
                roll = guard = 0;
            }
        }
        if (roll || guard) {            /* still holding g.lock from the check above */
            g.guard_from = cur_tick + GUARD_GRACE;
            ctl_t *bad = g.active;
            g.active = g.standby;
            g.standby = NULL;
            g.watch_until = 0;
            if (roll) {
                g.rollbacks++;
            } else {
                g.guards++;
            }
            doom_locked(bad);
            ctl_t *back = g.active;
            pthread_mutex_unlock(&g.lock);
            char lb2[64];
            if (roll) {
                ev(EV_BAD, "ROLLBACK: %s left the envelope (tilt %.1f deg) -> %s back in control at tick %llu",
                   ctl_label(bad, lb, sizeof(lb)), st.s.th * 57.29578f,
                   ctl_label(back, lb2, sizeof(lb2)), (unsigned long long)tick);
            } else {
                ev(EV_BAD, "GUARD: %s drove the robot to %.1f deg after its watch (hard limit %.0f) -> %s took over at tick %llu",
                   ctl_label(bad, lb, sizeof(lb)), st.s.th * 57.29578f, GUARD_RAD * 57.29578f,
                   ctl_label(back, lb2, sizeof(lb2)), (unsigned long long)tick);
            }
            u = NAN;
            if (back && ctl_call(back, PIT_F_LIVE | PIT_F_INCONTROL, t, &st.s, &u, &lat) == 0) {
                src = SRC_STANDBY;
            } else if (safety) {
                u = safety_net(&st.s);
                src = SRC_SAFETY;
            }
        }

        /* ---- actuator-side truth: what plantd saw since the last tick, while PitStop was in charge ---- */
        /* the delta covers the steps since the previous tick, so it belongs to the PREVIOUS tick's
         * mode: steps taken while the safety net was off (naive restart, operator test) are not
         * PitStop's, even if the net was switched back on in between */
        if (have_prev_plant && st.stale_steps >= prev_stale && st.cut_steps >= prev_cut && prev_safety) {
            plant_stale += st.stale_steps - prev_stale;
            plant_cut += st.cut_steps - prev_cut;
        }
        prev_stale = st.stale_steps;
        prev_cut = st.cut_steps;
        prev_safety = safety;
        have_prev_plant = 1;

        int written = isfinite(u) && plant_set(cp_clampf(u, -CP_FMAX, CP_FMAX)) == 0;
        /* whole-tick busy time: read sensors + controller + any failover + write motor */
        float busy = rt_cyc_to_us(ClockCycles() - c_wake, cps);
        unsigned bb = (unsigned)(busy / LAT_BIN_US);
        if (bb >= LAT_BINS) {
            bb = LAT_BINS - 1;
        }
        busy_hist[busy_win[wi]]--;
        busy_win[wi] = (uint16_t)bb;
        busy_hist[bb]++;
        bwin[wi] = busy;
        if (!written && safety) {
            uncontrolled++;     /* measured, not assumed: PitStop was in charge and nobody drove the motor */
        }
        /* with the safety net off (the deliberate "naive restart" baseline) gaps are the point of
         * the demo and are reported by the naive-restart event instead of this counter */
        /* no source: no command -> plantd's actuator watchdog cuts the motor after 20 ms */

        /* ---- cumulative timer-jitter histogram (skip the first tick: no previous period) ---- */
        if (tick > 1) {
            unsigned jb = (unsigned)(jitter / JH_BIN_US);
            jh[jb >= JH_BINS ? JH_BINS - 1 : jb]++;
            jh_n++;
            if (jitter > jmax_all) {
                jmax_all = jitter;
            }
            if (jitter > 500.0f) {      /* period off by > 0.5 ms either way (a late tick, or the short one catching up) */
                stalls++;
            }
            if (tick % 100 == 0) {
                uint64_t acc = 0;
                int got50 = 0, got99 = 0, got999 = 0;
                for (unsigned b = 0; b < JH_BINS; b++) {
                    acc += jh[b];
                    float v = (float)(b + 1) * JH_BIN_US;
                    if (!got50 && acc * 100 >= jh_n * 50) { jp50 = v; got50 = 1; }
                    if (!got99 && acc * 100 >= jh_n * 99) { jp99 = v; got99 = 1; }
                    if (!got999 && acc * 1000 >= jh_n * 999) { jp999 = v; got999 = 1; break; }
                }
            }
        }

        /* ---- statistics over the last LAT_WIN ticks ---- */
        unsigned bin = (unsigned)(lat / LAT_BIN_US);
        if (bin >= LAT_BINS) {
            bin = LAT_BINS - 1;
        }
        lat_hist[lat_win[wi]]--;
        lat_win[wi] = (uint16_t)bin;
        lat_hist[bin]++;
        jit_win[wi] = jitter;
        fwin[wi] = isfinite(u) ? fabsf(u) : 0.0f;
        wi = (wi + 1) % LAT_WIN;
        if (tick % 100 == 0) {
            unsigned acc = 0, b = 0;
            for (b = 0; b < LAT_BINS; b++) {
                acc += lat_hist[b];
                if (acc >= LAT_WIN * 99 / 100) {
                    break;
                }
            }
            p99 = (float)(b + 1) * LAT_BIN_US;
            latmax = 0;
            for (int i = LAT_BINS - 1; i >= 0; i--) {
                if (lat_hist[i]) {
                    latmax = (float)(i + 1) * LAT_BIN_US;
                    break;
                }
            }
            unsigned bacc = 0, bbin = 0;
            for (bbin = 0; bbin < LAT_BINS; bbin++) {
                bacc += busy_hist[bbin];
                if (bacc >= LAT_WIN * 99 / 100) {
                    break;
                }
            }
            lp99 = (float)(bbin + 1) * LAT_BIN_US;
            lmax = 0;
            jitmax = 0;
            fpeak = 0;
            for (unsigned i = 0; i < LAT_WIN; i++) {
                if (bwin[i] > lmax) {
                    lmax = bwin[i];
                }
                if (jit_win[i] > jitmax) {
                    jitmax = jit_win[i];
                }
                if (fwin[i] > fpeak) {
                    fpeak = fwin[i];
                }
            }
        }

        /* ---- publish ---- */
        telem_live_t *L = &T->live;
        pthread_mutex_lock(&g.lock);
        seq_begin(&L->seq);
        L->tick = tick;
        L->t = t;
        L->s = st.s;
        L->force = isfinite(u) ? u : 0.0f;
        L->fallen = st.fallen;
        L->source = src;
        L->jitter_us = jitter;
        L->jitter_max_us = jitmax;
        L->jit_p50_us = jp50;
        L->jit_p99_us = jp99;
        L->jit_p999_us = jp999;
        L->jit_all_max_us = jmax_all;
        L->stalls = stalls;
        L->lat_us = lat;
        L->lat_p99_us = p99;
        L->lat_max_us = latmax;
        L->misses_total = misses_total;
        L->failovers = g.failovers;
        L->rollbacks = g.rollbacks;
        L->uncontrolled_ticks = uncontrolled;
        L->guards = g.guards;
        L->plant_stale = plant_stale;
        L->plant_cut = plant_cut;
        L->plant_cut_total = prev_cut;     /* plantd's raw count, read this tick */
        L->force_peak = fpeak;
        L->loop_p99_us = lp99;
        L->loop_max_us = lmax;
        L->has_active = g.active != NULL;
        L->has_standby = g.standby != NULL;
        if (g.active) ctl_to_telem(g.active, &L->active);
        if (g.standby) ctl_to_telem(g.standby, &L->standby);
        L->safety_on = (uint32_t)g.safety_on;
        L->watch = tick < g.watch_until;
        L->watch_progress = L->watch ? 1.0f - (float)(g.watch_until - tick) / WATCH_MS : 0.0f;
        seq_end(&L->seq);
        pthread_mutex_unlock(&g.lock);

        pthread_mutex_lock(&mb_lock);
        mb.tick = tick;
        mb.t = t;
        mb.s = st.s;
        mb.u = isfinite(u) ? u : 0.0f;
        pthread_cond_signal(&mb_cond);
        pthread_mutex_unlock(&mb_lock);
    }
    return NULL;
}

/* ------------------------------------------------------------------ shadow thread */
static int valid_bin(const char *b)
{
    if (b[0] == '\0' || b[0] == '.' || strlen(b) >= 48) {
        return 0;
    }
    for (const char *p = b; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.')) {
            return 0;
        }
    }
    return 1;
}

/* unprivileged: controllers run as PIT_CTL_UID (never root), so the kernel's permission
 * check keeps them off /dev/cartpole; tools (the CPU storm) keep pitstopd's credentials */
static pid_t spawn_prog(const char *bin, char *const extra[], int prio, int unprivileged)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", bindir, bin);
    char *argv[12];
    int n = 0;
    argv[n++] = path;
    for (int i = 0; extra && extra[i] && n < 11; i++) {
        argv[n++] = extra[i];
    }
    argv[n] = NULL;

    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    posix_spawnattr_setschedpolicy(&a, SCHED_FIFO);
    posix_spawnattr_setschedparam(&a, &sp);
    uint32_t flags = POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM;
    if (unprivileged) {
        /* each controller gets its own uid, so one can't signal or debug another */
        static unsigned uid_next;
        posix_spawnattr_setcred(&a, (uid_t)(PIT_CTL_UID + uid_next++ % PIT_CTL_UIDS), PIT_CTL_GID);
        flags |= POSIX_SPAWN_SETCRED;
    }
    posix_spawnattr_setxflags(&a, flags);
    pid_t pid = -1;
    int rc = posix_spawn(&pid, path, NULL, &a, argv, environ);
    posix_spawnattr_destroy(&a);
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return pid;
}

static ctl_t *slot_alloc_locked(void)
{
    for (int i = 0; i < NSLOTS; i++) {
        if (!g.slot[i].used) {
            memset(&g.slot[i], 0, sizeof(g.slot[i]));
            g.slot[i].used = 1;
            g.slot[i].coid = -1;
            return &g.slot[i];
        }
    }
    return NULL;
}

static void start_candidate(const char *bin, unsigned init_ms, int naive)
{
    char ims[16], cms[16];
    snprintf(ims, sizeof(ims), "%u", init_ms);
    snprintf(cms, sizeof(cms), "0x%x", ctl_cpu_mask);
    char *extra[] = { "-i", ims, "-c", cms, NULL };

    if (!valid_bin(bin)) {
        ev(EV_WARN, "deploy refused: bad program name");
        return;
    }
    pthread_mutex_lock(&g.lock);
    int busy = g.cand != NULL || g.phase == PH_NAIVE;
    pthread_mutex_unlock(&g.lock);
    if (busy) {
        ev(EV_WARN, "deploy refused: an upgrade is already in progress");
        return;
    }

    if (naive) {
        /* the baseline everyone uses today: stop the old one, start the new one */
        pthread_mutex_lock(&g.lock);
        doom_locked(g.active);
        doom_locked(g.standby);
        g.active = g.standby = NULL;
        g.safety_on = 0;
        g.watch_until = 0;
        g.naive_t0 = cur_tick;
        pthread_mutex_unlock(&g.lock);
        ev(EV_WARN, "NAIVE restart: old controller stopped, starting %s (no PitStop)", bin);
    }

    pid_t pid = spawn_prog(bin, extra, CTL_BASE_PRIO, 1);
    if (pid == -1) {
        ev(EV_WARN, "deploy %s failed: %s", bin, strerror(errno));
        if (naive) {
            pthread_mutex_lock(&g.lock);
            g.safety_on = 1;
            pthread_mutex_unlock(&g.lock);
        }
        return;
    }
    pthread_mutex_lock(&g.lock);
    ctl_t *c = slot_alloc_locked();
    if (c == NULL) {
        pthread_mutex_unlock(&g.lock);
        kill(pid, SIGKILL);
        ev(EV_WARN, "deploy refused: no free slot");
        return;
    }
    c->pid = pid;
    snprintf(c->bin, sizeof(c->bin), "%s", bin);
    g.cand = c;
    g.phase = naive ? PH_NAIVE : PH_WAIT_REG;
    g.phase_tick = cur_tick;
    pthread_mutex_unlock(&g.lock);
    if (!naive) {
        ev(EV_INFO, "deploy %s: spawned pid %d (start-up %u ms), old version stays in control",
           bin, (int)pid, init_ms);
    }
}

/* ---- recovery state: the last controller that passed its watch. If pitstopd itself dies,
 * SLM restarts it; the new instance holds the robot with its safety net and sends this one
 * through the full pipeline again. start.sh removes the file for a fresh demo. ---- */
static char statefile[512] = "/data/pitstop/last_good";
static char last_saved[48];           /* shadow thread only */

static void save_last_good(const char *bin)
{
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", statefile);
    FILE *f = fopen(tmp, "w");
    if (f == NULL) {
        return;
    }
    fprintf(f, "%s\n", bin);
    if (fclose(f) == 0) {
        rename(tmp, statefile);     /* atomic: a crash never leaves half a name */
    }
}

static int load_last_good(char *bin, size_t n)
{
    FILE *f = fopen(statefile, "r");
    if (f == NULL) {
        return 0;
    }
    char line[64] = "";
    int ok = fgets(line, sizeof(line), f) != NULL;
    fclose(f);
    line[strcspn(line, "\r\n")] = '\0';
    if (!ok || !valid_bin(line)) {
        return 0;
    }
    snprintf(bin, n, "%s", line);
    return 1;
}

static void reject_candidate(const char *why)
{
    char lb[64];
    pthread_mutex_lock(&g.lock);
    ctl_t *c = g.cand;
    g.cand = NULL;
    g.phase = PH_IDLE;
    doom_locked(c);
    pthread_mutex_unlock(&g.lock);
    T->sh.rejects++;
    ev(EV_BAD, "REJECTED %s: %s. Robot never noticed.", ctl_label(c, lb, sizeof(lb)), why);
}

/* plantd refused an open of /dev/cartpole (root-only). If one of our controllers did it,
 * it tried to drive the motor around PitStop: a candidate is rejected, a controller in
 * charge is killed (the live loop fails over to the standby in the same tick). */
static void handle_security(pid_t pid)
{
    char lb[64];
    pthread_mutex_lock(&g.lock);
    ctl_t *c = (g.cand && g.cand->pid == pid) ? g.cand
             : (g.active && g.active->pid == pid) ? g.active
             : (g.standby && g.standby->pid == pid) ? g.standby : NULL;
    int is_cand = c && c == g.cand;
    if (c) {
        ctl_label(c, lb, sizeof(lb));
    }
    pthread_mutex_unlock(&g.lock);
    if (c == NULL) {
        ev(EV_WARN, "SECURITY: pid %d tried to open " CARTPOLE_DEV " and QNX refused it (root-only)",
           (int)pid);
        return;
    }
    ev(EV_BAD, "SECURITY: %s tried to open " CARTPOLE_DEV " and drive the motor directly. "
       "QNX refused it: controllers run unprivileged, the actuator is root-only", lb);
    if (is_cand) {
        reject_candidate("tried to reach the motor around PitStop");
    } else {
        kill(pid, SIGKILL);     /* the live thread sees it die and fails over in the same tick */
    }
}

static void handle_command(char *line)
{
    char a1[64] = "", a2[64] = "";
    unsigned v = 0;
    int n = sscanf(line, "%63s %63s %u", a1, a2, &v);
    if (n <= 0) {
        return;
    }
    if (strcmp(a1, "deploy") == 0 && n >= 2) {
        start_candidate(a2, n >= 3 ? v : g.init_ms_default, 0);
    } else if (strcmp(a1, "naive") == 0 && n >= 2) {
        start_candidate(a2, n >= 3 ? v : g.init_ms_default, 1);
    } else if (strcmp(a1, "abort") == 0) {
        pthread_mutex_lock(&g.lock);
        int has = g.cand != NULL;
        pthread_mutex_unlock(&g.lock);
        if (has) {
            reject_candidate("aborted by operator");
        }
    } else if (strcmp(a1, "load") == 0) {
        if (strcmp(a2, "on") == 0 && g.hog_pid <= 0) {
            int ncpu = _syspage_ptr->num_cpu;
            char nbuf[8];
            snprintf(nbuf, sizeof(nbuf), "%d", ncpu);
            char *extra[] = { "-n", nbuf, NULL };
            g.hog_pid = spawn_prog("hog", extra, HOG_PRIO, 0);
            if (g.hog_pid > 0) {
                T->sh.load_on = 1;
                ev(EV_WARN, "CPU storm ON: %d busy threads at prio %d, one per core", ncpu, HOG_PRIO);
            }
        } else if (strcmp(a2, "off") == 0 && g.hog_pid > 0) {
            kill(g.hog_pid, SIGKILL);
            g.hog_pid = 0;
            T->sh.load_on = 0;
            ev(EV_INFO, "CPU storm OFF");
        }
    }
}

static void *shadow_thread(void *arg)
{
    (void)arg;
    rt_pin(ctl_cpu_mask);
    uint64_t seen = 0;
    cp_state_t ghost = { 0 };
    cp_rng_t grng = { 0x2545F4914F6CDD1DULL };
    float ghost_t = 0, ghost_u = 0, ghost_max = 0, du_sum = 0, du_tail = 0;
    uint32_t ghost_miss = 0, ghost_consec = 0, sync_miss = 0, sync_n = 0, ghost_k = 0, tail_n = 0;
    float ghost_ss1 = 0, ghost_ss2 = 0, ghost_settle_rms = 0;
    uint32_t ghost_n1 = 0, ghost_n2 = 0;
    int ghost_stage = 0;
    uint32_t sec_seen = 0;
    char lb[64];

    for (;;) {
        pthread_mutex_lock(&mb_lock);
        while (mb.tick == seen) {
            pthread_cond_wait(&mb_cond, &mb_lock);
        }
        seen = mb.tick;
        cp_state_t s = mb.s;
        float u_live = mb.u;
        float t = mb.t;
        pthread_mutex_unlock(&mb_lock);

        /* ---- commands ---- */
        for (;;) {
            char line[96];
            pthread_mutex_lock(&cq_lock);
            int have = cq_head != cq_tail;
            if (have) {
                memcpy(line, cq[cq_tail % CMDQ], sizeof(line));
                cq_tail++;
            }
            pthread_mutex_unlock(&cq_lock);
            if (!have) {
                break;
            }
            handle_command(line);
        }

        /* ---- recovery state: remember whichever controller is in charge once the pipeline is
         * idle. A rollback, guard trip or failover changes it too, so a restart never brings
         * back a version that was removed. ---- */
        {
            char cur[48] = "";
            pthread_mutex_lock(&g.lock);
            if (g.phase == PH_IDLE && g.active && g.active->coid >= 0 && !g.active->doomed) {
                snprintf(cur, sizeof(cur), "%s", g.active->bin);
            }
            pthread_mutex_unlock(&g.lock);
            if (cur[0] && strcmp(cur, last_saved) != 0) {
                save_last_good(cur);
                snprintf(last_saved, sizeof(last_saved), "%s", cur);
            }
        }

        /* ---- access control: did a controller try to open the actuator? ---- */
        if (sec_seq != sec_seen) {
            sec_seen = sec_seq;
            __sync_synchronize();
            handle_security((pid_t)sec_pid);
        }

        /* ---- reap doomed slots once the live thread can no longer hold their coid ---- */
        pthread_mutex_lock(&g.lock);
        for (int i = 0; i < NSLOTS; i++) {
            ctl_t *c = &g.slot[i];
            if (c->used && c->doomed && seen > c->doom_tick + DETACH_DELAY &&
                c != g.active && c != g.standby && c != g.cand) {
                if (c->coid >= 0) {
                    ConnectDetach(c->coid);
                }
                c->used = 0;
            }
        }
        ctl_t *cand = g.cand;
        ctl_t *active = g.active;
        ctl_t *standby = g.standby;
        int phase = g.phase;
        /* the live thread may already be a tick ahead of `seen`: never let this go negative */
        uint64_t ph_ticks = seen > g.phase_tick ? seen - g.phase_tick : 0;
        pthread_mutex_unlock(&g.lock);

        /* ---- upgrade pipeline ---- */
        switch (phase) {
        case PH_WAIT_REG:
            if (cand->coid >= 0) {
                ghost = s;                      /* ghost starts from the robot's real state */
                ghost_t = 0;
                ghost_k = 0;
                ghost_max = 0;
                ghost_ss1 = ghost_ss2 = 0;
                ghost_n1 = ghost_n2 = 0;
                ghost_stage = 1;
                ghost_miss = 0;
                ghost_consec = 0;
                pthread_mutex_lock(&g.lock);
                g.phase = PH_GHOST;
                g.phase_tick = seen;
                pthread_mutex_unlock(&g.lock);
                ev(EV_INFO, "%s ready -> GHOST LAP: 24 s on the digital twin at 4x speed (kicks, side wind, hard kick, settle)",
                   ctl_label(cand, lb, sizeof(lb)));
            } else if (ph_ticks > ms_to_ticks(REG_TIMEOUT_MS)) {
                reject_candidate("did not start");
            }
            break;

        case PH_GHOST: {
            /* The twin is a simulation, so it runs faster than real time: GHOST_SPEED steps per
             * pass of this thread, at priority 30 on CPUs 1-2. 24 s of scripted test in ~6 s. */
            int verdict = 0;                    /* 0 running, 1 passed, -1 rejected */
            char why[112] = "";
            for (int step = 0; step < GHOST_SPEED && verdict == 0; step++) {
                /* scenario: kicks, a steady side wind, a harder kick, then a quiet settle */
                float tt = ghost_k * CP_DT;
                if (ghost_k == 1000) ghost.thd += 0.8f;
                if (ghost_k == 3000) ghost.thd -= 0.8f;
                if (ghost_k == 15000) ghost.thd += 1.2f;
                float wind = (tt >= 5.0f && tt < 13.0f) ? 1.0f : 0.0f;
                ghost_stage = tt < 5.0f ? 1 : tt < 13.0f ? 2 : tt < 16.0f ? 3 : 4;
                /* the candidate sees the twin through noisy sensors */
                cp_state_t seen_s = ghost;
                seen_s.x += 0.001f * cp_rng_gauss(&grng);
                seen_s.th += 0.00175f * cp_rng_gauss(&grng);
                seen_s.thd += 0.0105f * cp_rng_gauss(&grng);

                float uc = 0, lat = 0;
                int rc = ctl_call(cand, PIT_F_GHOST, tt, &seen_s, &uc, &lat);
                if (rc == ETIMEDOUT) {
                    ghost_miss++;
                    ghost_consec++;
                    uc = 0;                     /* a late answer is no answer */
                } else if (rc == 0) {
                    ghost_consec = 0;
                } else {
                    snprintf(why, sizeof(why), "crashed during ghost lap at t=%.2f s", tt);
                    verdict = -1;
                    break;
                }
                cp_step(&ghost, uc + wind, &grng);
                ghost_u = uc;
                ghost_k++;
                ghost_t = ghost_k * CP_DT;
                float th = fabsf(ghost.th);
                if (th > ghost_max) {
                    ghost_max = th;
                }
                if (ghost_t >= 16.0f && ghost_t < 20.0f) { ghost_ss1 += th * th; ghost_n1++; }
                else if (ghost_t >= 20.0f)                { ghost_ss2 += th * th; ghost_n2++; }

                /* misses: more than 5 AND more than 0.1% of calls (VM pauses alone cause a few) */
                if (ghost_miss > GHOST_MAX_MISSES && ghost_miss * 1000u > ghost_k) {
                    if (ghost_consec == ghost_miss) {
                        snprintf(why, sizeof(why), "stopped answering at t=%.2f s (crashed or hung)",
                                 (ghost_k - ghost_consec) * CP_DT);
                    } else {
                        snprintf(why, sizeof(why), "missed %u deadlines (budget %d us, worst %.0f us)",
                                 ghost_miss, BUDGET_US, cand->lat_max_us);
                    }
                    verdict = -1;
                } else if (th > GHOST_MAX_RAD) {
                    snprintf(why, sizeof(why), "ghost twin tipped to %.1f deg at t=%.2f s%s",
                             ghost.th * 57.29578f, ghost_t, wind > 0 ? " (side wind)" : "");
                    verdict = -1;
                } else if (fabsf(ghost.x) > GHOST_END_M) {
                    snprintf(why, sizeof(why), "ghost twin ran into the end stop at t=%.2f s%s",
                             ghost_t, wind > 0 ? " (side wind)" : "");
                    verdict = -1;
                } else if (ghost_t >= GHOST_LEN_S) {
                    float r1 = ghost_n1 ? sqrtf(ghost_ss1 / ghost_n1) * 57.29578f : 0;
                    float r2 = ghost_n2 ? sqrtf(ghost_ss2 / ghost_n2) * 57.29578f : 0;
                    if (r2 > 1.5f * r1 && r2 > 1.5f) {
                        snprintf(why, sizeof(why), "oscillation growing in the settle phase (%.1f -> %.1f deg rms)", r1, r2);
                        verdict = -1;
                    } else {
                        ghost_settle_rms = r2;
                        verdict = 1;
                    }
                }
            }
            if (verdict < 0) {
                reject_candidate(why);
            } else if (verdict > 0) {
                /* passed: import the state of the controller in charge, then sync on live data */
                pit_blob_t blob;
                memset(&blob, 0, sizeof(blob));
                if (active && active->coid >= 0) {
                    ctl_export(active, &blob);
                }
                int32_t res = 0;
                ctl_import(cand, &blob, &res);
                du_sum = 0;
                du_tail = 0;
                tail_n = 0;
                sync_n = 0;
                sync_miss = 0;
                pthread_mutex_lock(&g.lock);
                g.phase = PH_SYNC;
                g.phase_tick = seen;
                pthread_mutex_unlock(&g.lock);
                ev(EV_GOOD, "ghost lap PASSED: %.0f s twin, max tilt %.1f deg, settle %.2f deg rms, "
                   "%u late of %u -> SYNC: %s", GHOST_LEN_S, ghost_max * 57.29578f, ghost_settle_rms,
                   ghost_miss, ghost_k, (blob.schema && res == 0) ? "state handed over" : "cold start");
            }
            break;
        }
        case PH_SYNC: {
            float uc = 0, lat = 0;
            int rc = ctl_call(cand, PIT_F_LIVE, t, &s, &uc, &lat);
            if (rc == ETIMEDOUT) {
                sync_miss++;
            } else if (rc != 0) {
                reject_candidate("crashed during sync");
                break;
            } else {
                du_sum += fabsf(uc - u_live);
                sync_n++;
                if (ph_ticks + SYNC_TAIL_MS >= ms_to_ticks(SYNC_MS)) {
                    du_tail += fabsf(uc - u_live);  /* after the hand-over has settled */
                    tail_n++;
                }
            }
            float tail_du = tail_n ? du_tail / (float)tail_n : 0.0f;
            if (sync_miss > SYNC_MAX_MISSES) {
                reject_candidate("missed deadlines during sync");
            } else if (ph_ticks >= ms_to_ticks(SYNC_MS)) {
                /* ---- PROMOTE: swap pointers; the live thread picks it up at the next tick ---- */
                char old[64], nw[64];
                ctl_label(active, old, sizeof(old));
                ctl_label(cand, nw, sizeof(nw));
                pthread_mutex_lock(&g.lock);
                doom_locked(g.standby);             /* the version before last retires */
                g.guard_from = cur_tick + GUARD_GRACE;
                g.standby = g.active;               /* previous version stays warm for rollback */
                g.active = g.cand;
                g.cand = NULL;
                g.phase = PH_WATCH;
                g.phase_tick = seen;
                g.watch_until = seen + 1 + ms_to_ticks(WATCH_MS);
                uint64_t at = seen + 1;
                pthread_mutex_unlock(&g.lock);
                T->sh.promotions++;
                T->sh.sync_mean_du = tail_du;
                ev(EV_GOOD, "PROMOTED %s at tick %llu, replacing %s (sync gap %.2f N). Ticks without control so far: %u",
                   nw, (unsigned long long)at, old, tail_du, T->live.uncontrolled_ticks);
            }
            break;
        }

        case PH_WATCH:
            pthread_mutex_lock(&g.lock);
            if (g.watch_until == 0) {
                g.phase = PH_IDLE;              /* live thread rolled back or failed over */
            } else if (seen >= g.watch_until) {
                g.phase = PH_IDLE;
                g.watch_until = 0;
                pthread_mutex_unlock(&g.lock);
                if (standby) {
                    ev(EV_GOOD, "%s confirmed after %d s watch; v%s kept as warm standby",
                       ctl_label(active, lb, sizeof(lb)), WATCH_MS / 1000, standby->version);
                } else {
                    ev(EV_GOOD, "%s confirmed after %d s watch; built-in safety net stays armed",
                       ctl_label(active, lb, sizeof(lb)), WATCH_MS / 1000);
                }
                break;
            }
            pthread_mutex_unlock(&g.lock);
            break;

        case PH_NAIVE:
            if (cand->coid >= 0) {
                pthread_mutex_lock(&g.lock);
                g.guard_from = cur_tick + GUARD_GRACE;
                g.active = g.cand;
                g.cand = NULL;
                g.phase = PH_IDLE;
                g.safety_on = 1;
                float gap = (float)(seen - g.naive_t0);
                pthread_mutex_unlock(&g.lock);
                T->sh.naive_gap_ms = gap;
                ev(s.th > CP_FALL || s.th < -CP_FALL ? EV_BAD : EV_WARN,
                   "naive restart done: robot had NO controller for %.0f ms%s", gap,
                   (s.th > CP_FALL || s.th < -CP_FALL) ? " -> it fell" : "");
            } else if (ph_ticks > ms_to_ticks(REG_TIMEOUT_MS)) {
                pthread_mutex_lock(&g.lock);
                doom_locked(g.cand);
                g.cand = NULL;
                g.phase = PH_IDLE;
                g.safety_on = 1;
                pthread_mutex_unlock(&g.lock);
                ev(EV_BAD, "naive restart failed: new controller did not start");
            }
            break;
        default:
            break;
        }

        /* ---- keep the standby warm on live data so a failover/rollback is seamless ---- */
        pthread_mutex_lock(&g.lock);
        standby = (g.standby && !g.standby->doomed && g.standby->coid >= 0) ? g.standby : NULL;
        pthread_mutex_unlock(&g.lock);
        if (standby) {
            float us, lat;
            int rc = ctl_call(standby, PIT_F_LIVE, t, &s, &us, &lat);
            if (rc != 0 && rc != ETIMEDOUT && rc != EINTR) {
                pthread_mutex_lock(&g.lock);
                int was = g.standby == standby;
                if (was) {
                    g.standby = NULL;
                    doom_locked(standby);
                }
                pthread_mutex_unlock(&g.lock);
                if (was) {
                    ev(EV_WARN, "standby %s died; no warm standby until next deploy",
                       ctl_label(standby, lb, sizeof(lb)));
                }
            }
        }

        /* ---- publish ---- */
        telem_shadow_t *S = &T->sh;
        pthread_mutex_lock(&g.lock);
        seq_begin(&S->seq);
        S->phase = g.phase;
        uint64_t pt = seen > g.phase_tick ? seen - g.phase_tick : 0;
        S->progress = g.phase == PH_GHOST ? ghost_t / GHOST_LEN_S
                    : g.phase == PH_SYNC  ? (float)pt / SYNC_MS
                    : g.phase == PH_WATCH ? (float)pt / WATCH_MS
                    : g.phase == PH_WAIT_REG || g.phase == PH_NAIVE ? (float)pt / 1000.0f : 0.0f;
        S->has_cand = g.cand != NULL;
        if (g.cand) ctl_to_telem(g.cand, &S->cand);
        S->ghost_on = g.phase == PH_GHOST;
        S->ghost_t = ghost_t;
        S->ghost = ghost;
        S->ghost_force = ghost_u;
        S->ghost_max_tilt_deg = ghost_max * 57.29578f;
        S->ghost_len = GHOST_LEN_S;
        S->ghost_speed = GHOST_SPEED;
        S->ghost_stage = g.phase == PH_GHOST ? ghost_stage : 0;
        seq_end(&S->seq);
        pthread_mutex_unlock(&g.lock);
    }
    return NULL;
}

/* ------------------------------------------------------------------ resmgr /dev/pitstop */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (ocb->offset > 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }
    static const char *phase_name[] = { "idle", "waiting for start-up", "ghost lap", "sync",
                                        "watch", "naive restart" };
    char buf[1024], a[64], b[64], c[64];
    telem_live_t *L = &T->live;
    pthread_mutex_lock(&g.lock);
    int len = snprintf(buf, sizeof(buf),
        "PitStop  tick %llu  t=%.1f s\n"
        "  active    %s\n  standby   %s\n  candidate %s\n  phase     %s\n"
        "  robot     tilt %+.2f deg  x %+.3f m  force %+.2f N  %s\n"
        "  live loop jitter max %.1f us | MsgSend p99 %.1f us max %.1f us | misses %u\n"
        "  history   promotions %u  rejects %u  rollbacks %u  guard trips %u  failovers %u  safety-net %s\n"
        "  actuator  %llu steps on a skipped update, %llu steps with the motor cut (while PitStop in charge)\n",
        (unsigned long long)L->tick, L->t,
        g.active ? ctl_label(g.active, a, sizeof(a)) : "safety-net (built-in)",
        g.standby ? ctl_label(g.standby, b, sizeof(b)) : "-",
        g.cand ? ctl_label(g.cand, c, sizeof(c)) : "-",
        phase_name[g.phase],
        L->s.th * 57.29578f, L->s.x, L->force, L->fallen ? "FALLEN" : "upright",
        L->jitter_max_us, L->lat_p99_us, L->lat_max_us, L->misses_total,
        T->sh.promotions, T->sh.rejects, g.rollbacks, g.guards, g.failovers, g.safety_on ? "armed" : "OFF",
        (unsigned long long)L->plant_stale, (unsigned long long)L->plant_cut);
    pthread_mutex_unlock(&g.lock);
    if (len > (int)sizeof(buf)) {
        len = sizeof(buf);
    }
    size_t n = (size_t)len < msg->i.nbytes ? (size_t)len : msg->i.nbytes;
    ocb->offset += (off_t)n;
    MsgReply(ctp->rcvid, (long)n, buf, n);
    return _RESMGR_NOREPLY;
}

static int handle_register(resmgr_context_t *ctp, const char *line)
{
    int pid = 0, chid = -1;
    char name[24] = "", ver[24] = "";
    if (sscanf(line, "register %d %d %23s %23s", &pid, &chid, name, ver) != 4) {
        return EINVAL;
    }
    /* a process can only register itself, and only if pitstopd spawned it */
    if (pid != ctp->info.pid) {
        return EPERM;
    }
    pthread_mutex_lock(&g.lock);
    ctl_t *c = g.cand;
    int ok = c && c->pid == pid && c->coid < 0 && !c->doomed;
    pthread_mutex_unlock(&g.lock);
    if (!ok) {
        return EPERM;
    }
    int coid = ConnectAttach(0, pid, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        return errno;
    }
    pthread_mutex_lock(&g.lock);
    if (g.cand == c && c->pid == pid) {
        snprintf(c->name, sizeof(c->name), "%s", name);
        snprintf(c->version, sizeof(c->version), "%s", ver);
        c->coid = coid;
        coid = -1;
    }
    pthread_mutex_unlock(&g.lock);
    if (coid != -1) {
        ConnectDetach(coid);
        return EPERM;
    }
    return EOK;
}

static void *suicide_thread(void *arg)
{
    (void)arg;
    usleep(100000);
    kill(getpid(), SIGKILL);
    return NULL;
}

/* root, or a process whose effective group is the operators' group (telemd). The kernel
 * fills in the credentials of the connection; the client can't choose them. */
static int operator_client(resmgr_context_t *ctp)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return 0;
    }
    return ci.cred.euid == 0 || ci.cred.egid == PIT_OPS_GID;
}

static void plant_cmd(int dcmd, float v)
{
    devctl(plant_fd, dcmd, &v, sizeof(v), NULL);
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    char buf[96];
    size_t n = nbytes < sizeof(buf) - 1 ? nbytes : sizeof(buf) - 1;
    if (MsgRead(ctp->rcvid, buf, n, sizeof(msg->i)) == -1) {
        return errno;
    }
    buf[n] = '\0';
    char *nl = strchr(buf, '\n');
    if (nl) {
        *nl = '\0';
    }

    float v = 0;
    char who[32] = "";
    int rc = EOK;
    if (strncmp(buf, "register ", 9) == 0) {
        rc = handle_register(ctp, buf);
    } else if (!operator_client(ctp)) {
        /* controllers (and anything else unprivileged) may only register: a controller
         * can't deploy, kill, disarm the safety net or kick the robot */
        return EPERM;
    } else if (sscanf(buf, "kick %f", &v) == 1 && isfinite(v) && fabsf(v) <= 5.0f) {
        plant_cmd(DCMD_CARTPOLE_KICK, v);
        ev(EV_INFO, "operator kicked the robot (%.1f rad/s)", v);
    } else if (strcmp(buf, "reset") == 0) {
        plant_cmd(DCMD_CARTPOLE_RESET, 0.02f);
        ev(EV_INFO, "robot reset");
    } else if (sscanf(buf, "wind %f", &v) == 1 && isfinite(v) && fabsf(v) <= 10.0f) {
        plant_cmd(DCMD_CARTPOLE_WIND, v);
        ev(EV_INFO, "side wind set to %.1f N", v);
    } else if (sscanf(buf, "kill %31s", who) == 1) {
        pthread_mutex_lock(&g.lock);
        ctl_t *c = strcmp(who, "active") == 0 ? g.active
                 : strcmp(who, "standby") == 0 ? g.standby
                 : strcmp(who, "candidate") == 0 ? g.cand : NULL;
        pid_t pid = c ? c->pid : 0;
        pthread_mutex_unlock(&g.lock);
        if (pid > 0) {
            ev(EV_WARN, "operator: kill -9 %s (pid %d)", who, (int)pid);
            kill(pid, SIGKILL);     /* the live thread discovers it on its next MsgSend */
        } else {
            rc = ESRCH;
        }
    } else if (strcmp(buf, "crash plantd") == 0) {
        /* demo: the robot's driver dies. SLM restarts it, the live loop reconnects */
        struct _server_info si;
        if (ConnectServerInfo(0, plant_fd, &si) == -1) {
            return errno;
        }
        ev(EV_BAD, "operator: kill -9 plantd, the robot's driver (pid %d)", (int)si.pid);
        kill(si.pid, SIGKILL);
    } else if (strcmp(buf, "crash") == 0) {
        /* demo: the supervisor itself dies, as hard as it gets. SLM restarts it. Reply to the
         * writer first; the SIGKILL comes 100 ms later, once the dashboard has the event */
        ev(EV_BAD, "operator: kill -9 pitstopd itself (pid %d)", (int)getpid());
        pthread_t th;
        pthread_create(&th, NULL, suicide_thread, NULL);
    } else if (strncmp(buf, "secnote ", 8) == 0) {
        /* telemd: it refused a command from a process on the target (see telemd.c) */
        for (const char *p = buf + 8; *p; p++) {
            if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e) {
                return EINVAL;
            }
        }
        ev(EV_BAD, "SECURITY: dashboard API: %.80s", buf + 8);
    } else if (strncmp(buf, "note ", 5) == 0) {
        /* "note <info|good|warn|bad> <text>": host tools (the AI pit crew) write to the log */
        char lvl[8] = "";
        int off = 0;
        if (sscanf(buf + 5, "%7s %n", lvl, &off) < 1 || off == 0) {
            return EINVAL;
        }
        const char *text = buf + 5 + off;
        for (const char *p = text; *p; p++) {
            if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e) {
                return EINVAL;
            }
        }
        int level = strcmp(lvl, "good") == 0 ? EV_GOOD : strcmp(lvl, "warn") == 0 ? EV_WARN
                  : strcmp(lvl, "bad") == 0 ? EV_BAD : EV_INFO;
        ev(level, "AI pit crew: %.90s", text);
    } else if (sscanf(buf, "safety %31s", who) == 1) {
        pthread_mutex_lock(&g.lock);
        g.safety_on = strcmp(who, "on") == 0;
        pthread_mutex_unlock(&g.lock);
        ev(EV_INFO, "safety net %s", strcmp(who, "on") == 0 ? "armed" : "disarmed");
    } else if (strncmp(buf, "deploy ", 7) == 0 || strncmp(buf, "naive ", 6) == 0 ||
               strcmp(buf, "abort") == 0 || strncmp(buf, "load ", 5) == 0) {
        pthread_mutex_lock(&cq_lock);
        if (cq_head - cq_tail < CMDQ) {
            snprintf(cq[cq_head % CMDQ], sizeof(cq[0]), "%s", buf);
            cq_head++;
        } else {
            rc = EAGAIN;
        }
        pthread_mutex_unlock(&cq_lock);
    } else {
        rc = EINVAL;
    }
    if (rc != EOK) {
        return rc;
    }
    _IO_SET_WRITE_NBYTES(ctp, (long)nbytes);
    return _RESMGR_NPARTS(0);
}

/* ------------------------------------------------------------------ main */
static void usage(void)
{
    fprintf(stderr, "usage: pitstopd [-b bindir] [-i init_ms] [-l live_cpu_mask] [-m ctl_cpu_mask]\n"
                    "                [-s state_file] [-o event_log (appended)]\n");
}

int main(int argc, char **argv)
{
    int opt;
    g.init_ms_default = 1500;
    while ((opt = getopt(argc, argv, "b:i:l:m:s:o:h")) != -1) {
        switch (opt) {
        case 'b': snprintf(bindir, sizeof(bindir), "%s", optarg); break;
        case 's': snprintf(statefile, sizeof(statefile), "%s", optarg); break;
        case 'o':
            /* event log, appended: a restarted pitstopd continues the same history */
            if (freopen(optarg, "a", stdout) != NULL) {
                dup2(fileno(stdout), STDERR_FILENO);
            }
            break;
        case 'i': g.init_ms_default = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'l': live_cpu_mask = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'm': ctl_cpu_mask = (unsigned)strtoul(optarg, NULL, 0); break;
        default: usage(); return EXIT_FAILURE;
        }
    }
    /* explicit priority-inheritance mutexes, all memory locked before any thread runs */
    rt_pi_mutex_init(&g.lock);
    rt_pi_mutex_init(&ev_lock);
    rt_pi_mutex_init(&mb_lock);
    rt_pi_mutex_init(&cq_lock);
    if (rt_lock_memory() != 0) {
        perror("pitstopd: mlockall");
    }
    cps = rt_cycles_per_sec();
    signal(SIGCHLD, SIG_IGN);       /* children are reaped automatically */
    signal(SIGPIPE, SIG_IGN);

    /* telemetry shared memory. Reused, not unlinked and recreated: when SLM restarts a crashed
     * pitstopd, telemd's existing mapping stays the live object and the dashboard keeps going */
    int sfd = shm_open(PITSTOP_SHM, O_RDWR | O_CREAT, 0644);
    if (sfd == -1 || ftruncate(sfd, sizeof(pit_telem_t)) == -1) {
        perror("pitstopd: shm");
        return EXIT_FAILURE;
    }
    T = mmap(NULL, sizeof(pit_telem_t), PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    if (T == MAP_FAILED) {
        perror("pitstopd: mmap");
        return EXIT_FAILURE;
    }
    close(sfd);
    memset(T, 0, sizeof(*T));
    T->magic = TELEM_MAGIC;
    T->size = sizeof(*T);

    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.buffer_set_name = "pitstopd";
    cfg.num_buffers = 1;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "events";
    cfg.buffer_config[0].num_pages = 4;
    slog_ok = slog2_register(&cfg, &slog_buf, 0) == 0;

    for (int i = 0; i < 100 && plant_fd == -1; i++) {
        plant_fd = open(CARTPOLE_DEV, O_RDWR);
        if (plant_fd == -1) {
            usleep(50000);
        }
    }
    if (plant_fd == -1) {
        perror("pitstopd: open " CARTPOLE_DEV);
        return EXIT_FAILURE;
    }

    dispatch_t *dpp = dispatch_create();
    static resmgr_connect_funcs_t cfuncs;
    static resmgr_io_funcs_t iofuncs;
    static iofunc_attr_t attr;
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    iofuncs.read = io_read;
    iofuncs.write = io_write;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
    if (dpp == NULL ||
        resmgr_attach(dpp, &rattr, PITSTOP_DEV, _FTYPE_ANY, 0, &cfuncs, &iofuncs, &attr) == -1) {
        perror("pitstopd: resmgr_attach " PITSTOP_DEV);
        return EXIT_FAILURE;
    }

    pthread_t lt, st, lg;
    if (rt_thread(&lt, LIVE_PRIO, live_thread, NULL) != 0 ||
        rt_thread(&st, SHADOW_PRIO, shadow_thread, NULL) != 0 ||
        rt_thread(&lg, CTL_BASE_PRIO, log_thread, NULL) != 0) {
        fprintf(stderr, "pitstopd: cannot start threads\n");
        return EXIT_FAILURE;
    }
    ev(EV_INFO, "pitstopd up: 1 kHz live loop (prio %d), safety net in control, budget %d us",
       LIVE_PRIO, BUDGET_US);
    char last[48];
    if (load_last_good(last, sizeof(last))) {
        /* we are a restart (SLM brought us back after a crash): the safety net already holds
         * the robot; send the last good controller through the full pipeline again */
        ev(EV_WARN, "RECOVERED: pitstopd restarted, safety net in control; redeploying %s", last);
        pthread_mutex_lock(&cq_lock);
        snprintf(cq[cq_head % CMDQ], sizeof(cq[0]), "deploy %s 0", last);
        cq_head++;
        pthread_mutex_unlock(&cq_lock);
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        dispatch_context_t *n = dispatch_block(ctp);
        if (n == NULL) {
            continue;
        }
        ctp = n;
        dispatch_handler(ctp);
    }
    return EXIT_SUCCESS;
}
