/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the field encodings of form 0 say about how a value is read (RFC 7.3). */

#ifndef KPNP_ENCODING_H
#define KPNP_ENCODING_H

#include <stdbool.h>
#include <stdint.h>

/* 7.3: encodings 1, 2 and 3 of form 0 hold their 64 bits as a two's complement number, and send a zigzag integer;
   the others hold an unsigned number. */
static inline bool kpnp_enc_signed(uint64_t enc)
{
	return enc >= 1u && enc <= 3u;
}

#endif /* KPNP_ENCODING_H */
