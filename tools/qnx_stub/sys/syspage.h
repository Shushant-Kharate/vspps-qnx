/* Type-checking stub, NOT the real QNX header (see sys/neutrino.h in this directory).
 * QNX SDP 8.0: SYSPAGE_ENTRY(qtime)->cycles_per_sec is the ClockCycles() rate. */
#ifndef VSPPS_STUB_SYS_SYSPAGE_H
#define VSPPS_STUB_SYS_SYSPAGE_H

#include <stdint.h>

struct qtime_entry {
    uint64_t cycles_per_sec;
    uint64_t nsec_tod_adjust;
    uint64_t nsec;
};

struct vspps_stub_syspage {
    struct qtime_entry *qtime;
};

extern struct vspps_stub_syspage *_syspage_ptr;
#define SYSPAGE_ENTRY(entry) (_syspage_ptr->entry)

#endif
