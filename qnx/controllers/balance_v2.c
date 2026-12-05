/*
 * balance_v2 - the upgrade: tighter LQR + integral action. Holds the cart at the centre
 * even with a constant side wind (try: echo wind 1.0 > /dev/cartpole).
 * SPDX-License-Identifier: MIT
 */
#include "balance_v2.h"

static float compute(const pit_compute_msg_t *m, void *u)
{
    (void)u;
    return v2_compute(&m->s);
}

static const pitctl_ops_t ops = {
    .name = "balance", .version = "2.0", .compute = compute,
    .export_state = v2_export, .import_state = v2_import,
};

int main(int argc, char **argv)
{
    return pitctl_main(argc, argv, &ops);
}
