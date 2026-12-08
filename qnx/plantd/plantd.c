/*
 * plantd - the "hardware": a simulated balancing robot exposed as a QNX resource manager.
 *
 *   /dev/cartpole   devctl()  DCMD_CARTPOLE_GET / SET / KICK / RESET / WIND   (binary API)
 *                   read()    human-readable status       ->  cat /dev/cartpole
 *                   write()   "kick 0.8" | "reset" | "wind 1.0"  ->  echo kick 0.8 > /dev/cartpole
 *
 * Physics runs on its own 1 kHz timer-pulse thread at high priority, independent of any
 * controller. If nobody sends a force, the last force is held for 20 ms and then dropped
 * to zero, so a missing controller makes the robot fall in real time, like real hardware.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "../common/cartpole_model.h"
#include "../common/pitstop_proto.h"
#include "../common/rtutil.h"

#define PHYS_PRIO    63
#define CMD_HOLD_MS  20

static pthread_mutex_t g_lock;     /* priority inheritance, set explicitly in main() */
static cp_state_t g_s;
static float g_force;
static float g_wind;
static uint64_t g_steps;
static uint64_t g_last_cmd_step;
static int g_armed;                 /* a first command has arrived: start counting */
static uint64_t g_stale_steps;      /* steps on a command >= 2 steps old (a control update was skipped) */
static uint64_t g_cut_steps;        /* steps with the motor cut by the actuator watchdog */
static uint32_t g_denied_opens;     /* opens of /dev/cartpole refused by the permission check */
static int32_t g_denied_pid;
static float g_kick_pending;
static unsigned g_gen;
static cp_rng_t g_rng = { 0x9E3779B97F4A7C15ULL };
static unsigned g_cpu_mask;

static void plant_reset(float tilt)
{
    pthread_mutex_lock(&g_lock);
    memset(&g_s, 0, sizeof(g_s));
    g_s.th = tilt;
    g_force = 0.0f;
    g_kick_pending = 0.0f;
    g_steps = 0;
    g_last_cmd_step = 0;
    g_gen++;
    pthread_mutex_unlock(&g_lock);
}

