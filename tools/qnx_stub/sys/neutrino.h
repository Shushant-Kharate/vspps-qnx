/*
 * Type-checking stub, NOT the real QNX header. It declares only what VSPPS uses, with the
 * prototypes transcribed from the QNX SDP 8.0 C Library Reference (checked 2026-12-10):
 *   ChannelCreate, ChannelDestroy, ConnectAttach, ConnectDetach, MsgReceivePulse, ClockCycles,
 *   SIGEV_PULSE_INIT / SIGEV_PULSE_PRIO_INHERIT, struct _pulse.
 * tools/check_c.py compiles rt_qnx.c, vss_guard.c (slog2 enabled) and tutorial/code/pps_pub.c
 * against it with -fsyntax-only, so argument counts and types are checked before qcc is
 * available. It proves nothing about runtime behaviour; only qcc + QEMU does.
 */
#ifndef VSPPS_STUB_SYS_NEUTRINO_H
#define VSPPS_STUB_SYS_NEUTRINO_H

#include <stdint.h>
#include <signal.h>
#include <sys/types.h>

#define _NTO_CHF_FIXED_PRIORITY 0x0001u
#define _NTO_CHF_UNBLOCK        0x0002u
#define _NTO_CHF_DISCONNECT     0x0008u
#define _NTO_CHF_PRIVATE        0x1000u
#define _NTO_SIDE_CHANNEL       0x40000000u
#define _PULSE_CODE_MINAVAIL    0
#define _PULSE_CODE_MAXAVAIL    127
#define SIGEV_PULSE_PRIO_INHERIT (-1)

struct _msg_info;

struct _pulse {
    uint16_t     type;
    uint16_t     subtype;
    int8_t       code;
    uint8_t      zero[3];
    union sigval value;
    int32_t      scoid;
};

int ChannelCreate(unsigned flags);
int ChannelDestroy(int chid);
int ConnectAttach(uint32_t reserved, pid_t pid, int chid, unsigned index, int flags);
int ConnectDetach(int coid);
int MsgReceivePulse(int chid, void *pulse, size_t bytes, struct _msg_info *info);
uint64_t ClockCycles(void);

/* The real macro fills sigev_notify/coid/priority/code/value; musl's struct sigevent has no
 * QNX fields, so the stub checks the argument types through an inline function instead. */
static inline void vspps_stub_sigev_pulse_init(struct sigevent *e, int coid, short prio, short code, void *value)
{
    (void)coid; (void)prio; (void)code; (void)value;
    e->sigev_notify = SIGEV_SIGNAL;
}
#define SIGEV_PULSE_INIT(e, coid, prio, code, value) \
    vspps_stub_sigev_pulse_init((e), (coid), (short)(prio), (short)(code), (void *)(uintptr_t)(value))

#endif
