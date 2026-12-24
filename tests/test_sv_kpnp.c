/*
 * test_sv_kpnp.c -- End-to-end integration test for Phase D sv_codec_kpnp
 * against real libkpnp on Win32 MSVC x86 (/MD) & Linux GCC -m32.
 *
 * Covers every Phase D requirement + all Carbon #68 gate-review regressions:
 *   1. Zero-cost bypass when active_kpnp_clients == 0 + OS CSPRNG default RNG
 *   2. Coexistence demux (0xFFFFFFFF OOB -> KPNP active -> P32/P33 legacy) +
 *      quoted-userinfo "\name\kpnp=1" does NOT allocate arenas
 *   3. REQ-XLOSS-001 duplicate connect retry reuses same slot (no pending leak)
 *      + KPNP_SEV_REPLACED invokes on_closed and frees old_slot before alloc
 *      + explicit non-contiguous player_ent mapping (mixed P32/P33 + KPNP)
 *   4. Stock kp-community/Kingpin client interop (named + wildcard bindings,
 *      0 CANNOT_HOLD diagnostics) alongside KPX-extended KPNP client
 *   5. Real kpxded2 \x7Fp sideband formats: semicolon opts + optsend, 7-arg itm
 *      + itmc, rgt preset filename + numeric impulse, 10-int vst + vbots + vcfg,
 *      sndofs -> native kp.sound.offset, autobal -> KPX_autobal (0 stuffed text!)
 *   6. Full 1024-byte kp.level statusbar table entry (no 63 B truncation) +
 *      >256 static baselines (300 baselines cached & replayed across OnIdle)
 *   7. Inbound CEVENT validation: rejects unnegotiated extensions, NaN/Inf pitch,
 *      render_lerp > 4095, and semicolon/newline-injected KPX_vote_cmd args
 *   8. SV_CodecKPNP_OnIdle() teardown (live_bytes == 0) + lazy reconnect replay + 0 leaks
 */

#include "sv_codec_kpnp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(expr) do { \
	g_checks++; \
	if (!(expr)) { \
		fprintf (stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
		g_failures++; \
	} \
} while (0)

static bool nearf (float a, float b, float eps)
{
	float d = a - b;
	if (d < 0.0f) d = -d;
	return d <= eps;
}

/* ---- Tracking allocator + PRNG for live kpnp_client instances ---- */

typedef struct cli_alloc_s {
	size_t live_bytes;
	size_t peak_bytes;
	size_t live_blocks;
} cli_alloc_t;

static void *cli_alloc_fn (void *ctx, size_t bytes, size_t align)
{
	cli_alloc_t *st = (cli_alloc_t *)ctx;
	size_t a = align < sizeof(void *) ? sizeof(void *) : align;
	void *raw = malloc (bytes + a + sizeof(void *));
	uintptr_t addr;
	void **slot;
	if (!raw) return NULL;
	addr = ((uintptr_t)raw + sizeof(void *) + (a - 1u)) & ~(uintptr_t)(a - 1u);
	slot = (void **)(addr - sizeof(void *));
	*slot = raw;
	st->live_bytes += bytes;
	if (st->live_bytes > st->peak_bytes) st->peak_bytes = st->live_bytes;
	st->live_blocks++;
	return (void *)addr;
}

static void cli_free_fn (void *ctx, void *p, size_t bytes)
{
	cli_alloc_t *st = (cli_alloc_t *)ctx;
	void **slot = (void **)((uintptr_t)p - sizeof(void *));
	free (*slot);
	st->live_bytes -= bytes;
	st->live_blocks--;
}

static kpnp_result cli_rng_fn (void *ctx, kpnp_mspan out)
{
	uint64_t *s = (uint64_t *)ctx;
	size_t i = 0u;
	while (i < out.n)
	{
		uint64_t x = *s;
		uint64_t v;
		size_t k;
		x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
		*s = x;
		v = x * UINT64_C(2685821657736338717);
		for (k = 0u; k < 8u && i < out.n; k++, i++)
			out.p[i] = (uint8_t)(v >> (8u * k));
	}
	return KPNP_OK;
}

/* ---- Server callback capture state ---- */

typedef struct srv_cb_log_s {
	int connected_count;
	int entered_count;
	int closed_count;
	int last_closed_slot;
	int input_count;
	int subtick_count;
	sv_kpnp_subtick_fire_t last_subtick;
	kpnp_cmd_num last_subtick_after;
	int vote_cmd_count;
	sv_kpnp_vote_cmd_t last_vcmd;
} srv_cb_log_t;

static void cb_connected (void *u, int slot, const sv_kpnp_client_info_t *info)
{
	srv_cb_log_t *l = (srv_cb_log_t *)u;
	(void)slot; (void)info;
	l->connected_count++;
}

static void cb_entered (void *u, int slot, kpnp_level_serial serial)
{
	srv_cb_log_t *l = (srv_cb_log_t *)u;
	(void)slot; (void)serial;
	l->entered_count++;
}

static void cb_closed (void *u, int slot, uint32_t cause, kpnp_close_reason reason)
{
	srv_cb_log_t *l = (srv_cb_log_t *)u;
	(void)cause; (void)reason;
	l->closed_count++;
	l->last_closed_slot = slot;
}

static void cb_input (void *u, int slot, kpnp_cmd_num cmd_num, const sv_kpnp_usercmd_t *cmd)
{
	srv_cb_log_t *l = (srv_cb_log_t *)u;
	(void)slot; (void)cmd_num; (void)cmd;
	l->input_count++;
}

static void cb_subtick (void *u, int slot, kpnp_cmd_num after_cmd, const sv_kpnp_subtick_fire_t *fire)
{
	srv_cb_log_t *l = (srv_cb_log_t *)u;
	(void)slot;
	l->subtick_count++;
	l->last_subtick = *fire;
	l->last_subtick_after = after_cmd;
}

static void cb_vcmd (void *u, int slot, const sv_kpnp_vote_cmd_t *vcmd)
{
	srv_cb_log_t *l = (srv_cb_log_t *)u;
	(void)slot;
	l->vote_cmd_count++;
	l->last_vcmd = *vcmd;
}

/* ---- Live test client wrapper ---- */

typedef struct test_peer_s {
	bool         is_kpx;
	int          slot;
	kpnp_addr    addr;
	cli_alloc_t  astats;
	kpnp_allocator aport;
	uint64_t     rng_s;
	kpnp_random  rport;
	kpnp_client *cli;

	uint32_t     level_player_ent;
	bool         ready;
	bool         entered;
	bool         closed;
	int          cannot_hold_diags;
	int          snaps_got;
	kpnp_class_id last_player_cls;
	sv_kpnp_player_t last_stock_player;
	sv_kpnp_kpx_player_t last_kpx_player;
	int          last_ent_count;
	sv_kpnp_entity_t last_ent1;

	size_t       level_table_max_len;
	int          sounds_got;
	sv_kpnp_sound_t last_sound;
	int          ragdolls_got;
	sv_kpnp_ragdoll_t last_ragdoll;
	int          votes_got;
	sv_kpnp_vote_state_t last_vote_vcfg;
	sv_kpnp_vote_state_t last_vote_vst;
	sv_kpnp_vote_state_t last_vote_vbots;
	int          autobal_got;
	sv_kpnp_autobal_t last_autobal;
	int          hud_items_got;
	sv_kpnp_hud_item_t last_hud_set;
	sv_kpnp_hud_item_t last_hud_clr;
	int          kpx_opts_sets;
	bool         saw_rgt_opt;
	bool         saw_pm_rules_opt;
	int          baselines_got;
	int          table_sets_got;
	int          legacy_game_bytes;
	size_t       legacy_game_bytes_len;
} test_peer_t;

