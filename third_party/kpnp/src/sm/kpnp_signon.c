/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Level sign-on state machine (4.5, 7.1, 7.2, 11.1): the HELLO order on stream 0, the serial and game directory of
   each LEVEL, the classes READY needs, and the order of READY and ENTER. A received message that breaks a rule is a
   protocol error; this side's own send that would break one is the caller's mistake, never a protocol error. */

#include "sm/kpnp_signon.h"

#include <string.h>

#include "base/kpnp_diag.h"

struct kpnp_signon {
	kpnp_reg_from side;
	kpnp_signon_phase phase;
	kpnp_level_serial serial; /* 0 before any LEVEL */
	kpnp_gamedir game; /* valid when levels > 0 */
	uint64_t levels;
	uint32_t kind2; /* kind 2 classes declared for the current level */
	bool kind4;
	bool own_hello;
	bool peer_hello;
	bool reader; /* 13: a demo reader: the first LEVEL's serial is taken as it stands */
};

/* The server sends LEVEL and READY; the client sends ENTER. */
static bool own_sends_level(const kpnp_signon *s)
{
	return s->side == KPNP_FROM_SERVER;
}

/* A broken rule: KPNP_E_PROTOCOL for a received message, own_r for this side's own send; *diag names the rule. */
static kpnp_result refuse(bool own, kpnp_result own_r, uint32_t *diag, uint32_t code)
{
	kpnp_result r = kpnp_diag_protocol(diag, code);

	return own ? own_r : r;
}

/* 11.1: a READY or ENTER of no use now. Ignored when received; the caller's mistake when sent. */
static kpnp_result ignore(bool own, uint32_t *diag)
{
	if (own) {
		return KPNP_E_STATE;
	}
	*diag = KPNP_DIAG_STALE_SIGNON;
	return KPNP_DISCARDED;
}

static void hello_done(kpnp_signon *s)
{
	if (s->own_hello && s->peer_hello) {
		s->phase = KPNP_PHASE_CONNECTED;
	}
}

size_t kpnp_signon_need(void)
{
	return sizeof(kpnp_signon) + _Alignof(kpnp_signon) - 1u;
}

