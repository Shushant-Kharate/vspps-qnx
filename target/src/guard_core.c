#include "guard_core.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ppsio.h"

static const char *const kind_names[] = { "RANGE", "RATE", "STALE", "TYPE", "UNKNOWN" };

const char *guard_kind_name(alert_kind_t k)
{
    return kind_names[k];
}

void guard_init(guard_t *g, guard_alert_cb cb, void *ctx)
{
    memset(g, 0, sizeof(*g));
    g->stale_floor_ns = 250000000ull;   /* 250 ms */
    g->cb = cb;
    g->ctx = ctx;
}

static void raise_alert(guard_t *g, alert_kind_t k, const char *path, const char *msg)
{
    g->alerts++;
    if (g->cb) {
        g->cb(g->ctx, k, path, msg);
    }
}

void guard_update(guard_t *g, const char *obj, const char *attr, const char *enc,
                  const char *value, uint64_t t_ns)
{
    char msg[160];
    if (attr[0] == '_' || strncmp(obj, "VSPPS.", 6) == 0) {
        return;
    }
    const vss_signal_t *s = vss_find_attr(obj, attr);
    if (!s) {
        char path[192];
        snprintf(path, sizeof(path), "%s.%s", obj, attr);
        raise_alert(g, AL_UNKNOWN, path, "attribute not in VSS spec");
        return;
    }
    int i = vss_index(s);
    if (s->type == VSS_T_STRING) {
        g->have[i] = 1;
        g->last_t[i] = t_ns;
        return;
    }
    double v;
    int is_bool;
    if (pps_value_to_double(enc, value, &v, &is_bool) != 0 || (s->type == VSS_T_BOOL) != (is_bool != 0)) {
        snprintf(msg, sizeof(msg), "expected %s, got '%s:%s'",
                 s->type == VSS_T_BOOL ? "boolean" : "number", enc, value);
        raise_alert(g, AL_TYPE, s->path, msg);
        return;
    }
    if (s->type != VSS_T_BOOL) {
        if (s->has_min && v < s->min) {
            snprintf(msg, sizeof(msg), "%g %s below min %g", v, s->unit, s->min);
            raise_alert(g, AL_RANGE, s->path, msg);
        }
        if (s->has_max && v > s->max) {
            snprintf(msg, sizeof(msg), "%g %s above max %g", v, s->unit, s->max);
            raise_alert(g, AL_RANGE, s->path, msg);
        }
        if (g->rate_base[i] && s->has_max_rate && t_ns > g->last_t[i]) {
            double dt = (double)(t_ns - g->last_t[i]) / 1e9;
            double rate = fabs(v - g->last_v[i]) / dt;
            if (rate > s->max_rate) {
                snprintf(msg, sizeof(msg), "changed %.0f %s/s, limit %g", rate, s->unit, s->max_rate);
                raise_alert(g, AL_RATE, s->path, msg);
            }
        }
    }
    g->last_v[i] = v;
    g->last_t[i] = t_ns;
    g->have[i] = 1;
    g->rate_base[i] = 1;
    g->stale_reported[i] = 0;
}

int guard_object_seq(guard_t *g, const char *obj, uint64_t seq)
{
    int restarted = 0;
    for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
        if (strcmp(vss_signals[i].obj, obj) != 0) {
            continue;
        }
        if (g->last_seq[i] && seq <= g->last_seq[i]) {
            g->rate_base[i] = 0;
            restarted = 1;
        }
        g->last_seq[i] = seq;
    }
    return restarted;
}

void guard_touch_object(guard_t *g, const char *obj, uint64_t t_ns)
{
    for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
        const vss_signal_t *s = &vss_signals[i];
        if (s->kind != VSS_SENSOR || !g->have[i] || strcmp(s->obj, obj) != 0) {
            continue;
        }
        if (t_ns > g->last_t[i]) {
            g->last_t[i] = t_ns;   /* value unchanged at t_ns, so the next rate check uses the right dt */
        }
        g->stale_reported[i] = 0;
    }
}

void guard_check_stale(guard_t *g, uint64_t now_ns)
{
    char msg[160];
    for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
        const vss_signal_t *s = &vss_signals[i];
        if (s->kind != VSS_SENSOR || s->rate_hz <= 0 || !g->have[i] || g->stale_reported[i]) {
            continue;
        }
        uint64_t limit = (uint64_t)(3.0e9 / s->rate_hz);
        if (limit < g->stale_floor_ns) {
            limit = g->stale_floor_ns;
        }
        if (now_ns > g->last_t[i] && now_ns - g->last_t[i] > limit) {
            snprintf(msg, sizeof(msg), "no update for %llu ms (limit %llu ms)",
                     (unsigned long long)((now_ns - g->last_t[i]) / 1000000ull),
                     (unsigned long long)(limit / 1000000ull));
            g->stale_reported[i] = 1;
            raise_alert(g, AL_STALE, s->path, msg);
        }
    }
}
