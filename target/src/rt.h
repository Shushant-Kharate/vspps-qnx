/*
 * rt - the small real-time layer VSPPS needs.
 *
 * rt_qnx.c  : QNX 8.0 implementation. Periodic wake-ups come from a POSIX timer that
 *             delivers a *pulse* (SIGEV_PULSE) to a private native channel; the loop
 *             blocks in MsgReceivePulse(). Timing uses ClockCycles(). Priority via
 *             SCHED_FIFO. This is the code path used on QEMU / hardware.
 * rt_posix.c: host fallback (clock_nanosleep) used only to unit test and type-check
 *             the portable parts off-target. Not real-time.
 */
#ifndef RT_H
#define RT_H

#include <stdint.h>

typedef struct rt_timer rt_timer_t;

/* Set calling thread to SCHED_FIFO at prio (0 = leave unchanged). Returns 0 or -1. */
int rt_set_priority(int prio);

/* Create a periodic timer with the given period. pulse_prio is the priority the timer
 * pulse is delivered at (QNX); ignored on host. Returns NULL on failure. */
rt_timer_t *rt_timer_create(uint64_t period_ns, int pulse_prio);

/* Block until the next period. Returns 0, or -1 on error. */
int rt_timer_wait(rt_timer_t *t);

void rt_timer_destroy(rt_timer_t *t);

/* Monotonic time in ns (CLOCK_MONOTONIC: comparable across processes). */
uint64_t rt_now_ns(void);

/* High resolution cycle counter and its frequency (ClockCycles() on QNX). */
uint64_t rt_cycles(void);
uint64_t rt_cycles_per_sec(void);

/* Human readable description of the platform layer, e.g. "QNX 8.0 pulse timer". */
const char *rt_platform(void);

#endif
