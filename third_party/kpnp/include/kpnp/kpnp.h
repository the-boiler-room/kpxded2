/* SPDX-License-Identifier: MIT */
/*
 * Copyright (c) 2026 the libkpnp authors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef KPNP_KPNP_H
#define KPNP_KPNP_H

/* The endpoints: a server, a client and a demo player. Each is an opaque object the caller creates with an
   allocator and a source of random bytes, feeds with datagrams and the time, and drains of datagrams to send and
   events to act on. The library reads no clock, opens no socket and opens no file (a file the peer wants, or a
   download, is an event the caller answers).

   Start-up. A caller checks once, before it creates an object, that kpnp_api_version() equals the KPNP_API_VERSION
   it was built with and that kpnp_api_revision() is at least the KPNP_API_REVISION it was built with
   (kpnp/version.h). The first catches a library whose interface changed incompatibly; the second one that lacks
   something the caller's header added. A library that passes both accepts every struct the caller builds, so that
   KPNP_E_STRUCT_SIZE afterwards is a fault of the caller's own.

   Versioned structs. Every public struct except the value types of kpnp/types.h (and the value types of the events
   below) starts with a uint32_t size that the caller sets to the sizeof of the struct it was built with; the callee
   checks it. No versioned struct is embedded in another: a struct refers to another through a const pointer (a
   configuration to its limits and ports, a field description to its binding, a connect request to its address),
   whose size the callee checks as well and whose content it copies at the call. A caller built against a newer
   header than the library gets KPNP_E_STRUCT_SIZE. A NULL pointer where one is required is KPNP_E_INVALID. A struct
   the caller gives to be filled (an event, kpnp_conn_stats) follows the same rule: the library zeroes the size the
   caller set and fills the members within it.

   Arrays of versioned structs (classes, fields, field bindings, tables, manifest entries, class bindings,
   extension offers, and the extensions of a HELLO event) are strided by the size of their first element: element
   i is at (const char *)base + i * base[0].size, whatever sizeof is on the other side; kpnp_strided_at
   (kpnp/types.h) computes it, for the library as for the caller. Every element carries the same size; an array
   whose elements differ is KPNP_E_STRUCT_SIZE. An array of value types (kpnp_entity, kpnp_class_id,
   kpnp_proto_ver) is a plain C array.

   Layout. Members are fixed-width types, pointers and size_t, placed so that each starts where the one before it
   ends, and the struct ends where its last member ends, on 32-bit and 64-bit targets alike: the size, then 64-bit
   members, then pointers and size_t, then 32-bit and smaller members. The room after size holds a 32-bit member
   or pad. A pad fills room the layout needs, whatever its type: a uint32_t after the size or at the end, a size_t
   where a struct with 64-bit members would otherwise have an odd count of pointer-wide members, a narrower one
   beside a narrow member, or a byte array after checked text in an event. It has one of two names: pad for the
   first pad of a struct (a struct inside an event counts as its own), pad_end for a second. The proof is the
   generated tests/api/layout_asserts.h, which every build compiles; its generator refuses a pad of any other
   name. The caller sets every pad of what it gives to zero, and the library refuses a struct whose pad is not
   zero with KPNP_E_INVALID, so that a later version can give the room a meaning. The library writes zero into the
   pads of what it fills.

   Flags and widths. A yes-or-no member of a struct is a uint32_t that is 0 or 1 (anything else is
   KPNP_E_INVALID), so the layout stays fixed; a yes-or-no parameter is a bool. A set of flag bits the RFC defines
   is a uint64_t, as its varint, with the named bits of kpnp/types.h (KPNP_LEVEL_*, KPNP_FIELD_*,
   KPNP_MANIFEST_*). A count or a size of memory is a size_t. A value that travels as a varint is 64 bits wide
   unless the RFC bounds it below 2^32. A time or an interval is a kpnp_time_us or a kpnp_dur_us, whatever unit
   the wire gives it, except in the codecs (the headers of kpnp/codec), whose structs carry each field as the wire
   has it: kpnp_header.ack_delay_ms is the wire's byte, in milliseconds.

   Text. Text the caller gives the library (a string, text or name in the RFC's terms: no zero byte) is a
   NUL-terminated const char *; bytes it gives (a byte run, a game's unit, a connect request) are a kpnp_span. The
   library parses and checks both; it never takes a checked string type of kpnp/types.h. What it gives back is a
   checked type where kpnp/types.h has one (kpnp_name, kpnp_ext_name, kpnp_gamedir, kpnp_manifest_path), and a
   kpnp_span over its own bytes, with no terminating zero, everywhere else.

   Ownership. The library keeps no pointer the caller gave it. What a call reads (rows of a tick, a view, an event,
   text, bytes) it reads during the call only. Descriptions and bindings (classes, tables, manifest entries, a
   level, class bindings) and what a configuration or a request points to (limits, ports, extension offers, the
   software text, the version list, an address) are copied at the call; the caller may change or free them when
   the call returns.

   Pointers the library gives. Every span and pointer the library gives (in an event, in a HELLO's limits and
   extensions) points into the object's memory and stays valid until the next call on that object of a function
   that takes it as non-const. The const functions (kpnp_client_snapshot_read, kpnp_client_class_field,
   kpnp_server_snapshot_due, kpnp_server_conn_stats, kpnp_client_conn_stats, the wake functions and
   kpnp_demo_player_client) do not end it. The client a demo
   player gives is part of the player: a non-const call on the player ends what that client gave. A row an event
   gives (KPNP_SEV_INPUT, KPNP_SEV_CEVENT, KPNP_CEV_EVENT) is laid out by the caller's binding but is not aligned
   for any C type: the caller copies it out with memcpy, or reads its members through memcpy. A struct given by
   pointer carries the library's own size, which the start-up check makes at least the caller's sizeof: the caller
   reads the members its header names, and may copy the struct by assignment.

   Failure. A call that returns an error other than KPNP_E_PROTOCOL or KPNP_E_CLOSED leaves the object as it was:
   nothing is applied, queued or sent, and it writes no output except the ones its description names. The
   exceptions are stated at the functions. KPNP_E_PROTOCOL means the peer broke the protocol: the connection is
   closed with reason 1 (5.6), its CLOSE datagrams are queued for poll and a CLOSED event (cause
   KPNP_CAUSE_PROTOCOL) for next_event. A failure of the library's own that ends a connection closes it the same
   way, with cause KPNP_CAUSE_FAULT. KPNP_E_CLOSED means the connection is closed already, or the connection id
   is dead. An argument the library refuses (KPNP_E_INVALID, KPNP_E_STRUCT_SIZE) never closes anything.

   Connections. A kpnp_conn_id lives from the accepting answer of kpnp_server_connect until the caller takes the
   KPNP_SEV_CLOSED or KPNP_SEV_REPLACED event that ends it with kpnp_server_next_event, or until kpnp_server_cancel.
   KPNP_SEV_REPLACED is delivered for a pending or an active connection that a later connect request from its
   address and port ends (4.4). When that request is accepted as KPNP, ev.conn is the new id; otherwise ev.conn is
   {0}. u.replaced.old_conn is the ended id and u.replaced.summary its summary. A request the library accepts as
   KPNP or answers KPNP_ANS_P32 ends a pending or an active connection there. A refused request (KPNP_ANS_REFUSE or
   KPNP_ANS_SILENT) removes a pending connection with a different connect word or none, and never ends an active
   one.
   A pending connection that never receives a datagram (4.4) and a connection given up for silence (5.6) end with
   KPNP_SEV_CLOSED like any other. Between the end of the connection and that event, every function that names the
   id returns KPNP_E_CLOSED except kpnp_server_poll, which gives the CLOSE datagrams. When this side sent the CLOSE,
   the event is queued once poll has given its CLOSE datagrams, or five seconds after the close. After the event, or
   the cancel, the id is dead: a function that names it returns KPNP_E_CLOSED, and the caller does not use it
   again.
   The library gives the same number to another connection only when both have happened: the caller has taken the
   event that ends the connection (or cancelled it), and five seconds have passed since the connection ended (5.6:
   a server does not give a closed connection's identifier to another connection for five seconds).

   Attempts. A kpnp_client serves one connection attempt, from its connect word to the end of that connection. After
   KPNP_AOUT_P32, KPNP_AOUT_ABANDON or KPNP_AOUT_STOP from kpnp_client_answer (no event follows), or once a
   KPNP_CEV_CLOSED event of any reason (reason 6, "connect again", included) has been taken, every function except
   destroy, and kpnp_client_demo_take, which works until destroy, returns KPNP_E_CLOSED, and a new attempt (4.3,
   4.4, 11.3) is made with a new kpnp_client. Between the end of the connection and that event only
   kpnp_client_poll, kpnp_client_next_event, kpnp_client_demo_take and the const functions work.

   Polling and waking. Time passes only through the now arguments. A now earlier than the latest the object was
   given is KPNP_E_INVALID; a call without one acts at the latest. A poll (kpnp_server_poll, kpnp_client_poll) can
   queue events as well as give datagrams: a time-out found by a poll is a CLOSED event. The caller drains the
   events after it polls. A client's poll may queue an INPUT that only acknowledges the newest snapshot it holds,
   when no INPUT has named it yet. The wake functions give the earliest time at which a poll has something to do, a
   time-out that would queue an event included. Events waiting for next_event are never a reason to wake: work
   that waits for room in the event queue is done as the caller takes events, and the wake functions leave it out.

   Threads. An object is used by one thread at a time. Objects are independent of each other and the library has
   no global state, so different objects may be used from different threads at once.

   Events. The library zeroes the whole event the caller gives (the size it set) before it fills it, so that a
   member the kind does not use reads as zero. A caller ignores an event kind it does not know: a newer library
   may deliver kinds above any this header names. The library never delivers a kind whose member would not fit
   within the size the caller set in the event struct: such an event is not delivered to that caller.

   The header is C11 and C++11: no compound literals, no designated initialisers. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/diag.h"
#include "kpnp/export.h"
#include "kpnp/ports.h"
#include "kpnp/types.h"
#include "kpnp/version.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kpnp_server kpnp_server;
typedef struct kpnp_client kpnp_client;
typedef struct kpnp_demo_player kpnp_demo_player;

/* The time kpnp_server_wake and kpnp_client_wake give when nothing is scheduled: kpnp_time_of(KPNP_TIME_NEVER). */
#define KPNP_TIME_NEVER UINT64_MAX

/* ---- shared structs ---- */

/* The family of a kpnp_addr. LOCAL is a client and a server in one process that pass datagrams in memory (4.8):
   ip, scope_id and port then hold whatever the engine uses to tell its local peers apart, compared byte for
   byte. */
enum { KPNP_AF_LOCAL = 1, KPNP_AF_IPV4 = 4, KPNP_AF_IPV6 = 6 };

/* A peer's address. An IPv4 address uses the first four bytes of ip, and ip[4] to ip[15] and scope_id are zero:
   an IPv4 address in any other form is KPNP_E_INVALID, so that one peer has one form. An IPv6 address gives the
   interface of a link-local address in scope_id (zero for none). Two addresses are the same peer when family, ip,
   scope_id and port are equal (4.4, 5.2). */
typedef struct kpnp_addr {
	uint32_t size;
	uint32_t family; /* a KPNP_AF_* value */
	uint32_t scope_id;
	uint16_t port;
	uint16_t pad;
	uint8_t ip[16];
} kpnp_addr;

/* 4.5: the HELLO values a side states. A server sets the members both sides send (mtu, rate, window, max_message,
   ack_delay) and max_table_bytes and max_manifest, which bound what it declares in one level and are never sent;
   the other members only a client sends, and a server leaves them zero. A client sets every member. A demo player
   sends nothing: it sets what it can hold (the members only a client sends) and leaves the others zero. Each
   value set lies in the range 4.5 gives it (rate, window and max_message at most 4294967295): snap_interval is
   "snap_usec", at most KPNP_SNAP_USEC_MAX
   microseconds; ack_delay is "ack_delay", up to KPNP_ACK_DELAY_PARAM_MAX milliseconds. ack_delay is a
   kpnp_dur_us like every interval, but the parameter travels in whole milliseconds, so it is a multiple of 1000
   microseconds: any other value is KPNP_E_INVALID, because the library would otherwise send a value other than the
   one the caller set. */
typedef struct kpnp_limits {
	uint32_t size;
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
} kpnp_limits;

/* 4.7: an extension a side offers, by name, with the bytes its "ext" parameter carries after the name (for the
   server's KP_DRAFT_HASHFETCH_1 of 12.4, the count of base URLs and the URLs; empty unless the extension's
   definition says otherwise). needs_block is 0 or 1: 1 when the extension requires a 32-number block of 4.7, 0 when
   it numbers nothing (such as KP_DRAFT_HASHFETCH_1); needs_block 1 for KP_DRAFT_HASHFETCH_1, or any value other than
   0 or 1, is KPNP_E_INVALID. */
