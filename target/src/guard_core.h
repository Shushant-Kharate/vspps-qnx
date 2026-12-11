/* Signal validation against the generated VSS table. Portable; same rules as host/vspps/sim.py Guard. */
#ifndef GUARD_CORE_H
#define GUARD_CORE_H

#include <stdint.h>
#include "vss_signals.h"

typedef enum { AL_RANGE, AL_RATE, AL_STALE, AL_TYPE, AL_UNKNOWN } alert_kind_t;

typedef void (*guard_alert_cb)(void *ctx, alert_kind_t kind, const char *path, const char *msg);

typedef struct {
    double   last_v[VSS_SIGNAL_COUNT];
    uint64_t last_t[VSS_SIGNAL_COUNT];
    int      have[VSS_SIGNAL_COUNT];
    int      stale_reported[VSS_SIGNAL_COUNT];
    int      rate_base[VSS_SIGNAL_COUNT];   /* last_v may be used for the rate check */
    uint64_t last_seq[VSS_SIGNAL_COUNT];
    uint64_t stale_floor_ns;
    unsigned long alerts;
    guard_alert_cb cb;
    void    *ctx;
} guard_t;

void guard_init(guard_t *g, guard_alert_cb cb, void *ctx);

/* Validate one attribute update. t_ns is the publisher timestamp (_ts) if present,
 * otherwise the receive time. Attributes starting with '_' and objects starting with
 * "VSPPS." are VSPPS metadata and are skipped. */
void guard_update(guard_t *g, const char *obj, const char *attr, const char *enc,
                  const char *value, uint64_t t_ns);

/* Heartbeat: a block for `obj` carrying the publisher's _ts arrived at t_ns. PPS delta mode
 * (`?delta`, `.all?wait,delta`) only reports attributes whose value changed, so a sensor that is
 * steady (a parked car's Speed 0, a constant tyre pressure) is absent from later blocks. The block
 * itself proves the publisher is alive, so every already-seen sensor of the object is refreshed.
 * Call it after the guard_update() calls of the same block. */
void guard_touch_object(guard_t *g, const char *obj, uint64_t t_ns);

/* Publisher session check: a block for obj carried _seq. A publisher numbers its writes upwards,
 * so a _seq that does not increase means it restarted. Values from the old and the new session are
 * not one signal, so the rate baseline of every signal of the object is dropped: the next value is
 * checked for range and type only. Returns 1 when a restart was detected. Call it before the
 * guard_update() calls of the same block. */
int guard_object_seq(guard_t *g, const char *obj, uint64_t seq);

/* Raise STALE once for each periodic sensor not updated within max(3 periods, floor). */
void guard_check_stale(guard_t *g, uint64_t now_ns);

const char *guard_kind_name(alert_kind_t k);

#endif
