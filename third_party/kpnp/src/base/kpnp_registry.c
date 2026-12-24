/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The registry of Section 16 as read-only tables (interface header kpnp/registry.h). The tables are in
   kpnp_registry_tables.h, which tools/gen_registry.py writes from tests/data/rfc-tables.json; this file declares
   the shapes of the private tables and reads them all. */

#include <string.h>

#include "base/kpnp_count.h"
#include "base/kpnp_encoding.h"
#include "base/kpnp_registry.h"
#include "kpnp/registry.h"

/* 7.4: what a type's declaration asks of the param */
typedef enum decl_param {
	DECL_ZERO = 1,  /* the param is 0 (an integer's divisor) */
	DECL_ANY,       /* any param */
	DECL_RANGE,     /* within the encoding's param range (an angle's bits, 7.3) */
	DECL_TABLE      /* a table number; the caller checks the table's name (7.4) */
} decl_param;

/* 7.4: one declaration a type accepts */
typedef struct type_decl {
	kpnp_field_type type;
	uint32_t form;
	uint32_t enc;
	decl_param param;
} type_decl;

/* one value space and its rows */
typedef struct value_space {
	kpnp_reg_space space;
	const kpnp_reg_value *rows;
	size_t count;
} value_space;

/* 16: the recommended order of one class, without the any-order marker */
typedef struct order_entry {
	const char *class_name;
	const char *const *names;
	size_t count;
	uint32_t rest_any_order;
} order_entry;

/* 6.3, 4.5: the reserved message types and the reserved parameter identifiers */
typedef struct reg_rules {
	uint64_t msg_reserved_from;
	uint64_t msg_reserved_to;
	uint64_t msg_reserved_low_bit;
	uint64_t param_reserved_multiplier;
	uint64_t param_reserved_offset;
} reg_rules;

#include "kpnp_registry_tables.h"


/* ---- 6.5, 6.3: messages ---- */

/* 6.5 */
size_t kpnp_reg_msg_count(void)
{
	return COUNT_OF(messages);
}

/* 6.5 */
const kpnp_reg_msg *kpnp_reg_msg_at(size_t i)
{
	return i < COUNT_OF(messages) ? &messages[i] : NULL;
}

/* 6.5 */
const kpnp_reg_msg *kpnp_reg_msg_find(kpnp_msg_type t)
{
	for (size_t i = 0; i < COUNT_OF(messages); i++) {
		if (kpnp_msg_type_eq(messages[i].type, t)) {
			return &messages[i];
		}
	}
	return NULL;
}

/* 6.3, REQ-UNKNOWN-005: the types reserved and never defined, sent to exercise the receiver's skip path */
bool kpnp_reg_msg_reserved(kpnp_msg_type t)
{
	return t.v >= rules.msg_reserved_from && t.v <= rules.msg_reserved_to &&
	       (t.v & 1u) == rules.msg_reserved_low_bit;
}

/* ---- 4.5, 4.6: parameters ---- */

/* 4.5 */
size_t kpnp_reg_param_count(void)
{
	return COUNT_OF(params);
}

/* 4.5 */
const kpnp_reg_param *kpnp_reg_param_at(size_t i)
{
	return i < COUNT_OF(params) ? &params[i] : NULL;
}

/* 4.5, 4.6 */
const kpnp_reg_param *kpnp_reg_param_find(kpnp_param_id id)
{
	for (size_t i = 0; i < COUNT_OF(params); i++) {
		if (kpnp_param_id_eq(params[i].id, id)) {
			return &params[i];
		}
	}
	return NULL;
}

/* 4.5, REQ-HELLO-014: the identifiers 31 * N + 27 are reserved and never defined */
bool kpnp_reg_param_reserved(kpnp_param_id id)
{
	return id.v % rules.param_reserved_multiplier == rules.param_reserved_offset;
}

/* 4.5: an identifier used by an earlier draft is not reused */
bool kpnp_reg_param_retired(kpnp_param_id id)
{
	for (size_t i = 0; i < COUNT_OF(retired_params); i++) {
		if (retired_params[i] == id.v) {
			return true;
		}
	}
	return false;
}

/* ---- 5.6, 7.2, 7.3, 9.3, 13, 16: value spaces ---- */

