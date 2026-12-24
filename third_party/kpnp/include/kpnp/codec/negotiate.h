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

#ifndef KPNP_CODEC_NEGOTIATE_H
#define KPNP_CODEC_NEGOTIATE_H

/* 4.1, 4.1.1: the connect request as a KPNP server reads it. The argument split is this library's one
   implementation of 4.1.1: the server's handling of a connect request (kpnp_server_connect of kpnp/kpnp.h) uses
   it, the splitter of the stuffed text of 9.4 will use it, and a tool can. Every span these functions give points
   into the bytes they were given. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A walk over the arguments of one line: rest is what is left to split. The walk has the same form as
   kpnp_frame_iter's. */
typedef struct kpnp_split_iter {
	uint32_t size;
	uint32_t pad;
	kpnp_span rest;
} kpnp_split_iter;

/* 4.1.1: starts a walk over the arguments of line. The caller sets it->size and it->pad (zero); begin checks them as
   every function checks a struct, and sets rest. */
KPNP_API kpnp_result kpnp_split_begin(kpnp_split_iter *it, kpnp_span line);

/* 4.1.1: the next argument, or KPNP_EMPTY at the end of the line. The bytes 0x01 to 0x20 separate arguments; "//"
   where an argument would begin ends the line; an argument that begins with a double quote runs to the next double
   quote (or to the end of the line) and *arg holds the bytes between them, so that two double quotes in a row are an
   empty argument, and the byte after the closing quote begins the next argument; any other argument runs to the
   next separator, a double quote inside it being an ordinary byte. Every other byte, 0x00 and 0x80 to 0xFF
   included, is an ordinary byte of an argument. */
KPNP_API kpnp_result kpnp_split_next(kpnp_split_iter *it, kpnp_span *arg);

/* 4.1: the connect word of a request (the UDP payload, a connectionless packet of protocol 32). Its line is the
   bytes after the four bytes of all ones that begin request, up to the first line feed, zero byte or byte 0xFF, or
   to the end of the payload when it holds none of them; the word is the first argument of the line, from the fifth
   onward, that begins with "kpnp=" (the command name "connect" is not counted: the protocol number is the first
   argument and the user information string the fourth). KPNP_OK with *word that argument, "kpnp=" included;
   KPNP_EMPTY when there is none; KPNP_E_MALFORMED when request does not begin with four bytes of all ones.
   Whether the word matches the grammar of 4.1 is not judged here: a word that does not is treated as absent by the
   server, and any later argument that begins with "kpnp=" is ignored all the same. */
KPNP_API kpnp_result kpnp_connect_word_find(kpnp_span request, kpnp_span *word);

/* ---- 4.1 to 4.3: the connect word, the accepting answer and the refusal ---- */

/* 4.1: the versions of a connect word, in its order. */
typedef struct kpnp_versions {
	uint32_t size;
	uint32_t count; /* 1 to KPNP_CONNECT_VERSIONS_MAX */
	kpnp_proto_ver v[KPNP_CONNECT_VERSIONS_MAX];
} kpnp_versions;

/* 4.1: reads a connect word (the argument kpnp_connect_word_find gives, "kpnp=" included) by the grammar of 4.1:
   case as written, versions 1 to 999 with no leading zero, at most eight as written; KPNP_E_MALFORMED otherwise. A
   version listed twice is accepted and listed once, at its first place ("kpnp=2,1,2" lists 2 and 1). The caller sets
   out->size. */
KPNP_API kpnp_result kpnp_connect_word_parse(kpnp_span word, kpnp_versions *out);
/* 4.1: writes "kpnp=" and the list. KPNP_E_INVALID for a count of 0 or over 8, a version of 0 or over 999, or one
   repeated; a version of 0 or above 999 is KPNP_E_INVALID. out receives the bytes, len their count (0 when the
   result is not KPNP_OK). */
KPNP_API kpnp_result kpnp_connect_word_write(const kpnp_versions *v, kpnp_mspan out, size_t *len);
/* 4.1: writes the request with the word added: one space and the word, before a line feed that ends the request,
   else at the end (REQ-CONNECT-013, REQ-CONNECT-009). KPNP_EMPTY, and out holds the request unchanged, when the
   result would be longer than KPNP_CONNECT_REQ_MAX bytes of UDP payload (REQ-CONNECT-004, REQ-CONNECT-014,
   REQ-CONNECT-015). KPNP_E_INVALID: a request that does not begin with four bytes of all ones, or whose line (4.1)
   ends before the place of the word (a line feed, zero byte or byte 0xFF in it: the server would not find the
   word; REQ-CONNECT-013, REQ-CONNECT-018), or a list with a version of 0 or above 999 or one listed twice. out must
   not overlap request. */