typedef struct kpnp_ext_offer {
	uint32_t size;
	uint32_t needs_block;
	const char *name;
	kpnp_span bytes;
} kpnp_ext_offer;

/* 4.5, 4.7: an extension the peer named in its HELLO: the base the server gave it (zero for an extension that
   numbers nothing, and in every offer from a client, whose base a server ignores), the bytes after its name, and
   its name. */
typedef struct kpnp_ext_info {
	uint32_t size;
	uint32_t pad;
	uint64_t base;
	kpnp_span bytes;
	kpnp_ext_name name;
	uint8_t pad_end[5];
} kpnp_ext_info;

/* A datagram to send: the library writes it into buf and sets len. A client has one peer, so the struct carries
   no address; the server gives the connection's address through kpnp_server_poll. */
typedef struct kpnp_outgoing {
	uint32_t size;
	uint32_t pad;
	kpnp_mspan buf;
	size_t len;
} kpnp_outgoing;

/* How a field of a class lives in the caller's row. ctype is a KPNP_CT_* value. BYTES: a uint32_t length at
   offset, the bytes from offset + 4, capacity bytes of room (at least 1). count above 1 is an array: element i at
   offset + i * stride, where stride is at least the size of one element (larger for a member of an array of
   structs), named name followed by the decimal i; the name of an array ends in "." ("stats." gives stats.0,
   stats.1 ...).

   Members. The library reads and writes a bound member with memcpy, so a member needs no alignment: a member of a
   packed struct can be bound. A bitfield cannot be bound. An enum or a bool member is bound as the integer type of
   its size (a one-byte bool as KPNP_CT_U8). Every byte of every element lies inside the class's row_size, and no
   byte belongs to two bindings of one class: a union, or two names on one member, is refused. Two bindings of one
   class with the same name are refused too. These are checked when the bindings are given (kpnp_server_classes,
   kpnp_client_bind, kpnp_demo_player_bind), with KPNP_E_INVALID.

   Bytes. A BYTES member is a length and the bytes behind it, which an engine's own struct rarely holds (the
   registered fields "parts" and "lighting" among them): the engine copies such a value into a staging row of its
   own and binds that row. A second row for BYTES members in kpnp_rows is not offered, because every call that takes
   a row (a view, an event, a baseline, a snapshot read) would then need one too, and a binding would have to say
   which row it lives in.

   Scale. scale is what an integer member (KPNP_CT_I8 to KPNP_CT_U64) holds a real or angle field at: for form 0
   encodings 0, 1 and 2 a divisor (0 and 1 both mean the plain integer), for encoding 3 the bits of a full turn, for
   form 1 a multiplier (0 read as 1). It is 0 for a member of another C type (else KPNP_E_INVALID). When a class is
   declared (kpnp_server_classes on the server, the CLASSDEF a client reads: 7.2) the library compares the scale of
   each integer member with the declaration:
     equal: the integer of the wire is held as it is (the default added, 7.4);
     different, the field not exact: the library converts. The member holds v * scale / divisor (a divisor of 0
       read as 1); for an angle v * 2^scale / 2^bits, with v taken from 0 to 2^bits - 1; for form 1 the binary32
       value times scale, a value that is not a finite number read as zero (7.3). Each is computed without overflow
       and rounded toward zero. A server converts the other way when it sends. A result the member cannot hold is
       the outcome of "Narrow members" below;
     different, the field exact: the value has to reach the movement code unchanged (7.4), so the class cannot be
       held. A field of form 1 in an integer member is always different.
   Exact is as 7.4 has it: every field of an input class, and every field of a player class declared with
   KPNP_FIELD_EXACT. An exact field of form 0 bound to a KPNP_CT_F32 or KPNP_CT_F32_DEG member cannot be held
   either (7.4: no float on the way).

   Angles in integer members. An integer member holds an angle of scale bits as follows. When scale is the
   member's width in bits, the value modulo 2^scale (a signed member holds the same bits as two's complement). When
   it is fewer, a signed member holds the low scale bits sign-extended, from -2^(scale - 1) to 2^(scale - 1) - 1,
   and an unsigned member holds the value modulo 2^scale, from 0 to 2^scale - 1. When it is more, or 0, the member
   cannot hold the angle and the class cannot be held.

   Float members. KPNP_CT_F32 holds a real value as it is; KPNP_CT_F32_DEG holds an angle in degrees. A field of
   encoding 3 (an angle as a fraction of a turn) needs KPNP_CT_F32_DEG or an integer member: in a KPNP_CT_F32
   member it cannot be held. A real field of form 0 or 1, and an angle sent as a real (7.4: in degrees), may be
   bound to either and is held as it is. A client reads a form 0 value into a float member as the integer divided
   by the divisor (an angle: times 360 / 2^bits), computed in binary64 and rounded to the nearest binary32. A
   server sends a float member as a form 0 integer: v times the divisor (an angle: v times 2^bits / 360, then
   modulo 2^bits), truncated toward zero, as protocol 32 does and as 14.3 says a server should, so that a KPNP
   client and a protocol 32 client of one level see the same state. The product is computed in binary64: that
   step is the library's, which the RFC does not state. A value that is not a finite number, or whose integer does
   not fit the field's 64 bits, is refused when it is given (kpnp_server_tick, kpnp_server_snapshot,
   kpnp_server_baseline, kpnp_server_send_event: KPNP_E_RANGE).

   Other pairings. An index or entity field (encodings 4 and 5) needs an integer member of scale 0, a field of
   form 2 a KPNP_CT_BYTES member, and a field of form 0 or 1 a member that is not KPNP_CT_BYTES; any other pairing
   cannot be held. A field of an encoding this document does not define is not judged: a client steps over it
   (7.3).

   Classes. The bindings of one class have at most KPNP_CLASS_MAX_FIELDS elements in all, an element of an array
   counting as one (7.6), and the name of every element is at most KPNP_NAME_MAX bytes. kpnp_server_classes also
   refuses with KPNP_E_INVALID a form other than 0, 1 and 2 and a param outside the range 7.3 gives its encoding,
   or an index field naming a table not yet declared. A client keeps the tables of a level (7.5) and judges an
   index field (encoding 4) of a CLASSDEF it receives by the table it names, as a server does: a table the level
   has not declared is a protocol error (7.3), and a member that its table's entries - 1 does not fit is a
   declaration the binding cannot hold (Narrow members, below).

   Narrow members. The following are judged when the class is declared, never as a protocol error on a later value
   (7.4 closes the values that are protocol errors):
     an index field (encoding 4) whose table's entries - 1 does not fit the member (a table is declared before a
       class that refers to it, 7.2);
     an entity field (encoding 5) in a client whose max_entities - 1 does not fit the member;
     a field of form 0, encoding 0, 1 or 2, bound to an integer member that its registered range (7.4, 16) does
       not fit, taken at the member's scale (min * scale to max * scale, a scale of 0 read as 1);
     a field of form 2 whose greatest length (param) is more than the member's capacity.
   Each is a declaration this binding cannot hold. kpnp_server_classes then declares none of the classes it was
   given and returns KPNP_E_CANNOT_HOLD.

   Cannot hold, on a client. A client (or a demo player) that reads a CLASSDEF it cannot hold applies the rest of the
   datagram, gives the class's KPNP_CEV_CLASS event with bound 0, counts KPNP_DIAG_CANNOT_HOLD_CLASS, and steps over
   the records of that class; kpnp_client_datagram returns KPNP_OK. A KPNP_CEV_DIAGNOSTIC event with the code
   KPNP_E_CANNOT_HOLD follows the class's event by the rule of kpnp/diag.h (the first, then at most one a second):
   the sure sign is bound 0 for a class the caller gave a binding for. The engine closes the connection
   (kpnp_client_close) with KPNP_CLOSE_CANNOT_HOLD, the reason 5.6 gives a client that cannot hold what the protocol
   allows. Any other real or integer field bound to an integer member (one with no registered range, or of form 1) is
   judged by value when it is decoded: a value, converted when the scales differ, that does not fit the member is
   never truncated. An event that holds one is not delivered: it is dropped and counted in
   kpnp_conn_stats.events_dropped (The end of a level, below). For a snapshot the read's result is the sign:
   kpnp_client_snapshot_read returns KPNP_E_CANNOT_HOLD. It is not a protocol error. */
typedef struct kpnp_field_bind {
	uint32_t size;
	uint32_t ctype;
	uint64_t scale; /* the divisor or the bits an integer member holds its field at; 0: not applicable */
	const char *name;
	size_t offset;
	size_t count; /* 1 or more */
	size_t stride;
	size_t capacity;
	size_t pad;
} kpnp_field_bind;

/* 7.2, 7.3: a field as the server declares it: each of form, enc, param and flags is a varint on the wire (flags:
   KPNP_FIELD_EXACT). bind is where the field lives in the server's rows, and gives the field its name. */
typedef struct kpnp_field_desc {
	uint32_t size;
	uint32_t pad;
	uint64_t form;
	uint64_t enc;
	uint64_t param;
	uint64_t flags;
	const kpnp_field_bind *bind;
	size_t pad_end;
} kpnp_field_desc;

/* 7.2: a class the server declares (CLASSDEF) together with where its fields live in the server's rows. kind is a
   KPNP_KIND_* value; rate is at least 1 for a client event class and 0 for any other. */
typedef struct kpnp_class_desc {
	uint32_t size;
	kpnp_class_id id;
	uint64_t kind;
	uint64_t rate;
	const char *name;
	size_t row_size;
	const kpnp_field_desc *fields;
	size_t field_count; /* 0 to KPNP_CLASS_MAX_FIELDS */
} kpnp_class_desc;

/* The client's binding: where the fields of the classes of one kind live in its rows. class_name NULL binds every
   class of that kind. */
typedef struct kpnp_class_bind {
	uint32_t size;
	uint32_t pad;
	uint64_t kind;
	const char *class_name;
	size_t row_size;
	const kpnp_field_bind *fields;
	size_t field_count;
} kpnp_class_bind;

/* A field of a class a client has read (kpnp_client_class_field): its declaration and its name, and whether a
   binding of the caller holds it (bound 1). */
typedef struct kpnp_field_info {
	uint32_t size;
	uint32_t bound;
	uint64_t form;
	uint64_t enc;
	uint64_t param;
	uint64_t flags;
	kpnp_name name;
	uint8_t pad[7];
} kpnp_field_info;

/* 7.5: a configuration table the server declares. */
typedef struct kpnp_table_desc {
	uint32_t size;
	kpnp_table_id id;
	uint64_t entries;
	uint64_t length;
	const char *name;
	size_t pad;
} kpnp_table_desc;

/* 12.1: one manifest entry. flags: KPNP_MANIFEST_NEEDED, KPNP_MANIFEST_IN_BAND. */
typedef struct kpnp_manifest_entry {
	uint32_t size;
	uint32_t pad;
	uint64_t flags;
	uint64_t file_size;
	const char *path; /* at most KPNP_PATH_MAX bytes */
	size_t pad_end;
	kpnp_sha256 hash;
} kpnp_manifest_entry;

/* 7.1: a level the server starts; the serial is the library's and the player is per connection
   (kpnp_server_level). flags: KPNP_LEVEL_DEMO, KPNP_LEVEL_OPEN; the open bit is also what kpnp_server_connect goes
   by (4.3). tick_len is from KPNP_TICK_USEC_MIN to KPNP_TICK_USEC_MAX microseconds. */
typedef struct kpnp_level_desc {
	uint32_t size;
	uint32_t pad;
	uint64_t flags;
	kpnp_dur_us tick_len;
	const char *game;
	const char *map;
	const char *title;
	const char *movement;
	kpnp_span move_id;
} kpnp_level_desc;

/* The tick's entity rows: entity i at base + i * stride, for i below count; class 0 means not present. count is the
   capacity of the caller's entity array, the same for every tick of a level, its unused rows given class 0. */
typedef struct kpnp_rows {
	uint32_t size;
	uint32_t pad;
	const void *base;
	size_t stride;
	const kpnp_class_id *class_of;
	size_t count;
} kpnp_rows;

/* What one client sees in a snapshot (8.1): the player, and the entities visible to it. visible is in strictly rising
   order of entity number, and the caller cuts it to the client's max_entities (the limit its HELLO stated):
   kpnp_server_snapshot refuses a list out of order, and closes the connection for a number at or above that limit.
   input_applied is the newest command the engine has applied for the client (see the order of events below); it goes
   into the snapshot's "input" (8.1) and is used for nothing else. */
