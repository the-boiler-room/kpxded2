/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HELLO, PARAM and extension negotiation state (4.5, 4.6, 4.7, 12.4). Level 2. */

#ifndef KPNP_PARAMS_H
#define KPNP_PARAMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/registry.h"
#include "kpnp/types.h"

#define KPNP_PARAMS_MAX_EXT 32u /* active or offered extensions tracked per connection */
#define KPNP_HASHFETCH_EXT "KP_DRAFT_HASHFETCH_1"

/* 4.5: level-2 mirror of kpnp_limits (level 2 cannot include kpnp/kpnp.h). */
typedef struct kpnp_param_limits {
	uint32_t mtu;
	kpnp_rate rate;
	uint64_t window;
	uint64_t max_message;
	uint64_t max_table_bytes;
	uint64_t max_manifest;
	kpnp_dur_us snap_interval;
	kpnp_dur_us ack_delay;
	uint32_t max_entities;
	uint32_t max_classes;
	uint32_t max_tables;
	uint32_t max_table_entries;
	uint32_t history;
	uint32_t max_parts;
} kpnp_param_limits;

/* 4.7: one extension, offered by this side or active on the connection. In a configuration the base is not read:
   a client offers each extension with base 0 and the server chooses the bases. */
typedef struct kpnp_param_ext {
	kpnp_ext_name name;
	uint64_t base;      /* 0, or a multiple of 32 that is at least 64 (4.7) */
	kpnp_span bytes;    /* arena-copied payload after the name */
	bool needs_block;   /* true if base 0 from the server is a protocol error (REQ-EXT-010) */
} kpnp_param_ext;

/* 4.5, 4.7: configuration for one connection's parameter state. offered is the connect word's list (4.1): the
   client's as it wrote it, the server's as it read it, a repeated version listed once. chosen is the version the
   server's answer accepted (4.2), one of offered. The client's HELLO sends offered and the server's sends chosen;
   each side holds the peer's "offered" to the other one (REQ-HELLO-007). own holds this side's values; only those
   that differ from the default of 4.5 are sent, and ack_delay is a whole number of milliseconds. */
typedef struct kpnp_params_config {
	kpnp_reg_from side;
	kpnp_param_limits own;
	kpnp_proto_ver offered[KPNP_CONNECT_VERSIONS_MAX];
	uint32_t offered_count;
	kpnp_proto_ver chosen;
	kpnp_span software;                                /* optional, at most 64 bytes */
	const kpnp_param_ext *ext;
	size_t ext_count;
	uint64_t reserved_id;                              /* 0, or a 31*N+27 grease parameter (4.5) */
} kpnp_params_config;

/* 4.6: a PARAM change, sent or received. */
typedef struct kpnp_param_update {
	bool has_rate;
	bool has_snap_interval;
	kpnp_rate rate;
	kpnp_dur_us snap_interval;
	bool app; /* written by a server for its application (kpnp_server_param): its interval stands across levels */
} kpnp_param_update;

typedef struct kpnp_params kpnp_params;

/* The functions below return KPNP_E_INVALID for a NULL pointer or an invalid span. A function given a diag sets it
   to 0, or to the KPNP_DIAG_* code of the protocol error it returns as KPNP_E_PROTOCOL; the connection then closes
   with reason 1 (5.6). The tick length is the one kpnp_params_on_level last gave, zero before the first LEVEL. */

/* 4.5: whether this side could send the configuration; it changes nothing and takes no memory, so an endpoint
   judges its configuration with it before it allocates. KPNP_E_INVALID for NULL, and for a configuration this side
   could not send: a side other than client or server, an offered list of 0 or over 8 versions (a server's with a
   repeat), a version of 0 or over 999, a chosen version not in the list, a value of own out of the range of 4.5, an
   ack_delay that is not whole milliseconds, a software text over 64 bytes or with a zero byte, a reserved_id that
   is not reserved, over KPNP_PARAMS_MAX_EXT extensions, an extension name that is empty, off the syntax of 4.7 or
   given twice, KPNP_HASHFETCH_EXT with needs_block, or a server's KPNP_HASHFETCH_EXT whose bytes are not 1 to 4
   well-formed base URLs (12.4). */
kpnp_result kpnp_params_config_check(const kpnp_params_config *cfg);

/* 4.5: creates the parameter state inside arena a: KPNP_E_INVALID for NULL or what kpnp_params_config_check
   refuses, KPNP_E_NOMEM when a does not hold the state. On failure a is as it was. */
kpnp_result kpnp_params_create(kpnp_arena *a, const kpnp_params_config *cfg, kpnp_params **out);

/* 4.5: the most bytes kpnp_params_create and kpnp_params_on_hello take from their arena for cfg, alignment included
   (the peer's HELLO at its largest, KPNP_HELLO_BODY_MAX); SIZE_MAX for NULL, a list of extensions it cannot read,
   or a sum past SIZE_MAX. */
size_t kpnp_params_need(const kpnp_params_config *cfg);

