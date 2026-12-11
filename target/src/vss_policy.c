#include "vss_policy.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ppsio.h"
#include "vss_signals.h"

int vss_policy_check(const char *obj, const char *attr, const char *enc, const char *value,
                     char *why, size_t cap)
{
    if (attr[0] == '_' || strncmp(obj, "VSPPS.", 6) == 0) {
        return 0;
    }
    const vss_signal_t *s = vss_find_attr(obj, attr);
    if (!s) {
        snprintf(why, cap, "%s.%s is not in the VSS spec", obj, attr);
        return EINVAL;
    }
    if (s->type == VSS_T_STRING) {
        if (enc[0] != '\0') {
            snprintf(why, cap, "%s: expected a string, got encoding '%s'", s->path, enc);
            return EINVAL;
        }
        return 0;
    }
    double v;
    int is_bool;
    if (pps_value_to_double(enc, value, &v, &is_bool) != 0 || (s->type == VSS_T_BOOL) != (is_bool != 0)) {
        snprintf(why, cap, "%s: expected %s, got '%s:%s'", s->path,
                 s->type == VSS_T_BOOL ? "a boolean" : "a finite number", enc, value);
        return EINVAL;
    }
    if (s->type == VSS_T_BOOL) {
        return 0;
    }
    if (s->type == VSS_T_INT && v != floor(v)) {
        snprintf(why, cap, "%s: expected an integer, got %g", s->path, v);
        return EINVAL;
    }
    if ((s->has_min && v < s->min) || (s->has_max && v > s->max)) {
        snprintf(why, cap, "%s: %g %s outside %g..%g", s->path, v, s->unit,
                 s->has_min ? s->min : -INFINITY, s->has_max ? s->max : INFINITY);
        return EINVAL;
    }
    return 0;
}
