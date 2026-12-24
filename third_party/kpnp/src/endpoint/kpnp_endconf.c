/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An endpoint's configuration as the levels below take it (kpnp_endpump.h): its limits, its extension offers, a
   connection's delivery, and the bytes a connection's arena needs. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_names.h"
#include "endpoint/kpnp_endargs.h"
#include "endpoint/kpnp_endmem.h"
#include "endpoint/kpnp_endpump.h"
#include "kpnp/codec/decl.h"
#include "sm/kpnp_files.h"
#include "sm/kpnp_schema.h"
#include "sm/kpnp_snapdec.h"

/* A connection's arena is fixed over one block (no chunk records): what the alignment of its blocks besides the
   session's (delivery's, its receive copy, its CONNECTED storage) can take, with room to spare. */
#define ARENA_SLACK ((size_t)1024u)
/* The level arena's budget counts chunks, and each chunk begins with the arena's record of three words (the chunk
   before it, its length, the bytes handed out before it: src/base/kpnp_arena.c); a manifest of many small blocks
   holds that record for every one, beyond the bytes kpnp_files_table_need gives (its blocks and their padding). The
   sum below holds while the level arena is made with chunk_bytes 0 (kpnp_endmem.c), a chunk for each block. */
#define ARENA_RECORD (sizeof(void *) + 2u * sizeof(size_t))
/* The blocks of a full manifest: at most one entry for each KPNP_MANIFEST_ENTRY_MIN bytes of it, each with a block for
   its path, a page of entries for each 32 of them (a page holds more), and besides them the directories of the pages
   (at most 64) and the head of the table. */
#define FILES_ENTRIES_PER_PAGE 32u
#define FILES_BLOCKS_FIXED 66u
/* The sender's policy (conn/kpnp_delivery.h): stream 1's queue, which carries FILEDATA only (12.3) and holds one
   whole one framed: its type, its length and a body of its head and the data's most, and the history. */
#define S1_QUEUE ((size_t)(KPNP_FILEDATA_MAX + KPNP_FILES_DATA_HEAD_MAX + 2u * KPNP_VARINT_MAX_BYTES))
#define HISTORY ((size_t)64u)
/* 8.4: the direct queue holds the parts of two snapshots with a base (the one going out and the next, to which the
   older gives way), four parts each, a part a body of at most the largest mtu (the peer's, which is not known
   when the queue is made) with delivery's entry beside it. */
#define DIRECT_QUEUE ((size_t)8u * ((size_t)KPNP_MTU_MAX + KPNP_DELIVERY_DIRECT_ENTRY))
#define KEEPALIVE_US UINT64_C(1000000)  /* 5.6: a datagram a second */
#define IDLE_US UINT64_C(30000000)      /* 5.6: no giving up before 30 s of silence */
#define CLOSE_GAP_US UINT64_C(50000)

void kpnp_endpump_own_limits(const kpnp_limits *l, kpnp_param_limits *p, kpnp_delivery_limits *d)
{
	memset(p, 0, sizeof *p);
	p->mtu = l->mtu;
	p->rate = l->rate;
	p->window = l->window;
	p->max_message = l->max_message;
	p->max_table_bytes = l->max_table_bytes;
	p->max_manifest = l->max_manifest;
	p->snap_interval = l->snap_interval;
	p->ack_delay = l->ack_delay;
	p->max_entities = l->max_entities;
	p->max_classes = l->max_classes;
	p->max_tables = l->max_tables;
	p->max_table_entries = l->max_table_entries;
	p->history = l->history;
	p->max_parts = l->max_parts;
	memset(d, 0, sizeof *d);
	d->mtu = l->mtu;
	d->rate = l->rate;
	d->window = l->window;
	d->max_message = l->max_message;
	d->ack_delay = l->ack_delay;
}