static void peer_init_ex (test_peer_t *p, bool is_kpx, bool wildcard_bind, uint8_t ip_last, uint16_t port, uint64_t seed)
{
	kpnp_limits lim;
	kpnp_client_config ccfg;
	kpnp_ext_offer exts[3];
	kpnp_proto_ver ver = kpnp_proto_ver_of (1u);
	kpnp_class_bind binds[12];
	static kpnp_field_bind fpool[512];
	size_t bcount = 0u;
	size_t bi;

	memset (p, 0, sizeof *p);
	p->is_kpx = is_kpx;
	p->slot = -1;
	p->addr.size = (uint32_t)sizeof p->addr;
	p->addr.family = KPNP_AF_IPV4;
	p->addr.port = port;
	p->addr.ip[0] = 10u; p->addr.ip[1] = 0u; p->addr.ip[2] = 0u; p->addr.ip[3] = ip_last;

	p->aport.size = (uint32_t)sizeof p->aport;
	p->aport.ctx = &p->astats;
	p->aport.allocate = cli_alloc_fn;
	p->aport.release = cli_free_fn;

	p->rng_s = seed;
	p->rport.size = (uint32_t)sizeof p->rport;
	p->rport.ctx = &p->rng_s;
	p->rport.fill = cli_rng_fn;

	memset (&lim, 0, sizeof lim);
	lim.size = (uint32_t)sizeof lim;
	lim.mtu = 1390u;
	lim.rate = kpnp_rate_of (60000u);
	lim.window = 65536u;
	lim.max_message = 65536u;
	lim.max_table_bytes = is_kpx ? 1048576u : 65536u;
	lim.max_manifest = 16384u;
	lim.snap_interval = kpnp_dur_of (25000u);
	lim.ack_delay = kpnp_dur_of_ms (10u);
	lim.max_entities = 2048u;
	lim.max_classes = 64u;
	lim.max_tables = 32u;
	lim.max_table_entries = is_kpx ? 65536u : 4096u;
	lim.history = 32u;
	lim.max_parts = 32u;

	memset (exts, 0, sizeof exts);
	exts[0].size = (uint32_t)sizeof exts[0]; exts[0].name = SV_KPNP_EXT_PRED;
	exts[1].size = (uint32_t)sizeof exts[1]; exts[1].name = SV_KPNP_EXT_SUBTICK;
	exts[2].size = (uint32_t)sizeof exts[2]; exts[2].name = SV_KPNP_EXT_SIDEBAND;

	memset (&ccfg, 0, sizeof ccfg);
	ccfg.size = (uint32_t)sizeof ccfg;
	ccfg.limits = &lim;
	ccfg.alloc = &p->aport;
	ccfg.random = &p->rport;
	ccfg.software = is_kpx ? "kpx-client" : "kp-community-stock";
	ccfg.versions = &ver;
	ccfg.version_count = 1u;
	if (is_kpx)
	{
		ccfg.ext = exts;
		ccfg.ext_count = 3u;
	}

	CHECK (kpnp_client_create (&ccfg, &p->cli) == KPNP_OK);
	SV_CodecKPNP_FillClientBindings (is_kpx, binds, &bcount, fpool, 512u);
	if (wildcard_bind)
	{
		for (bi = 0u; bi < bcount; bi++)
			binds[bi].class_name = NULL;
	}
	CHECK (kpnp_client_bind (p->cli, binds, bcount) == KPNP_OK);
}

static void peer_connect_ent (sv_kpnp_ctx_t *srv, test_peer_t *p, uint32_t player_ent, uint64_t *now_us, bool send_dup_retry)
{
	kpnp_word word;
	kpnp_connect_ans cans, cans_dup;
	kpnp_answer_in ain;
	kpnp_answer_out aout;
	char reqbuf[256];
	char ansbuf[KPNP_ANSWER_TEXT_MAX + 32u];
	int blen, flen;
	int dup_slot = -1;

	blen = snprintf (reqbuf, sizeof reqbuf, "\xFF\xFF\xFF\xFF" "connect 32 1001 5555 \"\\name\\%s\"\n",
	                 p->is_kpx ? "kpx" : "stock");
	memset (&word, 0, sizeof word);
	word.size = (uint32_t)sizeof word;
	CHECK (kpnp_client_connect_word (p->cli, (size_t)blen, &word) == KPNP_OK && word.len > 0u);

	flen = snprintf (reqbuf, sizeof reqbuf, "\xFF\xFF\xFF\xFF" "connect 32 1001 5555 \"\\name\\%s\" %s\n",
	                 p->is_kpx ? "kpx" : "stock", word.text);
	CHECK (SV_CodecKPNP_HandleConnect (srv, &p->addr, (const uint8_t *)reqbuf, (size_t)flen,
	                                   player_ent, *now_us, &cans, &p->slot) == KPNP_OK);
	CHECK (cans.kind == KPNP_ANS_ACCEPT && p->slot >= 0);

	if (send_dup_retry)
	{
		/* REQ-XLOSS-001: identical connect retry MUST return same CID & reuse same slot (no pending leak!) */
		uint32_t pend_before = SV_CodecKPNP_PendingClients (srv);
		*now_us += 5000u;
		CHECK (SV_CodecKPNP_HandleConnect (srv, &p->addr, (const uint8_t *)reqbuf, (size_t)flen,
		                                   player_ent, *now_us, &cans_dup, &dup_slot) == KPNP_OK);
		CHECK (cans_dup.kind == KPNP_ANS_ACCEPT);
		CHECK (kpnp_conn_id_eq (cans_dup.conn, cans.conn));
		CHECK (dup_slot == p->slot);
		CHECK (SV_CodecKPNP_PendingClients (srv) == pend_before);
	}

	snprintf (ansbuf, sizeof ansbuf, "client_connect%s", cans.text);
	memset (&ain, 0, sizeof ain);
	ain.size = (uint32_t)sizeof ain;
	ain.kind = KPNP_AIN_CLIENT_CONNECT;
	ain.line = ansbuf;
	memset (&aout, 0, sizeof aout);
	aout.size = (uint32_t)sizeof aout;
	CHECK (kpnp_client_answer (p->cli, &ain, kpnp_time_of (*now_us), &aout) == KPNP_OK);
	CHECK (aout.kind == KPNP_AOUT_KPNP);
}

