/*
 * hog - CPU storm generator. Starts N threads that spin forever, one pinned per CPU,
 * at the priority the process was started with (pitstopd starts it at 15).
 * Used to show that the 1 kHz live loop (prio 60) keeps its timing under full load.
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/neutrino.h>

static volatile uint64_t sink;

static void *spin(void *arg)
{
    unsigned cpu = (unsigned)(uintptr_t)arg;
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << cpu));
    for (;;) {
        sink++;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int n = 4, opt;
    while ((opt = getopt(argc, argv, "n:")) != -1) {
        if (opt == 'n') {
            n = atoi(optarg);
        }
    }
    if (n < 1 || n > 32) {
        n = 4;
    }
    for (int i = 0; i < n; i++) {
        pthread_t t;
        pthread_create(&t, NULL, spin, (void *)(uintptr_t)i);   /* inherits our priority */
    }
    pause();
    return 0;
}