void kpnp_endpump_peer_limits(const kpnp_param_limits *p, kpnp_limits *out)
{
	memset(out, 0, sizeof *out);
	out->size = (uint32_t)sizeof *out;
	out->mtu = p->mtu;
	out->rate = p->rate;
	out->window = p->window;
	out->max_message = p->max_message;
	out->max_table_bytes = p->max_table_bytes;
	out->max_manifest = p->max_manifest;
	out->snap_interval = p->snap_interval;
	out->ack_delay = p->ack_delay;
	out->max_entities = p->max_entities;
	out->max_classes = p->max_classes;
	out->max_tables = p->max_tables;
	out->max_table_entries = p->max_table_entries;
	out->history = p->history;
	out->max_parts = p->max_parts;
}

kpnp_result kpnp_endpump_exts_read(const kpnp_ext_offer *ext, size_t n, kpnp_param_ext *out)
{
	size_t i;

	if (n > KPNP_PARAMS_MAX_EXT) {
		return KPNP_E_INVALID;
	}
	for (i = 0u; i < n; i++) {
		kpnp_ext_offer one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(ext, i));
		memset(&out[i], 0, sizeof out[i]);
		if (kpnp_ext_name_parse(kpnp_span_of(one.name, strlen(one.name)), &out[i].name) != KPNP_OK) {
			return KPNP_E_INVALID;
		}
		out[i].bytes = one.bytes;
		out[i].needs_block = one.needs_block != 0u;
	}
	return KPNP_OK;
}

void kpnp_endpump_offers_place(kpnp_endmem_layout *l, const kpnp_endoffers_in *in, kpnp_endoffers *at)
{
	size_t text = in->software != NULL ? strlen(in->software) + 1u : 0u; /* with its zero */
	size_t i;

	at->ext = kpnp_endmem_place(l, in->n, sizeof(kpnp_param_ext), _Alignof(kpnp_param_ext));
	for (i = 0u; i < in->n; i++) {
		text = kpnp_size_add(text, in->ext[i].bytes.n);
	}
	at->bytes = kpnp_endmem_place(l, text, 1u, 1u);
}

kpnp_span kpnp_endpump_offers_copy(void *block, const kpnp_endoffers *at, const kpnp_endoffers_in *in,
	kpnp_param_ext **ext_out)
{
	kpnp_param_ext *e = kpnp_endmem_at(block, at->ext);
	uint8_t *to = kpnp_endmem_at(block, at->bytes);
	size_t len;
	size_t i;

	for (i = 0u; i < in->n; i++) {
		size_t n = in->ext[i].bytes.n;

		e[i] = in->ext[i];
		if (n != 0u) {
			memcpy(to, in->ext[i].bytes.p, n);
		}
		e[i].bytes = kpnp_span_of(n != 0u ? to : NULL, n);
		to += n;
	}
	*ext_out = e;
	if (in->software == NULL || in->software[0] == '\0') {
		return kpnp_span_of(NULL, 0u);
	}
	len = strlen(in->software);
	memcpy(to, in->software, len + 1u);
	return kpnp_span_of(to, len);
}

kpnp_delivery_config kpnp_endpump_delivery_config(kpnp_reg_from side, kpnp_conn_id cid,
	const kpnp_delivery_limits *own, size_t s0, bool local)
{
	kpnp_delivery_config out;

	memset(&out, 0, sizeof out);
	out.side = side;
	out.conn = cid;
	out.own = *own;
	out.send_queue[0] = s0;
	out.send_queue[1] = S1_QUEUE;
	out.direct_queue = DIRECT_QUEUE;
	out.history = HISTORY;
	out.pacing.keepalive = kpnp_dur_of(KEEPALIVE_US);
	out.pacing.idle = kpnp_dur_of(IDLE_US);
	out.pacing.close_gap = kpnp_dur_of(CLOSE_GAP_US);
	out.pacing.ignore_rate = local ? 1u : 0u; /* 4.8: a peer in the same process */
	out.grease = 1u;                          /* 6.3: one reserved type after the HELLO */
	return out;
}

/* The bytes of the level arena a full manifest of cap bytes takes: its table, and the arena's record of each of its
   blocks (FILES_ENTRIES_PER_PAGE and FILES_BLOCKS_FIXED); SIZE_MAX when that passes a size_t. */