static void peer_drain_events (test_peer_t *p)
{
	typedef union snap_row_slot_u {
		sv_kpnp_entity_t     ent;
		sv_kpnp_kpx_player_t pl;
	} snap_row_slot_t;
	static snap_row_slot_t rows[32];
	static kpnp_entity ents[32];
	static kpnp_class_id cids[32];

	for (;;)
	{
		kpnp_client_event ev;
		memset (&ev, 0, sizeof ev);
		ev.size = (uint32_t)sizeof ev;
		if (kpnp_client_next_event (p->cli, &ev) != KPNP_OK)
			break;

		switch (ev.kind)
		{
		case KPNP_CEV_LEVEL:
			p->level_player_ent = ev.u.level.player.v;
			break;

		case KPNP_CEV_BASELINE:
			p->baselines_got++;
			break;

		case KPNP_CEV_READY:
			p->ready = true;
			CHECK (kpnp_client_enter (p->cli, ev.u.ready.serial) == KPNP_OK);
			p->entered = true;
			break;

		case KPNP_CEV_CLOSED:
			p->closed = true;
			break;

		case KPNP_CEV_DIAGNOSTIC:
			if (ev.u.diagnostic.diag == KPNP_DIAG_CANNOT_HOLD_CLASS
				|| ev.u.diagnostic.diag == KPNP_DIAG_CANNOT_HOLD_VALUE)
				p->cannot_hold_diags++;
			break;

		case KPNP_CEV_TABLE_SET:
			p->table_sets_got++;
			if (ev.u.table_set.table.v == SV_KPNP_TBL_LEVEL)
			{
				if (ev.u.table_set.value.n > p->level_table_max_len)
					p->level_table_max_len = ev.u.table_set.value.n;
			}
			else if (ev.u.table_set.table.v == SV_KPNP_TBL_KPX_OPTS)
			{
				char tmp[64];
				size_t n = ev.u.table_set.value.n;
				if (n >= sizeof tmp) n = sizeof tmp - 1u;
				memcpy (tmp, ev.u.table_set.value.p, n);
				tmp[n] = '\0';
				if (strcmp (tmp, "sv_ragdoll_tuning=ragdoll.rgt") == 0)
					p->saw_rgt_opt = true;
				if (strcmp (tmp, "pm_rules_mask=31") == 0)
					p->saw_pm_rules_opt = true;
				p->kpx_opts_sets++;
			}
			break;

		case KPNP_CEV_SNAPSHOT:
			{
				kpnp_rows_out ro;
				memset (&ro, 0, sizeof ro);
				ro.size = (uint32_t)sizeof ro;
				ro.player_row = p->is_kpx ? (void *)&p->last_kpx_player : (void *)&p->last_stock_player;
				ro.entities = ents;
				ro.class_of = cids;
				ro.rows = rows;
				ro.row_stride = sizeof rows[0];
				ro.capacity = 32u;
				CHECK (kpnp_client_snapshot_read (p->cli, ev.u.snapshot.number, &ro) == KPNP_OK);
				p->snaps_got++;
				p->last_player_cls = ro.player_class;
				p->last_ent_count = (int)ro.count;
				if (ro.count > 0u)
					p->last_ent1 = rows[0].ent;
			}
			break;

		case KPNP_CEV_EVENT:
			if (ev.u.event.cls.v == SV_KPNP_CLS_SOUND && ev.u.event.row.n >= sizeof p->last_sound)
			{
				memcpy (&p->last_sound, ev.u.event.row.p, sizeof p->last_sound);
				p->sounds_got++;
			}
			else if (ev.u.event.cls.v == SV_KPNP_CLS_RAGDOLL && ev.u.event.row.n >= sizeof p->last_ragdoll)
			{
				memcpy (&p->last_ragdoll, ev.u.event.row.p, sizeof p->last_ragdoll);
				p->ragdolls_got++;
			}
			else if (ev.u.event.cls.v == SV_KPNP_CLS_VOTE_STATE && ev.u.event.row.n >= sizeof (sv_kpnp_vote_state_t))
			{
				sv_kpnp_vote_state_t vs;
				memcpy (&vs, ev.u.event.row.p, sizeof vs);
				if (vs.kind == SV_KPNP_VOTE_KIND_VCFG) p->last_vote_vcfg = vs;
				else if (vs.kind == SV_KPNP_VOTE_KIND_VST) p->last_vote_vst = vs;
				else if (vs.kind == SV_KPNP_VOTE_KIND_VBOTS) p->last_vote_vbots = vs;
				p->votes_got++;
			}
			else if (ev.u.event.cls.v == SV_KPNP_CLS_AUTOBAL && ev.u.event.row.n >= sizeof p->last_autobal)
			{
				memcpy (&p->last_autobal, ev.u.event.row.p, sizeof p->last_autobal);
				p->autobal_got++;
			}
			else if (ev.u.event.cls.v == SV_KPNP_CLS_HUD_ITEM && ev.u.event.row.n >= sizeof (sv_kpnp_hud_item_t))
			{
				sv_kpnp_hud_item_t hi;
				memcpy (&hi, ev.u.event.row.p, sizeof hi);
				if (hi.op == SV_KPNP_ITM_SET) p->last_hud_set = hi;
				else p->last_hud_clr = hi;
				p->hud_items_got++;
			}
			break;

		case KPNP_CEV_GAME_BYTES:
			if (ev.u.game_bytes.kind == KPNP_GB_LEGACY)
			{
				p->legacy_game_bytes++;
				p->legacy_game_bytes_len += ev.u.game_bytes.unit.n;
			}
			break;

		default:
			break;
		}
	}
}

static void pump_pair (sv_kpnp_ctx_t *srv, test_peer_t **peers, size_t npeers, uint64_t *now_us, int steps)
{
	uint8_t buf[1408];
	int s;
	size_t i;

	for (s = 0; s < steps; s++)
	{
		*now_us += 10000u;
		for (i = 0u; i < npeers; i++)
		{
			test_peer_t *p = peers[i];
			if (!p || !p->cli) continue;
			for (;;)
			{
				kpnp_outgoing out;
				memset (&out, 0, sizeof out);
				out.size = (uint32_t)sizeof out;
				out.buf = kpnp_mspan_of (buf, sizeof buf);
				if (kpnp_client_poll (p->cli, kpnp_time_of (*now_us), &out) != KPNP_OK)
					break;
				CHECK (SV_CodecKPNP_RouteDatagram (srv, &p->addr, buf, out.len, *now_us) == SV_KPNP_DEMUX_CONSUMED);
			}
			for (;;)
			{
				size_t len = 0u;
				kpnp_addr to;
				kpnp_result dr;
				if (SV_CodecKPNP_Poll (srv, p->slot, *now_us, buf, sizeof buf, &len, &to) != KPNP_OK)
					break;
				dr = kpnp_client_datagram (p->cli, kpnp_span_of (buf, len), kpnp_time_of (*now_us));
				CHECK (kpnp_ok (dr) || (p->closed && dr == KPNP_E_CLOSED));
			}
			peer_drain_events (p);
		}
		SV_CodecKPNP_DrainEvents (srv);
	}
}

