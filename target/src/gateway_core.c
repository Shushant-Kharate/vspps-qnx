#include "gateway_core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ppsio.h"

const char *const gw_faults[] = { "none", "speed_spike", "tire_leak", "stale_steering" };
const int gw_fault_count = (int)(sizeof(gw_faults) / sizeof(gw_faults[0]));

int gw_json_field(const char *body, const char *key, char *out, size_t cap, int *is_string)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(body, pat);
    if (!p || cap == 0) return -1;
    p = strchr(p + strlen(pat), ':');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    size_t o = 0;
    *is_string = (*p == '"');
    if (*is_string) {
        p++;
        while (*p && *p != '"' && o + 1 < cap) out[o++] = *p++;
        out[o] = '\0';
        if (*p != '"') return -1;   /* unterminated or too long */
        return 0;
    }
    while (*p && *p != ',' && *p != '}' && *p != ' ' && *p != '\r' && *p != '\n' && o + 1 < cap) out[o++] = *p++;
    out[o] = '\0';
    return o > 0 ? 0 : -1;
}

void gw_render_value(char *out, size_t cap, const char *enc, const char *value)
{
    if (strcmp(enc, "n") == 0 || strcmp(enc, "json") == 0) {
        snprintf(out, cap, "%s", value);
    } else if (strcmp(enc, "b") == 0) {
        snprintf(out, cap, "%s", strcmp(value, "true") == 0 ? "true" : "false");
    } else {
        char esc[120];
        json_escape(esc, sizeof(esc), value);
        snprintf(out, cap, "\"%s\"", esc);
    }
}

const char *gw_validate_set(const char *body, const vss_signal_t **sig, char *line, size_t cap)
{
    char path[160], val[64];
    int s1, s2;
    if (gw_json_field(body, "path", path, sizeof(path), &s1) != 0 || !s1 ||
        gw_json_field(body, "value", val, sizeof(val), &s2) != 0) {
        return "need path and value";
    }
    const vss_signal_t *s = vss_find(path);
    if (!s) return "unknown signal";
    if (s->kind != VSS_ACTUATOR) return "only actuators are writable";
    size_t len = 0;
    line[0] = '\0';
    if (s->type == VSS_T_BOOL) {
        if (s2 || (strcmp(val, "true") != 0 && strcmp(val, "false") != 0)) return "expected boolean";
        if (pps_append_bool(line, cap, &len, s->attr, strcmp(val, "true") == 0) != 0) return "value too long";
    } else if (s->type == VSS_T_STRING) {
        if (!s2) return "expected string";
        if (pps_append_str(line, cap, &len, s->attr, val) != 0) return "value too long";
    } else {
        char *end;
        double v = strtod(val, &end);
        if (s2 || end == val || *end != '\0' || !isfinite(v)) return "expected number";
        if ((s->has_min && v < s->min) || (s->has_max && v > s->max)) return "out of range";
        if (pps_append_num(line, cap, &len, s->attr, v, s->type == VSS_T_INT) != 0) return "value too long";
    }
    *sig = s;
    return NULL;
}

int gw_validate_fault(const char *body, char *fault, size_t cap)
{
    int is_str;
    if (gw_json_field(body, "fault", fault, cap, &is_str) != 0 || !is_str) return -1;
    for (int i = 0; i < gw_fault_count; i++) {
        if (strcmp(fault, gw_faults[i]) == 0) return 0;
    }
    return -1;
}
