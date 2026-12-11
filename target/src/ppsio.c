#include "ppsio.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int pps_parse(char *buf, pps_cb_t cb, void *ctx)
{
    const char *obj = NULL;
    int nattr = 0;
    char *line = buf;

    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) {
            *nl = '\0';
        }
        if (line[0] == '\0') {
            /* empty line */
        } else if (line[0] == '@') {
            obj = line + 1;
            cb(ctx, PPS_EV_OBJECT, obj, NULL, NULL, NULL);
        } else if ((line[0] == '+' || line[0] == '#') && line[1] == '@') {
            obj = line + 2;
            cb(ctx, PPS_EV_OBJECT, obj, NULL, NULL, NULL);
        } else if (line[0] == '-' && line[1] == '@') {
            obj = line + 2;
            cb(ctx, PPS_EV_OBJECT_DEL, obj, NULL, NULL, NULL);
        } else if (obj == NULL) {
            return -1;
        } else if (line[0] == '-') {
            cb(ctx, PPS_EV_ATTR_DEL, obj, line + 1, NULL, NULL);
        } else {
            char *c1 = strchr(line, ':');
            char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
            if (!c1 || !c2 || c1 == line) {
                return -1;
            }
            *c1 = '\0';
            *c2 = '\0';
            cb(ctx, PPS_EV_ATTR, obj, line, c1 + 1, c2 + 1);
            nattr++;
        }
        line = nl ? nl + 1 : NULL;
    }
    return nattr;
}

int pps_value_to_double(const char *enc, const char *value, double *out, int *is_bool)
{
    *is_bool = 0;
    if (strcmp(enc, "b") == 0) {
        *is_bool = 1;
        if (strcmp(value, "true") == 0) {
            *out = 1.0;
            return 0;
        }
        if (strcmp(value, "false") == 0) {
            *out = 0.0;
            return 0;
        }
        return -1;
    }
    if (strcmp(enc, "n") != 0) {
        return -1;
    }
    char *end = NULL;
    double v = strtod(value, &end);
    if (end == value || *end != '\0' || !isfinite(v)) {
        return -1;
    }
    *out = v;
    return 0;
}

static int append(char *buf, size_t cap, size_t *len, int n)
{
    if (n < 0 || *len + (size_t)n >= cap) {
        buf[*len] = '\0';
        return -1;
    }
    *len += (size_t)n;
    return 0;
}

int pps_append_num(char *buf, size_t cap, size_t *len, const char *attr, double v, int as_int)
{
    if (!isfinite(v) || *len >= cap) {
        return -1;
    }
    int n = as_int ? snprintf(buf + *len, cap - *len, "%s:n:%lld\n", attr, (long long)llround(v))
                   : snprintf(buf + *len, cap - *len, "%s:n:%.6g\n", attr, v);
    return append(buf, cap, len, n);
}

int pps_append_i64(char *buf, size_t cap, size_t *len, const char *attr, long long v)
{
    if (*len >= cap) {
        return -1;
    }
    int n = snprintf(buf + *len, cap - *len, "%s:n:%lld\n", attr, v);
    return append(buf, cap, len, n);
}

int pps_append_bool(char *buf, size_t cap, size_t *len, const char *attr, int v)
{
    if (*len >= cap) {
        return -1;
    }
    int n = snprintf(buf + *len, cap - *len, "%s:b:%s\n", attr, v ? "true" : "false");
    return append(buf, cap, len, n);
}

int pps_append_str(char *buf, size_t cap, size_t *len, const char *attr, const char *v)
{
    if (*len >= cap || strchr(v, '\n') != NULL) {
        return -1;
    }
    int n = snprintf(buf + *len, cap - *len, "%s::%s\n", attr, v);
    return append(buf, cap, len, n);
}

size_t json_escape(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    if (cap == 0) {
        return 0;
    }
    for (; *src && o + 7 < cap; src++) {
        unsigned char ch = (unsigned char)*src;
        if (ch == '"' || ch == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)ch;
        } else if (ch < 0x20) {
            o += (size_t)snprintf(dst + o, cap - o, "\\u%04x", ch);
        } else {
            dst[o++] = (char)ch;
        }
    }
    dst[o] = '\0';
    return o;
}
