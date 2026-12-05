/*
 * balance_v1 - first release. Plain LQR state feedback.
 * Keeps the robot upright but has no integral action, so a steady push (wind) makes
 * the cart drift away from the centre of the track.
 * Gains from host/sim/design_and_check.py (K_v1).
 * SPDX-License-Identifier: MIT
 */
#include "../libpitctl/pitctl.h"

static float compute(const pit_compute_msg_t *m, void *u)
{
    (void)u;
    const cp_state_t *s = &m->s;
    float f = 0.9950f * s->x + 2.3625f * s->xd + 33.4247f * s->th + 8.4382f * s->thd;
    return cp_clampf(f, -CP_FMAX, CP_FMAX);
}

static const pitctl_ops_t ops = { .name = "balance", .version = "1.0", .compute = compute };

int main(int argc, char **argv)
{
    return pitctl_main(argc, argv, &ops);
}
