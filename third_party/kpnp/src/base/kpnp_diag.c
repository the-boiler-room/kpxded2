/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The diagnostic table of kpnp/diag.h (kpnp_diag_info_of, kpnp_diag_count) and the statistics helpers of
   kpnp_diag.h. The table is the one place that gives a code its name, section, requirement, result, text and
   kind; its row for code n is at index n - 1. */

#include <string.h>

#include "base/kpnp_count.h"
#include "kpnp_diag.h"

#define TEXT(s) {(const uint8_t *)(s), sizeof(s) - 1u}

/* One row: the enum name gives the name text, the rest is stated. */
#define ROW(code, section, req, result, kind, text) \
	{(uint32_t)sizeof(kpnp_diag_info), (code), TEXT(#code), TEXT(section), TEXT(req), TEXT(text), (result), (kind)}

static const kpnp_diag_info table[] = {
	ROW(KPNP_DIAG_SHORT_HEADER, "5.1", "REQ-HDR-005", KPNP_DISCARDED, KPNP_DIAGK_DISCARD,
	    "a datagram shorter than a header was discarded"),
	ROW(KPNP_DIAG_BAD_FLAGS, "5.1", "REQ-HDR-006", KPNP_DISCARDED, KPNP_DIAGK_DISCARD,
	    "a datagram whose bits 6 and 7 are not as given was discarded"),
	ROW(KPNP_DIAG_SEALED, "5.1", "REQ-HDR-007", KPNP_DISCARDED, KPNP_DIAGK_DISCARD,
	    "a datagram marked sealed was discarded, no sealing extension being active"),
	ROW(KPNP_DIAG_WRONG_CONN, "5.1", "REQ-HDR-008", KPNP_DISCARDED, KPNP_DIAGK_DISCARD,
	    "a datagram with another connection's identifier was discarded"),
	ROW(KPNP_DIAG_BAD_FRAMING, "6.2", "REQ-FRAME-002", KPNP_DISCARDED, KPNP_DIAGK_DISCARD,
	    "a datagram whose messages cannot be read as the framing requires was discarded"),
	ROW(KPNP_DIAG_DUPLICATE, "5.3", "REQ-ACK-002", KPNP_DISCARDED, KPNP_DIAGK_COUNT_ONLY,
	    "a datagram whose sequence was received before was discarded"),
	ROW(KPNP_DIAG_TOO_OLD, "5.3", "REQ-ACK-002", KPNP_DISCARDED, KPNP_DIAGK_COUNT_ONLY,
	    "a datagram whose sequence is too far below the highest received was discarded"),
	ROW(KPNP_DIAG_AFTER_CLOSE, "5.6", "REQ-CLOSE-008", KPNP_DISCARDED, KPNP_DIAGK_COUNT_ONLY,
	    "a datagram of a connection that has closed was discarded"),
	ROW(KPNP_DIAG_DIRECT_EXPIRED, "5.5", "", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "a direct message was dropped unsent at its expiry"),
	ROW(KPNP_DIAG_ACK_IGNORED, "5.3", "REQ-ACK-003", KPNP_OK, KPNP_DIAGK_SURVIVED,
	    "an acknowledgement of a sequence not sent, or too old, was ignored"),
	ROW(KPNP_DIAG_RTT_NO_SAMPLE, "5.3", "", KPNP_OK, KPNP_DIAGK_SURVIVED,
	    "an acknowledgement gave no round-trip sample"),
	ROW(KPNP_DIAG_STREAM_UNKNOWN, "6.4", "REQ-STREAM-010", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a STREAM message named a stream that does not exist"),
	ROW(KPNP_DIAG_STREAM_WINDOW, "6.4", "REQ-STREAM-008", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a STREAM message carried a byte at or beyond the end of the window"),
	ROW(KPNP_DIAG_STREAM_END, "6.4", "REQ-STREAM-013", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a STREAM message ended beyond the largest stream offset"),
	ROW(KPNP_DIAG_STREAM_MAX_MESSAGE, "6.2", "REQ-FRAME-004", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a message on a stream was longer than the largest message the receiver accepts"),
	ROW(KPNP_DIAG_STREAM_MALFORMED, "6.1", "REQ-INT-005", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a message had a malformed type, length or field"),
	ROW(KPNP_DIAG_WRONG_SIDE, "6.5", "REQ-MSG-004", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a core message arrived from the wrong side"),
	ROW(KPNP_DIAG_WRONG_PLACE, "6.5", "REQ-MSG-005", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a core message arrived in the wrong place"),
	ROW(KPNP_DIAG_UNKNOWN_TYPE, "6.3", "REQ-UNKNOWN-002", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a message of an unknown type that the receiver cannot do without arrived"),
	ROW(KPNP_DIAG_GIVEN_UP_ACKS, "5.3", "REQ-ACK-004", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "the connection was given up: too many datagrams went unacknowledged"),
	ROW(KPNP_DIAG_GIVEN_UP_SILENCE, "5.6", "REQ-CLOSE-002", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "the connection was given up: nothing was received for the idle limit"),
	ROW(KPNP_DIAG_CANNOT_HOLD_CLASS, "5.6", "", KPNP_E_CANNOT_HOLD, KPNP_DIAGK_SURVIVED,
	    "a class was declared that the binding cannot hold; its records are stepped over"),
	ROW(KPNP_DIAG_CANNOT_HOLD_VALUE, "5.6", "", KPNP_E_CANNOT_HOLD, KPNP_DIAGK_SURVIVED,
	    "a value did not fit its member; what held it was not delivered"),
	ROW(KPNP_DIAG_HELLO_FIRST, "4.5", "REQ-HELLO-017", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "the first message on stream 0 was not HELLO"),
	ROW(KPNP_DIAG_HELLO_SECOND, "4.5", "REQ-HELLO-019", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a second HELLO arrived on the connection"),
	ROW(KPNP_DIAG_HELLO_SIZE, "4.5", "REQ-HELLO-018", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a HELLO body exceeded the size limit"),
	ROW(KPNP_DIAG_HELLO_OFFERED, "4.5", "REQ-HELLO-007", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a HELLO carried an unacceptable offered version list"),
	ROW(KPNP_DIAG_HELLO_BAD, "4.5", "REQ-HELLO-005", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a HELLO body was malformed or held an out-of-range parameter"),
	ROW(KPNP_DIAG_EXT_BAD, "4.7", "REQ-EXT-006", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a HELLO carried an invalid ext parameter"),
	ROW(KPNP_DIAG_PARAM_BAD, "4.6", "REQ-PARAM-008", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a PARAM body was malformed, oversized, or out of range"),
	ROW(KPNP_DIAG_HTTP_URLS, "12.4", "REQ-HTTP-009", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "the HTTP base URL list for KP_DRAFT_HASHFETCH_1 was invalid"),
	ROW(KPNP_DIAG_LEVEL_SERIAL, "7.1", "REQ-LEVEL-007", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a LEVEL serial did not advance by one"),
	ROW(KPNP_DIAG_LEVEL_GAMEDIR, "7.1", "REQ-LEVEL-014", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a LEVEL changed the game directory"),
	ROW(KPNP_DIAG_LEVEL_BAD, "7.1", "REQ-LEVEL-008", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a LEVEL body was malformed or invalid"),
	ROW(KPNP_DIAG_CLASS_BAD, "7.2", "REQ-CLASS-006", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a CLASSDEF body was malformed or invalid"),
	ROW(KPNP_DIAG_READY_CLASSES, "7.2", "REQ-CLASS-018", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "READY arrived without the required player and input classes"),
	ROW(KPNP_DIAG_ENTER_EARLY, "11.1", "REQ-SIGNON-007", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "ENTER arrived before READY"),
	ROW(KPNP_DIAG_CONTROL_BAD, "10", "REQ-INPUT-005", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a COMMAND or USERINFO body was malformed or out of range"),
	ROW(KPNP_DIAG_MANIFEST_BAD, "12.1", "REQ-MANIFEST-002", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a MANIFEST body was malformed or invalid"),
	ROW(KPNP_DIAG_STALE_LEVEL, "6.5", "REQ-MSG-002", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "a message for an older level was dropped"),
	ROW(KPNP_DIAG_STALE_SIGNON, "11.1", "REQ-SIGNON-005", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "a pre-ENTER message for an older level was dropped"),
	ROW(KPNP_DIAG_FORBIDDEN_CMD, "10", "", KPNP_OK, KPNP_DIAGK_SURVIVED,
	    "retired: no longer counted"),
	ROW(KPNP_DIAG_PORT_MOVED, "5.2", "REQ-DEMUX-003", KPNP_OK, KPNP_DIAGK_SURVIVED,
	    "a connection's peer moved to a different port"),
	ROW(KPNP_DIAG_CONNECT_TIMEOUT, "4.4", "REQ-XLOSS-003", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "no datagram was received in the five seconds after the accepting answer"),
	ROW(KPNP_DIAG_COMMAND_RATE, "10", "REQ-INPUT-007", KPNP_OK, KPNP_DIAGK_SURVIVED,
	    "a COMMAND over the server's per-second limit was ignored"),
	ROW(KPNP_DIAG_PENDING_TIMEOUT, "4.4", "REQ-XLOSS-002", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "a pending connection received no datagram in the five seconds after its last answer"),
	ROW(KPNP_DIAG_OWN_FAULT, "5.6", "", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "this side could not go on for a failure of its own"),
	ROW(KPNP_DIAG_SNAP_BAD, "8.2", "REQ-RECORD-002", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a SNAP held a malformed or invalid record"),
	ROW(KPNP_DIAG_SNAP_PARTS, "8.4", "REQ-PART-010", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "the parts of one snapshot did not agree"),
	ROW(KPNP_DIAG_SNAP_NO_BASE, "8.3", "REQ-BASE-004", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "a SNAP whose base is not held was discarded"),
	ROW(KPNP_DIAG_SNAP_DROPPED, "8.4", "REQ-PART-004", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "a part of an older snapshot, or the parts of an incomplete one, were dropped"),
	ROW(KPNP_DIAG_SNAP_NO_ROOM, "8.3", "", KPNP_OK, KPNP_DIAGK_SURVIVED,
	    "a snapshot did not fit beside those the client keeps and was dropped as if lost"),
	ROW(KPNP_DIAG_INPUT_BAD, "10", "REQ-INPUT-009", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "an INPUT body was malformed or invalid"),
	ROW(KPNP_DIAG_INPUT_OLD, "8.3", "REQ-BASE-005", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "the \"snap\" of an INPUT from an older datagram was ignored"),
	ROW(KPNP_DIAG_ACK_AHEAD, "8.3", "REQ-BASE-002", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "an INPUT acknowledged a snapshot that was not sent"),
	ROW(KPNP_DIAG_EVENT_BAD, "9.1", "REQ-EVENT-004", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "an EVENT body was malformed or invalid"),
	ROW(KPNP_DIAG_CEVENT_BAD, "9.5", "REQ-CEVENT-005", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a CEVENT body was malformed or invalid"),
	ROW(KPNP_DIAG_CEVENT_RATE, "9.5", "REQ-CEVENT-008", KPNP_OK, KPNP_DIAGK_SURVIVED,
	    "a client event record beyond the rate of its class was discarded"),
	ROW(KPNP_DIAG_TABLE_BAD, "7.5", "REQ-TABLE-008", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a TABLEDEF or TABLESET body was malformed or invalid"),
	ROW(KPNP_DIAG_BASELINE_BAD, "8.5", "REQ-BASELINE-004", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a BASELINE body was malformed or invalid"),
	ROW(KPNP_DIAG_DECL_LIMIT, "7.6", "REQ-LIMIT-007", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "the server passed a limit the client stated"),
	ROW(KPNP_DIAG_UNIT_REFUSED, "9.2", "REQ-LEGACY-001", KPNP_E_INVALID, KPNP_DIAGK_SURVIVED,
	    "a unit whose first byte the table does not list was not sent"),
	ROW(KPNP_DIAG_NOT_ENTERED, "11.1", "REQ-SIGNON-002", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "an unreliable event or unit for a client that has not entered the level was not sent"),
	ROW(KPNP_DIAG_BASE_EVICTED, "8.3", "", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "a snapshot kept as a delta base was given up at the budget; one with no base follows"),
	ROW(KPNP_DIAG_FILEREQ_BAD, "12.3", "REQ-FETCH-006", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a FILEREQ body was malformed, or named an entry not in the manifest or an offset past its size"),
	ROW(KPNP_DIAG_FILEDATA_BAD, "12.3", "REQ-FETCH-008", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a FILEDATA body was malformed or held more than 16384 bytes of data"),
	ROW(KPNP_DIAG_FILEDATA_STALE, "12.3", "REQ-FETCH-002", KPNP_OK, KPNP_DIAGK_COUNT_ONLY,
	    "a FILEDATA the newest request does not lead the client to expect was ignored"),
	ROW(KPNP_DIAG_DEMO_CUT, "13", "REQ-DEMO-003", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "a demo file ended inside a record"),
	ROW(KPNP_DIAG_DEMO_BROKEN, "13", "REQ-DEMO-008", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "a demo file held a malformed record header"),
	ROW(KPNP_DIAG_DEMO_REFUSED, "13", "REQ-DEMO-011", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a demo file had no signature or first records of kind 1 and 2, or a HELLO record past its maximum"),
	ROW(KPNP_DIAG_DEMO_EXT, "13", "", KPNP_E_CLOSED, KPNP_DIAGK_ENDED,
	    "a demo file used an extension the library lacks"),
	ROW(KPNP_DIAG_DEMO_LIMIT, "13", "", KPNP_E_LIMIT, KPNP_DIAGK_ENDED,
	    "a demo file stated a limit above the player's"),
	ROW(KPNP_DIAG_DEMO_DGRAM, "13", "REQ-DEMO-002", KPNP_E_PROTOCOL, KPNP_DIAGK_PROTOCOL,
	    "a demo file held a record of kind 4 longer than a datagram can be"),
};
_Static_assert(COUNT_OF(table) == KPNP_DIAG_LAST, "a row for every code, the last one KPNP_DIAG_LAST");

uint32_t kpnp_diag_count(void)
{
	return (uint32_t)COUNT_OF(table);
}

const kpnp_diag_info *kpnp_diag_info_of(uint32_t diag)
{
	if (diag < 1u || diag > kpnp_diag_count()) {
		return NULL;
	}
	return &table[diag - 1u];
}

bool kpnp_diag_is_event(uint32_t diag)
{
	const kpnp_diag_info *i = kpnp_diag_info_of(diag);

	return i != NULL && i->kind != KPNP_DIAGK_COUNT_ONLY;
}

bool kpnp_diag_ends(uint32_t diag)
{
	const kpnp_diag_info *i = kpnp_diag_info_of(diag);

	return i != NULL && (i->kind == KPNP_DIAGK_PROTOCOL || i->kind == KPNP_DIAGK_ENDED);
}

kpnp_result kpnp_stats_size_ok(uint32_t size, size_t v1, size_t now)
{
	if (size % 8u != 0u) {
		return KPNP_E_STRUCT_SIZE;
	}
	return kpnp_check_size(size, v1, now);
}

kpnp_result kpnp_stats_check(uint32_t size)
{
	return kpnp_stats_size_ok(size, sizeof(kpnp_conn_stats), sizeof(kpnp_conn_stats));
}

kpnp_result kpnp_stats_fill(kpnp_conn_stats *out, const kpnp_conn_stats *src, size_t v1, size_t now)
{
	uint32_t size = out->size;
	kpnp_result r = kpnp_stats_size_ok(size, v1, now);

	if (r != KPNP_OK) {
		return r;
	}
	memcpy(out, src, size);
	out->size = size;
	out->pad = 0u;
	return KPNP_OK;
}
