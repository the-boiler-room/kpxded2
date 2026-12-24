/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The snapshot encoder (kpnp_snapenc.h): the base, the walk over visible and the base in rising entity order, the
   records of the tick remembered for every client (kpnp_snapenc_memo.c keeps them), and the faults. Parts are
   kpnp_snapenc_parts.c's. */

#include "sm/kpnp_snapenc.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "codec/kpnp_layout.h"
#include "codec/kpnp_record.h"
#include "codec/kpnp_rowpack.h"
#include "sm/kpnp_snapenc_impl.h"
#include "sm/kpnp_snapenc_memo.h"

#define SIZE_CAP ((size_t)1 << 31)
#define ALIGN 8u

/* A removal's record after "step": a head of bit 0 alone (8.2, 6.1). */
static const uint8_t REMOVAL[1] = {0x01u};

/* An encoder's memory after the memo: with entities above 0 the work array (entities x KPNP_SNAPENC_WORK_ENTRY) and
   the staging buffer (KPNP_SNAPENC_STAGE_BYTES) of hold-back with a base; NULL when not taken. */
typedef struct se_mem {
	kpnp_snapenc_note *work;
	uint8_t *stage;
} se_mem;

struct kpnp_snapenc {
	size_t entities; /* the configuration's */
	kpnp_snapenc_memo memo;
	se_mem mem;
	kpnp_level_serial level;
	kpnp_tick tick;
	const kpnp_class *ev_cls; /* the class whose "event" index ev_ix is */
	size_t ev_ix;
	kpnp_wval row_new[KPNP_CLASS_MAX_FIELDS];
	kpnp_wval row_base[KPNP_CLASS_MAX_FIELDS];
	uint8_t scratch[KPNP_SNAPENC_RECORD_MAX];
	kpnp_snapenc_stats st;
};

/* One record as the walk sees it: its bytes after "step" (valid until the next record), the greatest entity field
   value it sends, none when there is nothing to send, and whether it starts from a baseline. */
typedef struct se_rec {
	kpnp_span bytes;
	uint64_t ent_max;
	bool none;
	bool baseline;
} se_rec;

/* The state of one kpnp_snapenc_make. */
typedef struct se_walk {
	kpnp_snapenc *enc;
	kpnp_tickstore *ts;
	const kpnp_snapenc_in *in;
	kpnp_snapenc_out *out;
	kpnp_snapenc_parts parts;
	kpnp_tickstore_snap base; /* valid until kpnp_tickstore_snap_end */
	bool has_base;
	kpnp_tick newest;
	size_t count;               /* the entries the snapshot may add (scan_visible) */
	kpnp_snapenc_note *notes;   /* hold-back with a base: the work array; NULL: the rule with no base */
	size_t noted;
	uint16_t *ages;             /* the client's states (runs and waits), in its block */
	bool unranked;              /* with a base, made by the rule with no base */
	uint64_t bytes_copied;
	uint64_t from_baseline;
	uint64_t events_lost;
	uint64_t staged;
} se_walk;

static size_t round_up(size_t n)
{
	return (n + (ALIGN - 1u)) & ~(size_t)(ALIGN - 1u);
}

size_t kpnp_snapenc_ages_bytes(size_t entities)
{
	size_t n = kpnp_size_mul(entities, sizeof(uint16_t));

	return n != SIZE_MAX ? n : 0u; /* 0 for 0 entities too */
}

/* The work array and the staging buffer of entities entity numbers (at most KPNP_TICKSTORE_ENTITIES_MAX); 0 for
   none. */
static size_t work_bytes(size_t entities)
{
	if (entities == 0u) {
		return 0u;
	}
	return kpnp_size_add(kpnp_size_mul(entities, KPNP_SNAPENC_WORK_ENTRY), KPNP_SNAPENC_STAGE_BYTES);
}

size_t kpnp_snapenc_bytes(const kpnp_snapenc_config *cfg)
{
	size_t n;

	if (cfg == NULL || cfg->slots < KPNP_SNAPENC_SLOTS_MIN || cfg->slots > SIZE_CAP ||
	    (cfg->slots & (cfg->slots - 1u)) != 0u || cfg->pool_bytes > SIZE_CAP ||
	    cfg->entities > KPNP_TICKSTORE_ENTITIES_MAX) {
		return 0u;
	}
	n = kpnp_size_add(round_up(sizeof(kpnp_snapenc)), kpnp_snapenc_memo_slots_bytes(cfg->slots));
	n = kpnp_size_add(kpnp_size_add(n, round_up(cfg->pool_bytes)), work_bytes(cfg->entities));
	return n != SIZE_MAX ? n : 0u;
}

/* The memory after the memo into *m (se_mem): the work array and the staging buffer, each when cfg asks for it.
   KPNP_E_NOMEM when a holds them not. */
