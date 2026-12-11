/* QNX 8.0 implementation of rt.h: pulse-driven periodic timer on a native channel. */
#include "rt.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

#define RT_PULSE_CODE_TICK (_PULSE_CODE_MINAVAIL + 1)

struct rt_timer {
    int     chid;
    int     coid;
    timer_t timer_id;
};

int rt_set_priority(int prio)
{
    if (prio <= 0) {
        return 0;
    }
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        fprintf(stderr, "rt: pthread_setschedparam(SCHED_FIFO, %d): %s\n", prio, strerror(rc));
        return -1;
    }
    return 0;
}

rt_timer_t *rt_timer_create(uint64_t period_ns, int pulse_prio)
{
    rt_timer_t *t = calloc(1, sizeof(*t));
    if (!t) {
        return NULL;
    }
    /* Private channel: only this process can connect to it. */
    t->chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (t->chid == -1) {
        perror("rt: ChannelCreate");
        free(t);
        return NULL;
    }
    t->coid = ConnectAttach(0, 0, t->chid, _NTO_SIDE_CHANNEL, 0);
    if (t->coid == -1) {
        perror("rt: ConnectAttach");
        ChannelDestroy(t->chid);
        free(t);
        return NULL;
    }

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, t->coid, pulse_prio > 0 ? pulse_prio : SIGEV_PULSE_PRIO_INHERIT, RT_PULSE_CODE_TICK, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &t->timer_id) == -1) {
        perror("rt: timer_create");
        ConnectDetach(t->coid);
        ChannelDestroy(t->chid);
        free(t);
        return NULL;
    }

    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(period_ns / 1000000000ull);
    its.it_value.tv_nsec = (long)(period_ns % 1000000000ull);
    its.it_interval = its.it_value;
    if (timer_settime(t->timer_id, 0, &its, NULL) == -1) {
        perror("rt: timer_settime");
        rt_timer_destroy(t);
        return NULL;
    }
    return t;
}

int rt_timer_wait(rt_timer_t *t)
{
    struct _pulse pulse;
    for (;;) {
        if (MsgReceivePulse(t->chid, &pulse, sizeof(pulse), NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("rt: MsgReceivePulse");
            return -1;
        }
        if (pulse.code == RT_PULSE_CODE_TICK) {
            return 0;
        }
    }
}

void rt_timer_destroy(rt_timer_t *t)
{
    if (!t) {
        return;
    }
    timer_delete(t->timer_id);
    ConnectDetach(t->coid);
    ChannelDestroy(t->chid);
    free(t);
}

uint64_t rt_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t rt_cycles(void)
{
    return ClockCycles();
}

uint64_t rt_cycles_per_sec(void)
{
    return SYSPAGE_ENTRY(qtime)->cycles_per_sec;
}

const char *rt_platform(void)
{
    return "QNX 8.0: timer_create(SIGEV_PULSE) -> MsgReceivePulse on private channel, ClockCycles()";
}
