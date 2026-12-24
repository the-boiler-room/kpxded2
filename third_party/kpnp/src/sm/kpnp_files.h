/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Files (12): the manifest of a level, what a client does with each of its entries, and the one transfer a
   connection has on each side. Level 2: memory only from the arena a call is given, no clock, no function pointer;
   numbers and room arrive as arguments.

   The table (12.1). The entries of one level, numbered from zero in the order taken: a client takes them from
   MANIFEST bodies, a server from the game. Two entries whose paths are equal when ASCII letter case is ignored are
   refused, at a cost of O(log n) comparisons an entry whatever the paths; only the flag bits 12.1 defines are kept.
   The table lives in the arena it was created in, which every call that may take memory is given again, and goes
   with it (7.1: a level's arena is reset at the next level). A NULL table is a level with no manifest: it has no
   entries.

   Entries on a client (12.2-12.5). Each is offered once, in order, and answered once: held, skipped, or queued.
   Queued entries are fetched one at a time, in the order they were queued. An entry that cannot be had is FAILED,
   with its cause.

   Transfers (12.3-12.5). kpnp_files_fetch (client) and kpnp_files_send (server) are a connection's one transfer, of
   constant size, in the caller's state; neither keeps a pointer. FILEREQ and FILEDATA bodies are read and written
   here. A body that does not read (cut short, a malformed varint, data over KPNP_FILEDATA_MAX) is KPNP_E_PROTOCOL
   whatever its serial; only a body that reads is judged by its serial and then by the rest. A KPNP_E_PROTOCOL from
   a call that reads a peer's body is a protocol error of that message (5.6: reason 1); the caller names the
   diagnostic. A call that refuses changes nothing. */

#ifndef KPNP_FILES_H
#define KPNP_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/kpnp_sha256.h"
#include "kpnp/arena.h"
#include "kpnp/codec/decl.h"
#include "kpnp/types.h"

/* 12.3: the most bytes a FILEREQ body takes: three varints. */
#define KPNP_FILES_REQ_MAX 30u
/* 12.3: the most bytes a FILEDATA body takes before its data: three varints and the status. */
#define KPNP_FILES_DATA_HEAD_MAX 31u

/* ---- the table ---- */

typedef struct kpnp_files_table kpnp_files_table;
struct kpnp_files_page;

/* A point to go back to (kpnp_files_table_mark). Its members are this component's. */
typedef struct kpnp_files_mark {
	kpnp_arena_mark arena;
	uint64_t tally;
	size_t count;
	struct kpnp_files_page **dir;
} kpnp_files_mark;

/* 12.1: the most bytes a table of cap takes from its arena over its life (creation, every take or add, alignment
   included), for any entries within cap: bytes handed out, not chunk bytes. SIZE_MAX when that passes a size_t, and
   for a cap of 0 or above KPNP_CLIENT_LIMIT_MAX. */
size_t kpnp_files_table_need(uint64_t cap);

/* 12.1: an empty table in a, whose entries may total cap bytes (a max_manifest, 1 to KPNP_CLIENT_LIMIT_MAX; else
   KPNP_E_INVALID): on a client the bytes of MANIFEST bodies, on a server the bytes the entries take in them.
   KPNP_E_NOMEM: nothing taken, *out NULL. */
kpnp_result kpnp_files_table_create(kpnp_arena *a, uint64_t cap, kpnp_files_table **out);

/* 12.1, client: every entry of a MANIFEST body, numbered on from the entries before. KPNP_E_PROTOCOL: the body is
   malformed or cut short (a path over 127 bytes included), the level's bodies would pass cap (REQ-MANIFEST-008), or
   an entry's path equals another's when ASCII letter case is ignored, in this body or an earlier one
   (REQ-MANIFEST-009). KPNP_E_NOMEM: a holds no more. On any refusal the table is as it was. Flag bits other than
   KPNP_MANIFEST_NEEDED and KPNP_MANIFEST_IN_BAND are dropped (REQ-MANIFEST-001). */
kpnp_result kpnp_files_table_take(kpnp_files_table *t, kpnp_arena *a, kpnp_span body);

/* 12.1, server: one entry the game gives, numbered after the last. KPNP_E_INVALID: flag bits other than the two of
   12.1, or a path equal to another entry's when ASCII letter case is ignored (12.1: a server must not send two).
   KPNP_E_LIMIT: the entries would take more than cap bytes in MANIFEST bodies, or the table holds 2^32 - 1 entries.
   KPNP_E_NOMEM: a holds no more. On any refusal the entries are as they were; an add that fails with KPNP_E_NOMEM
   may still hold a page of entries it took first, until the level's arena is reset: take a mark before the add
   (kpnp_files_table_mark) and rewind to it to give the page back. */
kpnp_result kpnp_files_table_add(kpnp_files_table *t, kpnp_arena *a, const kpnp_manifest_item *item);

/* The table's present point, and a's. */
kpnp_files_mark kpnp_files_table_mark(const kpnp_files_table *t, const kpnp_arena *a);

/* Back to m: the entries taken or added since are gone (count, tally and the order of paths as they were at m), and
   a is rewound to m's point; the result is a's (kpnp_arena_rewind). When a refuses the mark the table is still back
   at m, and only the bytes taken since stay held until the level's arena is reset. KPNP_E_INVALID, nothing changed:
   m is not a point of this table (its count is above the present count). */
kpnp_result kpnp_files_table_rewind(kpnp_files_table *t, kpnp_arena *a, const kpnp_files_mark *m);

/* The entries of the level; 0 for a NULL table. */
size_t kpnp_files_table_count(const kpnp_files_table *t);

/* 12.1: entry e as the MANIFEST carries it (flags: the bits kept). KPNP_E_INVALID: e is not below the count. */
kpnp_result kpnp_files_table_item(const kpnp_files_table *t, kpnp_entry_ix e, kpnp_manifest_item *out);

/* ---- entries on a client ---- */

/* 12.2-12.5: what the client did with an entry. */
typedef enum kpnp_files_state {
	KPNP_FILES_LISTED = 0,   /* taken; not offered yet */
	KPNP_FILES_OFFERED = 1,  /* offered; no answer yet */
	KPNP_FILES_HELD = 2,     /* the caller holds content with the entry's size and hash */
	KPNP_FILES_SKIPPED = 3,  /* the caller uses what it would use without KPNP */
	KPNP_FILES_QUEUED = 4,   /* to be fetched after the entries queued before it */
	KPNP_FILES_ACTIVE = 5,   /* being fetched */
	KPNP_FILES_DONE = 6,     /* fetched: length and SHA-256 equal the entry's */
	KPNP_FILES_FAILED = 7    /* cannot be had; kpnp_files_cause_get says why */
} kpnp_files_state;

/* Why an entry is FAILED. */
typedef enum kpnp_files_cause {
	KPNP_FILES_CAUSE_NONE = 0,       /* not FAILED */
	KPNP_FILES_CAUSE_NO_SOURCE = 1,  /* no base URL and no KPNP_MANIFEST_IN_BAND (12.3, 12.4) */
	KPNP_FILES_CAUSE_PATH = 2,       /* the path fails kpnp_path_check (12.5) */
	KPNP_FILES_CAUSE_STATUS = 3,     /* the server's FILEDATA had a status other than 0 (12.3) */
	KPNP_FILES_CAUSE_PAST_SIZE = 4,  /* a FILEDATA's data would pass the entry's size (12.3, 12.5) */
	KPNP_FILES_CAUSE_HASH = 5,       /* every byte came, in-band or resumed, and the SHA-256 differs (12.5) */
	KPNP_FILES_CAUSE_SOURCES = 6     /* the last base URL failed and the entry has no KPNP_MANIFEST_IN_BAND (12.4) */
} kpnp_files_cause;

/* 12.2: the first entry not offered yet, now OFFERED; KPNP_EMPTY when every entry has been offered, and for a NULL
   table. */
kpnp_result kpnp_files_offer_next(kpnp_files_table *t, kpnp_entry_ix *e);

/* 12.2, 12.5: the caller holds entry e: HELD; or FAILED (cause PATH) when its path fails kpnp_path_check, since the
   content of such a path is never used whatever its source. KPNP_E_INVALID: a NULL table, or e not below the count;
   KPNP_E_STATE: e is not OFFERED (not offered yet, or answered). */
kpnp_result kpnp_files_have(kpnp_files_table *t, kpnp_entry_ix e);

/* 12.2: the caller does without entry e: SKIPPED. Results as kpnp_files_have. */
kpnp_result kpnp_files_skip(kpnp_files_table *t, kpnp_entry_ix e);

/* 12.2-12.5: the caller wants entry e fetched. from is what it holds of an earlier in-band fetch (0: nothing); urls
   is the base URLs the server gave (0 to 4; 0 when KP_DRAFT_HASHFETCH_1 is not active). QUEUED, or FAILED at once
   with KPNP_OK: cause PATH when its path fails kpnp_path_check, cause NO_SOURCE when urls is 0 and it has no
   KPNP_MANIFEST_IN_BAND. KPNP_E_INVALID: a NULL table, e not below the count, from past the entry's size, or urls
   above 4; KPNP_E_STATE: e is not OFFERED. */
kpnp_result kpnp_files_queue(kpnp_files_table *t, kpnp_entry_ix e, kpnp_file_off from, uint32_t urls);

/* Entry e's state. KPNP_E_INVALID: a NULL table, or e not below the count. */
kpnp_result kpnp_files_state_get(const kpnp_files_table *t, kpnp_entry_ix e, kpnp_files_state *out);

/* Why entry e is FAILED (KPNP_FILES_CAUSE_NONE when it is not). KPNP_E_INVALID: a NULL table, or e not below the
   count. */
kpnp_result kpnp_files_cause_get(const kpnp_files_table *t, kpnp_entry_ix e, kpnp_files_cause *out);

/* 12.2: whether e has KPNP_MANIFEST_NEEDED and is SKIPPED or FAILED: the client then closes with reason 5. False for
   a NULL table and for e not below the count. */
bool kpnp_files_lost_needed(const kpnp_files_table *t, kpnp_entry_ix e);

/* ---- the transfer's pieces ---- */

/* Bytes of an entry's file from an offset (12.3, 12.4): what a FILEDATA carries, what the game gives a server, what
   a client is given. data is the caller's, read during the call only. */
typedef struct kpnp_files_piece {
	kpnp_level_serial serial;
	kpnp_file_off offset;
	kpnp_span data;
	kpnp_entry_ix entry;
} kpnp_files_piece;

/* ---- the client's fetch ---- */

typedef enum kpnp_files_phase {
	KPNP_FILES_IDLE = 0,     /* no fetch */
	KPNP_FILES_HTTP = 1,     /* the caller fetches the whole file from base URL url and gives its bytes from 0 */
	KPNP_FILES_PREFIX = 2,   /* the caller gives the bytes it holds, offsets 0 to from */
	KPNP_FILES_REQUEST = 3,  /* a FILEREQ is due: kpnp_files_fetch_request */
	KPNP_FILES_IN_BAND = 4,  /* FILEDATA is awaited */
	KPNP_FILES_ENDED = 5     /* the entry is DONE or FAILED (kpnp_files_state_get); call kpnp_files_fetch_next */
} kpnp_files_phase;

/* The caller reads phase, entry, serial, url, from and next; the other members are this component's. Zeroed (or
   reset) it is IDLE. */
typedef struct kpnp_files_fetch {
	kpnp_level_serial serial;
	kpnp_file_off next;       /* the offset of the next byte the fetch takes */
	kpnp_file_off end;        /* the entry's size */
	kpnp_file_off from;       /* the bytes the caller holds (PREFIX), where the FILEREQ asks from */
	kpnp_sha256 want;         /* the entry's hash */
	kpnp_sha256_ctx sha;      /* over the bytes 0 to next */
	kpnp_entry_ix entry;
	uint32_t phase;           /* a kpnp_files_phase */
	uint32_t url;             /* HTTP: the base URL, 0 to urls - 1 */
	uint32_t urls;
	uint32_t in_band;         /* 1: the entry has KPNP_MANIFEST_IN_BAND */
	uint32_t pad;
} kpnp_files_fetch;

/* 11.2, 12.3: IDLE; a level change, or a new connection. */
void kpnp_files_fetch_reset(kpnp_files_fetch *f);

/* 12.3, 12.4: when IDLE or ENDED, the first QUEUED entry of t becomes ACTIVE for the level serial, and the phase
   says what follows:
     from 0:             base URL 0 (HTTP) when urls is above 0, else REQUEST from offset 0;
     from above 0:       PREFIX when the entry has KPNP_MANIFEST_IN_BAND (the held bytes, then REQUEST from from;
                         with from equal to the size, the last held byte ends it), else base URL 0 from offset 0;
     size 0:             ENDED at once: DONE when the hash of no bytes equals the entry's, else FAILED (HASH);
     no source now:      (urls 0 and no KPNP_MANIFEST_IN_BAND, the entry queued with other urls) ENDED, FAILED
                         (NO_SOURCE).
   KPNP_EMPTY: nothing is QUEUED, or t is NULL (the phase is IDLE). KPNP_E_STATE: a fetch is in progress.
   KPNP_E_INVALID: urls above 4. */
kpnp_result kpnp_files_fetch_next(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_level_serial serial, uint32_t urls);

/* 12.3: the FILEREQ body (serial, entry, from) into out (KPNP_FILES_REQ_MAX bytes are enough); the phase is
   IN_BAND. KPNP_E_STATE: the phase is not REQUEST; KPNP_E_BUFFER: out is too short. */
kpnp_result kpnp_files_fetch_request(kpnp_files_fetch *f, kpnp_mspan out, size_t *len);

/* 12.3: a FILEDATA body. KPNP_E_PROTOCOL: it does not read (cut short, malformed, data over KPNP_FILEDATA_MAX,
   REQ-FETCH-008), whatever its serial. KPNP_DISCARDED: the phase is not IN_BAND, or its serial, entry or offset is
   not what the fetch expects (REQ-FETCH-002); nothing changed. KPNP_OK: it was the one the newest request leads to
   expect, and *got is its serial, entry, offset and data (a span into body). The data is empty for status 0 with no
   data, which changes nothing (REQ-FETCH-005), and for every FILEDATA that ends the fetch without its bytes. The
   phase is then ENDED: FAILED (STATUS) for a status other than 0, a status this side does not know being read as 1
   (REQ-FETCH-004); FAILED (PAST_SIZE) when the data would pass the entry's size, with none of it taken; and, when
   the last byte came, DONE or FAILED (HASH) by the hash. */
kpnp_result kpnp_files_fetch_data(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_span body, kpnp_files_piece *got);

/* 12.4, 12.5: bytes the caller gives in phase HTTP (from offset 0 on) or PREFIX (offsets below from), with p->offset
   the next byte. PREFIX: the last held byte moves on to REQUEST, or, with from equal to the size, ends the fetch
   (DONE, or FAILED (HASH)). HTTP: KPNP_DISCARDED when the bytes would pass the entry's size; none is taken, this
   source is over and the fetch has moved on to the next (the next base URL; then REQUEST from 0 when the entry has
   KPNP_MANIFEST_IN_BAND; else ENDED, FAILED (SOURCES)). The caller stops that fetch and calls neither done nor fail
   for it. KPNP_E_STATE: no fetch of p's serial and entry is in one of those phases (a late call, or one after the
   level changed); KPNP_E_INVALID: p->offset is not the next byte, or, in PREFIX, the bytes pass from. */
kpnp_result kpnp_files_fetch_bytes(kpnp_files_fetch *f, kpnp_files_table *t, const kpnp_files_piece *p);

/* 12.4: the caller's HTTP fetch of (serial, e) ended whole: ENDED (DONE) when length and hash equal the entry's;
   else the next source, as kpnp_files_fetch_bytes. KPNP_E_STATE: no HTTP fetch of (serial, e) is in progress. */
kpnp_result kpnp_files_fetch_http_done(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_level_serial serial,
	kpnp_entry_ix e);

/* 12.4: the caller's HTTP fetch of (serial, e) failed: the next source, as kpnp_files_fetch_bytes. In PREFIX: the
   caller cannot give the bytes it holds; the resume is dropped, and the fetch goes to REQUEST from offset 0 with the
   hash started again. KPNP_E_STATE: no HTTP or PREFIX fetch of (serial, e) is in progress. */
kpnp_result kpnp_files_fetch_http_fail(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_level_serial serial,
	kpnp_entry_ix e);

/* ---- the server's send ---- */

typedef enum kpnp_files_send_phase {
	KPNP_FILES_SEND_IDLE = 0,
	KPNP_FILES_SEND_REFUSE = 1,  /* a FILEDATA of status 1 is due: kpnp_files_send_refusal */
	KPNP_FILES_SEND_ACTIVE = 2,  /* bytes are wanted from next on: kpnp_files_send_ask */
	KPNP_FILES_SEND_ASKED = 3    /* the game was asked for them */
} kpnp_files_send_phase;

/* The caller reads phase, serial, entry and next; zeroed (or reset) it is IDLE. */
typedef struct kpnp_files_send {
	kpnp_level_serial serial;
	kpnp_file_off next;
	kpnp_file_off end;
	kpnp_entry_ix entry;
	uint32_t phase;           /* a kpnp_files_send_phase */
} kpnp_files_send;

/* 11.2, 12.3: IDLE; a new connection, or the server's level changed. */
void kpnp_files_send_reset(kpnp_files_send *s);

/* 12.3: a FILEREQ body, judged against the table t of the level the server is running (NULL: no manifest) and that
   level's serial. In this order: a body that does not read is KPNP_E_PROTOCOL whatever its serial; another serial, or
   any serial when the one given is none (the server has not sent the connection a level), is KPNP_DISCARDED
   (REQ-FETCH-001); an entry not below the count (REQ-FETCH-006) or an offset past the entry's size (REQ-FETCH-007) is
   KPNP_E_PROTOCOL. Nothing changes on those. Otherwise the request replaces the transfer before, which places nothing
   more, and: an offset equal to the size asks for nothing (IDLE); an entry without KPNP_MANIFEST_IN_BAND is answered
   with status 1 (REFUSE); else ACTIVE from the offset. */
kpnp_result kpnp_files_send_request(kpnp_files_send *s, const kpnp_files_table *t, kpnp_level_serial serial,
	kpnp_span body);

/* 12.3: the FILEDATA of status 1 for the request, at its offset with no data, into out (KPNP_FILES_DATA_HEAD_MAX
   bytes are enough); IDLE after. KPNP_E_STATE: the phase is not REFUSE; KPNP_E_BUFFER: out is too short. */
kpnp_result kpnp_files_send_refusal(kpnp_files_send *s, kpnp_mspan out, size_t *len);

/* 12.3: room is the body bytes of one message that stream 1 can take now and the peer's max_message allows (4.5:
   it may be as low as 4096). When ACTIVE and a FILEDATA with at least one byte of data fits room: ASKED, and *max is
   the most data bytes the game may give now, the least of KPNP_FILEDATA_MAX, what is left of the file, and room less
   the head. KPNP_EMPTY otherwise (not ACTIVE, or no room). */
kpnp_result kpnp_files_send_ask(kpnp_files_send *s, size_t room, size_t *max);

/* 12.3: the game's bytes p for the transfer, as a FILEDATA of status 0 into out, room as kpnp_files_send_ask's;
   ACTIVE after, or IDLE once the last byte is placed. KPNP_E_STATE: p is not the transfer's next piece (its
   serial, entry or offset: a newer request replaced the one it answers, or the level changed), or the phase is not
   ACTIVE or ASKED; KPNP_E_INVALID: no data, or more than is left of the file; KPNP_E_BUFFER: more than
   KPNP_FILEDATA_MAX, or the FILEDATA does not fit room or out (nothing placed; the caller may give fewer bytes). */
kpnp_result kpnp_files_send_bytes(kpnp_files_send *s, const kpnp_files_piece *p, size_t room, kpnp_mspan out,
	size_t *len);

/* 12.3: the game cannot read (serial, e): a FILEDATA of status 1 at the next offset into out; IDLE after.
   KPNP_E_STATE: no transfer of (serial, e) is ACTIVE or ASKED; KPNP_E_BUFFER: out is too short. */
kpnp_result kpnp_files_send_fail(kpnp_files_send *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_mspan out,
	size_t *len);

#endif /* KPNP_FILES_H */