static kpnp_result after_memo_alloc(kpnp_arena *a, const kpnp_snapenc_config *cfg, se_mem *m)
{
	void *work = NULL;
	void *stage = NULL;

	if (cfg->entities != 0u &&
	    (kpnp_arena_alloc_array(a, cfg->entities, KPNP_SNAPENC_WORK_ENTRY, ALIGN, &work) != KPNP_OK ||
	     kpnp_arena_alloc(a, KPNP_SNAPENC_STAGE_BYTES, ALIGN, &stage) != KPNP_OK)) {
		return KPNP_E_NOMEM;
	}
	m->work = (kpnp_snapenc_note *)work;
	m->stage = (uint8_t *)stage;
	return KPNP_OK;
}

kpnp_result kpnp_snapenc_create(kpnp_arena *a, const kpnp_snapenc_config *cfg, kpnp_snapenc **out)
{
	kpnp_arena_mark m;
	void *mem = NULL;
	kpnp_snapenc_memo memo;
	se_mem after = {NULL, NULL};
	kpnp_snapenc *enc;

	if (a == NULL || out == NULL || kpnp_snapenc_bytes(cfg) == 0u) {
		return KPNP_E_INVALID;
	}
	m = kpnp_arena_mark_now(a);
	if (kpnp_arena_alloc(a, sizeof *enc, ALIGN, &mem) != KPNP_OK ||
	    kpnp_snapenc_memo_alloc(&memo, a, cfg->slots, cfg->pool_bytes) != KPNP_OK ||
	    after_memo_alloc(a, cfg, &after) != KPNP_OK) {
		(void)kpnp_arena_rewind(a, m);
		return KPNP_E_NOMEM;
	}
	enc = (kpnp_snapenc *)mem;
	enc->memo = memo;
	enc->mem = after;
	enc->entities = cfg->entities;
	enc->ev_ix = KPNP_ROWPACK_NONE;
	*out = enc;
	return KPNP_OK;
}

void kpnp_snapenc_level(kpnp_snapenc *enc)
{
	if (enc != NULL) {
		kpnp_snapenc_memo_forget(&enc->memo);
		enc->memo.have_tick = false;
		enc->ev_cls = NULL; /* a class of the new level may lie where one of the old did */
		enc->ev_ix = KPNP_ROWPACK_NONE;
	}
}

void kpnp_snapenc_stats_get(const kpnp_snapenc *enc, kpnp_snapenc_stats *out)
{
	if (enc != NULL && out != NULL) {
		*out = enc->st;
	}
}

size_t kpnp_snapenc_entities(const kpnp_snapenc *enc)
{
	return enc != NULL ? enc->entities : 0u;
}

/* ---- the records of the tick ---- */

/* The index of "event" in class c (16), worked out once a class. */
static size_t event_index(kpnp_snapenc *enc, const kpnp_class *c)
{
	if (enc->ev_cls != c) {
		enc->ev_cls = c;
		enc->ev_ix = kpnp_rowpack_kept_out(c);
	}
	return enc->ev_ix;
}

/* Whether the head sends field i, an integer of encoding 5 (an entity number). */
static bool sends_entity(const kpnp_lfield *f, const kpnp_bits *head, size_t i)
{
	return kpnp_lfield_is_entity(f) && kpnp_bits_test(head, KPNP_REC_BIT_FIRST_FIELD + i);
}

/* The greatest value of an entity field (7.3, encoding 5) the head sends; 0 when it sends none. */
static uint64_t entity_field_max(const kpnp_class *c, const kpnp_bits *head, const kpnp_wval *row)
{
	uint64_t most = 0u;
	size_t i;

	for (i = 0u; i < c->field_count; i++) {
		const kpnp_lfield *f = &c->fields[i];

		if (sends_entity(f, head, i) && row[i].v > most) {
			most = row[i].v;
		}
	}
	return most;
}

static void fault(se_walk *w, uint32_t what, kpnp_entity e, kpnp_class_id cls)
{
	w->out->fault.what = what;
	w->out->fault.entity = e;
	w->out->fault.cls = cls;
}

/* Writes the record into the scratch: its bytes from *at. A record larger than the scratch is a fault. */
static kpnp_result write_scratch(se_walk *w, const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                                 const kpnp_wval *row, size_t *len)
{
	kpnp_writer t;
	kpnp_result r;

	kpnp_writer_init(&t, kpnp_mspan_of(w->enc->scratch, sizeof w->enc->scratch));
	kpnp_rec_write(&t, rec, cls, start, row);
	r = kpnp_writer_finish(&t, len);
	if (r == KPNP_E_BUFFER) {
		fault(w, KPNP_SNAPENC_FAULT_RECORD, rec->entity, cls->id);
		w->out->fault.bytes = (size_t)KPNP_SNAPENC_RECORD_MAX + 1u;
		w->out->fault.limit = w->in->send.direct_max;
		return KPNP_E_LIMIT;
	}
	return r;
}

/* The row a record that does not start from the base starts from: zero (NULL) or the entity's baseline, fetched
   through start_of (counted in baseline_rows). KPNP_EMPTY when the entity has no baseline of class cls: no
   baseline, one of another class, or any other answer of start_of. */
