/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The stuffed-text splitter (kpnp/codec/gamebytes.h, 9.4, 16): cuts the text of one protocol 32 message 13 into
   commands, each into words by the argument split of 4.1.1, and classifies each command by the registry's
   stuffed-text words. It never runs anything.

   Four rules rest on the policy choices of Appendix B; each is one function below:
     B.32  a command never continues into the next message (kpnp_stuffed_begin: one text, one walk);
     B.36  "play" takes every further word (play_arg, kpnp_stuffed_sound);
     B.38  a registered word acts only with the words its entry takes (action_of);
     B.40  a "cmd" text longer than 1023 bytes is discarded, not cut (cmd_text_fits). */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "kpnp/codec/gamebytes.h"
#include "kpnp/codec/negotiate.h"
#include "kpnp_negotiate.h"
#include "kpnp/registry.h"

/* The extension a sound name gets when it has no ".", and the room it needs. */
#define SOUND_SUFFIX ".wav"
#define SOUND_SUFFIX_LEN (sizeof SOUND_SUFFIX - 1u)

/* 9.4: the walk starts at the first byte of the text. B.32: the walk is over one message's text. */
kpnp_result kpnp_stuffed_begin(kpnp_stuffed_iter *it, kpnp_span text)
{
	kpnp_result r;

	if (it == NULL || !kpnp_span_valid(text)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (r == KPNP_OK) {
		it->rest = text;
	}
	return r;
}

/* 9.4 step 2, REQ-STUFF-010 to REQ-STUFF-013: the next command of *rest, which is not empty. It ends at a line
   feed, at a semicolon after an even number of double quotes of the command, or at the end; the byte that ends it
   is not part of it, and a carriage return does not end it. *rest moves past the command and its end byte. */
static kpnp_span cut_command(kpnp_span *rest)
{
	size_t quotes = 0u;
	size_t i = 0u;
	size_t skip;
	kpnp_span command;

	while (i < rest->n) {
		uint8_t b = rest->p[i];

		if (b == (uint8_t)'"') {
			quotes++;
		} else if (b == (uint8_t)'\n' || (b == (uint8_t)';' && (quotes & 1u) == 0u)) {
			break;
		}
		i++;
	}
	command = kpnp_span_of(rest->p, i);
	skip = i < rest->n ? i + 1u : i;
	*rest = kpnp_span_of(rest->p + skip, rest->n - skip);
	return command;
}

/* 9.4 step 3, REQ-STUFF-014, REQ-STUFF-015: the first word of s as the split gives it, and the bytes after it;
   false when s has no word (REQ-STUFF-017, REQ-REG-009). Run on the bytes after a first word it finds the next word
   of the same split. */
static bool split_first(kpnp_span s, kpnp_span *word, kpnp_span *rest)
{
	kpnp_split_iter it;

	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	if (kpnp_split_begin(&it, s) != KPNP_OK || kpnp_split_next(&it, word) != KPNP_OK) {
		return false;
	}
	*rest = it.rest;
	return true;
}

/* REQ-REG-010, REQ-REG-005: s without the separator bytes at its start. */
static kpnp_span trim_start(kpnp_span s)
{
	size_t lo = 0u;

	while (lo < s.n && kpnp_is_separator(s.p[lo])) {
		lo++;
	}
	return kpnp_span_of(lo < s.n ? s.p + lo : NULL, s.n - lo);
}

/* REQ-REG-010: s without the separator bytes at both ends. */
static kpnp_span trim(kpnp_span s)
{
	kpnp_span t = trim_start(s);

	while (t.n > 0u && kpnp_is_separator(t.p[t.n - 1u])) {
		t.n--;
	}
	return kpnp_span_of(t.n != 0u ? t.p : NULL, t.n);
}

/* 16, REQ-STUFF-018, REQ-STUFF-005, B.38: the one action of a first word, from what its registry entry takes; a
   word that is not registered, and every entry this library does not know, is a discarded command. */
static uint32_t action_of(kpnp_span word)
{
	const kpnp_reg_name *entry = kpnp_reg_stuff_word_find(word);

	if (entry == NULL) {
		return KPNP_STUFF_DISCARDED;
	}
	switch (entry->takes) {
	case KPNP_TAKES_SOUND_NAMES:
		return KPNP_STUFF_PLAY;
	case KPNP_TAKES_TEXT:
		return KPNP_STUFF_CMD;
	case KPNP_TAKES_IGNORED:
		return KPNP_STUFF_DISCONNECT;
	default:
		return KPNP_STUFF_DISCARDED;
	}
}

/* 16 "play", REQ-REG-005 to REQ-REG-007, B.36: every further word is a sound name, so the arg is all the bytes after
   the first word, with the separators before it removed. Nothing at its end is removed: an unclosed double quote
   runs to the end of the command, separators included (4.1.1), and the caller's split of the arg sees the same. A
   "play" with no further word has an empty arg. */
static kpnp_span play_arg(kpnp_span after_word)
{
	return trim_start(after_word);
}

/* 16 "cmd", REQ-REG-012, B.40: a text over 1023 bytes is not cut; the command is discarded. */
static bool cmd_text_fits(kpnp_span text)
{
	return text.n <= KPNP_COMMAND_TEXT_MAX;
}

/* 16 "cmd", REQ-REG-008 to REQ-REG-010: the text after the first word with its quotes, or nothing when the split
   finds no further word. */
static kpnp_span cmd_arg(kpnp_span after_word)
{
	kpnp_span word;
	kpnp_span rest;

	return split_first(after_word, &word, &rest) ? trim(after_word) : kpnp_span_of(NULL, 0u);
}

/* 9.4 steps 4 and 5, 16: fills *out for a command that has a word. A discarded command's arg is the whole command,
   REQ-STUFF-002, REQ-STUFF-005; a "disconnect" has none, REQ-REG-003. */
static void classify(kpnp_span command, kpnp_span word, kpnp_span after_word, kpnp_stuffed_cmd *out)
{
	uint32_t action = action_of(word);
	kpnp_span arg = command;

	if (action == KPNP_STUFF_PLAY) {
		arg = play_arg(after_word);
	} else if (action == KPNP_STUFF_CMD) {
		arg = cmd_arg(after_word);
		if (!cmd_text_fits(arg)) {
			action = KPNP_STUFF_DISCARDED;
			arg = command;
		}
	} else if (action == KPNP_STUFF_DISCONNECT) {
		arg = kpnp_span_of(NULL, 0u);
	}
	out->action = action;
	out->command = word;
	out->arg = arg;
}

/* 9.4, REQ-STUFF-009 to REQ-STUFF-018 */
kpnp_result kpnp_stuffed_next(kpnp_stuffed_iter *it, kpnp_stuffed_cmd *out)
{
	kpnp_result r;

	if (it == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (r == KPNP_OK) {
		r = kpnp_check_size(out->size, sizeof *out, sizeof *out);
	}
	if (r == KPNP_OK && !kpnp_span_valid(it->rest)) {
		r = KPNP_E_INVALID;
	}
	if (r != KPNP_OK) {
		return r;
	}
	while (it->rest.n != 0u) {
		kpnp_span command = cut_command(&it->rest);
		kpnp_span word;
		kpnp_span after_word;

		if (split_first(command, &word, &after_word)) {
			classify(command, word, after_word, out);
			return KPNP_OK;
		}
	}
	return KPNP_EMPTY;
}

/* 16 "play", REQ-REG-018, REQ-REG-014, B.36: an empty word, or one that ends with "/", is not played. Otherwise ".wav"
   is added to a name with no ".", then the checks of 12.5 decide. A name too long for a path, or any byte the path
   grammar refuses, is refused. */
kpnp_result kpnp_stuffed_sound(kpnp_span word, kpnp_path *out)
{
	kpnp_manifest_path m;
	kpnp_result r;
	bool has_dot;

	if (out == NULL || !kpnp_span_valid(word)) {
		return KPNP_E_INVALID;
	}
	if (word.n == 0u || word.p[word.n - 1u] == (uint8_t)'/') {
		return KPNP_E_MALFORMED;
	}
	has_dot = memchr(word.p, '.', word.n) != NULL;
	if (word.n > KPNP_PATH_MAX || (!has_dot && word.n + SOUND_SUFFIX_LEN > KPNP_PATH_MAX)) {
		return KPNP_E_MALFORMED;
	}
	memset(&m, 0, sizeof m);
	memcpy(m.text, word.p, word.n);
	m.len = (uint8_t)word.n;
	if (!has_dot) {
		memcpy(m.text + m.len, SOUND_SUFFIX, SOUND_SUFFIX_LEN);
		m.len = (uint8_t)(m.len + SOUND_SUFFIX_LEN);
	}
	r = kpnp_path_check(&m, out);
	return r == KPNP_OK ? KPNP_OK : KPNP_E_MALFORMED;
}
