/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's front door (4.1 to 4.4): the connect word, and the lines the engine receives while it waits for
   the server's answer.

   What kpnp_client_answer makes of a line (kpnp/kpnp.h, KPNP_AOUT_*):

     line                                    WORD (waiting)        KPNP, no datagram yet     any datagram received
     client_connect alone (protocol 32)      P32                   P32                       IGNORED
     client_connect, the accept-line         KPNP; ABANDON when    IGNORED when the same     IGNORED
                                             the word was left out identifier and version,
                                                                   else ABANDON
     client_connect, other kpnp= or cid=     ABANDON               ABANDON                   IGNORED
     any other answer                        IGNORED               IGNORED                   IGNORED
     a print with a refusal-end              STOP when no version  IGNORED                   IGNORED
                                             is common or the word
                                             was left out, else
                                             IGNORED
     a print without one                     IGNORED               IGNORED                   IGNORED

   P32, ABANDON and STOP end the attempt (OVER): nothing is sent and no event follows. Once a close is under way
   every line is IGNORED, so the CLOSED event the close promised still comes. */

#include <string.h>

#include "endpoint/kpnp_client_impl.h"
#include "endpoint/kpnp_endargs.h"

/* 4.1 */
kpnp_result kpnp_client_connect_word(kpnp_client *c, size_t request_len, kpnp_word *word)
{
	kpnp_result r;
	bool fits;

	if (c == NULL || word == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(word->size, sizeof *word, sizeof *word);
	if (r == KPNP_OK) {
		r = kpnp_cli_live(c);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (c->state != KPNP_CLI_NEW && c->state != KPNP_CLI_WORD) {
		return KPNP_E_STATE; /* legal until the accepting answer is read */
	}
	/* REQ-CONNECT-004, REQ-CONNECT-015: the request with the space and the word is at most KPNP_CONNECT_REQ_MAX
	   bytes, or the word is left out */
	fits = request_len < KPNP_CONNECT_REQ_MAX && KPNP_CONNECT_REQ_MAX - request_len >= 1u + c->word_n;
	word->len = fits ? (uint32_t)c->word_n : 0u;
	memset(word->text, 0, sizeof word->text);
	memset(word->pad, 0, sizeof word->pad);
	if (fits) {
		memcpy(word->text, c->word, c->word_n);
	}
	c->word_omitted = !fits; /* the latest call decides */
	c->state = KPNP_CLI_WORD;
	return KPNP_OK;
}

static kpnp_result check_answer_in(const kpnp_answer_in *in)
{
	kpnp_result r = kpnp_check_size(in->size, sizeof *in, sizeof *in);

	if (r != KPNP_OK) {
		return r;
	}
	if (in->kind < KPNP_AIN_CLIENT_CONNECT || in->kind > KPNP_AIN_PRINT || in->line == NULL) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 4.2, 4.3: the accept-line; *kind what the engine does. KPNP_E_NOMEM when the connection's arena could not hold
   its objects, and nothing changed. */
static kpnp_result answer_kpnp(kpnp_client *c, const kpnp_answer_read *a, uint32_t *kind)
{
	kpnp_result r;

	if (c->state == KPNP_CLI_KPNP) {
		/* REQ-XLOSS-001: the server's answer to a request sent again; another one ends the attempt */
		bool same = kpnp_conn_id_eq(a->conn, c->cid) && a->version.v == c->version.v;

		*kind = same ? KPNP_AOUT_IGNORED : KPNP_AOUT_ABANDON;
		return KPNP_OK;
	}
	if (c->word_omitted) {
		*kind = KPNP_AOUT_ABANDON; /* tokens for a word that was not sent */
		return KPNP_OK;
	}
	r = kpnp_cli_open(c, a->conn, a->version);
	if (r != KPNP_OK) {
		return r;
	}
	c->cid = a->conn;
	c->version = a->version;
	c->answered = c->now; /* REQ-XLOSS-003: the first datagram's five seconds run from here */
	c->state = KPNP_CLI_KPNP;
	*kind = KPNP_AOUT_KPNP;
	return KPNP_OK;
}

/* 4.3: an answer that begins with client_connect, or any other. */
static kpnp_result answer_connect(kpnp_client *c, kpnp_span line, uint32_t *kind)
{
	kpnp_answer_read a;

	*kind = KPNP_AOUT_IGNORED;
	if (c->got_dgram) {
		return KPNP_OK; /* REQ-XLOSS-004 */
	}
	memset(&a, 0, sizeof a);
	a.size = (uint32_t)sizeof a;
	if (kpnp_answer_classify(line, &c->offer.versions, &a) != KPNP_OK) {
		return KPNP_OK;
	}
	switch (a.kind) {
	case KPNP_ANSWER_P32:
		*kind = KPNP_AOUT_P32; /* REQ-FALLBACK-001 */
		return KPNP_OK;
	case KPNP_ANSWER_KPNP:
		return answer_kpnp(c, &a, kind);
	case KPNP_ANSWER_ABANDON:
		*kind = KPNP_AOUT_ABANDON; /* REQ-FALLBACK-002 */
		return KPNP_OK;
	default:
		return KPNP_OK;
	}
}

/* 4.3: a print. A refusal stops the attempt when asking again cannot cure it: no version in common
   (REQ-FALLBACK-007), or a request that had no room for the word (REQ-FALLBACK-018). */
static uint32_t answer_print(const kpnp_client *c, kpnp_span text)
{
	kpnp_versions listed;
	kpnp_proto_ver common;

	if (c->state == KPNP_CLI_KPNP) {
		return KPNP_AOUT_IGNORED;
	}
	memset(&listed, 0, sizeof listed);
	listed.size = (uint32_t)sizeof listed;
	if (kpnp_refusal_read(text, &listed) != KPNP_OK) {
		return KPNP_AOUT_IGNORED;
	}
	if (c->word_omitted || kpnp_version_choose(&c->offer.versions, &listed, &common) != KPNP_OK) {
		return KPNP_AOUT_STOP;
	}
	return KPNP_AOUT_IGNORED;
}

/* 4.3 */
kpnp_result kpnp_client_answer(kpnp_client *c, const kpnp_answer_in *in, kpnp_time_us now, kpnp_answer_out *out)
{
	kpnp_span line;
	uint32_t kind;
	kpnp_result r;

	if (c == NULL || in == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_answer_in(in);
	if (r == KPNP_OK) {
		r = kpnp_check_size(out->size, sizeof *out, sizeof *out);
	}
	if (r == KPNP_OK) {
		r = kpnp_cli_call_ok(c, now);
	}
	if (r == KPNP_OK) {
		r = kpnp_cli_live(c);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (c->state == KPNP_CLI_NEW) {
		return KPNP_E_STATE;
	}
	line = kpnp_span_of(in->line, strlen(in->line));
	kind = KPNP_AOUT_IGNORED;
	/* a close under way ends with its CLOSED event, whatever the server answers */
	if (c->state == KPNP_CLI_KPNP && kpnp_endpump_closing(&c->conn)) {
		out->kind = kind;
		return KPNP_OK;
	}
	if (in->kind == KPNP_AIN_CLIENT_CONNECT) {
		r = answer_connect(c, line, &kind);
	} else {
		kind = answer_print(c, line);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (kind == KPNP_AOUT_P32 || kind == KPNP_AOUT_ABANDON || kind == KPNP_AOUT_STOP) {
		c->state = KPNP_CLI_OVER;
	}
	out->kind = kind;
	return KPNP_OK;
}
