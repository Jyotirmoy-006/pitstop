/*
 * pitctl.h - write a hot-swappable PitStop controller in ~20 lines.
 *
 *   static float compute(const pit_compute_msg_t *m, void *u) { return ...force...; }
 *   static const pitctl_ops_t ops = { .name = "balance", .version = "2.0", .compute = compute };
 *   int main(int argc, char **argv) { return pitctl_main(argc, argv, &ops); }
 *
 * The library owns the QNX side: it creates the channel, registers with pitstopd by
 * writing to /dev/pitstop, and serves MsgReceive()/MsgReply() forever.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PITCTL_H
#define PITCTL_H

#include "../common/pitstop_proto.h"

typedef struct {
    const char *name;
    const char *version;
    /* required: return actuator force in newtons */
    float (*compute)(const pit_compute_msg_t *m, void *user);
    /* optional: hand internal state to the next version / take it from the previous one */
    int (*export_state)(pit_blob_t *out, void *user);
    int (*import_state)(const pit_blob_t *in, void *user);
    void *user;
} pitctl_ops_t;

/*
 * Options understood by pitctl_main:
 *   -i <ms>   emulated start-up time (loading calibration, models...) before registering
 *   -c <mask> CPU run mask for the controller thread
 */
int pitctl_main(int argc, char **argv, const pitctl_ops_t *ops);

#endif
