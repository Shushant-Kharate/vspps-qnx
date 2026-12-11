/* Portable request handling for vss_gateway: tiny JSON field extraction and the actuator-only
 * write policy. Kept free of sockets and PPS so it is unit-tested on the host (target/tests). */
#ifndef GATEWAY_CORE_H
#define GATEWAY_CORE_H

#include <stddef.h>
#include "vss_signals.h"

/* Find "key": in body; copy a string value (without quotes) or a bare token into out.
 * Returns 0 on success, -1 if missing or malformed. */
int gw_json_field(const char *body, const char *key, char *out, size_t cap, int *is_string);

/* Render a PPS value (encoding + text) as a JSON value. */
void gw_render_value(char *out, size_t cap, const char *enc, const char *value);

/* Validate a POST /api/set body {"path": "...", "value": ...}.
 * On success returns NULL, sets *sig and writes the PPS line to send (e.g. "Temperature:n:22\n").
 * On refusal returns a short error message (never writes sensors, never out of range, never NaN). */
const char *gw_validate_set(const char *body, const vss_signal_t **sig, char *line, size_t cap);

/* Validate a POST /api/fault body {"fault": "..."}; returns 0 and copies the name if it is known. */
int gw_validate_fault(const char *body, char *fault, size_t cap);

extern const char *const gw_faults[];
extern const int gw_fault_count;

#endif