static kpnp_result fresh_row(se_walk *w, const kpnp_snapenc_memo_key *k, const kpnp_class *cls, const kpnp_wval **start)
{
	const kpnp_rec_ctx *ctx = w->in->ctx;
	kpnp_class_id got = {0u};

	*start = NULL;
	if (k->start != KPNP_START_BASELINE) {
		return KPNP_OK;
	}
	if (ctx->start_of == NULL) {
		return KPNP_EMPTY;
	}
	w->enc->st.baseline_rows++;
	if (ctx->start_of(ctx->user, KPNP_START_BASELINE, kpnp_entity_of(k->e), cls->id, &got, start) != KPNP_OK ||
	    *start == NULL || got.v != cls->id.v) {
		*start = NULL;
		return KPNP_EMPTY;
	}
	return KPNP_OK;
}

/* The start of the record and its head before the fields: from the base's row b, or fresh (head bit 1). */
static kpnp_result record_start(se_walk *w, const kpnp_snapenc_memo_key *k, const kpnp_class *cls, kpnp_record *rec,
                                const kpnp_wval **start)
{
	kpnp_tickstore_ref b = {k->b};
	kpnp_tickstore_row rb;

	if (k->start != KPNP_START_BASE) {
		kpnp_bits_set(&rec->head, KPNP_REC_BIT_REF);
		rec->ref = (uint64_t)cls->id.v * 2u + (k->start == KPNP_START_BASELINE ? 1u : 0u);
		return fresh_row(w, k, cls, start);
	}
	if (kpnp_tickstore_row_get(w->ts, b, &rb) != KPNP_OK ||
	    kpnp_rowpack_unpack(cls, rb.packed, w->enc->row_base) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	w->enc->st.rows_unpacked++;
	*start = w->enc->row_base;
	return KPNP_OK;
}

/* Computes the record of k for entity rows b (the base's) and n (the newest tick's) of class cls. */
static kpnp_result encode(se_walk *w, const kpnp_snapenc_memo_key *k, const kpnp_class *cls, se_rec *out)
{
	kpnp_snapenc *enc = w->enc;
	kpnp_tickstore_ref n = {k->n};
	kpnp_tickstore_row rn;
	kpnp_record rec;
	const kpnp_wval *start = NULL;
	kpnp_bits found;
	size_t len = 0u;
	kpnp_result r;

	if (kpnp_tickstore_row_get(w->ts, n, &rn) != KPNP_OK || kpnp_rowpack_unpack(cls, rn.packed, enc->row_new) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	enc->st.rows_unpacked++;
	if (k->ev != 0u) {
		enc->row_new[event_index(enc, cls)].v = k->ev;
	}
	memset(&found, 0, sizeof found);
	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_ENTITY;
	rec.step = 1u; /* one byte: the record's own bytes follow it */
	rec.entity = kpnp_entity_of(k->e);
	rec.class_id = cls->id;
	r = record_start(w, k, cls, &rec, &start);
	if (r == KPNP_OK) {
		r = kpnp_record_diff(&rec, cls, start, enc->row_new, &found);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (k->start == KPNP_START_BASE && kpnp_bits_highest(&found) == 0u) {
		out->none = true;
		return KPNP_OK;
	}
	if (k->start != KPNP_START_BASE) {
		kpnp_bits_set(&found, KPNP_REC_BIT_REF);
	}
	rec.head = found;
	out->ent_max = entity_field_max(cls, &found, enc->row_new);
	r = write_scratch(w, &rec, cls, start, enc->row_new, &len);
	if (r == KPNP_OK) {
		enc->st.records_encoded++;
		out->bytes = kpnp_span_of(enc->scratch + 1u, len - 1u);
	}
	return r;
}

/* The record of k: remembered, else computed (and remembered). Rows of the base that the store holds as the same
   bytes give none without a decode. A record from a baseline the entity does not have (fresh_row, KPNP_EMPTY)
   gives none, and is remembered as an empty record, which a later lookup of k gives as none too. */
static kpnp_result entity_record(se_walk *w, const kpnp_snapenc_memo_key *k, const kpnp_class *cls, se_rec *out)
{
	kpnp_tickstore_ref b = {k->b};
	kpnp_tickstore_ref n = {k->n};
	kpnp_snapenc *enc = w->enc;
	kpnp_snapenc_memo_slot *s = kpnp_snapenc_memo_find(&enc->memo, k);
	kpnp_result r = KPNP_OK;

	memset(out, 0, sizeof *out);
	if (kpnp_snapenc_memo_hit(&enc->memo, s, &out->bytes, &out->ent_max)) {
		enc->st.records_remembered++;
		out->none = out->bytes.n == 0u;
		return KPNP_OK;
	}
	if (k->start == KPNP_START_BASE && k->ev == 0u && kpnp_tickstore_same(w->ts, b, n)) {
		out->none = true;
	} else {
		r = encode(w, k, cls, out);
	}
	if (r == KPNP_EMPTY) {
		out->none = true;
		r = KPNP_OK;
	}
	if (r == KPNP_OK && !kpnp_snapenc_memo_put(&enc->memo, s, k, out->bytes, out->ent_max)) {
		enc->st.not_remembered++;
	}
	return r;
}

/* The record of k, whose start the baseline policy gave (kpnp_snapenc_fresh_start; 8.5). With KPNP_START_BASELINE:
   with no baseline of the entity's class the record starts from zero; else both records are computed, each
   remembered under its own key, and the baseline's is used only when it is shorter (a tie goes to zero), computed
   again when the zero record overwrote it in the scratch. k->start is the start used. Any other start is
   entity_record's. */
static kpnp_result fresh_record(se_walk *w, kpnp_snapenc_memo_key *k, const kpnp_class *cls, se_rec *out)
{
	const uint8_t *scratch = w->enc->scratch + 1u;
	kpnp_snapenc_memo_key zk = *k;
	se_rec zero;
	kpnp_result r;

	zk.start = KPNP_START_ZERO;
	memset(&zero, 0, sizeof zero);
	if (k->start != KPNP_START_BASELINE) {
		return entity_record(w, k, cls, out);
	}
	r = entity_record(w, k, cls, out);
	if (r == KPNP_OK && out->none) {
		*k = zk; /* no baseline of the class: from zero (not a fault) */
		return entity_record(w, k, cls, out);
	}
	r = r == KPNP_OK ? entity_record(w, &zk, cls, &zero) : r;
	if (r != KPNP_OK) {
		return r;
	}
	if (zero.bytes.n <= out->bytes.n) {
		*k = zk;
		*out = zero;
		return KPNP_OK;
	}
	if (out->bytes.p == scratch && zero.bytes.p == scratch) {
		r = entity_record(w, k, cls, out); /* the baseline's bytes were overwritten */
	}
	out->baseline = r == KPNP_OK;
	return r;
}

/* ---- the walk ---- */

static bool class_acked(const kpnp_snapenc_in *in, kpnp_class_id id)
{
	uint32_t d;

	if (in->decl_of == NULL) {
		return true;
	}
	if (id.v >= in->decl_count) {
		return false;
	}
	d = in->decl_of[id.v];
	return d != 0u && d <= in->decl_acked;
}

/* 16: the "event" entity e carries: its newest, when given after the tick of the client's snapshot before (the
   first snapshot of the level: at the newest tick); 0 for none. */
static uint64_t due_event(se_walk *w, kpnp_entity e, const kpnp_class *cls)
{
	uint64_t v = 0u;
	kpnp_tick t;
	bool due;

	if (event_index(w->enc, cls) == KPNP_ROWPACK_NONE || kpnp_tickstore_event(w->ts, e, &v, &t) != KPNP_OK) {
		return 0u;
	}
	due = w->in->has_last ? t.v > w->in->last_tick.v : t.v == w->newest.v;
	return due ? v : 0u;
}

/* The base's entry k of the walk (entries[0] is the player), or none past the end. */
static bool base_entry(const se_walk *w, size_t k, kpnp_tickstore_entry *out)
{
	if (!w->has_base || k >= w->base.count) {
		return false;
	}
	*out = w->base.entries[k];
	return true;
}

/* A record left out (8.4): the client keeps what the base holds. */
static kpnp_result hold(se_walk *w, kpnp_entity e, kpnp_tickstore_ref b)
{
	w->out->held++;
	return b.h != 0u ? kpnp_tickstore_snap_add(w->ts, e, b) : KPNP_OK;
}

/* Places a record; the snapshot then holds row n for e (none for a removal), or, when it is left out, what the base
   holds. */
static kpnp_result place(se_walk *w, kpnp_entity e, const se_rec *rec, kpnp_tickstore_ref b, kpnp_tickstore_ref n)
{
	size_t copied = 0u;

	if (!kpnp_snapenc_parts_put(&w->parts, e, rec->bytes, &copied)) {
		return hold(w, e, b);
	}
	w->out->records++;
	w->bytes_copied += copied;
	w->from_baseline += rec->baseline ? 1u : 0u;
	return n.h == 0u ? KPNP_OK : kpnp_tickstore_snap_add(w->ts, e, n);
}

/* The faults of a record before it is placed (7.6, 8.4). */
static kpnp_result record_faults(se_walk *w, kpnp_entity e, const kpnp_class *cls, const se_rec *rec)
{
	size_t alone = kpnp_snapenc_parts_alone(&w->parts, e, rec->bytes.n);

	if (rec->ent_max >= w->in->ctx->max_entities) {
		fault(w, KPNP_SNAPENC_FAULT_FIELD, e, cls->id);
		w->out->fault.value = rec->ent_max;
		w->out->fault.limit = (size_t)w->in->ctx->max_entities;
		return KPNP_E_LIMIT;
	}
	if (alone > w->in->send.direct_max) {
		fault(w, KPNP_SNAPENC_FAULT_RECORD, e, cls->id);
		w->out->fault.bytes = alone;
		w->out->fault.limit = w->in->send.direct_max;
		return KPNP_E_LIMIT;
	}
	return KPNP_OK;
}

/* An entity the newest tick holds as row n of class cls, the base holding row b of it or not. */
static kpnp_result shown(se_walk *w, kpnp_entity e, const kpnp_class *cls, kpnp_tickstore_ref b,
                         kpnp_tickstore_ref n)
{
	kpnp_snapenc_memo_key k = {e.v, 0u, n.h, 0u, due_event(w, e, cls)};
	kpnp_tickstore_row rb;
	se_rec rec;
	kpnp_result r;

	if (b.h != 0u && kpnp_tickstore_row_get(w->ts, b, &rb) == KPNP_OK && rb.cls.v == cls->id.v) {
		if (k.ev == 0u && kpnp_tickstore_ref_eq(b, n)) {
			return kpnp_tickstore_snap_add(w->ts, e, n);
		}
		k.b = b.h;
		k.start = KPNP_START_BASE;
	} else {
		k.start = kpnp_snapenc_fresh_start(w->in, e);
	}
	if (w->parts.full) {
		/* nothing more is sent: no record is computed or judged (a fault closes only for what would be sent) */
		bool same = k.start == KPNP_START_BASE && k.ev == 0u && kpnp_tickstore_same(w->ts, b, n);

		return same ? kpnp_tickstore_snap_add(w->ts, e, n) : hold(w, e, b);
	}
	r = fresh_record(w, &k, cls, &rec);
	if (r != KPNP_OK) {
		return r;
	}
	if (rec.none) {
		return kpnp_tickstore_snap_add(w->ts, e, n);
	}
	r = record_faults(w, e, cls, &rec);
	if (r == KPNP_OK) {
		size_t before = w->out->records;

		r = place(w, e, &rec, b, n);
		if (k.ev != 0u && w->out->records != before) {
			w->out->events++;
		}
	}
	return r;
}

/* An entity the snapshot does not show that the base holds as row b: removed, or held as the base has it. */
static kpnp_result removed(se_walk *w, kpnp_entity e, kpnp_tickstore_ref b)
{
	se_rec rec;

	memset(&rec, 0, sizeof rec);
	rec.bytes = kpnp_span_of(REMOVAL, sizeof REMOVAL);
	return place(w, e, &rec, b, (kpnp_tickstore_ref){0u});
}

/* Notes entity e for hold-back with a base: nothing to send (row n kept), held (cls NULL with a row n: its class
   not acknowledged), or a candidate with its rank key (a removal when n is none). No record is encoded: rows the
   store holds as other bytes have one (canonical packing). An entity past the work array ends the notes. */
static kpnp_result note_entity(se_walk *w, kpnp_entity e, const kpnp_class *cls, kpnp_tickstore_ref b,
                               kpnp_tickstore_ref n)
{
	kpnp_snapenc_note *t = &w->notes[w->noted];
	kpnp_tickstore_row rb;
	uint64_t ev = 0u;

	if (e.v >= w->enc->entities) {
		w->unranked = true;
		return KPNP_E_RANGE;
	}
	memset(t, 0, sizeof *t);
	t->e = e;
	t->b = b;
	t->n = n;
	t->what = cls == NULL && n.h != 0u ? KPNP_SNAPENC_NOTE_HELD : KPNP_SNAPENC_NOTE_CAND;
	if (cls != NULL) {
		ev = due_event(w, e, cls);
		if (b.h != 0u && kpnp_tickstore_row_get(w->ts, b, &rb) == KPNP_OK && rb.cls.v == cls->id.v) {
			t->start = KPNP_START_BASE;
			t->what = ev == 0u && kpnp_tickstore_same(w->ts, b, n) ? KPNP_SNAPENC_NOTE_SAME : t->what;
		} else {
			t->start = (uint8_t)kpnp_snapenc_fresh_start(w->in, e);
		}
	}
	t->key = kpnp_snapenc_key(ev != 0u, w->ages[e.v], w->in->number.v - w->base.num.v, e);
	w->noted++;
	return KPNP_OK;
}

/* Entity e of the walk: in visible or not, held by the base as row b or not; noted instead with notes. */
static kpnp_result one_entity(se_walk *w, kpnp_entity e, bool in_visible, kpnp_tickstore_ref b)
{
	kpnp_tickstore_ref n;
	kpnp_tickstore_row rn;
	const kpnp_class *cls;
	const kpnp_rec_ctx *ctx = w->in->ctx;

	if (!in_visible || kpnp_tickstore_row_of(w->ts, e, &n) != KPNP_OK) {
		n.h = 0u;
		return b.h == 0u ? KPNP_OK : (w->notes != NULL ? note_entity(w, e, NULL, b, n) : removed(w, e, b));
	}
	if (kpnp_tickstore_row_get(w->ts, n, &rn) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	cls = ctx->class_of(ctx->user, rn.cls);
	if (cls == NULL || cls->kind != KPNP_KIND_ENTITY || !class_acked(w->in, rn.cls)) {
		return w->notes != NULL ? note_entity(w, e, NULL, b, n) : hold(w, e, b);
	}
	return w->notes != NULL ? note_entity(w, e, cls, b, n) : shown(w, e, cls, b, n);
}

/* Every entity of visible and of the base, in rising order. */
static kpnp_result walk(se_walk *w)
{
	const kpnp_snapenc_in *in = w->in;
	size_t i = 0u;
	size_t k = 1u;
	kpnp_result r = KPNP_OK;

	while (r == KPNP_OK) {
		kpnp_tickstore_entry be = {{0u}, {0u}};
		bool have_b = base_entry(w, k, &be);
		uint32_t ev = i < in->visible_count ? in->visible[i].v : UINT32_MAX;
		uint32_t eb = have_b ? be.e.v : UINT32_MAX;
		uint32_t e = ev < eb ? ev : eb;

		if (e == UINT32_MAX) {
			break;
		}
		r = one_entity(w, kpnp_entity_of(e), ev == e, eb == e ? be.ref : (kpnp_tickstore_ref){0u});
		i += ev == e ? 1u : 0u;
		k += eb == e ? 1u : 0u;
	}
	return r;
}

/* ---- hold-back with a base ---- */

/* kpnp_snapenc_stage_fn: candidate t's record, fresh_record's or a removal, judged as every record is
   (record_faults), into room. */
static kpnp_result stage_record(void *user, kpnp_snapenc_note *t, kpnp_mspan room, size_t *len)
{
	se_walk *w = (se_walk *)user;
	kpnp_snapenc_memo_key k = {t->e.v, t->start == KPNP_START_BASE ? t->b.h : 0u, t->n.h, t->start, 0u};
	const kpnp_class *cls = NULL;
	kpnp_tickstore_row rn;
	se_rec rec;
	kpnp_result r;

	memset(&rec, 0, sizeof rec);
	rec.bytes = kpnp_span_of(REMOVAL, sizeof REMOVAL);
	if (t->n.h != 0u && kpnp_tickstore_row_get(w->ts, t->n, &rn) == KPNP_OK) {
		cls = w->in->ctx->class_of(w->in->ctx->user, rn.cls);
	}
	r = cls != NULL || t->n.h == 0u ? KPNP_OK : KPNP_E_INVALID;
	if (cls != NULL) {
		k.ev = (t->key & KPNP_SNAPENC_KEY_EVENT) != 0u ? due_event(w, t->e, cls) : 0u;
		r = fresh_record(w, &k, cls, &rec);
		r = r == KPNP_OK && !rec.none ? record_faults(w, t->e, cls, &rec) : r;
		t->start = (uint8_t)k.start;
		t->what = rec.none ? (uint8_t)KPNP_SNAPENC_NOTE_SAME : t->what;
	}
	if (r != KPNP_OK || rec.none) {
		return r;
	}
	if (rec.bytes.n > room.n) {
		return KPNP_E_BUFFER;
	}
	memcpy(room.p, rec.bytes.p, rec.bytes.n); /* NOLINT: room holds rec.bytes.n bytes, checked above */
	*len = rec.bytes.n;
	return KPNP_OK;
}

/* Note t placed: its staged record when it was taken and its part has room (place), else held as the base has it
   (a held record loses its "event", 16). */
static kpnp_result place_note(se_walk *w, kpnp_snapenc_note *t)
{
	bool due = (t->key & KPNP_SNAPENC_KEY_EVENT) != 0u;
	size_t before = w->out->records;
	se_rec rec;
	kpnp_result r;

	if (t->what == KPNP_SNAPENC_NOTE_SAME) {
		return kpnp_tickstore_snap_add(w->ts, t->e, t->n);
	}
	if (t->what != KPNP_SNAPENC_NOTE_TAKEN) {
		w->events_lost += due && t->what == KPNP_SNAPENC_NOTE_CAND ? 1u : 0u;
		return hold(w, t->e, t->b);
	}
	memset(&rec, 0, sizeof rec);
	rec.bytes = kpnp_span_of(w->enc->mem.stage + t->at, t->len);
	rec.baseline = t->start == KPNP_START_BASELINE;
	r = place(w, t->e, &rec, t->b, t->n);
	t->what = w->out->records != before ? t->what : (uint8_t)KPNP_SNAPENC_NOTE_CAND; /* held: it ages */
	w->out->events += due && t->what == KPNP_SNAPENC_NOTE_TAKEN ? 1u : 0u;
	w->events_lost += due && t->what == KPNP_SNAPENC_NOTE_CAND ? 1u : 0u;
	return r;
}

/* Hold-back with a base (8.4), every entity noted: the candidates selected within the parts' budget, each record
   encoded once into the staging buffer (kpnp_snapenc_select), then everything placed in rising order. */
static kpnp_result ranked(se_walk *w)
{
	kpnp_snapenc_sel s;
	size_t i;
	kpnp_result r;

	memset(&s, 0, sizeof s);
	s.notes = w->notes;
	s.count = w->noted;
	s.stage = kpnp_mspan_of(w->enc->mem.stage, KPNP_SNAPENC_STAGE_BYTES);
	s.budget = kpnp_snapenc_parts_budget(&w->parts);
	s.cap = w->parts.cap;
	s.stage_fn = stage_record;
	s.user = w;
	r = kpnp_snapenc_select(&s);
	w->staged = s.staged;
	for (i = 0u; i < w->noted && r == KPNP_OK; i++) {
		r = place_note(w, &w->notes[i]);
	}
	return r;
}

/* Whether hold-back with a base can rank, else the rule with no base (unranked): a work entry for each entity
   number the walk may meet and the states in the client's block. */
static bool notes_ready(se_walk *w)
{
	size_t entities = w->enc->entities;
	void *ages = kpnp_tickstore_client_block(w->ts, w->in->client);

	if (entities == 0u || w->count > entities || ages == NULL ||
	    kpnp_tickstore_client_block_bytes(w->ts) < kpnp_snapenc_ages_bytes(entities)) {
		w->unranked = true;
		return false;
	}
	w->notes = w->enc->mem.work;
	w->ages = (uint16_t *)ages;
	return true;
}

/* ---- one snapshot ---- */

/* The members of in that kpnp_snapenc_make reads before anything else. */
static bool in_present(const kpnp_snapenc_in *in)
{
	return in->ctx != NULL && in->ctx->class_of != NULL && in->player.cls != NULL && in->player.row != NULL &&
	       (in->visible != NULL || in->visible_count == 0u) && kpnp_span_valid(in->vis) && in->out.p != NULL &&
	       (in->decl_of != NULL || in->decl_count == 0u) && (in->baseline_decl != NULL || in->baseline_count == 0u) &&
	       (in->baseline_most != NULL || in->baseline_most_count == 0u);
}

static kpnp_result check_in(const kpnp_snapenc_in *in, const kpnp_snapenc_out *out)
{
	if (in == NULL || out == NULL || !in_present(in)) {
		return KPNP_E_INVALID;
	}
	if (in->number.v == 0u || in->max_parts == 0u || in->max_parts > KPNP_MAX_PARTS_MAX || in->send.direct_max == 0u) {
		return KPNP_E_INVALID;
	}
	return in->player.cls->kind == KPNP_KIND_PLAYER ? KPNP_OK : KPNP_E_INVALID;
}

/* The client's base, if it may be one (8.3): acknowledged, at most "history" below this snapshot, still kept. */
static bool base_of(const se_walk *w, kpnp_tickstore_snap *out)
{
	const kpnp_snapenc_in *in = w->in;

	return in->acked.v != 0u && in->acked.v < in->number.v && in->number.v - in->acked.v <= in->history &&
	       kpnp_tickstore_get(w->ts, in->client, in->acked, out) == KPNP_OK;
}

/* Visible against the client's limit and in rising order (7.6, 8.2), and the entries the snapshot may add: every
   entity of visible the newest tick holds and every entity the base holds, each once. */
static kpnp_result scan_visible(se_walk *w, size_t *count)
{
	const kpnp_snapenc_in *in = w->in;
	kpnp_tickstore_snap peek = {{0u}, {0u}, NULL, 0u};
	size_t k = 1u;
	size_t i;

	if (!base_of(w, &peek)) {
		peek.count = 0u; /* no base: nothing of it to count */
	}
	*count = 0u;
	for (i = 0u; i < in->visible_count; i++) {
		kpnp_entity e = in->visible[i];
		kpnp_tickstore_ref n;
		bool in_base;

		if (e.v >= in->ctx->max_entities) {
			fault(w, KPNP_SNAPENC_FAULT_ENTITY, e, kpnp_class_id_of(0u));
			w->out->fault.limit = (size_t)in->ctx->max_entities;
			return KPNP_E_LIMIT;
		}
		if (e.v == 0u || (i > 0u && e.v <= in->visible[i - 1u].v)) {
			return KPNP_E_INVALID;
		}
		for (; k < peek.count && peek.entries[k].e.v < e.v; k++) {
			(*count)++;
		}
		in_base = k < peek.count && peek.entries[k].e.v == e.v;
		*count += in_base || kpnp_tickstore_row_of(w->ts, e, &n) == KPNP_OK ? 1u : 0u;
		k += in_base ? 1u : 0u;
	}
	*count += k < peek.count ? peek.count - k : 0u;
	return KPNP_OK;
}

/* 8.2: the player record, never held back: from the base's player row when it is of the same class, else fresh. */
static kpnp_result player_record(se_walk *w, kpnp_span *bytes)
{
	const kpnp_snapenc_in *in = w->in;
	const kpnp_class *cls = in->player.cls;
	kpnp_tickstore_ref now = kpnp_tickstore_snap_player(w->ts);
	const kpnp_wval *start = NULL;
	kpnp_tickstore_row rb;
	kpnp_record rec;
	size_t len = 0u;
	uint64_t most;
	kpnp_result r = KPNP_OK;

	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_PLAYER;
	rec.class_id = cls->id;
	if (w->has_base && w->base.count > 0u && kpnp_tickstore_row_get(w->ts, w->base.entries[0].ref, &rb) == KPNP_OK &&
	    rb.cls.v == cls->id.v) {
		start = in->player.row; /* the same rows: no field is sent */
		if (!kpnp_tickstore_same(w->ts, now, w->base.entries[0].ref)) {
			r = kpnp_rowpack_unpack(cls, rb.packed, w->enc->row_base);
			w->enc->st.player_rows_unpacked++;
			start = w->enc->row_base;
			r = r == KPNP_OK ? kpnp_record_diff(&rec, cls, start, in->player.row, &rec.head) : r;
		}
	} else {
		kpnp_bits_set(&rec.head, KPNP_REC_BIT_REF);
		rec.ref = (uint64_t)cls->id.v * 2u;
		r = kpnp_record_diff(&rec, cls, NULL, in->player.row, &rec.head);
		kpnp_bits_set(&rec.head, KPNP_REC_BIT_REF);
	}
	if (r != KPNP_OK) {
		return r;
	}
	most = entity_field_max(cls, &rec.head, in->player.row);
	if (most >= in->ctx->max_entities) {
		fault(w, KPNP_SNAPENC_FAULT_FIELD, kpnp_entity_of(0u), cls->id);
		w->out->fault.value = most;
		w->out->fault.limit = (size_t)in->ctx->max_entities;
		return KPNP_E_LIMIT;
	}
	r = write_scratch(w, &rec, cls, start, in->player.row, &len);
	*bytes = kpnp_span_of(w->enc->scratch, len);
	return r;
}

/* Part 0 with the player record and "vis"; the parts' limits. */
static kpnp_result open_parts(se_walk *w)
{
	const kpnp_snapenc_in *in = w->in;
	kpnp_snapenc_parts *p = &w->parts;
	kpnp_span player;
	size_t need = 0u;
	kpnp_result r = player_record(w, &player);

	if (r != KPNP_OK) {
		return r;
	}
	memset(p, 0, sizeof *p);
	p->head.size = (uint32_t)sizeof p->head;
	p->head.level = in->level;
	p->head.number = in->number;
	p->head.base_back = kpnp_snap_num_of(w->has_base ? in->number.v - in->acked.v : 0u);
	p->head.tick = w->newest;
	p->head.input = in->input;
	p->send = in->send;
	p->out = in->out;
	p->cap = kpnp_snapenc_parts_cap(in, w->has_base);
	p->part_end = w->out->part_end;
	r = kpnp_snapenc_parts_open(p, player, in->vis, &need);
	if (r == KPNP_E_LIMIT) {
		fault(w, KPNP_SNAPENC_FAULT_RECORD, kpnp_entity_of(0u), in->player.cls->id);
		w->out->fault.bytes = need;
		w->out->fault.limit = in->send.direct_max;
	}
	return r;
}

/* Between snap_begin and snap_end: the base, part 0 and the walk. With a base the walk notes and ranked places,
   unless the notes cannot be had (notes_ready, or an entity past them): then the rule with no base. */
static kpnp_result build(se_walk *w)
{
	kpnp_result r;

	w->has_base = base_of(w, &w->base);
	r = open_parts(w);
	if (r == KPNP_OK && w->has_base && notes_ready(w)) {
		r = walk(w);
		if (!w->unranked) {
			return r == KPNP_OK ? ranked(w) : r;
		}
		w->notes = NULL;
		r = KPNP_OK;
	}
	return r == KPNP_OK ? walk(w) : r;
}

/* The counts of a snapshot kept (kpnp_snapenc_stats), and when it was ranked, the client's ages. */
static void count_kept(kpnp_snapenc *enc, const kpnp_snapenc_out *out, const se_walk *w)
{
	if (w->notes != NULL) {
		kpnp_snapenc_ages_write(w->ages, enc->entities, w->notes, w->noted);
	}
	enc->st.snapshots++; /* counted for a snapshot kept, not for one that faults */
	enc->st.parts += out->parts;
	enc->st.records_written += out->records;
	enc->st.held += out->held;
	enc->st.events += out->events;
	enc->st.bytes_copied += w->bytes_copied;
	enc->st.from_baseline += w->from_baseline;
	enc->st.events_lost += w->events_lost;
	enc->st.unranked += w->unranked ? 1u : 0u;
	enc->st.records_staged += w->staged;
}

kpnp_result kpnp_snapenc_make(kpnp_snapenc *enc, kpnp_tickstore *ts, const kpnp_snapenc_in *in, kpnp_snapenc_out *out)
{
	se_walk w;
	kpnp_result r = check_in(in, out);

	if (enc == NULL || ts == NULL || r != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	memset(out, 0, sizeof *out);
	memset(&w, 0, sizeof w);
	w.enc = enc;
	w.ts = ts;
	w.in = in;
	w.out = out;
	if (kpnp_tickstore_newest(ts, &w.newest) != KPNP_OK || !class_acked(in, in->player.cls->id)) {
		return KPNP_E_STATE;
	}
	if (!enc->memo.have_tick || enc->level.v != in->level.v) {
		kpnp_snapenc_level(enc); /* a level the encoder was not told of: nothing of the one before is used */
	}
	if (!enc->memo.have_tick || enc->tick.v != w.newest.v) {
		kpnp_snapenc_memo_forget(&enc->memo);
		enc->memo.have_tick = true;
		enc->level = in->level;
		enc->tick = w.newest;
	}
	r = scan_visible(&w, &w.count);
	if (r == KPNP_OK) {
		r = kpnp_tickstore_snap_begin(ts, in->client, in->number, in->player, w.count);
	}
	if (r != KPNP_OK) {
		return r;
	}
	r = build(&w);
	(void)kpnp_tickstore_snap_end(ts, r == KPNP_OK);
	if (r != KPNP_OK) {
		return r;
	}
	out->parts = kpnp_snapenc_parts_close(&w.parts);
	out->base = kpnp_snap_num_of(w.has_base ? in->acked.v : 0u);
	out->tick = w.newest;
	count_kept(enc, out, &w);
	return KPNP_OK;
}