KPNP_API kpnp_result kpnp_connect_word_append(kpnp_span request, const kpnp_versions *v, kpnp_mspan out, size_t *len);
/* 4.2: the first version of the client's list that the server implements; KPNP_EMPTY when there is none. */
KPNP_API kpnp_result kpnp_version_choose(const kpnp_versions *client, const kpnp_versions *server,
                                         kpnp_proto_ver *out);
/* 4.2: the most bytes kpnp_accept_write writes: " kpnp=" with three digits and " cid=" with eight. */
#define KPNP_ACCEPT_TOKENS_MAX 22u
/* 4.3: the bytes before a refusal's text in what kpnp_refusal_write writes: four bytes of all ones, "print" and a
   line feed. */
#define KPNP_REFUSAL_HEAD_LEN 10u

/* 4.2: writes " kpnp=<v> cid=<8 lower-case hex digits>", the two tokens the server appends to its accepting answer.
   KPNP_E_INVALID for connection 0 and for a version of 0 or above 999. */
KPNP_API kpnp_result kpnp_accept_write(kpnp_proto_ver v, kpnp_conn_id conn, kpnp_mspan out, size_t *len);

/* 4.3: what an answer to a connect request is (kpnp_answer_read.kind): protocol 32's accepting answer, a KPNP
   answer, an answer that ends the attempt, or any other (the first word is not "client_connect"). */
enum { KPNP_ANSWER_P32 = 1, KPNP_ANSWER_KPNP = 2, KPNP_ANSWER_ABANDON = 3, KPNP_ANSWER_OTHER = 4 };

/* 4.3: how an answer reads. conn and version are meaningful for KPNP_ANSWER_KPNP only, and zero otherwise. */
typedef struct kpnp_answer_read {
	uint32_t size;
	uint32_t kind; /* KPNP_ANSWER_*: the readings 1, 2 and 3 of 4.3; OTHER: the first word is not client_connect */
	kpnp_conn_id conn;
	kpnp_proto_ver version;
} kpnp_answer_read;

/* 4.3: classifies an answer. line is the answer's text after the four bytes of all ones. Readings 1 and 3 (the
   first word is "client_connect"; whether a later word begins "kpnp=" or "cid=") read the line as a protocol 32
   client does: it ends at the first line feed, zero byte or byte 0xFF, and its words are the arguments of the
   argument split above. Reading 2 (KPNP_ANSWER_KPNP) holds only when the bytes of line are the accept-line of 4.2
   exactly, with at most one line feed at the end; any other line with a "kpnp=" or "cid=" word is
   KPNP_ANSWER_ABANDON. sent is the list the client sent (1 to KPNP_CONNECT_VERSIONS_MAX versions, else
   KPNP_E_INVALID). The caller sets out->size. */
KPNP_API kpnp_result kpnp_answer_classify(kpnp_span line, const kpnp_versions *sent, kpnp_answer_read *out);
/* 4.3: writes the whole refusal payload (four bytes of all ones, "print", a line feed, the text, " (", the word,
   ")" and a line feed), at most request_len bytes long, the text cut from its end and not inside a UTF-8 sequence
   (REQ-FALLBACK-005, REQ-FALLBACK-006, REQ-FALLBACK-010, REQ-FALLBACK-012 to REQ-FALLBACK-016). KPNP_EMPTY when even
   an empty text does not fit (REQ-FALLBACK-017). The text's bytes are copied as given. KPNP_E_INVALID: a byte 0xFF
   or 0x00 in text, or a server list that kpnp_connect_word_write refuses. out must not overlap text. */
KPNP_API kpnp_result kpnp_refusal_write(kpnp_span text, const kpnp_versions *server, size_t request_len,
                                        kpnp_mspan out, size_t *len);
/* 4.3: the versions the refusal-end of a print text lists; KPNP_EMPTY when the text ends in none. The refusal-end
   is a space, "(", a connect word, ")" and a line feed, which may be missing. The caller sets listed->size. */
KPNP_API kpnp_result kpnp_refusal_read(kpnp_span print_text, kpnp_versions *listed);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_NEGOTIATE_H */