typedef struct kpnp_view {
	uint32_t size;
	kpnp_class_id player_class;
	kpnp_cmd_num input_applied;
	const void *player_row;
	kpnp_span vis;
	const kpnp_entity *visible;
	size_t visible_count;
	size_t pad;
} kpnp_view;

/* Where kpnp_client_snapshot_read writes a snapshot: the player's class and row, and for each entity present, in
   rising order, its number, its class and its row (row i at rows + i * row_stride), for at most capacity
   entities. The library sets player_class and count. */
typedef struct kpnp_rows_out {
	uint32_t size;
	kpnp_class_id player_class;
	void *player_row;
	kpnp_entity *entities;
	kpnp_class_id *class_of;
	void *rows;
	size_t row_stride;
	size_t capacity;
	size_t count;
} kpnp_rows_out;

/* 9.1: an event the server sends to one client: the tick in which it happened (the EVENT's "tick"), the command it
   came from (zero: none) and the row of its class. reliable: sent inside stream 0 rather than directly in a
   datagram. row may be NULL only when the class's row size is 0. */
typedef struct kpnp_event_out {
	uint32_t size;
	kpnp_class_id cls;
	kpnp_tick tick;
	kpnp_cmd_num predicted;
	const void *row;
	size_t pad;
	uint32_t reliable;
	uint32_t pad_end;
} kpnp_event_out;

/* 9.5: an event the client sends. reliable: inside stream 0, for an event that has to arrive; else directly in a
   datagram, where it can be lost. row may be NULL only when the class's row size is 0. */
typedef struct kpnp_cevent_out {
	uint32_t size;
	kpnp_class_id cls;
	const void *row;
	uint32_t reliable;
	uint32_t pad;
} kpnp_cevent_out;

/* 9.2, 9.3: bytes the game exchanges with its client. kind is a KPNP_GB_* value. */
enum { KPNP_GB_LEGACY = 1, KPNP_GB_GAMEDATA = 2 };

typedef struct kpnp_game_bytes {
	uint32_t size;
	uint32_t kind;
	kpnp_span unit;
	uint32_t reliable;
	uint32_t pad;
} kpnp_game_bytes;

/* 4.6: a change of the sender's rate, of its snapshot interval ("snap_usec"), or of both. snap_interval from a client
   is at most KPNP_SNAP_USEC_MAX microseconds; from a server it is from 1 to 4294967295 and must be a whole multiple
   of the tick_len of the level the connection was sent last (else KPNP_E_INVALID). */
typedef struct kpnp_param_change {
	uint32_t size;
	uint32_t pad;
	kpnp_rate rate;
	kpnp_dur_us snap_interval;
	uint32_t has_rate;
	uint32_t has_snap_interval;
} kpnp_param_change;

/* 12.1-12.4: a manifest entry of one level. Entries are numbered per level, so the serial goes with the number. url:
   answering KPNP_CEV_FILE_HTTP, that event's url (1 to 4); 0 otherwise, and always 0 in a server's call. */
typedef struct kpnp_file_ref {
	uint32_t size;
	kpnp_entry_ix entry;
	kpnp_level_serial serial;
	uint32_t url;
	uint32_t pad;
} kpnp_file_ref;

/* 12.3, 12.4: bytes of an entry's file from an offset; url as in kpnp_file_ref. */
typedef struct kpnp_file_chunk {
	uint32_t size;
	kpnp_entry_ix entry;
	kpnp_level_serial serial;
	kpnp_file_off offset;
	kpnp_span data;
	uint32_t url;
	uint32_t pad;
} kpnp_file_chunk;

/* 12.2-12.4: the client's answer to KPNP_CEV_FILE_WANT, a KPNP_FILE_* value:
     HAVE   the client holds content with the entry's size and hash (12.2: from its store, or a file of the user's
            it has checked), and uses it for the entry's path;
     FETCH  the client wants the content, and the library fetches it. With from zero: over HTTP
            (KPNP_CEV_FILE_HTTP) when KP_DRAFT_HASHFETCH_1 is active (12.4), falling back to the next base URL and
            then in-band; else in-band (12.3, KPNP_CEV_FILE_DATA). With from above zero (the bytes the caller holds
            of an earlier in-band fetch, at most the entry's size): an in-band fetch resumes from that offset, and
            only an in-band fetch does; an entry that can only be fetched over HTTP is fetched whole, from offset 0,
            because 12.4 defines one GET of the whole file (the KPNP_CEV_FILE_HTTP event says so). An entry without
            KPNP_MANIFEST_IN_BAND, when KP_DRAFT_HASHFETCH_1 is not active, cannot be fetched at all: the answer
            queues KPNP_CEV_FILE_FAILED for it at once and returns KPNP_OK;
     SKIP   the client does not fetch it and uses what it would use without KPNP (12.2).
   A path that fails kpnp_path_check makes the entry fail, for HAVE as for FETCH, since its content is never used.
   A resumed fetch whose SHA-256 differs fails, and the caller drops what it held.
   from is zero except with FETCH, and from above the entry's size is KPNP_E_INVALID. An entry with
   KPNP_MANIFEST_NEEDED that the client does not come to hold, whatever the answer was (a SKIP, or a FETCH that ends
   in KPNP_CEV_FILE_FAILED), closes the connection with reason 5 (12.2): a KPNP_CEV_CLOSED event with cause
   KPNP_CAUSE_FILE follows. */
enum { KPNP_FILE_HAVE = 1, KPNP_FILE_FETCH = 2, KPNP_FILE_SKIP = 3 };

typedef struct kpnp_file_answer {
	uint32_t size;
	kpnp_entry_ix entry;
	kpnp_level_serial serial;
	kpnp_file_off from;
	uint32_t answer;
	uint32_t pad;
} kpnp_file_answer;

/* 4.1: the connect word, NUL-terminated, and len its length. text is the word alone ("kpnp=1"): it does not hold
   the space that goes before it. The client inserts one space (0x20) and then text into its connect request,
   after the user information string and any other words, and before the line feed that ends the request (at the
   end of the request when no line feed ends it). */
typedef struct kpnp_word {
	uint32_t size;
	uint32_t len;
	char text[KPNP_WORD_MAX + 1u];
	uint8_t pad[3];
} kpnp_word;

/* 4.1, 4.3: a connect request as it arrived. request is the whole UDP payload, from the first of the four bytes of
   all ones to the last byte (a line feed that ends it included); the library finds the line and the connect word
   in it by the argument split of 4.1.1 (kpnp/codec/negotiate.h). from is the address it came from. refusal_text,
   or NULL, is the text for the user of a refusal (4.3). */
typedef struct kpnp_connect_req {
	uint32_t size;
	uint32_t pad;
	kpnp_span request;
	const kpnp_addr *from;
	const char *refusal_text;
} kpnp_connect_req;

/* 4.3: the server's answer to a connect request. kind is a KPNP_ANS_* value. ACCEPT: text is to be appended to the
   engine's answer; it begins with a space (" kpnp=<v> cid=<8 lower-case hex digits>", 4.2), so the engine appends
   it directly after its own "client_connect", with no separator of its own. REFUSE: text is the whole text to
   print. text is NUL-terminated. For REFUSE the engine sends FF FF FF FF, "print", a line feed and text, with no
   zero byte after it; that is never longer than the request. */
enum { KPNP_ANS_P32 = 1, KPNP_ANS_ACCEPT = 2, KPNP_ANS_REFUSE = 3, KPNP_ANS_SILENT = 4 };

typedef struct kpnp_connect_ans {
	uint32_t size;
	uint32_t kind;
	kpnp_conn_id conn;
	uint32_t len;
	char text[KPNP_ANSWER_TEXT_MAX + 1u];
} kpnp_connect_ans;

/* 4.3: a line the engine receives while the client waits for the server's answer. kind is a KPNP_AIN_* value.
   CLIENT_CONNECT: line is the packet's text after the four bytes of all ones. PRINT: for a packet that begins
   FF FF FF FF, "print" and a line feed, line is the text after those ten bytes. The engine ends line with a zero
   byte. */
enum { KPNP_AIN_CLIENT_CONNECT = 1, KPNP_AIN_PRINT = 2 };

typedef struct kpnp_answer_in {
	uint32_t size;
	uint32_t kind;
	const char *line;
} kpnp_answer_in;

/* 4.3: what the engine does next. kind is a KPNP_AOUT_* value. */
enum {
	KPNP_AOUT_P32 = 1,
	KPNP_AOUT_KPNP = 2,
	KPNP_AOUT_ABANDON = 3,
	KPNP_AOUT_STOP = 4,
	KPNP_AOUT_IGNORED = 5
};

typedef struct kpnp_answer_out {
	uint32_t size;
	uint32_t kind;
} kpnp_answer_out;

/* The server's configuration. alloc and random are the ports (kpnp/ports.h). software, or NULL, is the HELLO's
   "software" text, at most KPNP_SOFTWARE_MAX bytes. ext lists the extensions the server is willing to use, each
   with the bytes its "ext" parameter carries after the name (4.7; the base URLs of 12.4 for KP_DRAFT_HASHFETCH_1);
   it lists only those a client also offers in its HELLO. A non-zero level_arena_budget is at least
   limits->max_table_bytes + limits->max_manifest + the room of the table values: one capacity for what a level
   holds, never two settings that disagree; the same budget also holds the level's compiled classes and their
   bindings (kpnp_server_classes). The server keeps the bytes of every table value it sets (kpnp_server_table_set),
   and the room of the table values is what they take: each entry's value lies in a block that doubles as the
   value grows and stays until the level ends, so about four times max_table_bytes, with the bookkeeping of a block
   for each table and for each step of each entry, counted for the entries and tables a client holds by default
   (4.5: 65536 entries in 64 tables), and no more entries in all than max_table_bytes (an entry that holds a value
   holds a byte at least; a table of more declared entries needs a budget above the floor). The default level_arena_budget and
   the floor both count it: 35,653,568 bytes at the floor on a 64-bit build and 28,836,800 on a 32-bit build, at
   the default limits of 4.5. The room is not set aside from the rest of the level: a kpnp_server_table_set that
   keeps a level's table values within max_table_bytes (the longest value of each entry, summed over the entries),
   in no more than those entries and tables, never ends in KPNP_E_NOMEM for the level arena while the level's other
   declarations (its classes and their bindings, its baselines, the tables' own bookkeeping and its manifest) take no
   more of it than max_table_bytes + max_manifest at the floor, or than the default allows for them (a full
   manifest and 64 classes at their largest). A level with more entries, tables or declarations, or one that gives
   many entries long values in turn, needs a budget above the floor. On a 32-bit build a max_table_bytes that makes
   the room more than a size_t holds leaves 0 the only budget. Pass 0 unless a smaller ceiling is needed: the floor
   depends on the build and the library's version, and a library that grows its structures raises it. A level's
   manifest takes more of level_arena_budget than max_manifest: the default allows for a full one; a budget at the
   floor may not hold a full manifest (kpnp_server_manifest returns KPNP_E_NOMEM; a client closes as for a
   level it cannot hold). A value of 0 for max_pending, quarantine, conn_arena_budget or level_arena_budget selects
   the library default; a non-zero conn_arena_budget below what a connection requires, a non-zero
   level_arena_budget below that sum, or a non-zero quarantine below max_connections + max_pending (every
   connection can end at once, 5.6), is KPNP_E_INVALID. The budget is a ceiling, not a reservation: the library
   takes the memory as a level needs it, and a level it cannot hold is KPNP_E_NOMEM at the call that declares it.
   tick_store_budget is the ceiling of what the server keeps for kpnp_server_tick and for the snapshots of every
   connection; 0 selects the library default, sized from max_connections and the capacity of the caller's entity array.
   It is a ceiling, not a reservation. When it is reached the library gives up the oldest snapshots it keeps as delta
   bases (a client whose base goes is sent a snapshot with no base, 8.3, counted as KPNP_DIAG_BASE_EVICTED) and refuses
   nothing else for it: a tick that an empty store cannot hold is KPNP_E_NOMEM at kpnp_server_tick, and a snapshot the
   store cannot keep beside the ticks it needs is KPNP_E_NOMEM at kpnp_server_snapshot. */
typedef struct kpnp_server_config {
	uint32_t size;
	uint32_t pad;
	const kpnp_limits *limits;
	const kpnp_allocator *alloc;
	const kpnp_random *random;
	const kpnp_ext_offer *ext;
	size_t ext_count;
	size_t max_connections;
	size_t max_pending;
	size_t quarantine;
	size_t conn_arena_budget;
	size_t level_arena_budget;
	size_t tick_store_budget;
	const char *software;
} kpnp_server_config;

