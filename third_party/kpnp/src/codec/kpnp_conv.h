/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The conversions between a form 0 wire value and a float member of the caller's struct (the library's rule of
   kpnp/kpnp.h, 14.3). Private: the bindings call them. They cover form 0 of encodings 0 to 3 only: a form 1 value is
   already a binary32, which the bindings copy by its bits themselves (REQ-FORM-009 zeroes a non-finite one when it is
   read), so a form 1 field, form 2 or an encoding 4 or 5 field is KPNP_E_INVALID, as is a NULL argument.
   The product and the quotient are formed by kpnp_f32_times and kpnp_f32_over (base/kpnp_f32.h). */

#ifndef KPNP_CONV_H
#define KPNP_CONV_H

#include <stdbool.h>
#include <stdint.h>

#include "codec/kpnp_layout.h"

/* Client: a wire value into a float member. The value is read as 7.3 has it (a two's complement number for encodings
   1 and 2, an unsigned one for encoding 0) and divided by the divisor; an angle of a turn (form 0, encoding 3, bits 8
   to 32 in param) is the value modulo 2^bits times 360 / 2^bits, in degrees. Degrees come from the field, not from the
   member: ctype is the member's, KPNP_CT_F32 or KPNP_CT_F32_DEG, a real field is held as it is by either, and an
   angle in a KPNP_CT_F32 member is KPNP_E_INVALID (a binding judges that it cannot hold). Any other ctype is
   KPNP_E_INVALID. */
kpnp_result kpnp_conv_to_f32(const kpnp_lfield *f, uint64_t wire, uint32_t ctype, float *out);

/* Server: a float member to a wire value by the library's rule: the exact product of v and the divisor, truncated
   toward zero (an angle: the product of v and 2^bits, which must fit 64 bits, divided by 360 and truncated toward
   zero, then taken modulo 2^bits). KPNP_E_RANGE: v is not finite; the truncated integer does not fit 64 bits (a
   signed number for encodings 1 and 2, an unsigned one for encoding 0); or, in an encoding 0 field, the truncated
   integer is negative (so -0.2 at divisor 4 gives 0). *wire is the integer for encoding 0, its two's complement
   pattern for encodings 1 and 2, and for an angle 0 to 2^bits - 1. ctype is as for kpnp_conv_to_f32. */
kpnp_result kpnp_conv_from_f32(const kpnp_lfield *f, float v, uint32_t ctype, uint64_t *wire);

#endif /* KPNP_CONV_H */
