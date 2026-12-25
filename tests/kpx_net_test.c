/*
 * kpx_net_test.c: Offline verification of kpded2 (kpx) Layer B networking,
 * Netchan fragmentation & buffsize, 32-bit 29.3 coords, PmoveEx, and
 * live dual-ABI v3+v4 monkey-mod gamex86.dll compatibility.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include "qcommon/qcommon.h"
#include "server/server.h"
#include "server/sv_watchdog.h"
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

#define MAX_CAP_PKTS 128
#define MAX_CAP_LEN  2048
typedef struct {
	byte		data[MAX_CAP_LEN];
	int			len;
	netsrc_t	sock;
} cap_pkt_t;

static cap_pkt_t g_pkts[MAX_CAP_PKTS];
static int g_num_pkts = 0;

/* Required globals for common.c, net_chan.c, pmove.c */
static cvar_t s_dummy_cvar = { "dummy", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t s_qport_cvar = { "qport", "1234", NULL, 0, false, 1234.0f, NULL, NULL, 1234, NULL };
static cvar_t s_zero_cvar  = { "zero", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t s_svfps_cvar = { "sv_fps", "10", NULL, 0, false, 10.0f, NULL, NULL, 10, NULL };
static cvar_t s_maxcl_cvar = { "maxclients", "32", NULL, 0, false, 32.0f, NULL, NULL, 32, NULL };
static cvar_t s_maxmsg_cvar = { "net_maxmsglen", "1390", NULL, 0, false, 1390.0f, NULL, NULL, 1390, NULL };

unsigned int curtime = 1000;
cvar_t *maxclients = &s_maxcl_cvar;
cvar_t *sv_fps = &s_svfps_cvar;
cvar_t *sv_gamedebug = &s_zero_cvar;
cvar_t *nostdin = &s_zero_cvar;
cvar_t *sv_packetdup_adaptive = &s_zero_cvar;
client_t *sv_thinking_client = NULL;
server_static_t svs;

extern sizebuf_t msgbuff;
extern byte message_buff[0x10000];
extern jmp_buf abortframe;

void Sys_DebugBreak (void) {}
void WD_LogRingAppend (const char *msg) { (void)msg; }
qboolean WD_WorkerIsActive (void) { return false; }
qboolean WD_TierA_OnErrDrop (const char *failed_map, char *out_reload_map, size_t out_size, qboolean *out_exit_to_supervisor)
{
	(void)failed_map; (void)out_reload_map; (void)out_size;
	if (out_exit_to_supervisor) *out_exit_to_supervisor = false;
	return false;
}
void WD_WorkerShutdown (int exit_code) { (void)exit_code; }
void Sys_Error (const char *error, ...)
{
	va_list ap;
	va_start(ap, error);
	vfprintf(stderr, error, ap);
	va_end(ap);
	exit(2);
}
void Sys_Quit (void) { exit(0); }
void Sys_Init (void) {}
char *Sys_ConsoleInput (void) { return NULL; }
void Sys_ConsoleOutput (const char *string) { (void)string; }
void Sys_ProcessTimes_f (void) {}
void Sys_Spinstats_f (void) {}
unsigned int Sys_Milliseconds (void) { return curtime; }
int64 Sys_Microseconds (void) { return (int64)curtime * 1000LL; }

static void * EXPORT z_tagmalloc_stub (int size, int tag) { (void)tag; return calloc(1, (size_t)size); }
static void EXPORT z_free_stub (const void *ptr) { free((void *)ptr); }

cvar_t *Cvar_Get (const char *var_name, const char *value, int flags)
{
	(void)value; (void)flags;
	if (!strcmp(var_name, "qport"))
		return &s_qport_cvar;
	if (!strcmp(var_name, "sv_fps"))
		return &s_svfps_cvar;
	if (!strcmp(var_name, "maxclients"))
		return &s_maxcl_cvar;
	if (!strcmp(var_name, "net_maxmsglen"))
		return &s_maxmsg_cvar;
	return &s_zero_cvar;
}
cvar_t *Cvar_ForceSet (const char *var_name, const char *value) { (void)var_name; (void)value; return &s_dummy_cvar; }
const char *Cvar_VariableString (const char *var_name) { (void)var_name; return ""; }
void Cvar_Init (void) {}

void Cbuf_Init (void) {}
void Cbuf_AddText (const char *text) { (void)text; }
void Cbuf_AddEarlyCommands (qboolean clear) { (void)clear; }
qboolean Cbuf_AddLateCommands (void) { return false; }
void Cbuf_Execute (void) {}

void Cmd_Init (void) {}
void EXPORT Cmd_AddCommand (const char *cmd_name, xcommand_t function) { (void)cmd_name; (void)function; }
int EXPORT Cmd_Argc (void) { return 0; }
char * EXPORT Cmd_Argv (int arg) { (void)arg; return ""; }
char * EXPORT Cmd_Args (void) { return ""; }
void Cmd_ExecuteString (char *text) { (void)text; }

void FS_InitFilesystem (void) {}
void FS_AddPackDirs (void) {}
char * EXPORT FS_Gamedir (void) { return "main"; }
void SV_Init (void) {}
void SV_Shutdown (char *finalmsg, qboolean reconnect, qboolean crashing) { (void)finalmsg; (void)reconnect; (void)crashing; }
void SV_Frame (int msec) { (void)msec; }

void NET_Init (void) {}
int NET_SendPacket (netsrc_t sock, int length, const void *data, netadr_t *to)
{
	(void)to;
	if (g_num_pkts < MAX_CAP_PKTS && length <= MAX_CAP_LEN)
	{
		g_pkts[g_num_pkts].sock = sock;
		g_pkts[g_num_pkts].len = length;
		memcpy(g_pkts[g_num_pkts].data, data, (size_t)length);
		g_num_pkts++;
	}
	return length;
}
char *NET_AdrToString (netadr_t *a) { (void)a; return "127.0.0.1:31510"; }
unsigned int Com_BlockChecksum (void *buffer, int length) { (void)buffer; (void)length; return 0; }
void seedMT (uint32 seed) { (void)seed; }

#ifdef _WIN32
/* Mock game_import_t helpers for testing live monkey-mod gamex86.dll */
static char s_fake_cs[128][64];
static void EXPORT gmock_bprintf (int pl, const char *fmt, ...) { (void)pl; (void)fmt; }
static void EXPORT gmock_dprintf (const char *fmt, ...) { (void)fmt; }
static void EXPORT gmock_cprintf (edict_t *e, int pl, const char *fmt, ...) { (void)e; (void)pl; (void)fmt; }
static void EXPORT gmock_centerprintf (edict_t *e, const char *fmt, ...) { (void)e; (void)fmt; }
static void EXPORT gmock_sound (edict_t *e, int ch, int si, float v, float a, float to) { (void)e;(void)ch;(void)si;(void)v;(void)a;(void)to; }
static void EXPORT gmock_psound (vec3_t o, edict_t *e, int ch, int si, float v, float a, float to) { (void)o;(void)e;(void)ch;(void)si;(void)v;(void)a;(void)to; }
static void EXPORT gmock_configstring (int num, char *str)
{
	if (num >= 0 && num < 128 && str)
		strncpy(s_fake_cs[num], str, 63);
}
static void EXPORT gmock_error (const char *fmt, ...) { (void)fmt; g_fails++; }
static int  EXPORT gmock_idx (const char *name) { (void)name; return 1; }
static int  EXPORT gmock_skinidx (int mi, const char *name) { (void)mi; (void)name; return 1; }
static void EXPORT gmock_setmodel (edict_t *e, const char *name) { (void)e; (void)name; }
static trace_t EXPORT gmock_trace (vec3_t s, vec3_t mins, vec3_t maxs, vec3_t e, edict_t *pass, int mask)
{
	trace_t tr;
	(void)s; (void)mins; (void)maxs; (void)pass; (void)mask;
	memset(&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	VectorCopy(e, tr.endpos);
	return tr;
}
static int EXPORT gmock_pc (vec3_t p) { (void)p; return 0; }
static qboolean EXPORT gmock_pvs (vec3_t a, vec3_t b) { (void)a; (void)b; return true; }
static void EXPORT gmock_portal (int p, qboolean o) { (void)p; (void)o; }
static qboolean EXPORT gmock_areas (int a, int b) { (void)a; (void)b; return true; }
static void EXPORT gmock_ent (edict_t *e) { (void)e; }
static int EXPORT gmock_box (vec3_t mins, vec3_t maxs, edict_t **list, int maxcount, int areatype)
{
	(void)mins;(void)maxs;(void)list;(void)maxcount;(void)areatype; return 0;
}
static void EXPORT gmock_pmove (pmove_t *pm) { PmoveEx((pmove_new_t *)pm, NULL, NULL); }
static void EXPORT gmock_pmoveex (pmove_new_t *pm, int origin32[3], int velocity32[3]) { PmoveEx(pm, origin32, velocity32); }
static void EXPORT gmock_mcast (vec3_t o, multicast_t to) { (void)o; (void)to; }
static void EXPORT gmock_ucast (edict_t *e, qboolean r) { (void)e; (void)r; }
static void EXPORT gmock_wi (int c) { (void)c; }
static void EXPORT gmock_wf (float f) { (void)f; }
static void EXPORT gmock_ws (const char *s) { (void)s; }
static void EXPORT gmock_wv (vec3_t v) { (void)v; }

#define MAX_MOCK_ALLOCS 128
static void *g_mock_allocs[MAX_MOCK_ALLOCS];
static int g_num_mock_allocs = 0;
static void * EXPORT gmock_tagmalloc (int size, int tag)
{
	void *p = calloc(1, (size_t)size);
	(void)tag;
	if (p && g_num_mock_allocs < MAX_MOCK_ALLOCS)
		g_mock_allocs[g_num_mock_allocs++] = p;
	return p;
}
static void EXPORT gmock_tagfree (void *block) { (void)block; }
static void EXPORT gmock_freetags (int tag) { (void)tag; }
static void EXPORT gmock_void (void) {}
static void EXPORT gmock_getob (const char *f, model_part_t *mp) { (void)f; (void)mp; }

static cvar_t g_mock_cvars[128];
static char g_mock_cvar_strs[128][128];
static int g_num_mock_cvars = 0;
static cvar_t * EXPORT gmock_cvar (const char *name, const char *val, int flags)
{
	int i;
	(void)flags;
	for (i = 0; i < g_num_mock_cvars; i++)
		if (!strcmp(g_mock_cvars[i].name, name))
			return &g_mock_cvars[i];
	if (g_num_mock_cvars < 128)
	{
		cvar_t *cv = &g_mock_cvars[g_num_mock_cvars];
		strncpy(g_mock_cvar_strs[g_num_mock_cvars], val ? val : "", 127);
		g_mock_cvar_strs[g_num_mock_cvars][127] = 0;
		cv->name = _strdup(name);
		cv->string = g_mock_cvar_strs[g_num_mock_cvars];
		cv->value = (float)atof(cv->string);
		cv->intvalue = atoi(cv->string);
		g_num_mock_cvars++;
		return cv;
	}
	return &g_mock_cvars[127];
}
static cvar_t * EXPORT gmock_cvar_set (const char *name, const char *val)
{
	cvar_t *cv = gmock_cvar(name, val, 0);
	strncpy(cv->string, val ? val : "", 127);
	cv->string[127] = 0;
	cv->value = (float)atof(cv->string);
	cv->intvalue = atoi(cv->string);
	return cv;
}
static void EXPORT gmock_dgraph (float v, int c) { (void)v; (void)c; }

static void init_mock_import (game_import_t *imp)
{
	memset(imp, 0, sizeof(*imp));
	imp->bprintf = gmock_bprintf;
	imp->dprintf = gmock_dprintf;
	imp->cprintf = gmock_cprintf;
	imp->centerprintf = gmock_centerprintf;
	imp->sound = gmock_sound;
	imp->positioned_sound = gmock_psound;
	imp->configstring = gmock_configstring;
	imp->error = gmock_error;
	imp->modelindex = gmock_idx;
	imp->soundindex = gmock_idx;
	imp->imageindex = gmock_idx;
	imp->skinindex = gmock_skinidx;
	imp->setmodel = gmock_setmodel;
	imp->trace = gmock_trace;
	imp->pointcontents = gmock_pc;
	imp->inPVS = gmock_pvs;
	imp->inPHS = gmock_pvs;
	imp->SetAreaPortalState = gmock_portal;
	imp->AreasConnected = gmock_areas;
	imp->linkentity = gmock_ent;
	imp->unlinkentity = gmock_ent;
	imp->BoxEdicts = gmock_box;
	imp->Pmove = gmock_pmove;
	imp->multicast = gmock_mcast;
	imp->unicast = gmock_ucast;
	imp->WriteChar = gmock_wi;
	imp->WriteByte = gmock_wi;
	imp->WriteShort = gmock_wi;
	imp->WriteLong = gmock_wi;
	imp->WriteFloat = gmock_wf;
	imp->WriteString = gmock_ws;
	imp->WritePosition = gmock_wv;
	imp->WriteDir = gmock_wv;
	imp->WriteAngle = gmock_wf;
	imp->TagMalloc = gmock_tagmalloc;
	imp->TagFree = gmock_tagfree;
	imp->FreeTags = gmock_freetags;
	imp->ClearObjectBoundsCached = gmock_void;
	imp->StopRender = gmock_void;
	imp->cvar = gmock_cvar;
	imp->cvar_set = gmock_cvar_set;
	imp->cvar_forceset = gmock_cvar_set;
	imp->argc = Cmd_Argc;
	imp->argv = Cmd_Argv;
	imp->args = Cmd_Args;
	imp->AddCommandString = gmock_ws;
	imp->DebugGraph = gmock_dgraph;
	imp->GetObjectBounds = gmock_getob;
	imp->SaveCurrentGame = gmock_void;
}

static void free_mock_allocs (void)
{
	int i;
	for (i = 0; i < g_num_mock_allocs; i++)
		free(g_mock_allocs[i]);
	g_num_mock_allocs = 0;
}
#endif /* _WIN32 */

static csurface_t s_flat_surf = { "concrete", SURF_CONCRETE, 0 };
static trace_t IMPORT pm_flat_trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	trace_t tr;
	float z0 = start[2] + mins[2];
	float z1 = end[2] + mins[2];
	(void)maxs;
	memset(&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	tr.surface = &s_flat_surf;
	VectorCopy(end, tr.endpos);
	if (z1 < 976.0f && z0 >= 975.9f)
	{
		float denom = z0 - z1;
		tr.fraction = (denom > 0.0001f) ? (z0 - 976.0f) / denom : 0.0f;
		if (tr.fraction < 0.0f) tr.fraction = 0.0f;
		if (tr.fraction > 1.0f) tr.fraction = 1.0f;
		tr.endpos[0] = start[0] + tr.fraction * (end[0] - start[0]);
		tr.endpos[1] = start[1] + tr.fraction * (end[1] - start[1]);
		tr.endpos[2] = start[2] + tr.fraction * (end[2] - start[2]);
		tr.plane.normal[2] = 1.0f;
		tr.plane.dist = 976.0f;
		tr.contents = CONTENTS_SOLID;
		tr.ent = (struct edict_s *)1;
	}
	return tr;
}
static int IMPORT pm_flat_pc (vec3_t p) { (void)p; return 0; }

static void test_netchan_kpx (void)
{
	netchan_t tx, rx;
	netadr_t adr;
	byte payload[49152];
	sizebuf_t msg;
	byte msgbuf[2048];
	int i, delivered = 0;
	unsigned w1;

	memset(&tx, 0, sizeof(tx));
	memset(&rx, 0, sizeof(rx));
	memset(&adr, 0, sizeof(adr));
	adr.type = NA_IP;
	adr.port = 12345;

	/* Stock Protocol 32 */
	Netchan_Setup(NS_SERVER, &tx, &adr, PROTOCOL_ORIGINAL, 1234, 0);
	Netchan_Setup(NS_CLIENT, &rx, &adr, PROTOCOL_ORIGINAL, 1234, 0);
	for (i = 0; i < 600; i++)
		payload[i] = (byte)((i * 37) & 0xFF);
	g_num_pkts = 0;
	Netchan_Transmit(&tx, 600, payload);
	CHECK(g_num_pkts == 1, "stock packet sends in 1 datagram");
	w1 = (unsigned)(g_pkts[0].data[0] | (g_pkts[0].data[1] << 8) | (g_pkts[0].data[2] << 16) | (g_pkts[0].data[3] << 24));
	CHECK((w1 & NETCHAN_FRAG_BIT) == 0, "stock packet must NOT set NETCHAN_FRAG_BIT");

	SZ_Init(&msg, msgbuf, sizeof(msgbuf));
	memcpy(msg.data, g_pkts[0].data, (size_t)g_pkts[0].len);
	msg.cursize = g_pkts[0].len;
	CHECK(Netchan_Process(&rx, &msg) == true, "stock Netchan_Process succeeds");
	CHECK(msg.cursize - msg.readcount == 600, "stock Netchan_Process payload length == 600");
	CHECK(memcmp(msg.data + msg.readcount, payload, 600) == 0, "stock Netchan_Process payload matches");

	/* KPX Layer B: both maxsize and buffsize updated + 48 KB fragmented round-trip */
	CHECK(Netchan_EnableKPX(&tx, KPX_MAX_MSGLEN) == true, "Netchan_EnableKPX(tx) succeeds");
	CHECK(Netchan_EnableKPX(&rx, KPX_MAX_MSGLEN) == true, "Netchan_EnableKPX(rx) succeeds");
	CHECK(tx.message.maxsize == KPX_MAX_MSGLEN - 16, "Netchan_EnableKPX updates message.maxsize");
	CHECK(tx.message.buffsize == KPX_MAX_MSGLEN - 16, "Netchan_EnableKPX updates message.buffsize");
	CHECK(tx.kpx_frag_enabled && rx.kpx_frag_enabled, "Netchan_EnableKPX enables fragmentation");

	for (i = 0; i < (int)sizeof(payload); i++)
		payload[i] = (byte)((i * 131 + 7) & 0xFF);
	g_num_pkts = 0;
	Netchan_Transmit(&tx, (int)sizeof(payload), payload);
	CHECK(g_num_pkts > 30, "48 KB KPX transmit splits into >30 fragments");

	for (i = 0; i < g_num_pkts; i++)
	{
		w1 = (unsigned)(g_pkts[i].data[0] | (g_pkts[i].data[1] << 8) | (g_pkts[i].data[2] << 16) | (g_pkts[i].data[3] << 24));
		CHECK((w1 & NETCHAN_FRAG_BIT) != 0, "KPX fragment carries NETCHAN_FRAG_BIT");
		SZ_Init(&msg, msgbuf, sizeof(msgbuf));
		memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
		msg.cursize = g_pkts[i].len;
		if (Netchan_Process(&rx, &msg))
		{
			delivered++;
			CHECK(i == g_num_pkts - 1, "only final fragment completes reassembly");
			CHECK(msg.cursize - msg.readcount == (int)sizeof(payload), "reassembled size == 48 KB");
			CHECK(memcmp(msg.data + msg.readcount, payload, sizeof(payload)) == 0, "48 KB payload matches byte-for-byte");
		}
		if (i == 3)
		{
			SZ_Init(&msg, msgbuf, sizeof(msgbuf));
			memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
			msg.cursize = g_pkts[i].len;
			CHECK(Netchan_Process(&rx, &msg) == false, "duplicate fragment ignored");
		}
	}
	CHECK(delivered == 1, "48 KB packet delivered once");

	/* Drop fragment 2, verify next sequence recovers cleanly */
	g_num_pkts = 0;
	Netchan_Transmit(&tx, 8192, payload);
	for (i = 0; i < g_num_pkts; i++)
	{
		if (i == 2) continue;
		SZ_Init(&msg, msgbuf, sizeof(msgbuf));
		memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
		msg.cursize = g_pkts[i].len;
		CHECK(Netchan_Process(&rx, &msg) == false, "broken fragment stream does not complete");
	}
	g_num_pkts = 0;
	Netchan_Transmit(&tx, 4096, payload + 1024);
	delivered = 0;
	for (i = 0; i < g_num_pkts; i++)
	{
		SZ_Init(&msg, msgbuf, sizeof(msgbuf));
		memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
		msg.cursize = g_pkts[i].len;
		if (Netchan_Process(&rx, &msg))
		{
			delivered++;
			CHECK(msg.cursize - msg.readcount == 4096, "recovery sequence delivers 4096 bytes");
			CHECK(memcmp(msg.data + msg.readcount, payload + 1024, 4096) == 0, "recovery payload exact");
		}
	}
	CHECK(delivered == 1, "post-drop next sequence recovers cleanly");

	Netchan_FreeKPX(&tx);
	Netchan_FreeKPX(&rx);
}

static void test_caps_and_coords (void)
{
	byte buf[4096];
	sizebuf_t sb;
	kpx_caps_t c_in, c_out;
	vec3_t pos_in = { -24000.125f, 24000.375f, -4000.5f }, pos_out;
	vec3_t stock_in = { 1024.25f, -512.5f, 64.125f }, stock_out;

	KPX_CapsInitExtended(&c_in);
	SZ_Init(&sb, buf, sizeof(buf));
	KPX_WriteCapsBuf(&sb, &c_in);
	MSG_BeginReading(&sb);
	KPX_ReadCaps(&sb, &c_out);
	CHECK(c_out.version == KPX_CAPS_VERSION, "KPX_ReadCaps version matches");
	CHECK(c_out.coord_bits == 32, "KPX_ReadCaps coord_bits == 32");
	CHECK(c_out.max_edicts == KPX_DEFAULT_MAX_EDICTS, "KPX_ReadCaps max_edicts matches");
	CHECK(c_out.max_models == KPX_DEFAULT_MAX_MODELS, "KPX_ReadCaps max_models matches");
	CHECK(c_out.max_sounds == KPX_DEFAULT_MAX_SOUNDS, "KPX_ReadCaps max_sounds matches");
	CHECK(c_out.cs_general == c_in.cs_general && c_out.max_configstrings == c_in.max_configstrings, "KPX_ReadCaps offsets match");

	/* Write into global msgbuff */
	SZ_Init(&msgbuff, message_buff, sizeof(message_buff));
	MSG_SetWriteProtocol(PROTOCOL_KPX);
	MSG_SetReadProtocol(PROTOCOL_KPX);
	MSG_WritePos(pos_in);
	CHECK(msgbuff.cursize == 12, "PROTOCOL_KPX MSG_WritePos emits 12 bytes");
	MSG_BeginReading(&msgbuff);
	MSG_ReadPos(&msgbuff, pos_out);
	CHECK(fabsf(pos_out[0] - pos_in[0]) < 0.001f && fabsf(pos_out[1] - pos_in[1]) < 0.001f && fabsf(pos_out[2] - pos_in[2]) < 0.001f,
		"PROTOCOL_KPX 29.3 ReadPos exact at +/-24000");

	SZ_Init(&msgbuff, message_buff, sizeof(message_buff));
	MSG_SetWriteProtocol(PROTOCOL_ORIGINAL);
	MSG_SetReadProtocol(PROTOCOL_ORIGINAL);
	MSG_WritePos(stock_in);
	CHECK(msgbuff.cursize == 6, "Stock Protocol 32 MSG_WritePos emits 6 bytes");
	MSG_BeginReading(&msgbuff);
	MSG_ReadPos(&msgbuff, stock_out);
	CHECK(fabsf(stock_out[0] - stock_in[0]) < 0.001f && fabsf(stock_out[1] - stock_in[1]) < 0.001f && fabsf(stock_out[2] - stock_in[2]) < 0.001f,
		"Stock 13.3 ReadPos exact");
}

static void test_pmove_ex (void)
{
	pmove_new_t pm;
	int origin32[3] = { 24000 * 8, -24000 * 8, 1000 * 8 };
	int vel32[3]    = { 0, 0, 0 };
	int start_x = origin32[0];
	int tick;

	memset(&pm, 0, sizeof(pm));
	pm.trace = pm_flat_trace;
	pm.pointcontents = pm_flat_pc;
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = 800;
	pm.cmd.msec = 50;
	pm.cmd.forwardmove = 400;

	for (tick = 0; tick < 10; tick++)
		PmoveEx(&pm, origin32, vel32);

	CHECK(origin32[0] > start_x + 400, "PmoveEx moved +X cleanly beyond 24000 units");
	CHECK(origin32[1] == -24000 * 8, "PmoveEx preserved Y = -24000 without 16-bit wrap");
	CHECK(abs(origin32[2] - 1000 * 8) <= 8, "PmoveEx stayed grounded at Z = 1000");
}

#ifdef _WIN32
static void test_monkeymod_dual_abi (void)
{
	const char *dll_path = getenv ("KPX_MONKEYMOD_DLL");
	HMODULE hm;
	typedef game_export_t *(*get_api_fn)(game_import_t *);
	typedef game_export_ex_t *(*get_api_ex_fn)(game_import_ex_t *);
	get_api_fn pGetGameAPI;
	get_api_ex_fn pGetGameAPIEx;
	game_import_t imp;
	game_export_t *ge;
	game_import_ex_t imp_ex;
	game_export_ex_t *ge_ex;
	kpx_caps_t caps;

	if (!dll_path || !dll_path[0])
		dll_path = "..\\kingpin-monkeymod\\build-kpx\\gamex86.dll";
	hm = LoadLibraryA(dll_path);

	if (!hm)
	{
		printf("kpx_net_test: skipping live monkey-mod DLL check (%s not found)\n", dll_path);
		return;
	}

	{
		union { FARPROC p; get_api_fn fn; } u1;
		union { FARPROC p; get_api_ex_fn fn; } u2;
		u1.p = GetProcAddress(hm, "GetGameAPI");
		u2.p = GetProcAddress(hm, "GetGameAPIEx");
		pGetGameAPI = u1.fn;
		pGetGameAPIEx = u2.fn;
	}
	CHECK(pGetGameAPI != NULL, "GetGameAPI exported");
	CHECK(pGetGameAPIEx != NULL, "GetGameAPIEx exported");

	if (pGetGameAPI)
	{
		init_mock_import(&imp);
		ge = pGetGameAPI(&imp);
		CHECK(ge != NULL, "GetGameAPI returned non-NULL");
		if (ge)
		{
			CHECK(ge->apiversion == GAME_API_VERSION, "v3 apiversion == 3");
			ge->Init();
			CHECK(ge->edicts != NULL && ge->max_edicts == 2048, "v3 Init allocates 2048 edicts");
			ge->Shutdown();
		}
		free_mock_allocs();
	}

	if (pGetGameAPIEx)
	{
		g_num_mock_cvars = 0;
		init_mock_import(&imp);
		KPX_CapsInitExtended(&caps);
		memset(&imp_ex, 0, sizeof(imp_ex));
		imp_ex.apiversion = GAME_API_VERSION_KPX;
		imp_ex.struct_size = (int)sizeof(imp_ex);
		imp_ex.base = imp;
		imp_ex.limits.max_edicts = (int)caps.max_edicts;
		imp_ex.limits.max_models = (int)caps.max_models;
		imp_ex.limits.max_sounds = (int)caps.max_sounds;
		imp_ex.limits.max_images = (int)caps.max_images;
		imp_ex.limits.max_lightflares = (int)caps.max_lightflares;
		imp_ex.limits.max_juniors = (int)caps.max_juniors;
		imp_ex.limits.max_clients = (int)caps.max_clients;
		imp_ex.limits.max_object_bounds = KPX_DEFAULT_MAX_OBJECT_BOUNDS;
		imp_ex.limits.coord_bits = (int)caps.coord_bits;
		imp_ex.limits.cs_models = caps.cs_models;
		imp_ex.limits.cs_sounds = caps.cs_sounds;
		imp_ex.limits.cs_images = caps.cs_images;
		imp_ex.limits.cs_modelskins = caps.cs_modelskins;
		imp_ex.limits.cs_lights = caps.cs_lights;
		imp_ex.limits.cs_items = caps.cs_items;
		imp_ex.limits.cs_playerskins = caps.cs_playerskins;
		imp_ex.limits.cs_lightflares = caps.cs_lightflares;
		imp_ex.limits.cs_juniors = caps.cs_juniors;
		imp_ex.limits.cs_general = caps.cs_general;
		imp_ex.limits.max_configstrings = caps.max_configstrings;
		imp_ex.PmoveEx = gmock_pmoveex;

		ge_ex = pGetGameAPIEx(&imp_ex);
		CHECK(ge_ex != NULL, "GetGameAPIEx returned non-NULL");
		if (ge_ex)
		{
			CHECK(ge_ex->apiversion == GAME_API_VERSION_KPX, "v4 apiversion == 4");
			CHECK(ge_ex->struct_size >= (int)offsetof(game_export_ex_t, SetLevelMode), "v4 struct_size compatible with kpded2 game.h");
			CHECK(ge_ex->kpx_flags == (GMF_KPX_LIMITS | GMF_KPX_COORD32), "v4 kpx_flags matches");
			CHECK(ge_ex->client_pmove_ex_offset > 0, "v4 client_pmove_ex_offset > 0");
			ge_ex->base.Init();
			CHECK(ge_ex->base.edicts != NULL && ge_ex->base.max_edicts == (int)caps.max_edicts, "v4 Init allocates 16384 edicts");
			ge_ex->base.Shutdown();
		}
		free_mock_allocs();
	}

	FreeLibrary(hm);
}
#endif

int main (void)
{
	if (setjmp(abortframe))
	{
		fprintf(stderr, "kpx_net_test: UNEXPECTED Com_Error\n");
		return 1;
	}

	Z_TagMalloc = z_tagmalloc_stub;
	Z_Free = z_free_stub;
	Swap_Init();
	Netchan_Init();
	test_netchan_kpx();
	test_caps_and_coords();
	test_pmove_ex();
#ifdef _WIN32
	test_monkeymod_dual_abi();
#endif

	if (g_fails)
	{
		fprintf(stderr, "kpx_net_test: %d check(s) FAILED\n", g_fails);
		return 1;
	}
	printf("kpx_net_test: all checks PASSED\n");
	return 0;
}
