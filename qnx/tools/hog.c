/*
 * hog - CPU storm generator. Starts N threads that spin forever, one pinned per CPU,
 * at the priority the process was started with (pitstopd starts it at 9, HOG_PRIO).
 * Used to show that the 1 kHz live loop (prio 60) keeps its timing under full load.
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <sched.h>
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
    pid_t parent = getppid();
    struct sched_param sp;
    int pol;
    pthread_getschedparam(pthread_self(), &pol, &sp);
    int prio = sp.sched_priority;

    /*
     * Spinners are SCHED_RR, not FIFO. N FIFO spinners on N cores never yield to anything at
     * their own priority, and we observed on QNX 8.0 that the process then can't even be
     * torn down by SIGKILL (the teardown work never gets CPU). RR time-slices them instead.
     */
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_RR);
    struct sched_param tp = sp;
    tp.sched_priority = prio;
    pthread_attr_setschedparam(&a, &tp);
    for (int i = 0; i < n; i++) {
        pthread_t t;
        pthread_create(&t, &a, spin, (void *)(uintptr_t)i);
    }
    pthread_attr_destroy(&a);

    /* never outlive pitstopd: this thread sits one priority above the spinners */
    sp.sched_priority = prio + 1;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    while (getppid() == parent) {
        usleep(200000);
    }
    return 0;
}