static const value_space *space_of(kpnp_reg_space space)
{
	for (size_t i = 0; i < COUNT_OF(spaces); i++) {
		if (spaces[i].space == space) {
			return &spaces[i];
		}
	}
	return NULL;
}

/* 5.6, 7.2, 7.3, 9.3, 13, 16 */
size_t kpnp_reg_value_count(kpnp_reg_space space)
{
	const value_space *s = space_of(space);

	return s != NULL ? s->count : 0;
}

/* 5.6, 7.2, 7.3, 9.3, 13, 16 */
const kpnp_reg_value *kpnp_reg_value_at(kpnp_reg_space space, size_t i)
{
	const value_space *s = space_of(space);

	return s != NULL && i < s->count ? &s->rows[i] : NULL;
}

/* 5.6, 7.2, 7.3, 9.3, 13, 16 */
const kpnp_reg_value *kpnp_reg_value_find(kpnp_reg_space space, uint64_t value)
{
	const value_space *s = space_of(space);

	for (size_t i = 0; s != NULL && i < s->count; i++) {
		if (s->rows[i].value == value) {
			return &s->rows[i];
		}
	}
	return NULL;
}

/* ---- 7.3, 7.4: encodings and declarations ---- */

/* 7.3 */
size_t kpnp_reg_encoding_count(void)
{
	return COUNT_OF(encodings);
}

/* 7.3 */
const kpnp_reg_encoding *kpnp_reg_encoding_at(size_t i)
{
	return i < COUNT_OF(encodings) ? &encodings[i] : NULL;
}

/* 7.3: encodings are numbered separately in each form */
const kpnp_reg_encoding *kpnp_reg_encoding_find(uint64_t form, uint64_t enc)
{
	for (size_t i = 0; i < COUNT_OF(encodings); i++) {
		if (encodings[i].form == form && encodings[i].enc == enc) {
			return &encodings[i];
		}
	}
	return NULL;
}

/* 7.3, REQ-FORM-004: a param within the encoding's range, for an encoding that has one */
static bool param_in_range(uint64_t form, uint64_t enc, uint64_t param)
{
	const kpnp_reg_encoding *e = kpnp_reg_encoding_find(form, enc);

	return e != NULL && e->has_param_range && param >= e->param_min && param <= e->param_max;
}

/* 7.4, REQ-FNAME-001 to REQ-FNAME-007 */
bool kpnp_reg_type_accepts(kpnp_field_type type, uint64_t form, uint64_t enc, uint64_t param)
{
	for (size_t i = 0; i < COUNT_OF(type_decls); i++) {
		const type_decl *d = &type_decls[i];

		if (d->type != type || d->form != form || d->enc != enc) {
			continue;
		}
		if (d->param == DECL_ZERO) {
			return param == 0;
		}
		return d->param != DECL_RANGE || param_in_range(form, enc, param);
	}
	return false;
}

/* ---- 7.4, 16: names ---- */

/* 7.4, 16 */
size_t kpnp_reg_name_count(void)
{
	return COUNT_OF(names);
}

/* 7.4, 16 */
const kpnp_reg_name *kpnp_reg_name_at(size_t i)
{
	return i < COUNT_OF(names) ? &names[i] : NULL;
}

static bool name_of_class_is(const kpnp_reg_name *e, const char *of_class)
{
	return e->of_class != NULL && of_class != NULL && strcmp(e->of_class, of_class) == 0;
}

/* Whether an entry is the one asked for, apart from the class a field is registered for. */
static bool name_matches(const kpnp_reg_name *e, kpnp_reg_what what, kpnp_class_kind kind, const char *name)
{
	if (e->what != (uint32_t)what || strcmp(e->name, name) != 0) {
		return false;
	}
	return (what != KPNP_NAME_CLASS && what != KPNP_NAME_FIELD) || e->kind == (uint32_t)kind;
}

/* 7.4, 16: a field name registered for the class asked for is found first, then one registered for every class of
   the kind */
const kpnp_reg_name *kpnp_reg_name_find(kpnp_reg_what what, kpnp_class_kind kind, const char *of_class,
                                        const char *name)
{
	const kpnp_reg_name *for_kind = NULL;

	if (name == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < COUNT_OF(names); i++) {
		if (!name_matches(&names[i], what, kind, name)) {
			continue;
		}
		if (what != KPNP_NAME_FIELD || name_of_class_is(&names[i], of_class)) {
			return &names[i];
		}
		if (names[i].of_class == NULL && for_kind == NULL) {
			for_kind = &names[i];
		}
	}
	return for_kind;
}

