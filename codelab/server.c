/*
 * server.c - a "controller" that answers requests, and is sometimes slow.
 *   server [-u] [-s slow_every] [-d slow_us]
 *   -u   create the channel WITH _NTO_CHF_UNBLOCK (to see why PitStop doesn't)
 * Prints its pid and channel id; the client connects to them.
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

typedef struct { uint16_t type; uint16_t pad; uint32_t n; } req_t;   /* type > _IO_MAX */
typedef struct { uint32_t n; } rep_t;
#define REQ_TYPE 0x5101

static void spin_us(unsigned us)
{
    uint64_t end = ClockCycles() + SYSPAGE_ENTRY(qtime)->cycles_per_sec * us / 1000000;
    while (ClockCycles() < end) {
    }
}

int main(int argc, char **argv)
{
    int flags = 0, opt;
    unsigned every = 200, slow_us = 3000;
    while ((opt = getopt(argc, argv, "us:d:")) != -1) {
        if (opt == 'u') flags |= _NTO_CHF_UNBLOCK;
        if (opt == 's') every = (unsigned)atoi(optarg) ? (unsigned)atoi(optarg) : 1;
        if (opt == 'd') slow_us = (unsigned)atoi(optarg);
    }
    int chid = ChannelCreate(flags);
    if (chid == -1) {
        perror("ChannelCreate");
        return 1;
    }
    printf("server: pid %d chid %d%s, every %u-th request takes %u us\n", getpid(), chid,
           (flags & _NTO_CHF_UNBLOCK) ? " (_NTO_CHF_UNBLOCK)" : "", every, slow_us);
    fflush(stdout);

    union { req_t req; struct _pulse pulse; } msg;
    unsigned count = 0;
    for (;;) {
        int rcvid = MsgReceive(chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            perror("MsgReceive");
            return 1;
        }
        if (rcvid == 0) {
            continue;                   /* pulse, e.g. an unblock request: ignored here */
        }
        if (msg.req.type != REQ_TYPE) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (++count % every == 0) {
            spin_us(slow_us);           /* the bug: an occasional slow computation */
        }
        rep_t r = { msg.req.n };
        MsgReply(rcvid, 0, &r, sizeof(r));
    }
}