/* The client's configuration. versions: 1 to KPNP_CONNECT_VERSIONS_MAX versions for the connect word, preferred
   first. Each is a version this library implements (version 1 only) and none is listed twice; otherwise
   KPNP_E_INVALID. ext lists the extensions the client offers (4.7); a configuration whose HELLO body would pass
   4093 bytes is KPNP_E_INVALID. A non-zero level_arena_budget is at least
   limits->max_table_bytes + limits->max_manifest + the snapshot pool's room (below), and with keep_table_values
   the room of the table values (below). A value of 0 for conn_arena_budget or level_arena_budget selects
   the library default, sized from limits; a level a non-zero budget cannot hold ends the connection with
   KPNP_CAUSE_FAULT. A non-zero conn_arena_budget below what a connection requires is KPNP_E_INVALID.
   A level's manifest takes more of level_arena_budget than max_manifest: the default allows for a full one; a
   budget at the floor may not hold a full manifest (a client closes as for a level it cannot hold). A budget at the
   floor holds the level's tables and manifest and a snapshot pool of one chunk: the floor counts the room the
   snapshot pool takes when the level's first SNAP makes it, which is the decoder's fixed part (about 16.8 KB at 32
   snapshots of history), the reserve the pool leaves for later declarations at its least (28,560 bytes) and one
   pool chunk (16,384 bytes), with the arena's record of the three blocks taken: 61,822 bytes at history 32 on a
   64-bit build, 57,370 on a 32-bit build. The default budget counts it too. At create time the level is not known,
   so what the floor guarantees is one pool chunk: a first snapshot that fits in one chunk is held, whole, when the
   level's declarations (its classes with their bindings, its tables' bookkeeping and its manifest) take no more of
   the level arena than limits->max_table_bytes + limits->max_manifest, the first two terms of the floor. A snapshot
   that needs more than one chunk (many entities, many fields), or a level whose declarations take more, needs a
   budget above the floor; one that cannot be held closes the connection as below. A non-zero budget below the floor
   is KPNP_E_INVALID. Pass 0 unless a smaller ceiling is needed: the floor depends on the build and the library's
   version, and a library that grows its structures raises it.
   level_arena_budget also holds the client's snapshots, whose rows are shared between them. A snapshot it cannot
   hold beside those the client has to keep (8.3) is dropped as if it had been lost, and counted
   (KPNP_DIAG_SNAP_NO_ROOM); a snapshot with no base that does not fit when nothing else is kept closes the
   connection for a failure of the client's own, as a level it cannot hold does: reason 1, cause KPNP_CAUSE_FAULT,
   and kpnp_client_datagram returns KPNP_E_NOMEM. level_arena_budget also holds one row as large as the largest
   event class (kind 3) the caller's bindings hold, taken when the class is declared; a budget, or the default,
   that cannot hold it ends the connection as a level it cannot hold does. A recording takes one block of its
   budget at kpnp_client_demo_start.
   keep_table_values, 0 or 1: 1 keeps the bytes of every table value the server sets, beside its length, so that a
   recording started during a level can write them (kpnp_client_demo_start); with 0 such a start is KPNP_E_STATE,
   and a recording starts before the connection's first LEVEL. Kept values have room of their own in the level
   arena, which the snapshots are not given: each entry's value lies in a block that doubles as the value grows and
   stays until the level ends, so the room is about four times max_table_bytes, with the bookkeeping of a block for
   each table and for each step of each entry max_table_entries allows. The default level_arena_budget grows by it,
   and a non-zero one below limits->max_table_bytes + limits->max_manifest + the snapshot pool's room + that room is
   KPNP_E_INVALID. The room holds a level whose entries' longest values, summed over the entries, stay within
   max_table_bytes; a server that gives many entries long values in turn can take more, and the connection then
   ends with KPNP_CAUSE_FAULT as for a level the budget cannot hold. Pass 0 unless a smaller ceiling is needed: the
   floor depends on the build and the library's version. */
typedef struct kpnp_client_config {
	uint32_t size;
	uint32_t keep_table_values;
	const kpnp_limits *limits;
	const kpnp_allocator *alloc;
	const kpnp_random *random;
	const kpnp_ext_offer *ext;
	size_t ext_count;
	size_t conn_arena_budget;
	size_t level_arena_budget;
	const char *software;
	const kpnp_proto_ver *versions;
	size_t version_count;
} kpnp_client_config;

/* The demo player's configuration: an allocator and no random port. A non-zero level_arena_budget is at least
   limits->max_table_bytes + limits->max_manifest + the snapshot pool's room (kpnp_client_config); 0 selects the
   library default (pass 0 unless a smaller ceiling is needed: the floor depends on the build and the library's
   version). max_message is the longest stream 0 message the player plays: 0 selects the larger of
   limits->max_table_bytes and limits->max_manifest, at least 65536
   and at most 16777216; a non-zero value below KPNP_MAX_MESSAGE_MIN or above 16777216, the most a player holds, is
   KPNP_E_INVALID. The player takes its memory at create: about three times max_message (the buffer a record is
   read in, and the store its events wait in, which holds two of the longest), and its client's connection. The
   player refuses a demo whose record of kind 1 states a limit above limits, or a "max_message" above max_message:
   it could not hold what that demo may carry. A caller can read that record first with kpnp/codec/demofmt.h and
   kpnp_hello_read. */
typedef struct kpnp_demo_player_config {
	uint32_t size;
	uint32_t pad;
	const kpnp_limits *limits;
	const kpnp_allocator *alloc;
	size_t level_arena_budget;
	size_t max_message;
} kpnp_demo_player_config;

/* ---- events ----
   One struct per side with a named union u: kind says which member is valid. The members are value types, filled
   by the library. A row is laid out by the caller's binding for its class (and is not aligned: read it with
   memcpy).

   Order. Events are in the order to act on them. A KPNP_SEV_COMMAND or KPNP_SEV_CEVENT event comes after the
   KPNP_SEV_INPUT event of the command its "after" names, or of a later one, or once the library has stopped
   waiting for that command (10: at most one second). The engine applies a command, or drops it, when it takes its
   event; kpnp_view.input_applied is the newest it applied and goes into the snapshot's "input" (8.1).

   The end of a level. An event that gives a row (KPNP_SEV_INPUT, KPNP_SEV_CEVENT, KPNP_CEV_EVENT) belongs to the
   level whose class lays the row out. One still queued when that level ends (kpnp_server_level_begin on a server,
   the next LEVEL on a client) is dropped untaken and counted in kpnp_conn_stats.events_dropped. So is one whose
   record its binding cannot turn into the caller's row when it is given, or whose class no binding of the caller
   holds. */

/* 5.6: why a connection closed (kpnp_ev_closed.cause), and the reason, text and by_peer its event gives. A newer
   library may give a cause this header does not name; the reason says what the protocol makes of it.
     PEER         the peer's CLOSE: its reason (a client reads a reason it does not know as 1, 5.6) and its text;
                  by_peer 1.
     CALLER       kpnp_server_close or kpnp_client_close: the reason and text given; by_peer 0. A binding that
                  cannot hold a declaration, on a client, is closed this way (see Cannot hold above).
     PROTOCOL     the library found that the peer broke the protocol (KPNP_E_PROTOCOL): reason 1, and the text the
                  library sent in its CLOSE, which names the fault; by_peer 0.
     TIMEOUT      the peer was silent: a pending connection that never received a datagram (4.4), a client's
                  connection that received none in the five seconds after the accepting answer (4.4), or a
                  connection given up for silence (5.6). Reason 0, an empty text, and no CLOSE is sent; by_peer 0.
     CANNOT_HOLD  on a server: the level cannot be served within the client's limits (7.6, 8.4): reason 2, and the
                  text the library sent, which says what was needed; by_peer 0.
     FILE         on a client: an entry with KPNP_MANIFEST_NEEDED that the client does not hold and cannot fetch
                  (12.2): reason 5, and the text the library sent, which names the path; by_peer 0.
     FAULT        this side could not go on for a failure of its own: memory within the limits it stated (the
                  allocator, level_arena_budget) or a step the library could not complete. Reason 1 (5.6), the
                  text the library sent, and close_diag KPNP_DIAG_OWN_FAULT; by_peer 0. The peer broke no rule.
     DEMO         from a demo player only: play ended without a fault of the file's: a record of kind 5, a file cut
                  short or a malformed record header (13), an extension the library lacks, or a limit above the
                  player's; close_diag says which (0 for kind 5); reason 0, by_peer 0. */
enum {
	KPNP_CAUSE_PEER = 1,
	KPNP_CAUSE_CALLER = 2,
	KPNP_CAUSE_PROTOCOL = 3,
	KPNP_CAUSE_TIMEOUT = 4,
	KPNP_CAUSE_CANNOT_HOLD = 5,
	KPNP_CAUSE_FILE = 6,
	KPNP_CAUSE_FAULT = 7,
	KPNP_CAUSE_DEMO = 8
};

/* Once per connection, with the event that ends it (closed, or replaced): who the peer was and what the
   connection did. Given by pointer at the library's own size; valid until the next non-const call on the object.
   How it ended (reason, text, cause, by_peer) is in the closed event; a replaced connection ended by the peer's
   fresh attempt (4.4). */
typedef struct kpnp_conn_summary {
	uint32_t size;                  /* the library's sizeof */
	uint32_t pad;
	kpnp_time_us closed;            /* when the connection ended: the five seconds of 5.6 run from here */
	const kpnp_conn_stats *stats;   /* at the library's own size, as they stood when the event was queued */
	const kpnp_addr *peer;          /* the address the engine gave (a server); NULL on a client */
	const kpnp_ext_info *ext;       /* the extensions in use, strided (kpnp_strided_at) */
	size_t ext_count;
	kpnp_span software;             /* the peer's "software" text, or empty */
	const uint64_t *diag_counts;    /* diag_counts[d]: how often code d was found; entry 0 is zero */
	size_t diag_code_count;         /* the entries of diag_counts: kpnp_diag_count() + 1 */
	kpnp_proto_ver version;
	uint32_t close_diag;            /* the KPNP_DIAG_* code that ended the connection (a protocol error found here,
	                                   a giving up, a fault of this side's own, or the end of a demo's play, 13),
	                                   else 0 */
} kpnp_conn_summary;

/* 5.6: a connection closed: the reason on the wire, the text for the user, the connection's summary, the cause (a
   KPNP_CAUSE_* value), and by_peer, which is 1 for KPNP_CAUSE_PEER and 0 for every other cause. */
typedef struct kpnp_ev_closed {
	kpnp_close_reason reason;
	kpnp_span text;
	const kpnp_conn_summary *summary;
	size_t pad;
	uint32_t cause;
	uint32_t by_peer;
} kpnp_ev_closed;

/* A diagnostic (kpnp/diag.h): a fault the library noticed and survived, the protocol error it closed for, or the
   reason it gave the connection up. diag is its KPNP_DIAG_* code (kpnp_diag_info_of gives its name, section,
   requirement and kind); code is the kpnp_result behind it; text is a line for a person that can name the fault's
   values; msg_type is the message's type when has_msg_type is 1. The connection is the event's. */
typedef struct kpnp_ev_diag {
	kpnp_msg_type msg_type;
	kpnp_span text;
	kpnp_result code;
	uint32_t diag;
	uint32_t has_msg_type;
	uint32_t pad;
} kpnp_ev_diag;

/* 4.5, 4.7: what the peer stated in its HELLO; ext is an array of ext_count kpnp_ext_info, strided by the size of
   its first element (kpnp_strided_at). limits points at the peer's limits as they stand now: its rate and
   snap_interval follow each later PARAM (4.6), so read them when the event is taken. A demo player's
   KPNP_CEV_CONNECTED shows the values after the PARAM a recording begun in a level starts with, since that record
   plays before the event can be taken. */
typedef struct kpnp_ev_hello {
	const kpnp_limits *limits;
	kpnp_span software;
	const kpnp_ext_info *ext;
	size_t ext_count;
} kpnp_ev_hello;

/* 4.6: the peer changed its rate, its snapshot interval, or both. */
typedef struct kpnp_ev_param {
	kpnp_rate rate;
	kpnp_dur_us snap_interval;
	uint32_t has_rate;
	uint32_t has_snap_interval;
} kpnp_ev_param;