/* The sign of a - c * d, for a, c and d not negative and d not zero, without forming the product: a / d against c,
   and the remainder breaks a tie. */
static int cmp_scaled(uint64_t a, uint64_t c, uint64_t d)
{
	uint64_t q = a / d;

	if (q != c) {
		return q > c ? 1 : -1;
	}
	return a % d != 0 ? 1 : 0;
}

/* The sign of i - c * d, i given as a sign and a magnitude. */
static int cmp_signed(bool i_negative, uint64_t i_mag, int32_t c, uint64_t d)
{
	uint64_t c_mag = c < 0 ? (uint64_t)(-(int64_t)c) : (uint64_t)c;

	if (i_negative != (c < 0)) {
		return i_negative ? -1 : 1;
	}
	return i_negative ? -cmp_scaled(i_mag, c_mag, d) : cmp_scaled(i_mag, c_mag, d);
}

/* 7.4, REQ-FNAME-025: min * d <= I <= max * d, compared as whole numbers */
bool kpnp_reg_in_range_int(const kpnp_reg_name *field, uint64_t enc, uint64_t value, uint64_t divisor)
{
	bool negative = kpnp_enc_signed(enc) && (value >> 63) != 0;
	uint64_t mag = negative ? 0u - value : value;
	uint64_t d = divisor != 0 ? divisor : 1u;

	if (field == NULL) {
		return true;
	}
	return (!field->has_min || cmp_signed(negative, mag, field->min, d) >= 0) &&
	       (!field->has_max || cmp_signed(negative, mag, field->max, d) <= 0);
}

/* 7.4, REQ-FNAME-026: the binary32 value lies from min to max; a double holds both, and every int32_t, exactly */
bool kpnp_reg_in_range_real(const kpnp_reg_name *field, float value)
{
	double v = (double)value;

	if (field == NULL) {
		return true;
	}
	return (!field->has_min || v >= (double)field->min) && (!field->has_max || v <= (double)field->max);
}

/* 7.2, 16: the kind of a registered class name, whatever kind the caller has in hand */
kpnp_class_kind kpnp_reg_class_kind(const char *name)
{
	for (size_t i = 0; name != NULL && i < COUNT_OF(names); i++) {
		if (names[i].what == (uint32_t)KPNP_NAME_CLASS && strcmp(names[i].name, name) == 0) {
			return (kpnp_class_kind)names[i].kind;
		}
	}
	return KPNP_KIND_NONE;
}

static uint8_t ascii_lower(uint8_t c)
{
	return c >= (uint8_t)'A' && c <= (uint8_t)'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

static bool kpnp_reg_word_is(kpnp_span word, const char *s)
{
	size_t n = strlen(s);

	if (word.n != n) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (ascii_lower(word.p[i]) != ascii_lower((uint8_t)s[i])) {
			return false;
		}
	}
	return true;
}

/* 9.4, REQ-STUFF-002: "compares it without regard to the case of ASCII letters with the words in the registry" */
const kpnp_reg_name *kpnp_reg_stuff_word_find(kpnp_span word)
{
	if (word.p == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < COUNT_OF(names); i++) {
		if (names[i].what == (uint32_t)KPNP_NAME_STUFF_WORD && kpnp_reg_word_is(word, names[i].name)) {
			return &names[i];
		}
	}
	return NULL;
}

/* 7.2, 16: the recommended order of a class's fields */
const char *const *kpnp_reg_order(const char *class_name, size_t *count, bool *rest_any_order)
{
	const order_entry *found = NULL;

	for (size_t i = 0; class_name != NULL && i < COUNT_OF(orders); i++) {
		if (strcmp(orders[i].class_name, class_name) == 0) {
			found = &orders[i];
			break;
		}
	}
	if (count != NULL) {
		*count = found != NULL ? found->count : 0;
	}
	if (rest_any_order != NULL) {
		*rest_any_order = found != NULL && found->rest_any_order != 0u;
	}
	return found != NULL ? found->names : NULL;
}
