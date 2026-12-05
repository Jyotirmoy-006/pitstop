/*
 * balance_v2.h - LQR with integral action on cart position (holds centre against wind).
 * Shared by balance_v2 and the deliberately faulty v3 builds, which are v2 plus one bug.
 * Gains from host/sim/design_and_check.py (K_v2).
 * SPDX-License-Identifier: MIT
 */
#ifndef BALANCE_V2_H
#define BALANCE_V2_H

#include <string.h>
#include "../libpitctl/pitctl.h"

#define V2_SCHEMA 0x56320001u   /* "V2" state format, version 1 */

typedef struct {
    float z;            /* integral of cart position, m*s */
} v2_state_t;

static v2_state_t v2;

/* reference governor: act on at most 0.15 m / 0.5 m/s of position error, so taking over a
 * cart that drifted far from centre (v1 under wind) re-centres gently instead of lurching */
#define V2_XCLAMP 0.15f
#define V2_VCLAMP 0.5f
#define V2_ZCLAMP 0.5f

static inline float v2_compute(const cp_state_t *s)
{
    float x = cp_clampf(s->x, -V2_XCLAMP, V2_XCLAMP);
    float xd = cp_clampf(s->xd, -V2_VCLAMP, V2_VCLAMP);
    v2.z = cp_clampf(v2.z + x * CP_DT, -V2_ZCLAMP, V2_ZCLAMP);
    float f = 18.3705f * x + 17.0776f * xd + 95.3197f * s->th + 24.2965f * s->thd +
              7.0042f * v2.z;
    return cp_clampf(f, -CP_FMAX, CP_FMAX);
}

static int v2_export(pit_blob_t *out, void *u)
{
    (void)u;
    out->schema = V2_SCHEMA;
    out->len = sizeof(v2);
    memcpy(out->data, &v2, sizeof(v2));
    return 0;
}

static int v2_import(const pit_blob_t *in, void *u)
{
    (void)u;
    if (in->schema == V2_SCHEMA && in->len == sizeof(v2)) {
        memcpy(&v2, in->data, sizeof(v2));   /* continue exactly where the old version was */
        return 0;
    }
    memset(&v2, 0, sizeof(v2));              /* unknown predecessor: start clean */
    return 1;
}

#endif
