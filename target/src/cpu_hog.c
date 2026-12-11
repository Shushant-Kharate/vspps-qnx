/*
 * cpu_hog - burn CPU on N threads at a given priority, to show that the SCHED_FIFO feeder
 * and guard keep their timing while lower-priority work saturates the machine.
 *
 * usage: cpu_hog [-n threads] [-p priority] [-s seconds]
 *   defaults: one thread per online CPU, priority 9 (just below the default priority 10 of the
 *   shell, sshd and the gateway, so the console and cockpit stay usable), 30 s
 */
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile int g_run = 1;

static void *spin(void *arg)
{
    volatile unsigned long x = (unsigned long)(size_t)arg;
    while (g_run) {
        x = x * 1103515245ul + 12345ul;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int n = 0, prio = 9, secs = 30, opt;   /* n = 0: one thread per online CPU */
    while ((opt = getopt(argc, argv, "n:p:s:")) != -1) {
        switch (opt) {
        case 'n': n = atoi(optarg); break;
        case 'p': prio = atoi(optarg); break;
        case 's': secs = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-n threads] [-p prio] [-s seconds]\n", argv[0]);
            return 1;
        }
    }
    if (n < 1) {
        /* the QNX Everywhere QEMU image boots with 8 CPUs: every one must be busy to starve anything */
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        n = cpus > 0 ? (int)cpus : 2;
    }
    if (n > 64) n = 64;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_RR);
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    pthread_attr_setschedparam(&attr, &sp);
    pthread_t *th = calloc((size_t)n, sizeof(*th));
    if (!th) return 1;
    for (int i = 0; i < n; i++) {
        if (pthread_create(&th[i], &attr, spin, (void *)(size_t)i) != 0) {
            perror("cpu_hog: pthread_create");
            return 1;
        }
    }
    printf("cpu_hog: %d threads spinning at SCHED_RR prio %d for %d s\n", n, prio, secs);
    fflush(stdout);
    sleep((unsigned)secs);
    g_run = 0;
    for (int i = 0; i < n; i++) pthread_join(th[i], NULL);
    free(th);
    return 0;
}