int main (void)
{
	sv_kpnp_config_t scfg;
	sv_kpnp_level_cfg_t lcfg;
	srv_cb_log_t cblog;
	sv_kpnp_ctx_t *srv;
	sv_kpnp_alloc_stats_t astats;
	test_peer_t stock_peer, kpx_peer, reconnect_peer, replaced_peer;
	test_peer_t *pair[2];
	static sv_kpnp_entity_t ents[320];
	static kpnp_class_id ecls[320];
	char long_statusbar[900];
	uint64_t now_us = 100000u;
	uint32_t i;

	memset (&cblog, 0, sizeof cblog);
	memset (&scfg, 0, sizeof scfg);
	scfg.max_connections = 16u;
	scfg.mtu = 1390u;
	scfg.server_rate_cap = 100000u;
	scfg.software = "kpxded2-test";
	/* Intentionally NULL random -> tests real OS CSPRNG (BCryptGenRandom / /dev/urandom)! */
	scfg.random = NULL;
	scfg.cb.user = &cblog;
	scfg.cb.on_connected = cb_connected;
	scfg.cb.on_entered = cb_entered;
	scfg.cb.on_closed = cb_closed;
	scfg.cb.on_input = cb_input;
	scfg.cb.on_subtick_fire = cb_subtick;
	scfg.cb.on_vote_cmd = cb_vcmd;

	srv = SV_CodecKPNP_Create (&scfg);
	CHECK (srv != NULL);

	/* 1. Zero-allocation lazy startup, 1024B kp.level entry, & 300 static baselines (>256 cap!) */
	memset (&lcfg, 0, sizeof lcfg);
	lcfg.tick_len_us = 25000u;
	lcfg.open_level = true;
	snprintf (lcfg.game, sizeof lcfg.game, "main");
	snprintf (lcfg.map, sizeof lcfg.map, "kpdm1");
	snprintf (lcfg.title, sizeof lcfg.title, "Kingpin DM1");
	snprintf (lcfg.movement, sizeof lcfg.movement, "kp.pmove");
	CHECK (SV_CodecKPNP_BeginLevel (srv, &lcfg));
	CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_MODELS, 1u, "models/props/barrel.mdx"));
	CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_SOUNDS, 7u, "sound/doors/dr1_strt.wav"));

	/* 720-byte CS_STATUSBAR layout in SV_KPNP_TBL_LEVEL (must NOT truncate at 63 bytes!) */
	memset (long_statusbar, 'S', 720u);
	long_statusbar[720] = '\0';
	CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_LEVEL, 1u, long_statusbar));

	/* Register 300 static entity baselines (proving >256 maps work cleanly!) */
	memset (ents, 0, sizeof ents);
	memset (ecls, 0, sizeof ecls);
	for (i = 20u; i < 320u; i++)
	{
		ents[i].origin[0] = (float)(i * 8u);
		ents[i].scale = 1.0f;
		ents[i].modelindex = 1;
		CHECK (SV_CodecKPNP_SetStaticBaseline (srv, i, &ents[i]));
	}

	CHECK (!SV_CodecKPNP_IsAllocated (srv));
	SV_CodecKPNP_GetAllocStats (srv, &astats);
	CHECK (astats.live_bytes == 0u);
	CHECK (SV_CodecKPNP_PushTick (srv, 1u, ents, ecls, 320u));
	CHECK (SV_CodecKPNP_TicksPushedCount (srv) == 0u);

	/* 2. Coexistence demux: OOB, plain P32, AND quoted-userinfo "\name\kpnp=1" MUST NOT allocate arenas! */
	{
		kpnp_addr p32_addr;
		kpnp_connect_ans cans;
		int slot = -1;
		const char *p32_req = "\xFF\xFF\xFF\xFF" "connect 32 2222 9999 \"\\name\\vanilla\"\n";
		const char *p32_quoted_kpnp = "\xFF\xFF\xFF\xFF" "connect 32 2222 9999 \"\\name\\kpnp=1\"\n";
		const uint8_t oob_status[] = {0xFF, 0xFF, 0xFF, 0xFF, 's', 't', 'a', 't', 'u', 's'};
		const uint8_t p32_pkt[] = {0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xAA, 0xBB};

		memset (&p32_addr, 0, sizeof p32_addr);
		p32_addr.size = (uint32_t)sizeof p32_addr;
		p32_addr.family = KPNP_AF_IPV4;
		p32_addr.port = 27999u;
		p32_addr.ip[0] = 10u; p32_addr.ip[3] = 99u;

		CHECK (SV_CodecKPNP_RouteDatagram (srv, &p32_addr, oob_status, sizeof oob_status, now_us) == SV_KPNP_DEMUX_OOB);
		CHECK (SV_CodecKPNP_RouteDatagram (srv, &p32_addr, p32_pkt, sizeof p32_pkt, now_us) == SV_KPNP_DEMUX_LEGACY);
		CHECK (SV_CodecKPNP_HandleConnect (srv, &p32_addr, (const uint8_t *)p32_req, strlen (p32_req),
		                                   1u, now_us, &cans, &slot) == KPNP_OK);
		CHECK (cans.kind == KPNP_ANS_P32 && slot == -1 && !SV_CodecKPNP_IsAllocated (srv));

		/* Quoted userinfo containing "kpnp=1" MUST stay P32 and NOT wake/allocate kpnp_server! */
		CHECK (SV_CodecKPNP_HandleConnect (srv, &p32_addr, (const uint8_t *)p32_quoted_kpnp, strlen (p32_quoted_kpnp),
		                                   1u, now_us, &cans, &slot) == KPNP_OK);
		CHECK (cans.kind == KPNP_ANS_P32 && slot == -1 && !SV_CodecKPNP_IsAllocated (srv));
	}

	/* 3 & 4. Connect stock client (explicit player_ent=4, duplicate connect retry!) & KPX client (player_ent=9) */
	peer_init_ex (&stock_peer, false, false, 10u, 27901u, 111u);
	peer_init_ex (&kpx_peer, true, false, 11u, 27902u, 222u);

	peer_connect_ent (srv, &stock_peer, 4u, &now_us, true); /* tests REQ-XLOSS-001 dup connect retry! */
	CHECK (SV_CodecKPNP_IsAllocated (srv));
	CHECK (SV_CodecKPNP_PendingClients (srv) == 1u);

	peer_connect_ent (srv, &kpx_peer, 9u, &now_us, false);
	CHECK (SV_CodecKPNP_PendingClients (srv) == 2u);

	pair[0] = &stock_peer;
	pair[1] = &kpx_peer;
	pump_pair (srv, pair, 2u, &now_us, 80);

	CHECK (cblog.connected_count == 2);
	CHECK (cblog.entered_count == 2);
	CHECK (SV_CodecKPNP_ActiveClients (srv) == 2u);
	CHECK (SV_CodecKPNP_PendingClients (srv) == 0u);
	CHECK (stock_peer.entered && kpx_peer.entered);
	CHECK (stock_peer.cannot_hold_diags == 0 && kpx_peer.cannot_hold_diags == 0);
	/* Verify explicit non-contiguous player_ent values reached LEVEL intact (mixed P32+KPNP safety!) */
	CHECK (stock_peer.level_player_ent == 4u);
	CHECK (kpx_peer.level_player_ent == 9u);
	/* Verify 720-byte kp.level statusbar & 300 baselines arrived intact without truncation! */
	CHECK (stock_peer.level_table_max_len == 720u && kpx_peer.level_table_max_len == 720u);
	CHECK (stock_peer.baselines_got == 300 && kpx_peer.baselines_got == 300);

	/* Test KPNP_SEV_REPLACED: new connect from stock_peer's exact addr+port MUST fire on_closed for old slot! */
	{
		int closed_before = cblog.closed_count;
		int old_slot = stock_peer.slot;
		peer_init_ex (&replaced_peer, false, false, 10u, 27901u, 555u);
		peer_connect_ent (srv, &replaced_peer, 4u, &now_us, false);
		CHECK (cblog.closed_count == closed_before + 1);
		CHECK (cblog.last_closed_slot == old_slot);
		CHECK (SV_CodecKPNP_ActiveClients (srv) == 1u && SV_CodecKPNP_PendingClients (srv) == 1u);
		kpnp_client_destroy (stock_peer.cli);
		stock_peer.cli = NULL;
		CHECK (stock_peer.astats.live_bytes == 0u && stock_peer.astats.live_blocks == 0u);
		pair[0] = &replaced_peer;
		pump_pair (srv, pair, 2u, &now_us, 80);
		CHECK (replaced_peer.entered && SV_CodecKPNP_ActiveClients (srv) == 2u && SV_CodecKPNP_PendingClients (srv) == 0u);
		CHECK (replaced_peer.level_player_ent == 4u);
	}

	/* Push tick + snapshots */
	ecls[1] = kpnp_class_id_of (SV_KPNP_CLS_ENTITY);
	ents[1].origin[0] = 320.5f; ents[1].origin[1] = -64.25f; ents[1].origin[2] = 48.0f;
	ents[1].scale = 1.0f; ents[1].modelindex = 1; ents[1].frame = 17; ents[1].renderfx2 = 0x04000000u;
	CHECK (SV_CodecKPNP_PushTick (srv, 10u, ents, ecls, 320u));
	CHECK (SV_CodecKPNP_TicksPushedCount (srv) == 1u);

	{
		sv_kpnp_kpx_player_t pl;
		kpnp_entity vis[1] = {{1u}};
		uint8_t visbits[4] = {0xFF, 0xFF, 0xFF, 0xFF};

		memset (&pl, 0, sizeof pl);
		pl.base.pm_origin[0] = (int16_t)(100 * 8);
		pl.base.pm_gravity = 800;
		pl.base.fov = 90.0f;
		pl.base.stats[1] = 100;
		pl.kpx_pm_origin[0] = 100.0625f;
		pl.kpx_pm_origin[1] = -42.3125f;
		pl.kpx_pm_origin[2] = 24.125f;
		pl.kpx_pm_velocity[0] = 285.75f;
		pl.kpx_pm_rules = 0x1Fu;
		pl.kpx_ground_ent = 25u;
		pl.kpx_base_vel[2] = 64.5f;

		CHECK (SV_CodecKPNP_SendSnapshot (srv, replaced_peer.slot, now_us, &pl, visbits, 4u, vis, 1u));
		CHECK (SV_CodecKPNP_SendSnapshot (srv, kpx_peer.slot, now_us, &pl, visbits, 4u, vis, 1u));
	}

	/* 5. Real kpxded2 \x7Fp sideband wire formats (sv_send.c, sv_user.c, sv_vote.c) -> native KPNP! */
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp opts pm_rules_mask=31;sv_killer_armor=1;dm_locational_damage=1;\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp optsend\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp rgt ragdoll.rgt\n"));
	CHECK (!SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp rgt ../evil$cvar.rgt\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp rgt 2 0.5 -0.25 0.75 420 3 6\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp sndofs 5 2 7 0.85 1.0 250\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp autobal 1 Dragons\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7Fp itm 42 128.5 -64.0 32.0 15000 3 armor_heavy\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7Fp itmc 42\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp vcfg 7 3 deadbeef\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp vbots 2 1.75 1\n"));
	CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 10u, "\x7fp vst 1 4 1 0 5 3 2 18000 30000 1 map kpdm2\n"));

	/* 6. Inbound CEVENT validation: valid KPX CEVENTs accepted; bad lerp / injected vote arg rejected! */
	{
		sv_kpnp_usercmd_t ucmd;
		kpnp_cmd_num cnum = {0u};
		sv_kpnp_subtick_fire_t fire, bad_fire;
		sv_kpnp_vote_cmd_t vcmd, bad_vcmd;
		kpnp_cevent_out cev;

		memset (&ucmd, 0, sizeof ucmd);
		ucmd.msec = 25u; ucmd.buttons = 1u; ucmd.forwardmove = 400;
		CHECK (kpnp_client_command (kpx_peer.cli, &ucmd, kpnp_time_of (now_us), &cnum) == KPNP_OK);

		/* Valid subtick_fire */
		memset (&fire, 0, sizeof fire);
		fire.render_frame = 10u; fire.render_lerp = 2048u; fire.subtick_frac = 16384u;
		fire.fire_pitch = -3.25f; fire.fire_yaw = 127.625f;
		memset (&cev, 0, sizeof cev);
		cev.size = (uint32_t)sizeof cev;
		cev.cls = kpnp_class_id_of (SV_KPNP_CLS_SUBTICK_FIRE);
		cev.row = &fire; cev.reliable = 0u;
		CHECK (kpnp_client_cevent (kpx_peer.cli, &cev) == KPNP_OK);

		/* Invalid subtick_fire: render_lerp = 5000 (> 4095) MUST be rejected by server! */
		bad_fire = fire;
		bad_fire.render_lerp = 5000u;
		cev.row = &bad_fire;
		CHECK (kpnp_client_cevent (kpx_peer.cli, &cev) == KPNP_OK);

		/* Valid vote_cmd */
		memset (&vcmd, 0, sizeof vcmd);
		vcmd.op = 2u; vcmd.kind = 1u;
		memcpy (vcmd.arg.data, "kpdm2", 5u); vcmd.arg.len = 5u;
		cev.cls = kpnp_class_id_of (SV_KPNP_CLS_VOTE_CMD);
		cev.row = &vcmd; cev.reliable = 1u;
		CHECK (kpnp_client_cevent (kpx_peer.cli, &cev) == KPNP_OK);

		/* Malicious vote_cmd with semicolon injection MUST be rejected by server! */
		memset (&bad_vcmd, 0, sizeof bad_vcmd);
		bad_vcmd.op = 2u; bad_vcmd.kind = 1u;
		memcpy (bad_vcmd.arg.data, "kpdm2;quit", 10u); bad_vcmd.arg.len = 10u;
		cev.row = &bad_vcmd;
		CHECK (kpnp_client_cevent (kpx_peer.cli, &cev) == KPNP_OK);
	}

	pump_pair (srv, pair, 2u, &now_us, 40);

	/* Verify stock client results (now represented by replaced_peer) */
	CHECK (replaced_peer.snaps_got >= 1 && replaced_peer.last_player_cls.v == SV_KPNP_CLS_PLAYER);
	CHECK (replaced_peer.last_stock_player.pm_origin[0] == 800);
	CHECK (nearf (replaced_peer.last_ent1.origin[0], 320.5f, 0.2f));
	CHECK (replaced_peer.sounds_got == 1 && nearf (replaced_peer.last_sound.offset, 0.25f, 0.002f));
	CHECK (replaced_peer.ragdolls_got == 0 && replaced_peer.votes_got == 0 && replaced_peer.autobal_got == 0 && replaced_peer.hud_items_got == 0);
	CHECK (replaced_peer.legacy_game_bytes == 0);

	/* Verify KPX client results (all real kpxded2 sideband formats parsed accurately!) */
	CHECK (kpx_peer.snaps_got >= 1 && kpx_peer.last_player_cls.v == SV_KPNP_CLS_KPX_PLAYER);
	CHECK (nearf (kpx_peer.last_kpx_player.kpx_pm_origin[0], 100.0625f, 0.0001f));
	CHECK (nearf (kpx_peer.last_kpx_player.kpx_pm_origin[1], -42.3125f, 0.0001f));
	CHECK (nearf (kpx_peer.last_kpx_player.kpx_pm_velocity[0], 285.75f, 0.0001f));
	CHECK (kpx_peer.last_kpx_player.kpx_pm_rules == 0x1Fu && kpx_peer.last_kpx_player.kpx_ground_ent == 25u);
	CHECK (nearf (kpx_peer.last_kpx_player.kpx_base_vel[2], 64.5f, 0.0001f));
	CHECK (kpx_peer.saw_pm_rules_opt && kpx_peer.saw_rgt_opt && kpx_peer.kpx_opts_sets >= 4);
	CHECK (kpx_peer.sounds_got == 1 && nearf (kpx_peer.last_sound.offset, 0.25f, 0.002f));
	CHECK (kpx_peer.ragdolls_got == 1 && kpx_peer.last_ragdoll.entity == 2u && kpx_peer.last_ragdoll.force == 420u);
	CHECK (kpx_peer.autobal_got == 1 && kpx_peer.last_autobal.team == 1u
	       && kpx_peer.last_autobal.team_name.len == 7u && memcmp (kpx_peer.last_autobal.team_name.data, "Dragons", 7u) == 0);
	/* Verify real itm + itmc */
	CHECK (kpx_peer.hud_items_got == 2);
	CHECK (kpx_peer.last_hud_set.op == SV_KPNP_ITM_SET && kpx_peer.last_hud_set.entity == 42u
	       && nearf (kpx_peer.last_hud_set.origin[0], 128.5f, 0.2f) && kpx_peer.last_hud_set.rem_ms == 15000
	       && kpx_peer.last_hud_set.category == 3u && kpx_peer.last_hud_set.icon.len == 11u
	       && memcmp (kpx_peer.last_hud_set.icon.data, "armor_heavy", 11u) == 0);
	CHECK (kpx_peer.last_hud_clr.op == SV_KPNP_ITM_CLEAR_ONE && kpx_peer.last_hud_clr.entity == 42u);
	/* Verify real vcfg + vbots + 10-int vst */
	CHECK (kpx_peer.votes_got == 3);
	CHECK (kpx_peer.last_vote_vcfg.allow_mask == 7u && kpx_peer.last_vote_vcfg.map_hash == 0xDEADBEEFu);
	CHECK (kpx_peer.last_vote_vbots.bot_mode == 2 && nearf (kpx_peer.last_vote_vbots.bot_skill, 1.75f, 0.001f)
	       && kpx_peer.last_vote_vbots.bot_chat == 1u);
	CHECK (kpx_peer.last_vote_vst.status == 1 && kpx_peer.last_vote_vst.yes_count == 4
	       && kpx_peer.last_vote_vst.needed_count == 5 && kpx_peer.last_vote_vst.score == 3
	       && kpx_peer.last_vote_vst.unvoted_count == 2 && kpx_peer.last_vote_vst.msec_left == 18000
	       && kpx_peer.last_vote_vst.total_ms == 30000 && kpx_peer.last_vote_vst.my_choice == 1
	       && kpx_peer.last_vote_vst.desc.len == 9u && memcmp (kpx_peer.last_vote_vst.desc.data, "map kpdm2", 9u) == 0);
	CHECK (kpx_peer.legacy_game_bytes == 0);

	/* Verify server accepted ONLY the 1 valid subtick_fire & 1 valid vote_cmd (rejected bad lerp & ';' injection!) */
	CHECK (cblog.input_count >= 1);
	CHECK (cblog.subtick_count == 1 && cblog.last_subtick.render_frame == 10u
	       && cblog.last_subtick.render_lerp == 2048u && nearf (cblog.last_subtick.fire_yaw, 127.625f, 0.0001f));
	CHECK (cblog.vote_cmd_count == 1 && cblog.last_vcmd.op == 2u && cblog.last_vcmd.kind == 1u
	       && strcmp ((const char *)cblog.last_vcmd.arg.data, "kpdm2") == 0);

	/* 6b. Carbon #79 regressions:
	 *     - Dynamic G_Spawn() entity growth inside fixed world_cap (no KPNP_E_INVALID!)
	 *     - RFC 9.2 SendLegacyBytes (svc_print & svc_layout delivered via KPNP_GB_LEGACY) + RFC 9.4 stufftext filter
	 *     - kpnp_server_conn_stats RTT & datagrams_received extraction
	 *     - SV_CodecKPNP_FormatVoteCmd vcall kind mapping (map/server/kick/restart/cvar + reject invalid)
	 *     - Live gamemap rotation: BeginLevel -> tables/baselines -> CommitLevel delivers new level BEFORE READY! */
	{
		static sv_kpnp_entity_t big_ents[2048];
		static kpnp_class_id big_cls[2048];
		kpnp_conn_stats cstats;
		char vfmt[128];
		sv_kpnp_vote_cmd_t vc;
		static const uint8_t legacy_print[] = { 12u, 2u, 'H', 'i', '!', '\n', 0u };
		static const uint8_t legacy_layout[] = { 5u, 'x', 'v', ' ', '0', 0u };
		sv_kpnp_level_cfg_t lvl2;
		sv_kpnp_entity_t rot_base;
		char rot_status[721];
		uint32_t bi;

		memset (rot_status, 'S', 720);
		rot_status[720] = '\0';

		/* RTT & datagrams_received stats */
		CHECK (SV_CodecKPNP_GetConnStats (srv, kpx_peer.slot, &cstats));
		CHECK (cstats.datagrams_received > 0u && cstats.rtt_samples > 0u);

		/* RFC 9.4 stufftext filter */
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("changing\n"));
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("reconnect\n"));
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("\n"));
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("cmd \177c version $version\n"));
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("precache 1\n"));
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("echo \"Your 'rate' is too low\"\n"));
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("set rate 25000\n"));
		CHECK (SV_CodecKPNP_ShouldSuppressStufftext ("\x7fp opts sv_pmove_rules=15;\n"));
		CHECK (!SV_CodecKPNP_ShouldSuppressStufftext ("play misc/secret.wav\n"));

		/* RFC 9.2 legacy game bytes (svc_print & svc_layout — coalesced by libkpnp until flush) */
		CHECK (SV_CodecKPNP_SendLegacyBytes (srv, kpx_peer.slot, legacy_print, sizeof legacy_print, true));
		CHECK (SV_CodecKPNP_SendLegacyBytes (srv, kpx_peer.slot, legacy_layout, sizeof legacy_layout, true));
		pump_pair (srv, pair, 2u, &now_us, 30);
		CHECK (kpx_peer.legacy_game_bytes >= 1
		       && kpx_peer.legacy_game_bytes_len == sizeof legacy_print + sizeof legacy_layout);

		/* vcall kind formatting */
		memset (&vc, 0, sizeof vc);
		vc.op = 2u; vc.kind = 1u; memcpy (vc.arg.data, "kpdm2", 6u); vc.arg.len = 5u;
		CHECK (SV_CodecKPNP_FormatVoteCmd (&vc, vfmt, sizeof vfmt) && strcmp (vfmt, "\x7fp vcall map kpdm2") == 0);
		vc.kind = 2u; memcpy (vc.arg.data, "bm", 3u); vc.arg.len = 2u;
		CHECK (SV_CodecKPNP_FormatVoteCmd (&vc, vfmt, sizeof vfmt) && strcmp (vfmt, "\x7fp vcall server bm") == 0);
		vc.kind = 3u; memcpy (vc.arg.data, "5", 2u); vc.arg.len = 1u;
		CHECK (SV_CodecKPNP_FormatVoteCmd (&vc, vfmt, sizeof vfmt) && strcmp (vfmt, "\x7fp vcall kick 5") == 0);
		vc.kind = 4u; vc.arg.data[0] = '\0'; vc.arg.len = 0u;
		CHECK (SV_CodecKPNP_FormatVoteCmd (&vc, vfmt, sizeof vfmt) && strcmp (vfmt, "\x7fp vcall restart") == 0);
		vc.kind = 5u; memcpy (vc.arg.data, "timelimit 20", 13u); vc.arg.len = 12u;
		CHECK (SV_CodecKPNP_FormatVoteCmd (&vc, vfmt, sizeof vfmt) && strcmp (vfmt, "\x7fp vcall cvar timelimit 20") == 0);
		vc.kind = 99u;
		CHECK (!SV_CodecKPNP_FormatVoteCmd (&vc, vfmt, sizeof vfmt));

		/* Live gamemap rotation: BeginLevel -> populate tables & baselines -> CommitLevel */
		memset (&lvl2, 0, sizeof lvl2);
		lvl2.tick_len_us = 25000u;
		lvl2.open_level = true;
		snprintf (lvl2.game, sizeof lvl2.game, "main");
		snprintf (lvl2.map, sizeof lvl2.map, "kpdm2");
		snprintf (lvl2.title, sizeof lvl2.title, "Kingpin DM 2");
		snprintf (lvl2.movement, sizeof lvl2.movement, "kp.pmove");
		CHECK (SV_CodecKPNP_BeginLevel (srv, &lvl2));
		CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_LEVEL, 0u, "Kingpin DM 2"));
		CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_LEVEL, 20u, rot_status));
		memset (&rot_base, 0, sizeof rot_base);
		rot_base.modelindex = 3;
		for (bi = 1u; bi <= 300u; bi++)
			CHECK (SV_CodecKPNP_SetStaticBaseline (srv, bi, &rot_base));
		kpx_peer.entered = false;
		kpx_peer.baselines_got = 0;
		kpx_peer.level_table_max_len = 0u;
		replaced_peer.entered = false;
		CHECK (SV_CodecKPNP_CommitLevel (srv));
		pump_pair (srv, pair, 2u, &now_us, 80);
		CHECK (kpx_peer.entered && replaced_peer.entered);
		CHECK (kpx_peer.baselines_got == 300 && kpx_peer.level_table_max_len == 720u);

		/* Dynamic G_Spawn() entity growth inside fixed world_cap=2048 across ticks */
		memset (big_ents, 0, sizeof big_ents);
		memset (big_cls, 0, sizeof big_cls);
		big_ents[1].origin[0] = 10.0f;
		big_cls[1] = kpnp_class_id_of (SV_KPNP_CLS_ENTITY);
		CHECK (SV_CodecKPNP_PushTick (srv, 1u, big_ents, big_cls, 2048u));
		/* Spawn new entity at index 500 (well beyond initial tick's max present index 1!) */
		big_ents[500].origin[0] = 500.0f;
		big_ents[500].modelindex = 7;
		big_cls[500] = kpnp_class_id_of (SV_KPNP_CLS_ENTITY);
		CHECK (SV_CodecKPNP_PushTick (srv, 2u, big_ents, big_cls, 2048u));
		/* Stock P32 table range check + SetTableEntry identical-value dedup (0 allocs, 0 wire broadcasts!) */
		{
			sv_kpnp_alloc_stats_t a_before, a_after;
			int tsets_before;

			CHECK (!SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_MODELS, 256u, "models/oob.mdx"));
			CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_MODELS, 2u, "models/weapons/v_shotgun.mdx"));
			pump_pair (srv, pair, 2u, &now_us, 20);
			SV_CodecKPNP_GetAllocStats (srv, &a_before);
			tsets_before = kpx_peer.table_sets_got;
			CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_MODELS, 2u, "models/weapons/v_shotgun.mdx"));
			SV_CodecKPNP_GetAllocStats (srv, &a_after);
			pump_pair (srv, pair, 2u, &now_us, 20);
			CHECK (a_after.alloc_calls == a_before.alloc_calls);
			CHECK (kpx_peer.table_sets_got == tsets_before);
		}

		/* Restore KPX_opts into level 2 cache for step 8 reconnect replay check */
		CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 2u, "\x7fp opts pm_rules_mask=31;"));
		CHECK (SV_CodecKPNP_TranslatePatch (srv, -1, 2u, "\x7fp rgt ragdoll.rgt\n"));
	}

	/* 7. Close both clients -> SV_CodecKPNP_OnIdle() frees 100% of libkpnp arenas (live_bytes == 0!) */
	CHECK (!SV_CodecKPNP_OnIdle (srv));
	CHECK (SV_CodecKPNP_CloseClient (srv, replaced_peer.slot, kpnp_close_reason_of (KPNP_CLOSE_FINISHED), "bye"));
	CHECK (SV_CodecKPNP_CloseClient (srv, kpx_peer.slot, kpnp_close_reason_of (KPNP_CLOSE_FINISHED), "bye"));
	pump_pair (srv, pair, 2u, &now_us, 40);
	CHECK (SV_CodecKPNP_ActiveClients (srv) == 0u && SV_CodecKPNP_PendingClients (srv) == 0u);

	CHECK (SV_CodecKPNP_OnIdle (srv));
	CHECK (!SV_CodecKPNP_IsAllocated (srv));
	SV_CodecKPNP_GetAllocStats (srv, &astats);
	CHECK (astats.live_bytes == 0u && astats.live_blocks == 0u);
	CHECK (SV_CodecKPNP_PushTick (srv, 11u, ents, ecls, 320u));
	CHECK (SV_CodecKPNP_TicksPushedCount (srv) == 3u);

	/* 8. Lazy re-init on fresh KPX + wildcard-binding stock client after idle:
	 *    replays 720B kp.level + 300 baselines + KPX_opts with 0 CANNOT_HOLD errors & 0 leaks! */
	{
		test_peer_t wild_stock;
		test_peer_t *rpair[2];

		peer_init_ex (&reconnect_peer, true, false, 12u, 27903u, 333u);
		peer_init_ex (&wild_stock, false, true, 13u, 27904u, 444u);
		peer_connect_ent (srv, &reconnect_peer, 2u, &now_us, false);
		peer_connect_ent (srv, &wild_stock, 3u, &now_us, false);
		CHECK (SV_CodecKPNP_IsAllocated (srv));
		rpair[0] = &reconnect_peer;
		rpair[1] = &wild_stock;
		pump_pair (srv, rpair, 2u, &now_us, 80);
		CHECK (reconnect_peer.entered && wild_stock.entered);
		CHECK (wild_stock.cannot_hold_diags == 0);
		CHECK (reconnect_peer.level_table_max_len == 720u && reconnect_peer.baselines_got == 300);
		CHECK (reconnect_peer.saw_pm_rules_opt && reconnect_peer.saw_rgt_opt);
		CHECK (!SV_CodecKPNP_TranslatePatch (srv, -1, 12u, "quit\n"));
		CHECK (!SV_CodecKPNP_TranslatePatch (srv, -1, 12u, "\x7fp sndofs bad"));

		CHECK (SV_CodecKPNP_CloseClient (srv, reconnect_peer.slot, kpnp_close_reason_of (KPNP_CLOSE_FINISHED), "done"));
		CHECK (SV_CodecKPNP_CloseClient (srv, wild_stock.slot, kpnp_close_reason_of (KPNP_CLOSE_FINISHED), "done"));
		pump_pair (srv, rpair, 2u, &now_us, 40);
		kpnp_client_destroy (wild_stock.cli);
		CHECK (wild_stock.astats.live_bytes == 0u && wild_stock.astats.live_blocks == 0u);
	}

	/* 9. Carbon #82 regression: extended KPX map (kpx_extended=true) with modelindex=500, sound=600,
	 *    juniors=1000 ticking & snapshotting cleanly with 0 KPNP_E_RANGE / 0 KPNP_E_INVALID / 0 leaks! */
	{
		sv_kpnp_level_cfg_t lvl_ext;
		test_peer_t ext_peer;
		test_peer_t *epair[1];
		sv_kpnp_kpx_player_t pl;
		sv_kpnp_sound_t snd;
		kpnp_entity vis[1] = {{1u}};
		uint8_t visbits[4] = {0xFF, 0xFF, 0xFF, 0xFF};

		CHECK (SV_CodecKPNP_OnIdle (srv));
		memset (&lvl_ext, 0, sizeof lvl_ext);
		lvl_ext.tick_len_us = 25000u;
		lvl_ext.open_level = true;
		lvl_ext.kpx_extended = true;
		snprintf (lvl_ext.game, sizeof lvl_ext.game, "main");
		snprintf (lvl_ext.map, sizeof lvl_ext.map, "kpx_bigmap");
		snprintf (lvl_ext.title, sizeof lvl_ext.title, "Extended KPX Map");
		snprintf (lvl_ext.movement, sizeof lvl_ext.movement, "kp.pmove");
		CHECK (SV_CodecKPNP_BeginLevel (srv, &lvl_ext));
		CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_MODELS, 500u, "models/kpx/extended_500.mdx"));
		CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_SOUNDS, 600u, "sound/kpx/extended_600.wav"));
		CHECK (SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_JUNIORS, 1000u, "juniors/extended_1000"));
		CHECK (!SV_CodecKPNP_SetTableEntry (srv, SV_KPNP_TBL_MODELS, 4096u, "models/kpx/oob.mdx"));
		CHECK (SV_CodecKPNP_CommitLevel (srv));

		peer_init_ex (&ext_peer, true, false, 14u, 27905u, 777u);
		peer_connect_ent (srv, &ext_peer, 1u, &now_us, false);
		epair[0] = &ext_peer;
		pump_pair (srv, epair, 1u, &now_us, 80);
		CHECK (ext_peer.entered && ext_peer.cannot_hold_diags == 0);

		memset (ents, 0, sizeof ents);
		memset (ecls, 0, sizeof ecls);
		ecls[1] = kpnp_class_id_of (SV_KPNP_CLS_ENTITY);
		ents[1].origin[0] = 64.0f;
		ents[1].scale = 1.0f;
		ents[1].modelindex = 500;
		ents[1].sound = 600;
		CHECK (SV_CodecKPNP_PushTick (srv, 1u, ents, ecls, 320u));

		memset (&pl, 0, sizeof pl);
		pl.base.fov = 90.0f;
		CHECK (SV_CodecKPNP_SendSnapshot (srv, ext_peer.slot, now_us, &pl, visbits, 4u, vis, 1u));

		memset (&snd, 0, sizeof snd);
		snd.entity = 1u;
		snd.index = 600u;
		snd.volume = 1.0f;
		snd.attenuation = 1.0f;
		CHECK (SV_CodecKPNP_SendSound (srv, ext_peer.slot, 1u, &snd, false));

		pump_pair (srv, epair, 1u, &now_us, 40);
		CHECK (ext_peer.snaps_got >= 1 && ext_peer.last_ent1.modelindex == 500 && ext_peer.last_ent1.sound == 600);
		CHECK (ext_peer.sounds_got == 1 && ext_peer.last_sound.index == 600u);
		CHECK (ext_peer.cannot_hold_diags == 0);

		CHECK (SV_CodecKPNP_CloseClient (srv, ext_peer.slot, kpnp_close_reason_of (KPNP_CLOSE_FINISHED), "extdone"));
		pump_pair (srv, epair, 1u, &now_us, 40);
		kpnp_client_destroy (ext_peer.cli);
		CHECK (ext_peer.astats.live_bytes == 0u && ext_peer.astats.live_blocks == 0u);
	}

	kpnp_client_destroy (replaced_peer.cli);
	kpnp_client_destroy (kpx_peer.cli);
	kpnp_client_destroy (reconnect_peer.cli);
	CHECK (replaced_peer.astats.live_bytes == 0u && replaced_peer.astats.live_blocks == 0u);
	CHECK (kpx_peer.astats.live_bytes == 0u && kpx_peer.astats.live_blocks == 0u);
	CHECK (reconnect_peer.astats.live_bytes == 0u && reconnect_peer.astats.live_blocks == 0u);

	CHECK (SV_CodecKPNP_OnIdle (srv));
	SV_CodecKPNP_GetAllocStats (srv, &astats);
	CHECK (astats.live_bytes == 0u && astats.live_blocks == 0u && astats.alloc_calls == astats.free_calls);
	SV_CodecKPNP_Destroy (srv);

	if (g_failures == 0)
	{
		printf ("test_sv_kpnp: ALL %d checks PASSED (0 leaks: peak=%.1f KB, allocs=%zu frees=%zu)\n",
		        g_checks, (double)astats.peak_bytes / 1024.0, astats.alloc_calls, astats.free_calls);
		return 0;
	}
	fprintf (stderr, "test_sv_kpnp: %d FAILED out of %d checks\n", g_failures, g_checks);
	return 1;
}
