/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What a receiver does with a message by its type, side and place (kpnp/codec/frame.h), 6.3 and 6.5, and why it
   refuses one (codec/kpnp_frame.h). */

#include "codec/kpnp_frame.h"
#include "kpnp/codec/frame.h"
#include "kpnp/diag.h"
#include "kpnp/registry.h"

/* 6.3, 6.5, REQ-UNKNOWN-001, -002, -004, REQ-MSG-004, -005: a core type is read when its side and its place are
   the table's and refused when not; a type the table does not list (below 64 or not, the library implements no
   extension) is skipped when its lowest bit is zero, which covers 48 to 62 (REQ-UNKNOWN-005), and refused when it
   is set. The arguments are a place of the three and a side of the two. */
kpnp_result kpnp_frame_rule(kpnp_msg_type t, kpnp_reg_place in, kpnp_reg_from from, uint32_t *rule)
{
	const kpnp_reg_msg *row;

	if (rule == NULL || (in != KPNP_PLACE_D && in != KPNP_PLACE_S0 && in != KPNP_PLACE_S1) ||
	    (from != KPNP_FROM_CLIENT && from != KPNP_FROM_SERVER)) {
		return KPNP_E_INVALID;
	}
	row = kpnp_reg_msg_find(t);
	if (row == NULL) {
		*rule = kpnp_msg_type_may_skip(t) ? KPNP_MSG_SKIP : KPNP_MSG_REFUSE;
	} else if ((row->from & (uint32_t)from) != 0u && (row->places & (uint32_t)in) != 0u) {
		*rule = KPNP_MSG_READ;
	} else {
		*rule = KPNP_MSG_REFUSE;
	}
	return KPNP_OK;
}

uint32_t kpnp_frame_refusal_diag(kpnp_msg_type t, kpnp_reg_from from)
{
	const kpnp_reg_msg *row = kpnp_reg_msg_find(t);

	if (row == NULL) {
		return KPNP_DIAG_UNKNOWN_TYPE;
	}
	return (row->from & (uint32_t)from) == 0u ? KPNP_DIAG_WRONG_SIDE : KPNP_DIAG_WRONG_PLACE;
}