/* The server's events (kind), each with the section that gives it. */
enum {
	KPNP_SEV_CONNECTED = 1,  /* 4.5, 4.7 */
	KPNP_SEV_CLOSED = 2,     /* 5.6; also a pending connection that timed out (4.4) */
	KPNP_SEV_REPLACED = 3,   /* 4.4 */
	KPNP_SEV_ENTER = 4,      /* 11.1 */
	KPNP_SEV_INPUT = 5,      /* 10 */
	KPNP_SEV_COMMAND = 6,    /* 10: delivered after the hold */
	KPNP_SEV_USERINFO = 7,   /* 10 */
	KPNP_SEV_CEVENT = 8,     /* 9.5 */
	KPNP_SEV_FILE_NEED = 9,  /* 12.3: after a FILEREQ, at kpnp_server_poll while stream 1 has room. Answer with at most
	                            max_bytes from offset with kpnp_server_file_bytes, or with kpnp_server_file_fail. A
	                            need not answered leaves the transfer waiting; a newer request, or a new level,
	                            replaces it, and an answer to the older is KPNP_E_STATE. */
	KPNP_SEV_PARAM = 10,     /* 4.6 */
	KPNP_SEV_DIAGNOSTIC = 11
};

typedef struct kpnp_server_event {
	uint32_t size;
	uint32_t kind;
	kpnp_conn_id conn;
	uint32_t pad;
	union {
		kpnp_ev_hello connected;
		kpnp_ev_closed closed;
		struct {
			const kpnp_conn_summary *summary;   /* the old connection's */
			kpnp_conn_id old_conn;
			uint32_t pad;
		} replaced;
		struct {
			kpnp_level_serial serial;
		} enter;
		struct {
			kpnp_cmd_num cmd;
			kpnp_span row;
		} input;
		struct {
			kpnp_cmd_num after;
			/* The console command as the client sent it (10), not interpreted by the library. A server built from
			   a protocol 32 engine should ignore, in its own command handling, the commands that drive protocol
			   32's sign-on and file transfer ("new", "configstrings", "baselines", "begin", "download", "nextdl",
			   "download5", "nextdl2"). */
			kpnp_span text;
		} command;
		struct {
			kpnp_span text;
		} userinfo;
		struct {
			kpnp_cmd_num after;
			kpnp_span row;
			kpnp_class_id cls;
			uint32_t pad;
		} cevent;
		struct {
			kpnp_level_serial serial;
			kpnp_file_off offset;
			size_t max_bytes;
			size_t pad;
			kpnp_entry_ix entry;
			uint32_t pad_end;
		} file_need;
		kpnp_ev_param param;
		kpnp_ev_diag diagnostic;
	} u;
} kpnp_server_event;

/* The client's events (kind), each with the section that gives it. */
enum {
	KPNP_CEV_CONNECTED = 1,   /* 4.5, 4.7 */
	KPNP_CEV_CLOSED = 2,      /* 5.6; the attempt is over (see Attempts above) */
	KPNP_CEV_LEVEL = 3,       /* 7.1 */
	KPNP_CEV_CLASS = 4,       /* 7.2: kpnp_client_class_field lists its fields */
	KPNP_CEV_TABLE = 5,       /* 7.5 */
	KPNP_CEV_TABLE_SET = 6,   /* 7.5 */
	KPNP_CEV_BASELINE = 7,    /* 8.5 */
	KPNP_CEV_FILE_WANT = 8,   /* 12.2: answer with kpnp_client_file_answer. From a demo player: the recording's
	                             manifest, for information; no answer is taken */
	KPNP_CEV_FILE_HTTP = 9,   /* 12.4: answer with file_bytes, file_done or file_fail */
	KPNP_CEV_FILE_DATA = 10,  /* 12.3: write under a temporary name */
	KPNP_CEV_FILE_DONE = 11,  /* 12.5: size and hash matched */
	KPNP_CEV_FILE_FAILED = 12,
	KPNP_CEV_READY = 13,      /* 11.1: load the level, then call kpnp_client_enter */
	KPNP_CEV_SNAPSHOT = 14,   /* 8.1: read the rows with kpnp_client_snapshot_read */
	KPNP_CEV_EVENT = 15,      /* 9.1 */
	KPNP_CEV_GAME_BYTES = 16, /* 9.2, 9.3 */
	KPNP_CEV_PARAM = 17,      /* 4.6 */
	KPNP_CEV_DIAGNOSTIC = 18,
	KPNP_CEV_FILE_RESUME = 19 /* 12.3: give the bytes held with kpnp_client_file_bytes, or kpnp_client_file_fail
	                             when they cannot be read */
};

/* demo_time: from the demo player, the time of the record the event came from, since the start of the demo (13);
   zero from a client. */
typedef struct kpnp_client_event {
	uint32_t size;
	uint32_t kind;
	kpnp_dur_us demo_time;
	union {
		kpnp_ev_hello connected;
		kpnp_ev_closed closed;
		struct {
			kpnp_level_serial serial;
			kpnp_dur_us tick_len;
			uint64_t flags; /* KPNP_LEVEL_DEMO, KPNP_LEVEL_OPEN */
			kpnp_span map;
			kpnp_span title;
			kpnp_span move_id;
			kpnp_entity player;
			kpnp_gamedir game;
			kpnp_name movement;
			uint8_t pad[2];
		} level;
		struct {
			uint64_t kind; /* a KPNP_KIND_* value, or a kind this document does not define (7.2) */
			size_t field_count;
			size_t pad;
			kpnp_class_id id;
			uint32_t bound; /* 1 when a binding of the caller holds the class */
			kpnp_name name;
			uint8_t pad_end[7];
		} cls;
		struct {
			uint64_t entries;
			uint64_t length;
			kpnp_table_id id;
			kpnp_name name;
			uint8_t pad[3];
		} table;
		struct {
			kpnp_table_id table;
			kpnp_table_ix index;
			kpnp_span value;
		} table_set;
		struct {
			kpnp_entity entity;
			kpnp_class_id cls;
		} baseline;
		struct {
			kpnp_level_serial serial;
			uint64_t file_size;
			uint64_t flags; /* KPNP_MANIFEST_NEEDED, KPNP_MANIFEST_IN_BAND */
			kpnp_entry_ix entry;
			kpnp_sha256 hash;
			kpnp_manifest_path path; /* kpnp_path_check makes the path the client may use */
			uint8_t pad[3];
		} file_want;
		/* 12.4: fetch the entry's file with a GET of base_url followed by the 64 lower-case hexadecimal digits of
		   hash. The fetch is of the whole file and always starts at offset 0, whatever from the answer gave: the
		   caller drops what it held of the entry, gives the bytes from offset 0 with kpnp_client_file_bytes, and
		   ends with kpnp_client_file_done or kpnp_client_file_fail. A late bytes, done or fail of an earlier GET
		   names that GET's url and is KPNP_E_STATE; 0 names no GET. */
		struct {
			kpnp_level_serial serial;
			uint64_t file_size;
			kpnp_span base_url;
			kpnp_entry_ix entry;
			uint32_t url; /* which base URL, 1 to 4, in the order the server gave them: give it back in
			                 kpnp_file_ref and kpnp_file_chunk */
			kpnp_sha256 hash;
		} file_http;
		struct {
			kpnp_level_serial serial;
			kpnp_file_off offset;
			kpnp_span data;
			kpnp_entry_ix entry;
			uint32_t pad;
		} file_data;
		struct {
			kpnp_level_serial serial;
			kpnp_entry_ix entry;
			uint32_t pad;
		} file_done;
		/* 12.2-12.4: the entry cannot be had (no way to fetch it, or every way failed); for an entry with
		   KPNP_MANIFEST_NEEDED a KPNP_CEV_CLOSED event follows, unless a LEVEL is read first
		   (kpnp_file_answer). why: a line for a person saying what ended it: no source, a path a client may not
		   use, the server's refusal, more bytes than the size, a SHA-256 that differs, or every base URL
		   failed. */
		struct {
			kpnp_level_serial serial;
			kpnp_span why;
			kpnp_entry_ix entry;
			uint32_t pad;
		} file_failed;
		/* 12.3, 12.5: a fetch of the entry resumes in-band from "from": give the bytes held of it, from offset 0
		   to from, with kpnp_client_file_bytes, so that the whole file is checked, or call kpnp_client_file_fail,
		   and it is fetched from offset 0. */
		struct {
			kpnp_level_serial serial;
			kpnp_file_off from;
			kpnp_entry_ix entry;
			uint32_t pad;
		} file_resume;
		struct {
			kpnp_level_serial serial;
		} ready;
		struct {
			kpnp_snap_num number;
			kpnp_tick tick;
			kpnp_cmd_num input_applied;
			kpnp_snap_num base;         /* 8.3: the number of the snapshot it was built on, 0 for none: an entity
			                               with no record in it is as that snapshot has it (8.4). That snapshot can
			                               be read while the client still holds it */
			kpnp_span vis;
			size_t entities;            /* the entities it holds: the capacity kpnp_client_snapshot_read needs */
			size_t pad;
			kpnp_class_id player_class; /* 7.2, 8.2: a level can have several player classes */
			uint32_t pad_end;
		} snapshot;
		struct {
			kpnp_tick tick;
			kpnp_cmd_num predicted; /* zero when none */
			kpnp_span row;
			kpnp_class_id cls;
			uint32_t pad;
		} event;
		struct {
			kpnp_span unit;
			uint32_t kind; /* a KPNP_GB_* value */
			uint32_t pad;
		} game_bytes;
		kpnp_ev_param param;
		kpnp_ev_diag diagnostic;
	} u;
} kpnp_client_event;

/* ---- server ----
   Every function takes the object first and returns a kpnp_result unless shown.

   A level (7.1, 11.1): kpnp_server_level_begin starts it for the whole server and discards the declarations,
   tables and rows of the level before; the classes, tables, table entries, baselines and manifest given after it
   belong to the new level. Then kpnp_server_level, once for each connection, sends that connection LEVEL, the
   declarations and READY. READY needs the class of kind 4 and at least one class of kind 2 (7.2, 11.1): until both
   are declared kpnp_server_level refuses with KPNP_E_STATE and sends nothing. Classes of kinds 1, 2, 3 and 5 and
   table entries given after a connection's kpnp_server_level reach it after READY (7.2). The declare calls
   (kpnp_server_classes, kpnp_server_tables, kpnp_server_table_set, kpnp_server_baseline) return KPNP_E_LIMIT when
   the level has had 2^32 - 1 declarations. Once kpnp_server_level has queued the next level for a connection,
   nothing of the level before is sent to it (11.2). What the library held to send it reliably is queued on stream
   0 before the LEVEL and is delivered. What it held to send it unreliably is dropped and counted in
   kpnp_conn_stats.direct_dropped, and so is every direct message of the level before still waiting (snapshot
   parts, events, units). A call that is refused drops nothing. Snapshot and command numbers run on across levels,
   and no snapshot of the level before is a base. A server that restarts, or changes its game directory, closes
   each connection with kpnp_server_close and KPNP_CLOSE_RESTART (11.3), where it would send a protocol 32 client
   the reconnect message; each client then connects again with a new kpnp_client. */

/* 4.2: creates a server. On failure *out is NULL and nothing is held. */
KPNP_API kpnp_result kpnp_server_create(const kpnp_server_config *cfg, kpnp_server **out);
/* Frees everything the server holds; NULL is accepted. */
KPNP_API void kpnp_server_destroy(kpnp_server *s);
/* 4.1-4.4: the engine's connect request, answered in ans. Whether the level is open (4.3) is the KPNP_LEVEL_OPEN
   bit of the current level: before the first kpnp_server_level_begin there is none, and the call is KPNP_E_STATE.
   A request that does not begin with the four bytes FF FF FF FF (a connectionless packet of protocol 32) is
   KPNP_E_INVALID. KPNP_E_RANDOM: the random port failed while choosing an identifier; no connection is taken or
   ended by the request and ans is untouched, so the engine may answer as protocol 32 would or not at all.
   KPNP_E_LIMIT: the pending table, the connection table or the quarantine has no room for a new connection; no
   connection is taken or ended by the request and ans is untouched, and the engine answers as protocol 32 does for
   a full server (4.2). Time passes all the same: a pending connection whose five seconds are over ends. */
KPNP_API kpnp_result kpnp_server_connect(kpnp_server *s, const kpnp_connect_req *req, kpnp_time_us now,
                                         kpnp_connect_ans *ans);
/* 4.2: forgets a connection that was accepted but never used; its id is dead at once, with no event, and its
   number is not given to another connection for five seconds (see Connections above). KPNP_E_STATE once the
   connection has received a datagram: use kpnp_server_close. */
KPNP_API kpnp_result kpnp_server_cancel(kpnp_server *s, kpnp_conn_id c);
/* 5.1, 5.2: a datagram that arrived at the engine's socket. KPNP_NOT_MINE: protocol 32's; KPNP_DISCARDED: dropped as
   5.1 says, or, while messages of its connection wait for the caller to take events, when it holds a message for the
   session or more stream bytes than the connection can hold beside them (6.4). A datagram that breaks the protocol
   on one connection is not reported by the result: that connection is closed (its CLOSE datagrams queued for
   kpnp_server_poll; KPNP_SEV_CLOSED with reason 1 follows them) and the call returns KPNP_OK, because the other
   connections are not affected. KPNP_E_NOMEM: the first datagram a pending connection receives gives it its memory
   (conn_arena_budget bytes, 4.2), and the allocator had none; the connection stays pending, as if the datagram had
   not arrived, and a later datagram may succeed. */
