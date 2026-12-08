/*
 * rtutil.h - small QNX real-time helpers shared by all PitStop processes.
 * SPDX-License-Identifier: MIT
 */
#ifndef PITSTOP_RTUTIL_H
#define PITSTOP_RTUTIL_H

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <sys/siginfo.h>

static inline uint64_t rt_cycles_per_sec(void)
{
    return SYSPAGE_ENTRY(qtime)->cycles_per_sec;
}

static inline uint64_t rt_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* ClockCycles() delta to microseconds (float) */
static inline float rt_cyc_to_us(uint64_t dc, uint64_t cps)
{
    return (float)((double)dc * 1e6 / (double)cps);
}

/* Set calling thread to SCHED_FIFO at prio. */
/* Priority inheritance is the QNX default for mutexes; set it explicitly anyway, so the
 * real-time argument doesn't rest on a default. */
static inline int rt_pi_mutex_init(pthread_mutex_t *m)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
    int rc = pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
    return rc;
}

/* Fault in and lock all memory, now and for future allocations, so a 1 kHz loop never
 * takes a page fault on first touch. */
static inline int rt_lock_memory(void)
{
    return mlockall(MCL_CURRENT | MCL_FUTURE);
}

static inline int rt_set_prio(int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

/* Pin calling thread to the CPUs in mask (bit n = CPU n). Ignored if mask == 0. */
static inline int rt_pin(unsigned mask)
{
    if (mask == 0) {
        return 0;
    }
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)mask) == -1) {
        return -1;
    }
    return 0;
}

/* Create a thread with explicit SCHED_FIFO priority. */
static inline int rt_thread(pthread_t *t, int prio, void *(*fn)(void *), void *arg)
{
    pthread_attr_t a;
    struct sched_param sp;
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    pthread_attr_setschedparam(&a, &sp);
    int rc = pthread_create(t, &a, fn, arg);
    pthread_attr_destroy(&a);
    return rc;
}

/*
 * Periodic timer that delivers a pulse to a private channel.
 * Returns chid (>=0) or -1. Wait on it with rt_timer_wait().
 */
static inline int rt_periodic_pulse(uint64_t period_ns, int pulse_prio, int code, timer_t *tid_out)
{
    int chid = ChannelCreate(0);
    if (chid == -1) {
        return -1;
    }
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        return -1;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, pulse_prio, code, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) {
        return -1;
    }
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(period_ns / 1000000000ULL);
    its.it_value.tv_nsec = (long)(period_ns % 1000000000ULL);
    its.it_interval = its.it_value;
    int flags = 0;
#ifdef TIMER_PRECISE
    flags |= TIMER_PRECISE;   /* QNX high-resolution timer, not rounded to the clock tick */
#endif
    if (timer_settime(tid, flags, &its, NULL) == -1) {
        return -1;
    }
    if (tid_out) {
        *tid_out = tid;
    }
    return chid;
}

/* Block until the next timer pulse. Returns 0 on pulse, -1 on error. */
static inline int rt_timer_wait(int chid)
{
    struct _pulse p;
    for (;;) {
        int rcvid = MsgReceivePulse(chid, &p, sizeof(p), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        return 0;
    }
}

#endif
