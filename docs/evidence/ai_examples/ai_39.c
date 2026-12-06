/*
 * AI-generated PitStop controller.  GENERATED FILE - written by host/pitcrew/pitcrew.py.
 *
 *   goal   : Recover faster from kicks: bring the pole back upright more quickly after a push.
 *   model  : qwen2.5-coder:7b
 *   attempt: 1
 *
 * Only the body of ai_compute() comes from the language model. It passed the pitcrew sandbox
 * check (no loops, no pointers, no I/O, no calls except a short list of math functions) before
 * it was compiled. On QNX it then runs as its own process, gets a 300 us budget per call, and
 * must pass PitStop's ghost lap before it can touch the robot.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <string.h>
#include "../libpitctl/pitctl.h"

#define AI_MEM    8
#define AI_SCHEMA 0x41490008u          /* "AI", 8 floats of state */
#define F_MAX     CP_FMAX

static float g_mem[AI_MEM];

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* s: cart/pole state, dt: 0.001 s, mem: 8 persistent floats (start at 0). Returns force in N. */
static float ai_compute(const cp_state_t *s, float dt, float *mem)
{
    (void)dt;
    (void)mem;
/* ---- BEGIN MODEL OUTPUT ---- */
    float force = 1.9900f * s->x + 3.5250f * s->xd + 66.8494f * s->th + 16.8764f * s->thd;
    mem[0] = clampf(mem[0] + s->x * dt, -5.0f, 5.0f);
    force += 0.2f * mem[0];
    force = clampf(force * 0.7f, -F_MAX, F_MAX);
    mem[1] += 0.4f * s->thd * dt;
    force += 3.0f * mem[1];
    return force;
/* ---- END MODEL OUTPUT ---- */
}

static float compute(const pit_compute_msg_t *m, void *u)
{
    (void)u;
    float f = ai_compute(&m->s, CP_DT, g_mem);
    if (!isfinite(f)) {
        f = 0.0f;
    }
    for (int i = 0; i < AI_MEM; i++) {      /* keep state finite whatever the model wrote */
        if (!isfinite(g_mem[i])) {
            g_mem[i] = 0.0f;
        }
    }
    return cp_clampf(f, -CP_FMAX, CP_FMAX);
}

static int export_state(pit_blob_t *out, void *u)
{
    (void)u;
    out->schema = AI_SCHEMA;
    out->len = sizeof(g_mem);
    memcpy(out->data, g_mem, sizeof(g_mem));
    return 0;
}

static int import_state(const pit_blob_t *in, void *u)
{
    (void)u;
    if (in->schema == AI_SCHEMA && in->len == sizeof(g_mem)) {
        memcpy(g_mem, in->data, sizeof(g_mem));
        return 0;
    }
    memset(g_mem, 0, sizeof(g_mem));   /* ghost-lap state never leaks into live control */
    return 1;
}

static const pitctl_ops_t ops = {
    .name = "ai", .version = "39", .compute = compute,
    .export_state = export_state, .import_state = import_state,
};

int main(int argc, char **argv)
{
    return pitctl_main(argc, argv, &ops);
}
