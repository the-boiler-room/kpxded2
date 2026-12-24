/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The baseline policy of the snapshot encoder (8.5): which record that cannot start from the base starts from the
   entity's baseline. A record may refer to a baseline only once the client has acknowledged stream 0 to the end of
   its BASELINE (8.5), which the policy reads from the declaration numbers alone: in->baseline_decl against
   in->decl_acked; with no numbers there is no baseline to refer to. A baseline the client was not sent (7.6: the
   server leaves out one with an entity field value at or above the client's max_entities) is not one: the figure
   in->baseline_most, kept beside the number, says so without reading a row. Whether the entity's baseline is of its class,
   and whether the record is shorter that way, is the encoder's to judge once a record (fresh_record), against the
   row in->ctx->start_of gives: the policy reads no row, so its cost does not grow with the clients that share a
   record. */

#include "sm/kpnp_snapenc_impl.h"

/* KPNP_START_BASELINE when entity e's baseline is acknowledged: its declaration number, read below baseline_count
   only, is not 0 and at most decl_acked. Else KPNP_START_ZERO, as with no numbers (baseline_decl NULL): no baseline
   to refer to. KPNP_START_ZERO too when the baseline's greatest entity field value, read below baseline_most_count
   only, is at or above the client's max_entities: it was left out for this client, whose record then starts from
   zero. An entity at or above max_entities never reaches here: its number closes the snapshot first. */
uint32_t kpnp_snapenc_fresh_start(const kpnp_snapenc_in *in, kpnp_entity e)
{
	uint32_t d;

	if (in->baseline_decl == NULL || e.v >= in->baseline_count) {
		return KPNP_START_ZERO;
	}
	d = in->baseline_decl[e.v];
	if (e.v < in->baseline_most_count && in->baseline_most[e.v] >= in->ctx->max_entities) {
		return KPNP_START_ZERO;
	}
	return d != 0u && d <= in->decl_acked ? KPNP_START_BASELINE : KPNP_START_ZERO;
}
