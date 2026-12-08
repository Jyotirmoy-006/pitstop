/*
 * pitstop_proto.h - wire formats between pitstopd, plantd and controller processes.
 *
 * Controllers are plain QNX processes that own a channel. pitstopd connects to that
 * channel and sends one PIT_MSG_COMPUTE per tick with MsgSend(); the controller answers
 * with MsgReply(). Because QNX servers inherit the priority of the client that sent the
 * message, the same controller binary runs at live priority when pitstopd's live thread
 * calls it and at shadow priority when the shadow thread calls it. No configuration needed.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PITSTOP_PROTO_H
#define PITSTOP_PROTO_H

#include <stdint.h>
#include <devctl.h>
#include "cartpole_model.h"

/* ---- controller messages (types above _IO_MAX so they never collide with I/O msgs) ---- */
#define PIT_MSG_COMPUTE  0x5101
#define PIT_MSG_EXPORT   0x5102
#define PIT_MSG_IMPORT   0x5103

/* why pitstopd is calling. Used inside pitstopd only: the message a controller receives always
 * has flags 0, so a controller can't tell a ghost-lap call from one that drives the robot. */
#define PIT_F_LIVE       0x0001  /* real sensor data                                  */
#define PIT_F_INCONTROL  0x0002  /* reply will drive the real actuator this tick      */
#define PIT_F_GHOST      0x0004  /* ghost-twin data during a ghost lap                */

typedef struct {
    uint16_t type;
    uint16_t flags;
    uint32_t seq;         /* calls to this controller so far                        */
    float t;              /* seconds since pitstopd start, for every kind of call     */
    cp_state_t s;
} pit_compute_msg_t;

typedef struct {
    int32_t status;       /* 0 = ok */
    float force;          /* N, positive pushes the cart toward +x */
} pit_compute_reply_t;

#define PIT_BLOB_MAX 64
typedef struct {
    uint32_t schema;      /* 0 = no state / reset */
    uint32_t len;
    uint8_t data[PIT_BLOB_MAX];
} pit_blob_t;

typedef struct {
    uint16_t type;
    uint16_t pad;
} pit_export_msg_t;

typedef struct {
    int32_t status;
    pit_blob_t blob;
} pit_export_reply_t;

typedef struct {
    uint16_t type;
    uint16_t pad;
    pit_blob_t blob;
} pit_import_msg_t;

/* ---- plantd devctl interface on /dev/cartpole ---- */
typedef struct {
    cp_state_t s;
    float force;          /* force currently applied */
    uint64_t steps;       /* physics steps since reset */
    uint32_t fallen;
    uint32_t last_cmd_age_ms;
    /* ground truth from the actuator side, counted by plantd itself once commands have started */
    uint64_t stale_steps; /* physics steps that ran on a command older than one period */
    uint64_t cut_steps;   /* physics steps with the motor cut (no command for > 20 ms) */
    /* access control: opens of /dev/cartpole that QNX refused (mode 0600, owner root) */
    uint32_t denied_opens;
    int32_t denied_pid;   /* pid of the most recent refused opener */
} cp_status_t;

/* ---- least privilege (see docs/SECURITY.md) ----
 * Controllers run as PIT_CTL_UID, never as root. Only root (pitstopd) may open /dev/cartpole.
 * telemd drops to PIT_WEB_UID in group PIT_OPS_GID; non-root writers to /dev/pitstop outside
 * that group may only "register". The IDs need no passwd entry on QNX. */
#define PIT_CTL_UID   2001     /* first controller uid; each spawn takes the next one     */
#define PIT_CTL_UIDS  900      /* ... from 2001 to 2900, then wraps                        */
#define PIT_CTL_GID   2001
#define PIT_WEB_UID   2002
#define PIT_OPS_GID   2100

#define DCMD_CARTPOLE_GET    __DIOF(_DCMD_MISC, 0x31, cp_status_t)
#define DCMD_CARTPOLE_SET    __DIOT(_DCMD_MISC, 0x32, float)
#define DCMD_CARTPOLE_KICK   __DIOT(_DCMD_MISC, 0x33, float)   /* delta pole rate, rad/s */
#define DCMD_CARTPOLE_RESET  __DIOT(_DCMD_MISC, 0x34, float)   /* initial tilt, rad      */
#define DCMD_CARTPOLE_WIND   __DIOT(_DCMD_MISC, 0x35, float)   /* constant force, N      */

#define PITSTOP_DEV   "/dev/pitstop"
#define CARTPOLE_DEV  "/dev/cartpole"
#define PITSTOP_SHM   "/pitstop_telem"

#endif
