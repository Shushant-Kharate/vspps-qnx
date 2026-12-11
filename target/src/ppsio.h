/*
 * ppsio - minimal, allocation-free codec for the QNX PPS text format.
 *
 *   @Vehicle.Powertrain          <- object line ("+@obj" created, "-@obj" deleted)
 *   Range:n:412.5                <- attribute "name:encoding:value"
 *   -OldAttr                     <- attribute deleted
 *
 * The parser works in place on a NUL-terminated buffer filled by read() from
 * a PPS object or a directory's ".all" object. Portable C11 so it is unit
 * tested on the host (tests/test_ppsio.c); used unchanged on QNX.
 */
#ifndef PPSIO_H
#define PPSIO_H

#include <stddef.h>

typedef enum {
    PPS_EV_OBJECT,       /* start of an object block; attr/enc/value are NULL */
    PPS_EV_OBJECT_DEL,   /* object deleted */
    PPS_EV_ATTR,         /* attribute set */
    PPS_EV_ATTR_DEL      /* attribute deleted; value/enc NULL */
} pps_event_t;

typedef void (*pps_cb_t)(void *ctx, pps_event_t ev, const char *obj,
                         const char *attr, const char *enc, const char *value);

/* Parse buf in place. Returns number of attribute events, or -1 on a malformed line. */
int pps_parse(char *buf, pps_cb_t cb, void *ctx);

/* Convert a PPS value with encoding to a double. Returns 0 on success.
 * Booleans map to 0/1. *is_bool is set when the encoding is "b". */
int pps_value_to_double(const char *enc, const char *value, double *out, int *is_bool);

/* Append "attr:n:<v>\n" etc. to buf (cap bytes, current length *len).
 * Return 0 on success, -1 if it would not fit (buf is left unchanged). */
int pps_append_num(char *buf, size_t cap, size_t *len, const char *attr, double v, int as_int);
int pps_append_bool(char *buf, size_t cap, size_t *len, const char *attr, int v);
int pps_append_str(char *buf, size_t cap, size_t *len, const char *attr, const char *v);
int pps_append_i64(char *buf, size_t cap, size_t *len, const char *attr, long long v);

/* JSON-escape src into dst (always NUL terminated). Returns bytes written (excl NUL). */
size_t json_escape(char *dst, size_t cap, const char *src);

#endif