/* 4.5: encodes this side's HELLO body into out. KPNP_E_STATE for a server that has not read the client's HELLO;
   its HELLO lists the active extensions with their bases. */
kpnp_result kpnp_params_write_hello(const kpnp_params *p, kpnp_mspan out, size_t *len);

/* 4.5, 4.7, 12.4: processes the peer's HELLO body, copying what it keeps into a. KPNP_E_STATE for a second call.
   Protocol errors: a body the HELLO reader refuses (KPNP_DIAG_HELLO_SIZE over 4096 bytes; else by the parameter at
   fault: KPNP_DIAG_HELLO_OFFERED for "offered", KPNP_DIAG_EXT_BAD for "ext", KPNP_DIAG_HELLO_BAD for any other or
   a body that does not split into parameters), an "offered" other than this side's list or chosen version
   (KPNP_DIAG_HELLO_OFFERED), a server's extension the client did not offer, or base 0 for one that needs a block
   (KPNP_DIAG_EXT_BAD), and a KPNP_HASHFETCH_EXT whose bytes are not 1 to 4 base URLs (KPNP_DIAG_HTTP_URLS). Nothing
   is kept on failure. */
kpnp_result kpnp_params_on_hello(kpnp_params *p, kpnp_arena *a, kpnp_span body, uint32_t *diag);

/* 4.6: processes a peer PARAM body; fills *out with the values as read (a client's view of the server's interval
   rounded up to whole ticks once the tick length is known). KPNP_E_STATE before the peer's HELLO; a body the PARAM
   reader refuses is a protocol error (KPNP_DIAG_PARAM_BAD). On a server, a client's "snap_usec" that, in whole
   ticks of the level, differs from the interval sent makes a PARAM due unless the application set the interval
   (REQ-PARAM-004). */
kpnp_result kpnp_params_on_param(kpnp_params *p, kpnp_span body, kpnp_param_update *out, uint32_t *diag);

/* 4.6: encodes a local PARAM change into out. KPNP_E_INVALID for a change with nothing in it, a value the PARAM
   writer refuses, or a server's interval of zero or not a whole number of ticks; KPNP_E_STATE for a server's
   interval before the first level. */
kpnp_result kpnp_params_write_param(kpnp_params *p, const kpnp_param_update *in, kpnp_mspan out, size_t *len);

/* 4.6: a level with this tick length begins (a zero tick_len is ignored). A server's interval is due at its first
   level and when the tick length changes; a client rounds the server's interval to the new ticks. */
void kpnp_params_on_level(kpnp_params *p, kpnp_dur_us tick_len);

/* 4.5: the peer's limits as read (rate at least 2500), or NULL before its HELLO is accepted. */
const kpnp_param_limits *kpnp_params_peer_limits(const kpnp_params *p);

/* 4.5: the peer's software text (empty if absent). */
kpnp_span kpnp_params_peer_software(const kpnp_params *p);

/* 4.7: number of active extensions. */
size_t kpnp_params_active_ext_count(const kpnp_params *p);

/* 4.7: active extension i, or NULL. Its bytes are the peer's, as its HELLO gave them (on a server, the client's
   offer; the server's own HELLO still sends the bytes of its configuration). */
const kpnp_param_ext *kpnp_params_active_ext_at(const kpnp_params *p, size_t i);

/* 4.7: whether number lies in the 32-number block of an active extension. */
bool kpnp_params_ext_owns(const kpnp_params *p, uint64_t number);

/* 4.6, REQ-PARAM-004: whether a server must send a PARAM with "snap_usec" (cleared when it writes one). */
bool kpnp_params_snap_usec_due(const kpnp_params *p);

/* 4.6: a server's "snap_usec" as it last sent it, a whole number of ticks of the level it was sent in; zero before
   the first, and on a client. */
kpnp_dur_us kpnp_params_snap_interval_sent(const kpnp_params *p);

/* 4.6: a client's view of the server's PARAM: true with its "rate" in *out as read (kpnp_params_peer_limits gives the
   same value), once a PARAM with one was read; false before, and on a server. */
bool kpnp_params_peer_rate_sent(const kpnp_params *p, kpnp_rate *out);

/* 4.6: a client's view of the server's PARAM: true with its "snap_usec" in *out as the server sent it (before it is
   rounded to whole ticks), once a PARAM with one was read; false before, and on a server. */
bool kpnp_params_peer_snap_sent(const kpnp_params *p, kpnp_dur_us *out);

/* 4.6: the interval a server's application set (the last PARAM written with app), zero when it set none: it then
   stands, taken up to whole ticks at a level of another tick length, and a client's "snap_usec" no longer changes
   the interval. */
kpnp_dur_us kpnp_params_snap_app(const kpnp_params *p);

/* 12.4: number of well-formed HASHFETCH base URLs the server gave (at most KPNP_HASHFETCH_URLS_MAX). */
size_t kpnp_params_http_url_count(const kpnp_params *p);

/* 12.4: HASHFETCH URL i, or an empty span. */
kpnp_span kpnp_params_http_url_at(const kpnp_params *p, size_t i);

#endif /* KPNP_PARAMS_H */