kpnp_result kpnp_signon_create(kpnp_arena *a, kpnp_reg_from side, kpnp_signon **out)
{
	void *block = NULL;
	kpnp_signon *s;
	kpnp_result r;

	if (a == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (side != KPNP_FROM_CLIENT && side != KPNP_FROM_SERVER) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arena_alloc(a, sizeof(kpnp_signon), _Alignof(kpnp_signon), &block);
	if (r != KPNP_OK) {
		return r;
	}
	s = block;
	memset(s, 0, sizeof *s);
	s->side = side;
	s->phase = KPNP_PHASE_INIT;
	*out = s;
	return KPNP_OK;
}

kpnp_result kpnp_signon_rx_s0_check(const kpnp_signon *s, kpnp_msg_type t, uint32_t *diag)
{
	bool hello = kpnp_msg_type_eq(t, kpnp_msg_type_of(KPNP_MSG_HELLO));

	if (s == NULL || diag == NULL) {
		return KPNP_E_INVALID;
	}
	*diag = 0u;
	if (!s->peer_hello && !hello) {
		return kpnp_diag_protocol(diag, KPNP_DIAG_HELLO_FIRST);
	}
	if (s->peer_hello && hello) {
		return kpnp_diag_protocol(diag, KPNP_DIAG_HELLO_SECOND);
	}
	return KPNP_OK;
}

kpnp_result kpnp_signon_on_peer_hello(kpnp_signon *s, uint32_t *diag)
{
	kpnp_result r = kpnp_signon_rx_s0_check(s, kpnp_msg_type_of(KPNP_MSG_HELLO), diag);

	if (r != KPNP_OK) {
		return r;
	}
	s->peer_hello = true;
	hello_done(s);
	return KPNP_OK;
}

kpnp_result kpnp_signon_on_own_hello(kpnp_signon *s)
{
	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	if (s->own_hello) {
		return KPNP_E_STATE;
	}
	s->own_hello = true;
	hello_done(s);
	return KPNP_OK;
}

/* 7.1: the serial is the one after the current one, the first being 1; 13: a demo reader takes the first one as it
   stands, whatever it is other than zero. */
static bool serial_ok(const kpnp_signon *s, kpnp_level_serial serial)
{
	kpnp_level_serial next;

	if (s->reader && s->levels == 0u) {
		return !kpnp_level_serial_is_none(serial);
	}
	return kpnp_level_serial_next(s->serial, &next) && kpnp_level_serial_eq(serial, next);
}

/* 7.1: the serial after the current one, the first being 1, and the game directory of every earlier LEVEL. */
static kpnp_result level_check(const kpnp_signon *s, kpnp_level_serial serial, const kpnp_gamedir *game,
	uint32_t *diag)
{
	bool own = own_sends_level(s);

	if (!serial_ok(s, serial)) {
		return refuse(own, KPNP_E_INVALID, diag, KPNP_DIAG_LEVEL_SERIAL);
	}
	if (s->levels > 0u && !kpnp_gamedir_eq(&s->game, game)) {
		return refuse(own, KPNP_E_INVALID, diag, KPNP_DIAG_LEVEL_GAMEDIR);
	}
	return KPNP_OK;
}

kpnp_result kpnp_signon_level_check(const kpnp_signon *s, kpnp_level_serial serial, const kpnp_gamedir *game,
	uint32_t *diag)
{
	if (s == NULL || game == NULL || diag == NULL) {
		return KPNP_E_INVALID;
	}
	*diag = 0u;
	if (s->phase == KPNP_PHASE_INIT) {
		return KPNP_E_STATE;
	}
	return level_check(s, serial, game, diag);
}

kpnp_result kpnp_signon_on_level(kpnp_signon *s, kpnp_level_serial serial, const kpnp_gamedir *game, uint32_t *diag)
{
	kpnp_result r = kpnp_signon_level_check(s, serial, game, diag);

	if (r != KPNP_OK) {
		return r;
	}
	s->serial = serial;
	s->game = *game;
	s->levels++;
	s->kind2 = 0u;
	s->kind4 = false;
	s->phase = KPNP_PHASE_DECLARING;
	return KPNP_OK;
}

void kpnp_signon_note_class(kpnp_signon *s, kpnp_class_kind kind)
{
	if (s == NULL) {
		return;
	}
	if (kind == KPNP_KIND_PLAYER && s->kind2 < UINT32_MAX) {
		s->kind2++;
	} else if (kind == KPNP_KIND_INPUT) {
		s->kind4 = true;
	}
}

/* 6.5, 11.1: whether serial is that of the current level. No level has the serial zero, so before the first LEVEL
   none is. */
static bool serial_current(const kpnp_signon *s, kpnp_level_serial serial)
{
	return !kpnp_level_serial_is_none(s->serial) && kpnp_level_serial_eq(serial, s->serial);
}

/* 11.1, REQ-SIGNON-005: the serial is tested before the classes. */
kpnp_result kpnp_signon_on_ready(kpnp_signon *s, kpnp_level_serial serial, uint32_t *diag)
{
	bool own;
	bool current;

	if (s == NULL || diag == NULL) {
		return KPNP_E_INVALID;
	}
	*diag = 0u;
	if (s->phase == KPNP_PHASE_INIT) {
		return KPNP_E_STATE;
	}
	own = own_sends_level(s);
	current = serial_current(s, serial);
	if (own && !current) {
		return KPNP_E_INVALID;
	}
	if (!current || s->phase != KPNP_PHASE_DECLARING) {
		return ignore(own, diag);
	}
	if (!kpnp_signon_classes_ready(s->kind2, s->kind4 ? 1u : 0u)) {
		return refuse(own, KPNP_E_STATE, diag, KPNP_DIAG_READY_CLASSES);
	}
	s->phase = KPNP_PHASE_READY;
	return KPNP_OK;
}

/* 11.1, REQ-SIGNON-006, REQ-SIGNON-007: another serial is ignored; the right one before READY is refused. */
kpnp_result kpnp_signon_on_enter(kpnp_signon *s, kpnp_level_serial serial, uint32_t *diag)
{
	bool own;
	bool current;

	if (s == NULL || diag == NULL) {
		return KPNP_E_INVALID;
	}
	*diag = 0u;
	if (s->phase == KPNP_PHASE_INIT) {
		return KPNP_E_STATE;
	}
	own = !own_sends_level(s);
	current = serial_current(s, serial);
	if (own && !current) {
		return KPNP_E_INVALID;
	}
	if (!current || s->phase == KPNP_PHASE_PLAYING) {
		return ignore(own, diag);
	}
	if (s->phase != KPNP_PHASE_READY) {
		return refuse(own, KPNP_E_STATE, diag, KPNP_DIAG_ENTER_EARLY);
	}
	s->phase = KPNP_PHASE_PLAYING;
	return KPNP_OK;
}

bool kpnp_signon_may_send_enter(const kpnp_signon *s, kpnp_level_serial serial)
{
	return s != NULL && s->phase == KPNP_PHASE_READY && kpnp_level_serial_eq(serial, s->serial);
}

bool kpnp_signon_classes_ready(uint64_t kind2, uint64_t kind4)
{
	return kind4 != 0u && kind2 != 0u;
}

bool kpnp_signon_own_hello_sent(const kpnp_signon *s)
{
	return s != NULL && s->own_hello;
}

kpnp_signon_phase kpnp_signon_phase_of(const kpnp_signon *s)
{
	return s != NULL ? s->phase : KPNP_PHASE_INIT;
}

kpnp_level_serial kpnp_signon_serial(const kpnp_signon *s)
{
	return s != NULL ? s->serial : kpnp_level_serial_of(0u);
}

uint64_t kpnp_signon_levels_count(const kpnp_signon *s)
{
	return s != NULL ? s->levels : 0u;
}

/* 13 */
kpnp_result kpnp_signon_set_reader(kpnp_signon *s)
{
	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	if (s->levels != 0u) {
		return KPNP_E_STATE;
	}
	s->reader = true;
	return KPNP_OK;
}
