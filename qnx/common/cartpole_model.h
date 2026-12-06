/*
 * cartpole_model.h - physics of the simulated balancing robot (cart + inverted pole).
 *
 * Shared by plantd (the "real" robot) and pitstopd (the ghost twin used for ghost laps),
 * so the twin is bit-for-bit the same model. Parameters mirror host/sim/design_and_check.py,
 * where the controller gains were designed and every demo scenario was validated offline.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PITSTOP_CARTPOLE_MODEL_H
#define PITSTOP_CARTPOLE_MODEL_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#define CP_MC      1.0f    /* cart mass, kg            */
#define CP_MP      0.1f    /* pole mass, kg            */
#define CP_L       0.5f    /* pole half length, m      */
#define CP_G       9.81f   /* gravity, m/s^2           */
#define CP_FMAX    30.0f   /* actuator limit, N        */
#define CP_TRACK   2.4f    /* cart travel limit, m     */
#define CP_DT      0.001f  /* control period, s        */
#define CP_SUB     4       /* RK4 substeps per period  */
#define CP_NOISE   4.0f    /* floor vibration, rad/s^2 */
#define CP_FALL    0.785398f /* 45 deg: robot has fallen */
/* Geometry of the cell, for where a fallen rod comes to rest (must match web/index.html).
 * Upright, these limits are all beyond 90 deg, so they never touch the balancing dynamics. */
#define CP_PIVOT_H 0.385f    /* pivot above the guide rail: wheel 0.065 x 1.15 + body 0.25 + housing 0.06 */
#define CP_TIP_CAP 0.045f    /* half height of the end cap at the tip                                   */
#define CP_STOP_X  2.725f    /* end-stop face: track 2.4 + half cart 0.295 + 0.03                       */
#define CP_POST_H  0.25f     /* end-stop post top above the rail                                        */
#define CP_BEAM_X  2.855f    /* end of the beam (and of the rail tray)                                  */

/* Rest angle (magnitude, rad) of a rod falling towards `side` (+1 right, -1 left) with the cart at
 * x: whichever it meets first, the rail tray under the tip or the top corner of the end-stop post. */
static inline float cp_rest_angle(float x, float side)
{
    const float L = 2.0f * CP_L;
    float rest = 3.1416f;
    float th_tray = acosf(-(CP_PIVOT_H - CP_TIP_CAP) / L);         /* ~110 deg */
    float tip = x + side * sinf(th_tray) * L;
    if (fabsf(tip) <= CP_BEAM_X) {
        rest = th_tray;
    }
    float dx = CP_STOP_X - side * x;                                  /* distance to that post */
    float dy = CP_POST_H - CP_PIVOT_H;
    if (dx > 0.0f && dx * dx + dy * dy <= L * L) {
        float th_post = atan2f(dx, dy);
        if (th_post < rest) {
            rest = th_post;
        }
    }
    return rest;
}

typedef struct {
    float x, xd, th, thd;
} cp_state_t;

typedef struct {
    uint64_t s;
} cp_rng_t;

static inline float cp_rng_uniform(cp_rng_t *r)
{
    /* xorshift64* - deterministic, allocation free */
    r->s ^= r->s >> 12;
    r->s ^= r->s << 25;
    r->s ^= r->s >> 27;
    uint64_t v = r->s * 2685821657736338717ULL;
    return (float)((v >> 11) * (1.0 / 9007199254740992.0));
}

static inline float cp_rng_gauss(cp_rng_t *r)
{
    float u1 = cp_rng_uniform(r);
    float u2 = cp_rng_uniform(r);
    if (u1 < 1e-9f) {
        u1 = 1e-9f;
    }
    return sqrtf(-2.0f * logf(u1)) * cosf(6.2831853f * u2);
}

static inline void cp_deriv(const cp_state_t *s, float f, cp_state_t *d)
{
    const float tot = CP_MC + CP_MP;
    const float sn = sinf(s->th), cs = cosf(s->th);
    const float temp = (f + CP_MP * CP_L * s->thd * s->thd * sn) / tot;
    const float thdd = (CP_G * sn - cs * temp) /
                       (CP_L * (4.0f / 3.0f - CP_MP * cs * cs / tot));
    d->x = s->xd;
    d->xd = temp - CP_MP * CP_L * thdd * cs / tot;
    d->th = s->thd;
    d->thd = thdd;
}

static inline float cp_clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Advance one control period (CP_DT) with force f held constant (zero-order hold). */
static inline void cp_step(cp_state_t *s, float f, cp_rng_t *rng)
{
    const float h = CP_DT / CP_SUB;
    int fallen = fabsf(s->th) > CP_FALL;

    if (!isfinite(f) || fallen) {
        f = 0.0f;
    }
    f = cp_clampf(f, -CP_FMAX, CP_FMAX);

    for (int i = 0; i < CP_SUB; i++) {
        cp_state_t k1, k2, k3, k4, t;
        cp_deriv(s, f, &k1);
        t.x = s->x + 0.5f * h * k1.x;   t.xd = s->xd + 0.5f * h * k1.xd;
        t.th = s->th + 0.5f * h * k1.th; t.thd = s->thd + 0.5f * h * k1.thd;
        cp_deriv(&t, f, &k2);
        t.x = s->x + 0.5f * h * k2.x;   t.xd = s->xd + 0.5f * h * k2.xd;
        t.th = s->th + 0.5f * h * k2.th; t.thd = s->thd + 0.5f * h * k2.thd;
        cp_deriv(&t, f, &k3);
        t.x = s->x + h * k3.x;   t.xd = s->xd + h * k3.xd;
        t.th = s->th + h * k3.th; t.thd = s->thd + h * k3.thd;
        cp_deriv(&t, f, &k4);
        s->x += (h / 6.0f) * (k1.x + 2 * k2.x + 2 * k3.x + k4.x);
        s->xd += (h / 6.0f) * (k1.xd + 2 * k2.xd + 2 * k3.xd + k4.xd);
        s->th += (h / 6.0f) * (k1.th + 2 * k2.th + 2 * k3.th + k4.th);
        s->thd += (h / 6.0f) * (k1.thd + 2 * k2.thd + 2 * k3.thd + k4.thd);
        if (rng != NULL) {
            s->thd += CP_NOISE * h * cp_rng_gauss(rng);
        }
    }

    /* track end stops */
    if (s->x > CP_TRACK) { s->x = CP_TRACK; if (s->xd > 0) s->xd = 0; }
    if (s->x < -CP_TRACK) { s->x = -CP_TRACK; if (s->xd < 0) s->xd = 0; }
    /* a fallen rod comes to rest on the rail tray or on an end-stop post */
    float lim_r = cp_rest_angle(s->x, 1.0f), lim_l = cp_rest_angle(s->x, -1.0f);
    if (s->th > lim_r) { s->th = lim_r; s->thd = 0; }
    if (s->th < -lim_l) { s->th = -lim_l; s->thd = 0; }
}

static inline int cp_fallen(const cp_state_t *s)
{
    return fabsf(s->th) > CP_FALL;
}

#endif
