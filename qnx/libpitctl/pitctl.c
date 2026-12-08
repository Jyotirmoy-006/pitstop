/*
 * pitctl.c - controller-side runtime for PitStop.
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>

#include "pitctl.h"
#include "../common/rtutil.h"

typedef union {
    uint16_t type;
    struct _pulse pulse;
    pit_compute_msg_t compute;
    pit_export_msg_t exp;
    pit_import_msg_t imp;
} pit_any_msg_t;

/*
 * Defence in depth, after registering: a controller only ever needs MsgReceive/MsgReply.
 * Deny and LOCK (so not even a later exec of a setuid binary can regain them) the QNX process
 * manager abilities to create processes, change identity, attach pathnames, do port I/O,
 * attach interrupts, map physical memory or touch other processes. This applies whether the
 * process runs as root or not. The hard boundary is still the uid pitstopd spawns it with.
 */
#define PIT_DENY(aid) (PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | (aid))
static int drop_abilities(void)
{
    if (procmgr_ability(0,
                        PIT_DENY(PROCMGR_AID_SPAWN), PIT_DENY(PROCMGR_AID_FORK),
                        PIT_DENY(PROCMGR_AID_SETUID), PIT_DENY(PROCMGR_AID_SETGID),
                        PIT_DENY(PROCMGR_AID_SPAWN_SETUID), PIT_DENY(PROCMGR_AID_SPAWN_SETGID),
                        PIT_DENY(PROCMGR_AID_PATHSPACE), PIT_DENY(PROCMGR_AID_IO),
                        PIT_DENY(PROCMGR_AID_INTERRUPT), PIT_DENY(PROCMGR_AID_MEM_PHYS),
                        PIT_DENY(PROCMGR_AID_SIGNAL), PIT_DENY(PROCMGR_AID_XPROCESS_DEBUG),
                        PIT_DENY(PROCMGR_AID_XPROCESS_MEM_READ), PIT_DENY(PROCMGR_AID_REBOOT),
                        PROCMGR_AID_EOL) != EOK) {
        fprintf(stderr, "pitctl: procmgr_ability failed: refusing to run with full abilities\n");
        return -1;
    }
    return 0;
}

static int register_with_pitstopd(int chid, const pitctl_ops_t *ops)
{
    for (int attempt = 0; attempt < 50; attempt++) {
        int fd = open(PITSTOP_DEV, O_WRONLY);
        if (fd != -1) {
            char line[160];
            int n = snprintf(line, sizeof(line), "register %d %d %s %s\n",
                             (int)getpid(), chid, ops->name, ops->version);
            ssize_t w = write(fd, line, (size_t)n);
            int err = errno;
            close(fd);
            if (w == n) {
                return 0;
            }
            fprintf(stderr, "%s: registration refused: %s\n", ops->name, strerror(err));
            return -1;
        }
        usleep(100000);
    }
    fprintf(stderr, "%s: %s not available\n", ops->name, PITSTOP_DEV);
    return -1;
}

int pitctl_main(int argc, char **argv, const pitctl_ops_t *ops)
{
    unsigned init_ms = 0;
    unsigned cpu_mask = 0;
    int opt;
    while ((opt = getopt(argc, argv, "i:c:")) != -1) {
        switch (opt) {
        case 'i': init_ms = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'c': cpu_mask = (unsigned)strtoul(optarg, NULL, 0); break;
        default: break;
        }
    }
    rt_pin(cpu_mask);

    /*
     * No _NTO_CHF_UNBLOCK, on purpose: so when pitstopd's MsgSend() times out
     * (TimerTimeout) the client is released immediately even if we are still computing.
     * A slow controller can never hold the live loop hostage.
     */
    /* _NTO_CHF_DISCONNECT: the kernel tells us when pitstopd's connection goes away (it was
     * restarted after a crash). An orphaned controller then exits instead of lingering. */
    int chid = ChannelCreate(_NTO_CHF_DISCONNECT);
    if (chid == -1) {
        perror("ChannelCreate");
        return EXIT_FAILURE;
    }

    if (init_ms > 0) {          /* emulate real start-up work: calibration, model load, homing */
        usleep(init_ms * 1000U);
    }
    if (register_with_pitstopd(chid, ops) != 0) {
        return EXIT_FAILURE;
    }
    if (drop_abilities() != 0) {
        return EXIT_FAILURE;     /* pitstopd sees it die and rejects it */
    }

    pit_any_msg_t msg;
    for (;;) {
        int rcvid = MsgReceive(chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceive");
            return EXIT_FAILURE;
        }
        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                return EXIT_SUCCESS;    /* pitstopd is gone; a restarted one deploys afresh */
            }
            continue;   /* other pulses: nothing to do */
        }
        switch (msg.type) {
        case PIT_MSG_COMPUTE: {
            pit_compute_reply_t r;
            r.force = ops->compute(&msg.compute, ops->user);
            r.status = 0;
            MsgReply(rcvid, 0, &r, sizeof(r));
            break;
        }
        case PIT_MSG_EXPORT: {
            pit_export_reply_t r;
            memset(&r, 0, sizeof(r));
            r.status = ops->export_state ? ops->export_state(&r.blob, ops->user) : 0;
            MsgReply(rcvid, 0, &r, sizeof(r));
            break;
        }
        case PIT_MSG_IMPORT: {
            int32_t st = ops->import_state ? ops->import_state(&msg.imp.blob, ops->user) : 0;
            MsgReply(rcvid, 0, &st, sizeof(st));
            break;
        }
        case _IO_CONNECT:
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        default:
            MsgError(rcvid, ENOSYS);
            break;
        }
    }
    return EXIT_SUCCESS;
}
