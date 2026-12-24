/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KPNP_BYTES_H
#define KPNP_BYTES_H

/* Level 0: the bounded reader and writer, and the wire primitives of Section 6.1 (varint, zigzag, bit string, byte
   run, string) and the little-endian fields of the header (5.1). Every codec reads and writes bytes through these.

   Errors are sticky. The first error is kept in the reader or writer; afterwards every read returns 0 or an empty
   span, every write does nothing, and the position does not move. A read that fails does not move the position
   either. A stream that gets KPNP_E_SHORT keeps kpnp_reader_pos from where its record began and, when more bytes
   have arrived, reads again from that offset with a new reader over the longer input. A writer that gets
   KPNP_E_BUFFER goes back to a mark taken before the record (kpnp_writer_rewind) and tries again elsewhere.

   The errors, in full:
     reader  KPNP_E_SHORT      the input ends before the field (for a varint or bit string: while the continuation
                               bit is set, and no refusal below holds);
             KPNP_E_MALFORMED  a varint or bit string not in its one accepted form, or a zero byte in a string;
             KPNP_E_LIMIT      a run longer than the bound given to kpnp_read_run_max;
             KPNP_E_INVALID    kpnp_reader_init given a span with a length and no pointer.
     writer  KPNP_E_BUFFER     the write does not fit; nothing is written (kpnp_write_run_from: see there);
             KPNP_E_INVALID    kpnp_writer_init given a buffer with a capacity and no pointer, and after init:
                               a source span with a length and no pointer (kpnp_write_bytes, kpnp_write_run,
                               kpnp_write_string); a bit at or above KPNP_BITSTR_MAX_BITS set directly in
                               kpnp_bits.w (kpnp_write_bits); a zero byte in a string (kpnp_write_string); a
                               sub-writer that is not over this writer's free room (kpnp_write_run_from); a mark
                               past the position (kpnp_writer_rewind).
   Nothing here allocates, prints or reads a clock. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/types.h"

typedef struct kpnp_reader {
	const uint8_t *p;
	size_t n;
	size_t pos;
	kpnp_result err;
} kpnp_reader;

typedef struct kpnp_writer {
	uint8_t *p;
	size_t cap;
	size_t pos;
	kpnp_result err;
} kpnp_writer;

/* A writer's position, kept to go back to (kpnp_writer_save, kpnp_writer_rewind). */
typedef struct kpnp_writer_mark {
	size_t pos;
} kpnp_writer_mark;

/* ---- reader ---- */

/* Library interface; no section of the RFC applies. A span with no pointer and a length leaves the reader empty
   with KPNP_E_INVALID. */
void kpnp_reader_init(kpnp_reader *r, kpnp_span s);
kpnp_result kpnp_reader_result(const kpnp_reader *r);
size_t kpnp_reader_pos(const kpnp_reader *r); /* bytes read so far */
size_t kpnp_reader_left(const kpnp_reader *r);
bool kpnp_reader_at_end(const kpnp_reader *r);

/* 5.1: one byte, and the little-endian fields. Fewer bytes than the field needs: KPNP_E_SHORT. */
uint8_t kpnp_read_u8(kpnp_reader *r);
uint16_t kpnp_read_u16le(kpnp_reader *r);
uint32_t kpnp_read_u32le(kpnp_reader *r);

/* 6.1. KPNP_E_MALFORMED when an eleventh byte would be needed, when the value bits of the tenth byte are greater
   than one, or when more than one byte was read and the last is zero; KPNP_E_SHORT when the input ends while the
   continuation bit is set and none of that already holds. The two differ because a datagram is discarded for
   either, while a stream waits only for the second. */
uint64_t kpnp_read_varint(kpnp_reader *r);
int64_t kpnp_read_zigzag(kpnp_reader *r);

/* 6.1. KPNP_E_MALFORMED when a 38th byte would be needed or when more than one byte was read and the last is
   zero; KPNP_E_SHORT when cut. *out is all zero when the read fails. */
void kpnp_read_bits(kpnp_reader *r, kpnp_bits *out);

/* 6.1: a varint length and that many bytes of any value. The span points into the reader's input. The length
   running past the end is KPNP_E_SHORT; a malformed length is KPNP_E_MALFORMED. */
kpnp_span kpnp_read_run(kpnp_reader *r);

/* 6.1, 6.2, 7.6: a run whose length may not pass `max` (a stated limit such as "max_message"). A longer length is
   KPNP_E_LIMIT before the bytes are looked for, so that a stream refuses it at once instead of waiting for them. */
kpnp_span kpnp_read_run_max(kpnp_reader *r, uint64_t max);

/* 6.1: a run in which no byte is zero (KPNP_E_MALFORMED otherwise, the position not moved). A text is read the
   same way. */
kpnp_span kpnp_read_string(kpnp_reader *r);

/* 6.1, 7.3: a string whose length may not pass `max`: KPNP_E_LIMIT before the bytes are looked for, as
   kpnp_read_run_max, then KPNP_E_MALFORMED for a zero byte. The position is where it was after either. */
kpnp_span kpnp_read_string_max(kpnp_reader *r, uint64_t max);