KPNP_API kpnp_result kpnp_server_datagram(kpnp_server *s, const kpnp_addr *from, kpnp_span d, kpnp_time_us now);
/* 7.1: starts a level for every connection (see above). On failure the level before stays current: its
   declarations, tables, baselines, manifest and rows are kept as they were. A game directory or a movement name
   that LEVEL cannot carry (7.1) is KPNP_E_INVALID. */
KPNP_API kpnp_result kpnp_server_level_begin(kpnp_server *s, const kpnp_level_desc *d);
/* 7.2: declares classes of the current level: all of them, or none when one is refused. A binding that cannot hold
   its field is KPNP_E_CANNOT_HOLD (kpnp_field_bind). A class number or name the level already has, or one given
   twice, and a second class of kind 4 are KPNP_E_INVALID. KPNP_E_STATE before the first kpnp_server_level_begin.
   Classes given once kpnp_server_level has sent the current level to a connection reach it on stream 0 after READY,
   in the order of the calls (7.2). A connection whose stated limits (7.6) the class would pass is closed with
   reason 2 (KPNP_CAUSE_CANNOT_HOLD), the text saying what was needed; one whose stream 0 cannot take it now is
   closed for a failure of this side (KPNP_CAUSE_FAULT); the call returns KPNP_OK and the others have it.
   KPNP_E_NOMEM: level_arena_budget cannot hold these classes; none is declared. */
KPNP_API kpnp_result kpnp_server_classes(kpnp_server *s, const kpnp_class_desc *c, size_t n);
/* 7.5: declares configuration tables of the current level: all of them, or none when one is refused. A table
   number the level already has or that is given twice, a number of zero, a name a table cannot have, or entries
   past the range of 4.5 is KPNP_E_INVALID. KPNP_E_STATE before the first kpnp_server_level_begin, and
   once kpnp_server_level has sent the current level to a connection. KPNP_E_NOMEM: level_arena_budget cannot hold
   these tables; none is declared. */
KPNP_API kpnp_result kpnp_server_tables(kpnp_server *s, const kpnp_table_desc *t, size_t n);
/* 7.5: sets one entry of a table. A table the level has not declared, an index at or beyond its entries, a value
   longer than its length or holding a zero byte is KPNP_E_INVALID. KPNP_E_STATE before the first
   kpnp_server_level_begin. KPNP_E_NOMEM: level_arena_budget cannot hold the value; the entry keeps the value it
   had. An entry set once kpnp_server_level has sent the current level to a connection reaches it as a class does
   (kpnp_server_classes): after READY, in the order of the calls. Unlike a class, an entry is not waited for: a snapshot
   or an unreliable event made after the call can reach the client before the TABLESET, and KPNP_CEV_TABLE_SET then
   follows it. A connection whose limits it would pass is closed with reason 2, one whose stream 0 cannot take it is
   closed for a failure of this side, and the call returns KPNP_OK. */
KPNP_API kpnp_result kpnp_server_table_set(kpnp_server *s, kpnp_table_id t, kpnp_table_ix i, kpnp_span value);
/* 8.5: the baseline row of an entity. row may be NULL only when the class's row size is 0: entity 0, a class the
   level has not declared or not of kind 1, a second baseline of the entity, and a NULL row for a class whose rows
   have bytes are KPNP_E_INVALID. KPNP_E_STATE before the first kpnp_server_level_begin. KPNP_E_NOMEM:
   level_arena_budget cannot hold the baseline; nothing is declared. A value its field cannot carry is KPNP_E_RANGE,
   as kpnp_server_tick. A baseline given once kpnp_server_level has sent the current level to a connection reaches
   it as a class does (kpnp_server_classes). A baseline is not sent to a connection whose max_entities is at or
   below the entity's number or the value of one of its entity fields (encoding 5; 7.6, REQ-LIMIT-001), with the
   level or after (8.5 makes a baseline optional). A record of that entity is then never started from it: it
   starts from zero, and a snapshot that sends such a value still closes the connection. A record of the entity
   starts from its baseline only when the connection has acknowledged stream 0 to the end of that BASELINE (8.5),
   the entity is of the baseline's class, and the record is shorter that way. */
KPNP_API kpnp_result kpnp_server_baseline(kpnp_server *s, kpnp_entity e, kpnp_class_id cls, const void *row);
/* 12.1: manifest entries of the current level, numbered on from the entries given before: all of them, or none when
   one is refused. The game lists the map file (12.1). KPNP_E_STATE before the first kpnp_server_level_begin, or once
   kpnp_server_level has sent the current level to a connection, as kpnp_server_tables: the manifest goes with the
   level, before READY. KPNP_E_INVALID: flag bits other than KPNP_MANIFEST_NEEDED and KPNP_MANIFEST_IN_BAND, or a path
   equal to another entry's when ASCII letter case is ignored. KPNP_E_LIMIT: the entries would take more than the
   server's max_manifest in MANIFEST bodies, or the level would hold 2^32 - 1 entries. KPNP_E_NOMEM:
   level_arena_budget cannot hold them. The MANIFEST bodies also carry their counts: a client whose max_manifest they
   pass is closed by kpnp_server_level with reason 2. */
KPNP_API kpnp_result kpnp_server_manifest(kpnp_server *s, const kpnp_manifest_entry *e, size_t n);
/* 7.1, 11.1: sends the current level to one connection, with its player (0: none), and READY (see above): the whole
   of LEVEL, the declarations and READY is queued for the connection, or nothing is. The serial is one more than
   the last this connection was sent. KPNP_E_STATE: the connection has not yet given KPNP_SEV_CONNECTED, no level
   is begun or its classes are not complete (see above), or the connection was sent this level already. A game
   directory other than the one the connection was sent before is KPNP_E_INVALID (7.1). KPNP_E_BUFFER: the
   connection's stream 0 has no room for the whole level now; nothing of the level is queued (what was given to
   the connection before may have gone out first), call again after polling.
   KPNP_E_NOMEM: conn_arena_budget is too small for this level ever to fit. A level whose tables, entries, value
   bytes or classes pass the client's limits (7.6) closes the connection with reason 2 (KPNP_CAUSE_CANNOT_HOLD) and
   returns KPNP_E_CLOSED. The refusals that leave
   the connection as it was (KPNP_E_STATE, KPNP_E_INVALID) are judged before the client's limits: a call that is
   refused closes nothing. */
KPNP_API kpnp_result kpnp_server_level(kpnp_server *s, kpnp_conn_id c, kpnp_entity player);
/* 8.1: the world at one tick, shared by every client. t is above the tick given before in this level (else
   KPNP_E_INVALID); ticks may be skipped. The library takes what it needs before it returns and keeps no pointer into
   world. Row 0 is not read: entity number 0 is not used (8.2). world->count is the capacity of the caller's entity
   array (kpnp_rows): the level's first stored tick fixes it, and a present row at or beyond that count in a later
   tick of the level is KPNP_E_INVALID. A present row whose class the level does not declare, or whose class is not
   of kind 1, is KPNP_E_INVALID. A value in a row that its field cannot carry (a float that is not a finite number, an
   integer the field's 64 bits cannot hold, an index at or beyond its table's entries, a value outside the range the
   registry states for its field, a BYTES length above its room or its field's greatest length) is KPNP_E_RANGE. A
   tick refused is not stored, nothing of it is kept, and the tick before stays the newest. KPNP_E_STATE before the
   first kpnp_server_level_begin. KPNP_E_NOMEM: the tick does not fit tick_store_budget with nothing else kept
   (kpnp_server_config). */
KPNP_API kpnp_result kpnp_server_tick(kpnp_server *s, kpnp_tick t, const kpnp_rows *world);
/* 8.1: the snapshot one client sees of the newest tick. In this order: KPNP_E_INVALID for the arguments (v->visible in
   strictly rising order of entity number: a number given twice is not rising), and nothing is sent; KPNP_E_CLOSED for a
   connection that is not open; KPNP_E_STATE before the client's ENTER for the current level, with no tick of it stored,
   or before the client has acknowledged the declarations the level was sent with (7.2); KPNP_E_INVALID for a player
   class that is not the level's class of kind 2, or one left unbound (its binding was refused when it was declared),
   or a NULL player row for a class whose rows have bytes; KPNP_E_RANGE
   for a value of the player row that its field cannot carry (as kpnp_server_tick): no snapshot is made for that
   connection at this tick, and nothing else changes; KPNP_E_BUFFER when stream 0 has no room for the PARAM (below), and
   no snapshot is made. A PARAM queued by this call stays queued when the snapshot is then not made. Then an entity
   number in visible, or the value of an entity field this snapshot would send, at or above the client's max_entities
   closes that connection with reason 2 (KPNP_CAUSE_CANNOT_HOLD, 7.6) and returns KPNP_E_CLOSED; KPNP_E_NOMEM when
   tick_store_budget cannot keep this snapshot now (none is made; the connection stays); else KPNP_OK, also when room or
   credit let fewer parts go than the snapshot has (8.4: the rest is held back). With a base a snapshot has at most four
   parts. What does not fit waits, in this order: an entity whose "event" is due goes first; then one whose turn came
   while its base already held its newest row; then an entity first sent in a snapshot the client has not yet
   acknowledged, which is sent again until it has; then the one that has waited the most snapshots, ties to the lower
   entity number. An entity held back is shown as the snapshot's base has it; the base member of its
   KPNP_CEV_SNAPSHOT event names that snapshot (0 for none). The base is a round trip old, so the client can see such an entity go back: by one snapshot fewer than the snapshot is from its base, or, when it was
   dropped before the client acknowledged it, to its row from before it was sent. An entity that has stopped changing
   shows its last row from its next turn on. A record that is held back loses its "event" (16). The player record is
   never held back. With no base the same entities, those of the highest numbers, are left out each time. When
   tick_store_budget does not hold what this order needs, the highest numbers are left out, as with no base. An entity
   in visible that the newest tick does not hold is left out. The PARAM that states the interval goes on stream 0 before
   the SNAP (4.6): kpnp_server_param queues its PARAM at the call; kpnp_server_snapshot queues one only for an interval
   the client has not been told: before the connection's first snapshot, before the first after a level of another tick
   length changed the interval in whole ticks, and before the first after a client's "snap_usec" changed it. The
   interval kpnp_server_param gave stands across levels, taken up to whole ticks of a level of another tick length (and
   told again there), and a client's "snap_usec" no longer changes it. */
KPNP_API kpnp_result kpnp_server_snapshot(kpnp_server *s, kpnp_conn_id c, const kpnp_view *v);
/* 8.1, 4.6: whether a snapshot for the connection is due, so that the engine builds a view only when one is wanted. due
   is true when the client has sent ENTER for the current level (11.1), a tick of it is stored, the client has
   acknowledged the level's declarations, and either no snapshot of this level has been made for the connection or
   the newest tick is at least its interval, in ticks, after the tick of the last one. The interval is the one
   kpnp_server_param gave, else the client's "snap_usec" taken up to whole ticks of the level, one tick at least;
   the PARAM that states it goes as kpnp_server_snapshot says. due is advice: kpnp_server_snapshot does not require
   it. now is not read: the interval is counted in ticks. */
KPNP_API kpnp_result kpnp_server_snapshot_due(const kpnp_server *s, kpnp_conn_id c, kpnp_time_us now, bool *due);
/* The statistics of a live connection: out->size is the caller's sizeof, a multiple of 8, and the library fills the
   members within it. O(1), no allocation, safe to call every frame. KPNP_E_CLOSED for a dead id. A connection that has
   ended but whose ending event the caller has not taken gives its counters as they stood when that event was
   queued; a pending connection gives zeros with its opened and age. */
KPNP_API kpnp_result kpnp_server_conn_stats(const kpnp_server *s, kpnp_conn_id c, kpnp_conn_stats *out);
/* 9.1: an event for one client. A value its field cannot carry, and an entity number at or above the client's
   max_entities, is KPNP_E_RANGE, as kpnp_server_tick. A class the level has not declared or not of kind 3, a NULL
   row for a class whose rows have bytes, and a "predicted" above the newest command the library has given in a
   KPNP_SEV_INPUT event for that connection are KPNP_E_INVALID. KPNP_E_STATE: the connection has not been sent the
   current level (kpnp_server_level). Before the client's ENTER for it (11.1) a reliable one is queued on stream 0,
   behind READY, and an unreliable one is not sent: the call returns KPNP_OK and counts KPNP_DIAG_NOT_ENTERED.
   KPNP_E_BUFFER: stream 0 or the direct queue has no room now; nothing is queued. KPNP_E_LIMIT: the record does
   not fit an EVENT the client's max_message allows. KPNP_E_NOMEM: the level's memory for the connection (its level
   block, kpnp_server_config) cannot hold the events' bodies; nothing is queued. */
