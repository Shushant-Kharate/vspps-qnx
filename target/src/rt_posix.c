/* Host (non-QNX) fallback for rt.h. Used only for off-target tests; NOT real-time. */
#include "rt.h"

#include <stdlib.h>
#include <time.h>

struct rt_timer {
    uint64_t period_ns;
    uint64_t next_ns;
};

int rt_set_priority(int prio)
{
    (void)prio;
    return 0;
}

uint64_t rt_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

rt_timer_t *rt_timer_create(uint64_t period_ns, int pulse_prio)
{
    (void)pulse_prio;
    rt_timer_t *t = calloc(1, sizeof(*t));
    if (t) {
        t->period_ns = period_ns;
        t->next_ns = rt_now_ns() + period_ns;
    }
    return t;
}

int rt_timer_wait(rt_timer_t *t)
{
    uint64_t now = rt_now_ns();
    if (t->next_ns > now) {
        uint64_t d = t->next_ns - now;
        struct timespec ts = { (time_t)(d / 1000000000ull), (long)(d % 1000000000ull) };
        nanosleep(&ts, NULL);
    }
    t->next_ns += t->period_ns;
    return 0;
}

void rt_timer_destroy(rt_timer_t *t)
{
    free(t);
}

uint64_t rt_cycles(void)
{
    return rt_now_ns();
}

uint64_t rt_cycles_per_sec(void)
{
    return 1000000000ull;
}

const char *rt_platform(void)
{
    return "host POSIX fallback (not real-time)";
}