/* Library interface; no section of the RFC applies. n bytes, or every byte left (never an error of its own). */
kpnp_span kpnp_read_bytes(kpnp_reader *r, size_t n);
kpnp_span kpnp_read_rest(kpnp_reader *r);

/* ---- writer ---- */

/* Library interface; no section of the RFC applies. A buffer with no pointer and a capacity leaves the writer with
   no room and KPNP_E_INVALID. */
void kpnp_writer_init(kpnp_writer *w, kpnp_mspan buf);
kpnp_result kpnp_writer_result(const kpnp_writer *w);
kpnp_span kpnp_writer_written(const kpnp_writer *w);
size_t kpnp_writer_left(const kpnp_writer *w); /* room after the position */
/* Ends a write into a caller's buffer: *len is the bytes written, or 0 when the writer failed; gives the writer's
   result. */
kpnp_result kpnp_writer_finish(const kpnp_writer *w, size_t *len);

/* Library interface; no section of the RFC applies. True when head bytes and then tail more bytes fit in room bytes
   as a whole (head + tail <= room), without the sum being formed, so no operand can overflow it. A codec that must
   write the whole message or nothing asks this before it writes, and answers KPNP_E_BUFFER when it is false. */
bool kpnp_fits_room(size_t head, size_t tail, size_t room);

/* Library interface; no section of the RFC applies. Gives the writer the error e unless it already has one (the
   first error is kept); a codec that refuses a value it was asked to write calls it, and nothing is written. */
void kpnp_writer_fail(kpnp_writer *w, kpnp_result e);

/* Library interface; no section of the RFC applies. kpnp_writer_save marks the position; kpnp_writer_rewind goes
   back to it, dropping what was written since, and clears KPNP_E_BUFFER (any other error stays, and the position
   with it). A mark past the position is KPNP_E_INVALID. */
kpnp_writer_mark kpnp_writer_save(const kpnp_writer *w);
void kpnp_writer_rewind(kpnp_writer *w, kpnp_writer_mark m);

/* A write that does not fit sets KPNP_E_BUFFER and writes nothing at all, not even part of a field. */

/* 5.1: one byte, and the little-endian fields. */
void kpnp_write_u8(kpnp_writer *w, uint8_t v);
void kpnp_write_u16le(kpnp_writer *w, uint16_t v);
void kpnp_write_u32le(kpnp_writer *w, uint32_t v);

/* 6.1: the fewest bytes. */
void kpnp_write_varint(kpnp_writer *w, uint64_t v);
void kpnp_write_zigzag(kpnp_writer *w, int64_t v);

/* 6.1: the fewest bytes; no bit set is the one byte 00. */
void kpnp_write_bits(kpnp_writer *w, const kpnp_bits *b);

/* 6.1: a varint length, then the bytes. */
void kpnp_write_run(kpnp_writer *w, kpnp_span s);

/* 6.1: a run with no zero byte. The room is checked before the bytes are looked at. */
void kpnp_write_string(kpnp_writer *w, kpnp_span s);

/* Library interface; no section of the RFC applies. The bytes alone. */
void kpnp_write_bytes(kpnp_writer *w, kpnp_span s);

/* 6.2: a body whose length is not known before it is written (a message is a type, a length, a body).
   kpnp_writer_init_tail makes `sub` a writer over w's free room (with w's error, if it has one); the body is
   written into sub; kpnp_write_run_from then writes the body's length and moves the body after it, as
   kpnp_write_run would have written it. A body that fits sub but not with its length is KPNP_E_BUFFER in w, and an
   error of sub becomes w's; then w's written bytes are as they were, though its free room was used. */
void kpnp_writer_init_tail(kpnp_writer *sub, const kpnp_writer *w);
void kpnp_write_run_from(kpnp_writer *w, const kpnp_writer *sub);

/* ---- helpers ---- */

/* 6.1: the number of bytes of the shortest varint of v, 1 to KPNP_VARINT_MAX_BYTES. */
size_t kpnp_varint_size(uint64_t v);

/* 6.2: the bytes a message of type t takes framed: its type and its length as varints, then the body of len bytes;
   SIZE_MAX when that passes it. */
size_t kpnp_framed_size(kpnp_msg_type t, size_t len);

/* 6.1: the number of bytes of the shortest zigzag varint of v, 1 to KPNP_VARINT_MAX_BYTES. */
size_t kpnp_zigzag_size(int64_t v);

/* 6.1: true when a byte of s is zero. A string's test: a codec asks it once and never scans a second time. */
bool kpnp_span_has_zero(kpnp_span s);

/* 6.1: bit i of a bit string; bits at or above KPNP_BITSTR_MAX_BITS read as clear, and setting one does nothing. */
bool kpnp_bits_test(const kpnp_bits *b, size_t i);
void kpnp_bits_set(kpnp_bits *b, size_t i);

/* 6.1: the index of the highest set bit below KPNP_BITSTR_MAX_BITS plus one; 0 when none is set. */
size_t kpnp_bits_highest(const kpnp_bits *b);

#endif /* KPNP_BYTES_H */