KPNP_API kpnp_result kpnp_server_send_event(kpnp_server *s, kpnp_conn_id c, const kpnp_event_out *e);
/* 9.2, 9.3: legacy or game data bytes for one client, one unit a call. KPNP_E_STATE: the connection has not been sent
   the current level (kpnp_server_level), or a newer level has begun since. An empty unit is KPNP_OK and sends
   nothing. A unit is judged by its first byte, a KPNP_GB_GAMEDATA one by the byte protocol 32 would have written
   first (9.2, 9.3): a unit whose first byte is 9 closes the connection with reason 0, and 10 with reason 6, and the
   call returns KPNP_OK; a unit whose first byte 9.2 does not list is not sent and the call returns KPNP_E_INVALID,
   which counts KPNP_DIAG_UNIT_REFUSED and may queue its diagnostic event: the one exception to Failure above, which
   leaves the object as it was. A KPNP_GB_GAMEDATA unit whose first item its reader refuses (9.3) is KPNP_E_INVALID,
   with nothing counted. Nothing past the first byte (for KPNP_GB_GAMEDATA, the first item) is read: a stuffed text
   (13) is sent whatever its text says. The stuffed text of protocol 32's own sign-on and level change is not for a
   KPNP connection (9.4); the engine's code that composes it does not hand it over here. Before the client's ENTER
   for the level (11.1) a reliable unit is queued on stream 0, behind READY, and an unreliable one is not sent: the call returns KPNP_OK and counts KPNP_DIAG_NOT_ENTERED. KPNP_E_LIMIT:
   the unit's message would pass the client's max_message. KPNP_E_BUFFER: stream 0, or for an unreliable unit the
   direct queue, has no room for it now; nothing is queued. An unreliable unit not sent within the larger of the
   client's snapshot interval and one tick of the level is dropped. Units sent the same way may be joined into one
   message; their order is kept. KPNP_E_NOMEM is not a result of this call: when the level's memory cannot hold the
   buffers that join units, the unit is sent alone. Refusing LEGACY units on a level that is not open (REQ-LEGACY-006)
   is the engine's: the library does not judge it. */
KPNP_API kpnp_result kpnp_server_game_bytes(kpnp_server *s, kpnp_conn_id c, const kpnp_game_bytes *g);
/* 4.6: changes the rate or the snapshot interval of one client. Returns KPNP_E_STATE before KPNP_SEV_CONNECTED or (when
   has_snap_interval is 1) before kpnp_server_level. KPNP_E_BUFFER: the connection's stream 0 has no room for the PARAM
   now; nothing is queued, call again after polling. kpnp_server_param queues its PARAM at the call; when
   kpnp_server_snapshot queues one is said there. */
KPNP_API kpnp_result kpnp_server_param(kpnp_server *s, kpnp_conn_id c, const kpnp_param_change *p);
/* 12.3: bytes of a file the client asked for, answering KPNP_SEV_FILE_NEED. KPNP_E_STATE: not the next bytes of the
   transfer the event asked for (a newer request, a new level, or no need outstanding). KPNP_E_INVALID: no data, or
   more than is left of the file, or a url other than 0. KPNP_E_BUFFER: more than max_bytes; nothing is sent.
   KPNP_E_CLOSED: the connection is not open. */
KPNP_API kpnp_result kpnp_server_file_bytes(kpnp_server *s, kpnp_conn_id c, const kpnp_file_chunk *b);
/* 12.3: the file cannot be read, answering KPNP_SEV_FILE_NEED. KPNP_E_STATE as kpnp_server_file_bytes. KPNP_E_BUFFER:
   no room now; call it again after kpnp_server_poll. */
KPNP_API kpnp_result kpnp_server_file_fail(kpnp_server *s, kpnp_conn_id c, const kpnp_file_ref *f);
/* 5.6: closes a connection with a reason and a text of at most KPNP_CLOSE_TEXT_MAX bytes: a KPNP_CLOSE_* reason, or
   a number of the block of an extension active on the connection (KPNP_EXT_BASE_MIN and up, 4.7). 8 to 63 are
   KPNP_E_INVALID, and so is a number from KPNP_EXT_BASE_MIN up that lies in no active extension's block. The
   KPNP_SEV_CLOSED event that follows has cause KPNP_CAUSE_CALLER and follows the CLOSE datagrams. */
KPNP_API kpnp_result kpnp_server_close(kpnp_server *s, kpnp_conn_id c, kpnp_close_reason r, const char *text);
/* 5.5: the next datagram for a connection, or KPNP_EMPTY; *to is the address to send it to. KPNP_E_BUFFER: out->buf
   is smaller than the datagram; out->len is set to the room it needs, and the datagram is kept for the next poll.
   A poll can queue events (see Polling above). */
KPNP_API kpnp_result kpnp_server_poll(kpnp_server *s, kpnp_conn_id c, kpnp_time_us now, kpnp_outgoing *out,
                                      kpnp_addr *to);
/* The next event, or KPNP_EMPTY. */
KPNP_API kpnp_result kpnp_server_next_event(kpnp_server *s, kpnp_server_event *ev);
/* The time from which a poll has work to do, a time-out included; KPNP_TIME_NEVER when there is none. */
KPNP_API kpnp_time_us kpnp_server_wake(const kpnp_server *s);

/* ---- client ----
   Sending. kpnp_client_enter, kpnp_client_console, kpnp_client_userinfo and kpnp_client_param return KPNP_E_STATE
   before KPNP_CEV_CONNECTED. KPNP_E_BUFFER: stream 0 has no room for the message now; nothing is queued, call
   again after polling.

   Levels. 12.2-12.4: a LEVEL ends every offer and fetch of the level before, and the close for an entry of it that
   was lost and not yet closed for, with no event: stop any GET of it. A FILEDATA of the level before may still
   arrive; it is counted (KPNP_DIAG_FILEDATA_STALE), not given. */

/* 4.1: creates a client, for one connection attempt (see Attempts above). On failure *out is NULL and nothing is
   held. */
KPNP_API kpnp_result kpnp_client_create(const kpnp_client_config *cfg, kpnp_client **out);
/* Frees everything the client holds; NULL is accepted. */
KPNP_API void kpnp_client_destroy(kpnp_client *c);
/* 7.2, 8.2: where the fields of the classes of a kind live in the caller's rows: all of the bindings, or none when
   one is refused. Legal from create until the first kpnp_client_connect_word; later it is KPNP_E_STATE. A kind and
   class name bound by an earlier call or twice in this one, and a kind bound twice with class_name NULL, are
   KPNP_E_INVALID. Each CLASSDEF the client reads is judged against the binding that names its kind and name, else
   the one of its kind with class_name NULL; the KPNP_CEV_CLASS event says whether that binding holds the class.
   KPNP_E_NOMEM: the allocator has no room for the bindings; none is kept. */
KPNP_API kpnp_result kpnp_client_bind(kpnp_client *c, const kpnp_class_bind *b, size_t n);
/* 4.1: the connect word, or word->len 0 when no word is to be sent. text excludes the space before the word: the
   caller inserts one space and text before the line feed that ends the request (kpnp_word). request_len is the
   size of the connect request without the word, as 4.1 counts it: every byte of its UDP payload, from the first of
   the four bytes of all ones to the last, a line feed that ends it included. A word is given only when the request
   with the space and the word is at most KPNP_CONNECT_REQ_MAX bytes. May be called again until the accepting
   answer is read; the latest call decides whether the word was left out. */
KPNP_API kpnp_result kpnp_client_connect_word(kpnp_client *c, size_t request_len, kpnp_word *word);
/* 4.3: a line the engine received while it waits for the server's answer. KPNP_E_STATE before
   kpnp_client_connect_word. KPNP_AOUT_IGNORED: nothing changes (an answer that is not client_connect, a print
   that is no refusal or that asking again can cure, any line once a datagram has been received, any line once a
   close is under way). KPNP_AOUT_KPNP: the connection is open and its HELLO queued for kpnp_client_poll; if no
   datagram is received in the five seconds that follow, a KPNP_CEV_CLOSED event (KPNP_CAUSE_TIMEOUT, reason 0)
   ends it and no CLOSE is sent (4.4). The same accept-line again before the first datagram is ignored; any other
   is KPNP_AOUT_ABANDON, and so is an accept-line when the word was left out. A plain client_connect is
   KPNP_AOUT_P32 until a datagram has been received. KPNP_AOUT_STOP only for a refusal (4.3). */
KPNP_API kpnp_result kpnp_client_answer(kpnp_client *c, const kpnp_answer_in *in, kpnp_time_us now,
                                        kpnp_answer_out *out);
/* 5.1: a datagram from the server. The engine gives only datagrams from the server's address and port (5.2).
   KPNP_NOT_MINE: the first four bytes are all ones, a connectionless packet of protocol 32. KPNP_DISCARDED: dropped
   as 5.1 says, or, while messages wait for the caller to take events, when it holds a message for the session or
   more stream bytes than the connection can hold beside them (6.4). KPNP_E_STATE before the accepting answer.
   KPNP_E_PROTOCOL: the server broke the protocol and the connection is closed (see Failure above). KPNP_E_NOMEM: the
   allocator or level_arena_budget could not hold what the level declares; the connection is closed with reason 1 as
   for KPNP_E_PROTOCOL, cause KPNP_CAUSE_FAULT. A protocol error found later, from a backlog, is reported by the
   CLOSED event only. */
KPNP_API kpnp_result kpnp_client_datagram(kpnp_client *c, kpnp_span d, kpnp_time_us now);
/* 7.2: field index of a class of the current level, as the CLASSDEF declared it, in field order. KPNP_EMPTY when
   index is at or beyond the class's field count; KPNP_E_STATE for a class the current level has not declared. The
   caller sets out->size. */
KPNP_API kpnp_result kpnp_client_class_field(const kpnp_client *c, kpnp_class_id cls, size_t index,
                                             kpnp_field_info *out);
/* The statistics of the connection, as kpnp_server_conn_stats. KPNP_E_STATE before the accepting answer: there is
   no connection yet. KPNP_E_CLOSED once the attempt has ended and its closed event has been taken, or ended without
   one (KPNP_AOUT_P32, KPNP_AOUT_ABANDON, KPNP_AOUT_STOP). */
KPNP_API kpnp_result kpnp_client_conn_stats(const kpnp_client *c, kpnp_conn_stats *out);
/* 11.1: the level is loaded; the client may be sent snapshots. KPNP_E_STATE before the KPNP_CEV_READY event of level
   s has been queued, for another level, and once the ENTER of s is sent. */
KPNP_API kpnp_result kpnp_client_enter(kpnp_client *c, kpnp_level_serial s);
/* 10: a movement command, as a row of the bound input class; *num is the number it was given. KPNP_E_STATE before
   KPNP_CEV_CONNECTED, before the first LEVEL, or for a level whose input class no binding of the caller holds;
   KPNP_E_CLOSED once the connection is closing. Before the client's ENTER for the level (11.1) the command is given
   its number and an INPUT with a count of zero goes in its place (REQ-INPUT-014): the command itself is not sent. A
   value its field cannot carry is KPNP_E_RANGE, as kpnp_server_tick, and so is a command when the numbers run out.
   KPNP_E_LIMIT: the command alone does not fit a datagram of the server's. KPNP_E_BUFFER: the direct queue has no
   room for its INPUT now. KPNP_E_NOMEM: the level arena cannot hold the commands kept. Nothing is queued, and no
   number given, on a refusal. */
KPNP_API kpnp_result kpnp_client_command(kpnp_client *c, const void *cmd_row, kpnp_time_us now, kpnp_cmd_num *num);
/* 10: a console command for the server, at most KPNP_COMMAND_TEXT_MAX bytes. The text is game text: the library sends
   it as given and refuses none for what it says. */
KPNP_API kpnp_result kpnp_client_console(kpnp_client *c, const char *text);
/* 10: the client's user information, at most KPNP_USERINFO_MAX bytes, sent as given (game text). */
KPNP_API kpnp_result kpnp_client_userinfo(kpnp_client *c, const char *text);
/* 9.5: an event the client sends. KPNP_E_STATE before the CLASSDEF of the class has been read; it may be sent
   before ENTER (9.5). KPNP_E_CANNOT_HOLD: the class was declared but no binding of the caller holds it (its
   KPNP_CEV_CLASS event gave bound 0); nothing is queued. KPNP_E_BUFFER: no room now, on stream 0 for a reliable one
   (or one larger than a direct message may be), in the direct queue for an unreliable one; nothing is queued, call
   again after polling. KPNP_E_LIMIT: with this record the client would send more records of the class than its rate
   in one second, counted at the latest now the client was given, or the CEVENT would pass 4096 bytes (the most the
   client writes one in) or the server's max_message; nothing is queued. The library may refuse a record the rate
   would just allow, never the reverse. A value its field cannot carry is KPNP_E_RANGE. KPNP_E_NOMEM: the level
   arena cannot hold the class's count of what was sent. */
