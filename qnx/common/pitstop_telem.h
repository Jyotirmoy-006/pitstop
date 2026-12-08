/*
 * pitstop_telem.h - shared-memory telemetry published by pitstopd, read by telemd.
 *
 * Two seqlocked sections, each with exactly one writer thread:
 *   live    written by the 1 kHz live thread
 *   sh      written by the shadow/management thread
 * Events are a ring written under a mutex; each entry carries its sequence number.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PITSTOP_TELEM_H
#define PITSTOP_TELEM_H

#include <stdint.h>
#include "cartpole_model.h"

#define TELEM_MAGIC   0x50495431u   /* "PIT1" */
#define TELEM_EVENTS  64

enum { SRC_NONE = 0, SRC_ACTIVE = 1, SRC_STANDBY = 2, SRC_SAFETY = 3 };
enum { PH_IDLE = 0, PH_WAIT_REG, PH_GHOST, PH_SYNC, PH_WATCH, PH_NAIVE };
enum { EV_INFO = 0, EV_GOOD = 1, EV_WARN = 2, EV_BAD = 3 };

typedef struct {
    char name[24];
    char version[24];
    int32_t pid;
    uint32_t calls;
    uint32_t misses;
    float lat_last_us;
    float lat_max_us;
} telem_ctl_t;

typedef struct {
    volatile uint32_t seq;
    uint32_t pad;
    uint64_t tick;
    float t;
    cp_state_t s;
    float force;
    uint32_t fallen;
    int32_t source;
    float jitter_us;          /* |actual period - 1 ms| of this tick       */
    float jitter_max_us;      /* max over the last 1000 ticks              */
    float jit_p50_us;         /* |period - 1 ms| percentiles since start    */
    float jit_p99_us;
    float jit_p999_us;
    float jit_all_max_us;     /* worst since start                          */
    uint32_t stalls;          /* ticks whose period exceeded 1.5 ms         */
    uint32_t pad2;
    float lat_us;             /* live MsgSend round trip this tick          */
    float lat_p99_us;         /* p99 over last 1000 ticks                   */
    float lat_max_us;         /* max over last 1000 ticks                   */
    uint32_t misses_total;    /* live calls that missed the budget          */
    uint32_t failovers;
    uint32_t rollbacks;
    uint32_t uncontrolled_ticks; /* ticks on which no controller of any kind produced a force */
    uint32_t guards;             /* permanent hard-limit trips (outside the watch window)       */
    uint64_t plant_stale;        /* actuator steps on a skipped update while PitStop was in charge */
    uint64_t plant_cut;          /* actuator steps with the motor cut while PitStop was in charge  */
    uint64_t plant_cut_total;    /* plantd's own count since the robot started, whoever was (not)
                                  * in charge: shows the gap while pitstopd itself was restarting */
    float force_peak;            /* max |force| over the last 1000 ticks (true 1 kHz peak)       */
    float loop_p99_us;           /* whole tick, timer wake -> motor command written: p99 / max   */
    float loop_max_us;           /* over the last 1000 ticks. The real deadline is this < 1 ms.  */
    float pad3;
    uint32_t has_active;
    uint32_t has_standby;
    uint32_t safety_on;
    uint32_t watch;
    float watch_progress;
    telem_ctl_t active;
    telem_ctl_t standby;
} telem_live_t;

typedef struct {
    volatile uint32_t seq;
    int32_t phase;
    float progress;           /* 0..1 within the current phase */
    uint32_t has_cand;
    telem_ctl_t cand;
    uint32_t ghost_on;
    float ghost_t;
    cp_state_t ghost;
    float ghost_force;
    float ghost_max_tilt_deg;
    float ghost_len;          /* twin seconds in a ghost lap                  */
    uint32_t ghost_speed;     /* twin steps per real tick                      */
    uint32_t ghost_stage;     /* 1 kicks, 2 side wind, 3 hard kick, 4 settle   */
    float sync_mean_du;       /* mean |u_candidate - u_live| during sync, N */
    uint32_t promotions;
    uint32_t rejects;
    uint32_t load_on;
    float naive_gap_ms;       /* last naive restart: time without control */
} telem_shadow_t;

typedef struct {
    uint64_t seq;             /* 1-based index of this event; 0 = empty */
    float t;
    int32_t level;
    char text[112];
} telem_event_t;

typedef struct {
    uint32_t magic;
    uint32_t size;
    telem_live_t live;
    telem_shadow_t sh;
    volatile uint64_t ev_head;   /* number of events written so far */
    telem_event_t ev[TELEM_EVENTS];
} pit_telem_t;

static inline void seq_begin(volatile uint32_t *seq)
{
    (*seq)++;
    __sync_synchronize();
}

static inline void seq_end(volatile uint32_t *seq)
{
    __sync_synchronize();
    (*seq)++;
}

#endif
