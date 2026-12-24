/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The frame rule's private side (kpnp/codec/frame.h is the public one): why a message the rule refuses is
   refused. Delivery and the session both judge received messages by the rule; this is the one place that names
   the diagnostic for them. */

#ifndef KPNP_CODEC_FRAME_PRIV_H
#define KPNP_CODEC_FRAME_PRIV_H

#include <stdint.h>

#include "kpnp/codec/frame.h"
#include "kpnp/registry.h"

/* 6.3, 6.5, REQ-MSG-004, -005, REQ-UNKNOWN-002: the KPNP_DIAG_* code of kpnp/diag.h for a message of type t from
   the side from that kpnp_frame_rule refuses: KPNP_DIAG_UNKNOWN_TYPE for a type that is not a core type,
   KPNP_DIAG_WRONG_SIDE for a core type from does not send, else KPNP_DIAG_WRONG_PLACE. */
uint32_t kpnp_frame_refusal_diag(kpnp_msg_type t, kpnp_reg_from from);

#endif /* KPNP_CODEC_FRAME_PRIV_H */