KPNP_API kpnp_result kpnp_client_cevent(kpnp_client *c, const kpnp_cevent_out *e);
/* 4.6: changes the client's rate or snapshot interval. */
KPNP_API kpnp_result kpnp_client_param(kpnp_client *c, const kpnp_param_change *p);
/* The four file calls below return KPNP_E_BUFFER when the client holds as many events as it can and the caller has
   not taken them: nothing changes; take events with kpnp_client_next_event and call again. */
/* 12.2-12.4: the answer to KPNP_CEV_FILE_WANT for one entry (kpnp_file_answer). KPNP_E_STATE: before
   KPNP_CEV_CONNECTED, for a serial that is not the current level's, or for an entry not offered yet or answered
   already. KPNP_E_INVALID: an entry the manifest does not have, or from past its size. */
KPNP_API kpnp_result kpnp_client_file_answer(kpnp_client *c, const kpnp_file_answer *a);
/* 12.4, 12.3: bytes of the entry's file, from offset 0 on, in order: answering KPNP_CEV_FILE_HTTP, the bytes the
   GET gives; answering KPNP_CEV_FILE_RESUME, the bytes held. KPNP_DISCARDED: they would pass the entry's size; none
   is taken and that fetch is over: stop the GET, and call neither kpnp_client_file_done nor kpnp_client_file_fail
   for it; the library goes on to the next source. KPNP_E_STATE: no such fetch is in progress: a late call, one
   after the level changed, or one after KPNP_DISCARDED, done or fail before the next KPNP_CEV_FILE_HTTP or
   KPNP_CEV_FILE_RESUME is taken, or one whose url is not the open fetch's (0 for KPNP_CEV_FILE_RESUME).
   KPNP_E_INVALID: an offset that is not the next byte, or held bytes past from. */
KPNP_API kpnp_result kpnp_client_file_bytes(kpnp_client *c, const kpnp_file_chunk *b);
/* 12.4: the HTTP fetch of an entry is complete. KPNP_E_STATE as kpnp_client_file_bytes. */
KPNP_API kpnp_result kpnp_client_file_done(kpnp_client *c, const kpnp_file_ref *f);
/* 12.4: the HTTP fetch of an entry failed; the library falls back to the next base URL, then to 12.3 when the
   entry has KPNP_MANIFEST_IN_BAND, and otherwise gives KPNP_CEV_FILE_FAILED. Answering KPNP_CEV_FILE_RESUME: the
   bytes held cannot be read, and the entry is fetched from offset 0. KPNP_E_STATE as kpnp_client_file_bytes. */
KPNP_API kpnp_result kpnp_client_file_fail(kpnp_client *c, const kpnp_file_ref *f);
/* 5.6: closes the connection with a reason and a text of at most KPNP_CLOSE_TEXT_MAX bytes: a KPNP_CLOSE_* reason,
   or a number of the block of an extension active on the connection (KPNP_EXT_BASE_MIN and up, 4.7); 8 to 63, and
   a number from KPNP_EXT_BASE_MIN up in no active extension's block, are KPNP_E_INVALID. A fault only the engine
   can see in the game's bytes (9.2, 9.3) closes with KPNP_CLOSE_PROTOCOL. The KPNP_CEV_CLOSED event that follows
   has cause KPNP_CAUSE_CALLER. Before the accepting answer nothing is sent and the event follows at once; after it
   the event follows the CLOSE datagrams, or five seconds (5.6), and a close before the first poll gives a first
   datagram that holds only the CLOSE. The library never sends reason 7 itself; the caller keeps REQ-CLOSE-011. */
KPNP_API kpnp_result kpnp_client_close(kpnp_client *c, kpnp_close_reason r, const char *text);
/* 8.1: writes the rows of a snapshot the client holds into the caller's storage. A snapshot the client no longer
   holds (evicted, or never complete) is KPNP_E_STATE; more entities than out->capacity is KPNP_E_BUFFER, with
   out->count set to the number needed and no row written. A bound class among the snapshot's rows whose row_size is
   above out->row_stride is KPNP_E_INVALID, nothing written; the player's row is held to it too, when
   out->player_row is given. A value its member cannot hold (Cannot hold, on a client) is KPNP_E_CANNOT_HOLD: the
   rows already written are then unspecified and the snapshot is not to be used. out->count and out->player_class
   are set on KPNP_OK, KPNP_E_BUFFER and that KPNP_E_INVALID. An entity of a class no binding holds is given its
   class, and its row_stride bytes are zeroed; the player's row is not written when out->player_row is NULL or no
   binding holds its class. A snapshot can be read from its KPNP_CEV_SNAPSHOT event until the client has seen a SNAP
   numbered more than its history above it (8.3), or the next LEVEL. At a LEVEL the client drops its snapshots, and
   counts an incomplete one in kpnp_conn_stats.snaps_incomplete: a KPNP_CEV_SNAPSHOT event left untaken while the
   client goes on past a LEVEL names a snapshot it no longer holds (KPNP_E_STATE). A demo player plays no record
   while such an event waits. The "event" member of a row is what that
   snapshot carried: zero for an entity with no record in it (16). */
KPNP_API kpnp_result kpnp_client_snapshot_read(const kpnp_client *c, kpnp_snap_num n, kpnp_rows_out *out);
/* 5.5: the next datagram to send, or KPNP_EMPTY. KPNP_E_BUFFER as kpnp_server_poll: the datagram is kept for the
   next poll. A poll can queue events (see Polling above). KPNP_EMPTY before the accepting answer (REQ-CONNECT-005)
   and once the KPNP_CEV_CLOSED event is queued. */
KPNP_API kpnp_result kpnp_client_poll(kpnp_client *c, kpnp_time_us now, kpnp_outgoing *out);
/* The next event, or KPNP_EMPTY. */
KPNP_API kpnp_result kpnp_client_next_event(kpnp_client *c, kpnp_client_event *ev);
/* The time from which a poll has work to do, a time-out included; KPNP_TIME_NEVER when there is none. */
KPNP_API kpnp_time_us kpnp_client_wake(const kpnp_client *c);
/* 13: starts recording the connection into a buffer of the client's own of budget bytes (0: the library default,
   which holds what the recording starts with, the client's window, max_parts datagrams of its mtu twice over (the
   parts of a snapshot are held until it is complete and then written beside them) and one datagram more), taken
   from the allocator now and given back at the next start or at destroy. The file starts with the two HELLO
   bodies; during a level, the level's declarations as the client holds them now follow, the table values with
   them, READY when it was read, and the server's PARAM values, and the client asks the server for a snapshot with
   no base (8.3), which is the first the recording holds (a snapshot whose parts began to arrive before the start
   is not it). now is the time of these records; each later record's time counts from it. KPNP_E_STATE before
   KPNP_CEV_CONNECTED, during a level when the configuration's keep_table_values is 0, while a recording runs, or
   while bytes of an earlier one wait to be taken. KPNP_E_NOMEM: the allocator, or budget, cannot hold what the
   recording starts with; nothing changes. */
KPNP_API kpnp_result kpnp_client_demo_start(kpnp_client *c, size_t budget, kpnp_time_us now);
/* 13: takes the bytes recorded so far into buf, as many whole records as fit (the file's signature with the first);
   *len is how many bytes. KPNP_EMPTY: none waits, *len 0. KPNP_E_BUFFER: not even the first waiting record fits;
   *len is set to the room it needs, and the bytes are kept for the next call. KPNP_E_NOMEM, once, after the last
   bytes: a record did not fit in the budget, and the recording ended there without its record of kind 5 (a reader
   plays such a file to its last whole record). KPNP_E_STATE: no recording was started. kpnp_client_demo_take works
   until destroy, after KPNP_CEV_CLOSED too, so that the end of a recording that ended with its connection can be
   taken. */
KPNP_API kpnp_result kpnp_client_demo_take(kpnp_client *c, kpnp_mspan buf, size_t *len);
/* 13: stops recording: the record of kind 5 ends the file, and its bytes wait for kpnp_client_demo_take. A
   recording also ends so when the connection ends. KPNP_E_STATE when no recording runs. */
KPNP_API kpnp_result kpnp_client_demo_stop(kpnp_client *c);

/* ---- demo player ----
   A demo player is a client inside: it reads the records of a demo (13) and feeds each to a kpnp_client it owns,
   which has no peer and sends nothing, and it gives that client's events with the time of their record. The
   caller binds and drains through the player, and reads what the client holds (the fields of a class, the rows of
   a snapshot) through the client itself: kpnp_demo_player_client gives it, const, for the const client functions
   (kpnp_client_class_field, kpnp_client_snapshot_read). There is no second copy of those functions. While a
   KPNP_CEV_SNAPSHOT event of the client, or a KPNP_CEV_EVENT of a record, waits untaken the player plays no record,
   so each snapshot can be read and no record is dropped at a LEVEL before its event is taken, as with a live client
   that takes its events before the next datagram: kpnp_demo_player_feed then takes fewer bytes. */

/* 13: creates a demo player. On failure *out is NULL and nothing is held. */
KPNP_API kpnp_result kpnp_demo_player_create(const kpnp_demo_player_config *cfg, kpnp_demo_player **out);
/* Frees everything the player holds; NULL is accepted. */
KPNP_API void kpnp_demo_player_destroy(kpnp_demo_player *p);
/* 7.2, 8.2: as kpnp_client_bind; legal until the first kpnp_demo_player_feed. */
KPNP_API kpnp_result kpnp_demo_player_bind(kpnp_demo_player *p, const kpnp_class_bind *b, size_t n);
/* 13: the next bytes of the file. The player copies what it takes and plays whole records while their events have room.
   *taken, set on every return, is the bytes taken: fewer than given when it holds all it can; then take events with
   kpnp_demo_player_next_event, which plays on, and feed the rest. It never takes none while no event waits and play has
   not ended. KPNP_E_PROTOCOL: the file is refused, or a record breaks a rule a client applies to the same messages
   (13); play ends there, after the events before it, with a KPNP_CEV_DIAGNOSTIC and KPNP_CEV_CLOSED. KPNP_E_LIMIT: the
   record of kind 1 states a limit above the player's; play ends. KPNP_E_NOMEM: the player could not go on for a failure
   of its own (memory within its limits, or a step it could not complete); play ends with cause KPNP_CAUSE_FAULT, as a
   client's connection does. An extension the library lacks ends play too: KPNP_OK, then KPNP_E_CLOSED. A refusal found
   while kpnp_demo_player_next_event plays on is not a result of feed: it ends play the same way, and the next feed
   gives KPNP_E_CLOSED. KPNP_E_STATE: after kpnp_demo_player_finish. KPNP_E_CLOSED: play has ended. */
KPNP_API kpnp_result kpnp_demo_player_feed(kpnp_demo_player *p, kpnp_span bytes, size_t *taken);
/* 13: the end of the file. What the player holds plays to its last whole record as events are taken; play then
   ends with KPNP_CEV_CLOSED. KPNP_E_STATE: a second call while play goes on. KPNP_E_CLOSED: play has ended. */
KPNP_API kpnp_result kpnp_demo_player_finish(kpnp_demo_player *p);
/* The next event, with the time of its record in demo_time, or KPNP_EMPTY. Play ends with one KPNP_CEV_CLOSED
   event: cause KPNP_CAUSE_DEMO, reason 0 and by_peer 0, with close_diag 0 at a record of kind 5,
   KPNP_DIAG_DEMO_CUT at the end of a file cut short, KPNP_DIAG_DEMO_BROKEN at a malformed record header,
   KPNP_DIAG_DEMO_EXT for an extension the library lacks, KPNP_DIAG_DEMO_LIMIT for a limit above the player's;
   cause KPNP_CAUSE_PEER at a CLOSE the recording holds, with its reason and text, as a peer's close gives them;
   cause KPNP_CAUSE_PROTOCOL at a refused file or record. */
KPNP_API kpnp_result kpnp_demo_player_next_event(kpnp_demo_player *p, kpnp_client_event *ev);
/* The client inside the player, for the const client functions; it lives as long as the player, and what it
   gives follows the rule of Pointers above. NULL for a NULL player. */
KPNP_API const kpnp_client *kpnp_demo_player_client(const kpnp_demo_player *p);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_KPNP_H */
