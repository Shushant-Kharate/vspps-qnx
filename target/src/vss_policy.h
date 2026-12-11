/* Write-time VSS policy for vsbrokerd's strict mode (-s <dir>). Portable, unit-tested on the host.
 *
 * vss_guard detects bad values after they are published. In strict mode the broker checks each
 * write to the VSS directory against the generated table before applying it, and refuses the whole
 * write (EINVAL, nothing applied, no subscriber woken) when any line is
 *   - an attribute the spec does not define for that object,
 *   - the wrong type (a number for a boolean, a non-number for a number, a fraction for an int),
 *   - outside the spec's [min, max], or not finite.
 * Rate of change and staleness need history and stay with vss_guard. Attributes starting with '_'
 * (_ts, _seq) and objects starting with "VSPPS." are VSPPS metadata and are not checked. */
#ifndef VSS_POLICY_H
#define VSS_POLICY_H

#include <stddef.h>

/* Returns 0 if the line may be written, EINVAL otherwise, with a one-line reason in why. */
int vss_policy_check(const char *obj, const char *attr, const char *enc, const char *value,
                     char *why, size_t cap);

#endif