static size_t files_budget(uint64_t cap)
{
	size_t entries = (size_t)(cap / KPNP_MANIFEST_ENTRY_MIN);
	size_t blocks = kpnp_size_add(kpnp_size_add(entries, entries / FILES_ENTRIES_PER_PAGE), FILES_BLOCKS_FIXED);

	return kpnp_size_add(kpnp_files_table_need(cap), kpnp_size_mul(blocks, ARENA_RECORD));
}

size_t kpnp_endpump_level_budget(const kpnp_limits *l, size_t classes, size_t room, size_t given)
{
	size_t need;

	if (given != 0u) {
		return given;
	}
	if (l->max_table_bytes > (uint64_t)SIZE_MAX) {
		return SIZE_MAX;
	}
	need = kpnp_size_add((size_t)l->max_table_bytes, files_budget(l->max_manifest));
	need = kpnp_size_add(need, room);
	return kpnp_size_add(need, kpnp_size_mul(classes, KPNP_ENDPUMP_CLASS_COST));
}

size_t kpnp_endpump_values_budget(const kpnp_limits *l)
{
	kpnp_schema_limits lim;

	memset(&lim, 0, sizeof lim);
	lim.max_entities = l->max_entities;
	lim.max_classes = l->max_classes;
	lim.max_tables = l->max_tables;
	lim.max_table_entries = l->max_table_entries;
	lim.max_table_bytes = l->max_table_bytes;
	return kpnp_schema_values_need(&lim, ARENA_RECORD);
}

size_t kpnp_endpump_pool_room(const kpnp_limits *l)
{
	/* what a first SNAP finds: the decoder's fixed part, the reserve the pool leaves at its least
	   (kpnp_session_snap_rx_budget, never allocated) and one chunk, and the arena's record of the three blocks taken:
	   the decoder's struct, its slots and the chunk */
	size_t n = kpnp_size_add(kpnp_snapdec_fixed_need(l->history), (size_t)KPNP_SCHEMA_STAGE);

	n = kpnp_size_add(n, (size_t)KPNP_SNAPDEC_CHUNK);
	return kpnp_size_add(n, kpnp_size_mul(3u, ARENA_RECORD));
}

/* A server's limits leave the entries and tables to the level (a server states max_table_bytes, which bounds what a
   level declares), so its values room is found for the protocol's defaults of what a client holds (4.5: 65536
   entries in 64 tables; a client that states less is refused a level that needs more, 7.6) and the bytes: an entry
   that holds a value holds a byte at least, so the room is for tables that declare no more entries than
   max_table_bytes in all (the array of a table's blocks is sized by the entries it declares); one that declares more
   needs a budget above the floor. */
#define SERVER_ENTRIES 65536u
#define SERVER_TABLES 64u

static size_t server_values_room(const kpnp_limits *l)
{
	kpnp_limits t = *l;

	t.max_table_entries = l->max_table_bytes < SERVER_ENTRIES ? (uint32_t)l->max_table_bytes : SERVER_ENTRIES;
	t.max_tables = t.max_table_entries < SERVER_TABLES ? t.max_table_entries : SERVER_TABLES;
	return kpnp_endpump_values_budget(&t);
}

size_t kpnp_endpump_arena_room(const kpnp_limits *l, kpnp_room_kind kind)
{
	if (kind == KPNP_ROOM_SERVER) {
		return server_values_room(l);
	}
	if (kind == KPNP_ROOM_CLIENT_KEEPING) {
		return kpnp_size_add(kpnp_endpump_values_budget(l), kpnp_endpump_pool_room(l));
	}
	return kpnp_endpump_pool_room(l);
}

size_t kpnp_endpump_conn_fixed(kpnp_reg_from side, const kpnp_delivery_limits *own, const kpnp_params_config *probe)
{
	kpnp_delivery_config d = kpnp_endpump_delivery_config(side, kpnp_conn_id_of(0u), own, 0u, false);
	size_t n;

	n = kpnp_size_add(kpnp_delivery_size(&d), kpnp_session_need(probe));
	return kpnp_size_add(kpnp_size_add(n, kpnp_endpump_conn_extra()), ARENA_SLACK);
}