static void *physics_thread(void *arg)
{
    (void)arg;
    rt_pin(g_cpu_mask);
    int chid = rt_periodic_pulse(1000000ULL, PHYS_PRIO, _PULSE_CODE_MINAVAIL, NULL);
    if (chid == -1) {
        perror("plantd: timer");
        exit(EXIT_FAILURE);
    }
    for (;;) {
        if (rt_timer_wait(chid) == -1) {
            continue;
        }
        pthread_mutex_lock(&g_lock);
        float f = g_force;
        uint64_t age = g_steps - g_last_cmd_step;
        if (age > CMD_HOLD_MS) {
            f = 0.0f;   /* actuator watchdog: stale command -> motor off */
        }
        /* ground truth for "no tick without control", seen from the actuator. The two 1 kHz timers
         * drift in phase, so one step on an old command is normal; two or more means a control
         * update was really skipped. */
        if (g_armed) {
            if (age >= 2) {
                g_stale_steps++;
            }
            if (age > CMD_HOLD_MS) {
                g_cut_steps++;
            }
        }
        g_s.thd += g_kick_pending;   /* kicks are applied at a step boundary */
        g_kick_pending = 0.0f;
        cp_state_t s = g_s;
        float wind = g_wind;
        unsigned gen = g_gen;
        pthread_mutex_unlock(&g_lock);

        cp_step(&s, f + wind, &g_rng);   /* integrate outside the lock */

        pthread_mutex_lock(&g_lock);
        if (gen == g_gen) {              /* drop the step if a reset happened meanwhile */
            g_s = s;
            g_steps++;
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

static void get_status(cp_status_t *st)
{
    pthread_mutex_lock(&g_lock);
    st->s = g_s;
    st->force = (g_steps - g_last_cmd_step > CMD_HOLD_MS) ? 0.0f : g_force;
    st->steps = g_steps;
    st->fallen = (uint32_t)cp_fallen(&g_s);
    st->last_cmd_age_ms = (uint32_t)(g_steps - g_last_cmd_step);
    st->stale_steps = g_stale_steps;
    st->cut_steps = g_cut_steps;
    st->denied_opens = g_denied_opens;
    st->denied_pid = g_denied_pid;
    pthread_mutex_unlock(&g_lock);
}

static void apply_kick(float dv)
{
    pthread_mutex_lock(&g_lock);
    g_kick_pending += dv;
    pthread_mutex_unlock(&g_lock);
}

/* ------------------------------------------------------------------ resmgr */

/* The actuator is root-only (mode 0600). The standard permission check does the refusing;
 * we only count who was refused, so pitstopd can name and remove a controller that tried to
 * reach the motor around it. ctp->info.pid comes from the kernel, not from the caller. */
static int io_open(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    int rc = iofunc_open_default(ctp, msg, handle, extra);
    if (rc == EACCES || rc == EPERM) {
        pthread_mutex_lock(&g_lock);
        g_denied_opens++;
        g_denied_pid = (int32_t)ctp->info.pid;
        pthread_mutex_unlock(&g_lock);
    }
    return rc;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }
    void *data = _DEVCTL_DATA(msg->i);
    size_t nbytes = 0;
    float v;

    switch (msg->i.dcmd) {
    case DCMD_CARTPOLE_GET: {
        cp_status_t st;
        get_status(&st);
        memcpy(data, &st, sizeof(st));
        nbytes = sizeof(st);
        break;
    }
    case DCMD_CARTPOLE_SET:
        memcpy(&v, data, sizeof(v));
        if (!isfinite(v)) {
            return EINVAL;
        }
        pthread_mutex_lock(&g_lock);
        g_force = cp_clampf(v, -CP_FMAX, CP_FMAX);
        g_last_cmd_step = g_steps;
        g_armed = 1;
        pthread_mutex_unlock(&g_lock);
        break;
    case DCMD_CARTPOLE_KICK:
        memcpy(&v, data, sizeof(v));
        if (!isfinite(v) || fabsf(v) > 5.0f) {
            return EINVAL;
        }
        apply_kick(v);
        break;
    case DCMD_CARTPOLE_RESET:
        memcpy(&v, data, sizeof(v));
        if (!isfinite(v) || fabsf(v) > 0.5f) {
            return EINVAL;
        }
        plant_reset(v);
        break;
    case DCMD_CARTPOLE_WIND:
        memcpy(&v, data, sizeof(v));
        if (!isfinite(v) || fabsf(v) > 10.0f) {
            return EINVAL;
        }
        pthread_mutex_lock(&g_lock);
        g_wind = v;
        pthread_mutex_unlock(&g_lock);
        break;
    default:
        return ENOSYS;
    }

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.ret_val = 0;
    msg->o.nbytes = (uint32_t)nbytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + nbytes);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (ocb->offset > 0) {             /* whole status is returned in the first read */
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }
    cp_status_t st;
    get_status(&st);
    char buf[384];
    int len = snprintf(buf, sizeof(buf),
                       "x=%+.3f m  v=%+.3f m/s  tilt=%+.2f deg  rate=%+.2f deg/s\n"
                       "force=%+.2f N  steps=%llu  cmd_age=%u ms  %s\n"
                       "actuator: %llu steps on a skipped update, %llu steps with the motor cut\n",
                       st.s.x, st.s.xd, st.s.th * 57.29578f, st.s.thd * 57.29578f,
                       st.force, (unsigned long long)st.steps, st.last_cmd_age_ms,
                       st.fallen ? "FALLEN" : "upright",
                       (unsigned long long)st.stale_steps, (unsigned long long)st.cut_steps);
    size_t n = (size_t)len < msg->i.nbytes ? (size_t)len : msg->i.nbytes;
    ocb->offset += (off_t)n;
    MsgReply(ctp->rcvid, (long)n, buf, n);
    return _RESMGR_NOREPLY;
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
    char buf[128];
    size_t n = nbytes < sizeof(buf) - 1 ? nbytes : sizeof(buf) - 1;
    if (MsgRead(ctp->rcvid, buf, n, sizeof(msg->i)) == -1) {
        return errno;
    }
    buf[n] = '\0';

    float v = 0.0f;
    if (sscanf(buf, "kick %f", &v) == 1 && isfinite(v) && fabsf(v) <= 5.0f) {
        apply_kick(v);
    } else if (strncmp(buf, "reset", 5) == 0) {
        if (sscanf(buf, "reset %f", &v) != 1 || !isfinite(v) || fabsf(v) > 0.5f) {
            v = 0.02f;
        }
        plant_reset(v);
    } else if (sscanf(buf, "wind %f", &v) == 1 && isfinite(v) && fabsf(v) <= 10.0f) {
        pthread_mutex_lock(&g_lock);
        g_wind = v;
        pthread_mutex_unlock(&g_lock);
    } else {
        return EINVAL;
    }
    _IO_SET_WRITE_NBYTES(ctp, (long)nbytes);
    return _RESMGR_NPARTS(0);
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "c:")) != -1) {
        if (opt == 'c') {
            g_cpu_mask = (unsigned)strtoul(optarg, NULL, 0);
        }
    }

    rt_pi_mutex_init(&g_lock);
    if (rt_lock_memory() != 0) {
        perror("plantd: mlockall");
    }
    plant_reset(0.02f);

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("plantd: dispatch_create");
        return EXIT_FAILURE;
    }
    static resmgr_connect_funcs_t cfuncs;
    static resmgr_io_funcs_t iofuncs;
    static iofunc_attr_t attr;
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    iofuncs.devctl = io_devctl;
    iofuncs.read = io_read;
    iofuncs.write = io_write;
    cfuncs.open = io_open;
    iofunc_attr_init(&attr, S_IFCHR | 0600, NULL, NULL);   /* owner root: only pitstopd drives */
    attr.uid = 0;
    attr.gid = 0;

    if (resmgr_attach(dpp, &rattr, CARTPOLE_DEV, _FTYPE_ANY, 0, &cfuncs, &iofuncs, &attr) == -1) {
        perror("plantd: resmgr_attach " CARTPOLE_DEV);
        return EXIT_FAILURE;
    }

    pthread_t th;
    if (rt_thread(&th, PHYS_PRIO, physics_thread, NULL) != 0) {
        fprintf(stderr, "plantd: cannot start physics thread\n");
        return EXIT_FAILURE;
    }

    printf("plantd: robot online at %s (1 kHz physics, prio %d)\n", CARTPOLE_DEV, PHYS_PRIO);
    fflush(stdout);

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
