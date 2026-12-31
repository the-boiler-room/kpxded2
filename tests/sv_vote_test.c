/*
 * sv_vote_test.c: Offline unit tests for kpded2 server-side voting engine:
 *   - Non-KPX weapon-key paginated text vote menu ("vote")
 *   - Stock Kingpin (1-8) and Crash weapon aliases + console digits/slot/putaway
 *   - Map-vote console exception ("votemap <mapname>")
 *   - Mode-filtered Server Options pagination, toggles, choice pickers, numeric presets
 *   - JoyBots Bot Options submenu & game-DLL command forwarding
 *   - Kick Player pagination & Switch Server (`sv_vote_servers`) pagination
 *   - Active-vote Yes/No/Abstain menu & vote-end cleanup
 *   - Centerprint refresh (no console spam), 30s timeout, disconnect/reset cleanup
 *   - KPX client bare "vote" -> stuffed "votemenu\n"
 *   - `votecommands` / `votecmds` output on KPX & non-KPX clients (with/without JoyBots)
 *   - Bare `voteset` option listing & non-regression of `vote set`, `vote bots`, `yes`/`no`
 */
#include "server.h"
#include "../qcommon/cl_votecore.h"
#include "sv_vote.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#define _mkdir(p) mkdir((p), 0755)
#define _rmdir rmdir
#define _strdup strdup
#endif

/* ---- Minimal engine globals & mock state ---- */
server_static_t	svs;
server_t		sv;
cvar_t			*maxclients = NULL;
cvar_t			*cvar_vars = NULL;
game_export_t	*ge = NULL;
client_t		*sv_client = NULL;
edict_t			*sv_player = NULL;

static client_t			mock_clients[32];
static client_t			mock_clients_alt[32];
static edict_t			mock_edicts[33];
static struct gclient_s	mock_gclients[32];
static game_export_t	mock_ge;

#define MAX_MOCK_CVARS 128
static cvar_t	mock_cvars[MAX_MOCK_CVARS];
static char		mock_cvar_names[MAX_MOCK_CVARS][64];
static char		mock_cvar_vals[MAX_MOCK_CVARS][256];
static char		mock_cvar_latched[MAX_MOCK_CVARS][256];
static int		mock_cvar_count = 0;

static char		mock_gamedir[64] = "main";
static int		mock_now_ms = 1000;

/* Captured outputs */
static char		cap_centerprint[16][1024];
static int		cap_centerprint_slot[16];
static int		cap_centerprint_count = 0;

static char		cap_stufftext[16][256];
static int		cap_stufftext_slot[16];
static int		cap_stufftext_count = 0;

static char		cap_client_print[8192];
static int		cap_client_print_chunks = 0;
static int		cap_client_print_max_chunk = 0;

static char		cap_broadcast[4096];
static char		cap_com_printf[2048];
static char		cap_cbuf[1024];
static char		cap_game_cmds[16][128];
static int		cap_game_cmd_count = 0;
static int		cap_dropped_slot = -1;

static int		msg_cur_type = -1;
static char		msg_cur_str[1024];

/* Mock tokenizer (matching Quake2/Kingpin Cmd_TokenizeString) */
static int		mock_argc = 0;
static char		mock_argv[16][128];
static char		mock_args_str[256];

static void Mock_ResetCaptures (void)
{
	cap_centerprint_count = 0;
	cap_stufftext_count = 0;
	cap_client_print[0] = 0;
	cap_client_print_chunks = 0;
	cap_client_print_max_chunk = 0;
	cap_broadcast[0] = 0;
	cap_com_printf[0] = 0;
	cap_cbuf[0] = 0;
	cap_game_cmd_count = 0;
	cap_dropped_slot = -1;
}

static void Mock_ClearCvars (void)
{
	mock_cvar_count = 0;
	cvar_vars = NULL;
	memset (mock_cvars, 0, sizeof(mock_cvars));
	memset (mock_cvar_latched, 0, sizeof(mock_cvar_latched));
}

cvar_t *Cvar_FindVar (const char *var_name)
{
	int i;
	if (!var_name)
		return NULL;
	for (i = 0; i < mock_cvar_count; i++)
	{
		if (Q_stricmp (mock_cvars[i].name, var_name) == 0)
			return &mock_cvars[i];
	}
	return NULL;
}

cvar_t * EXPORT Cvar_Get (const char *var_name, const char *value, int flags)
{
	cvar_t *v = Cvar_FindVar (var_name);
	if (v)
		return v;
	if (mock_cvar_count >= MAX_MOCK_CVARS)
		return NULL;
	v = &mock_cvars[mock_cvar_count];
	strncpy (mock_cvar_names[mock_cvar_count], var_name, 63);
	mock_cvar_names[mock_cvar_count][63] = 0;
	strncpy (mock_cvar_vals[mock_cvar_count], value ? value : "", 255);
	mock_cvar_vals[mock_cvar_count][255] = 0;
	mock_cvar_latched[mock_cvar_count][0] = 0;
	v->name = mock_cvar_names[mock_cvar_count];
	v->string = mock_cvar_vals[mock_cvar_count];
	v->latched_string = NULL;
	v->flags = flags;
	v->value = (float)atof (v->string);
	v->intvalue = atoi (v->string);
	v->modified = false;
	v->next = cvar_vars;
	cvar_vars = v;
	mock_cvar_count++;
	return v;
}

cvar_t * EXPORT Cvar_Set (const char *var_name, const char *value)
{
	cvar_t *v = Cvar_FindVar (var_name);
	int idx;
	if (!v)
		return Cvar_Get (var_name, value, 0);
	idx = (int)(v - mock_cvars);
	if (v->flags & CVAR_LATCH)
	{
		strncpy (mock_cvar_latched[idx], value ? value : "", 255);
		mock_cvar_latched[idx][255] = 0;
		v->latched_string = mock_cvar_latched[idx];
		v->modified = true;
		return v;
	}
	strncpy (v->string, value ? value : "", 255);
	v->string[255] = 0;
	v->value = (float)atof (v->string);
	v->intvalue = atoi (v->string);
	v->modified = true;
	return v;
}

int Cvar_IntValue (const char *var_name)
{
	cvar_t *v = Cvar_FindVar (var_name);
	return v ? v->intvalue : 0;
}

const char *Cvar_VariableString (const char *var_name)
{
	cvar_t *v = Cvar_FindVar (var_name);
	return (v && v->string) ? v->string : "";
}

int EXPORT Cmd_Argc (void) { return mock_argc; }
char * EXPORT Cmd_Argv (int arg) { return (arg >= 0 && arg < mock_argc) ? mock_argv[arg] : ""; }
char * EXPORT Cmd_Args (void) { return mock_args_str; }

void Cmd_TokenizeString (char *text, qboolean macroExpand)
{
	const char *p = text ? text : "";
	(void)macroExpand;
	mock_argc = 0;
	mock_args_str[0] = 0;

	while (*p && mock_argc < 16)
	{
		int n = 0;
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		if (!*p)
			break;
		if (mock_argc == 1)
		{
			strncpy (mock_args_str, p, sizeof(mock_args_str) - 1);
			mock_args_str[sizeof(mock_args_str) - 1] = 0;
		}
		if (*p == '"')
		{
			p++;
			while (*p && *p != '"' && n + 1 < 128)
				mock_argv[mock_argc][n++] = *p++;
			if (*p == '"')
				p++;
		}
		else
		{
			while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && n + 1 < 128)
				mock_argv[mock_argc][n++] = *p++;
		}
		mock_argv[mock_argc][n] = 0;
		mock_argc++;
	}
}

void MSG_BeginWriting (int c)
{
	msg_cur_type = c;
	msg_cur_str[0] = 0;
}

void MSG_WriteString (const char *s)
{
	strncpy (msg_cur_str, s ? s : "", sizeof(msg_cur_str) - 1);
	msg_cur_str[sizeof(msg_cur_str) - 1] = 0;
}

void SV_AddMessage (client_t *cl, qboolean reliable)
{
	int slot = cl ? (int)(cl - svs.clients) : -1;
	(void)reliable;
	if (msg_cur_type == svc_centerprint && cap_centerprint_count < 16)
	{
		strncpy (cap_centerprint[cap_centerprint_count], msg_cur_str, sizeof(cap_centerprint[0]) - 1);
		cap_centerprint[cap_centerprint_count][sizeof(cap_centerprint[0]) - 1] = 0;
		cap_centerprint_slot[cap_centerprint_count] = slot;
		cap_centerprint_count++;
	}
	else if (msg_cur_type == svc_stufftext && cap_stufftext_count < 16)
	{
		strncpy (cap_stufftext[cap_stufftext_count], msg_cur_str, sizeof(cap_stufftext[0]) - 1);
		cap_stufftext[cap_stufftext_count][sizeof(cap_stufftext[0]) - 1] = 0;
		cap_stufftext_slot[cap_stufftext_count] = slot;
		cap_stufftext_count++;
	}
}

void SV_ClientPrintf (client_t *cl, int level, const char *fmt, ...)
{
	va_list ap;
	char buf[2048];
	size_t cur, add;
	(void)cl;
	(void)level;
	va_start (ap, fmt);
	vsnprintf (buf, sizeof(buf) - 1, fmt, ap);
	va_end (ap);
	buf[sizeof(buf) - 1] = 0;
	add = strlen (buf);
	cap_client_print_chunks++;
	if ((int)add > cap_client_print_max_chunk)
		cap_client_print_max_chunk = (int)add;
	cur = strlen (cap_client_print);
	if (cur + add + 1 < sizeof(cap_client_print))
		memcpy (cap_client_print + cur, buf, add + 1);
}

void EXPORT SV_BroadcastPrintf (int level, const char *fmt, ...)
{
	va_list ap;
	char buf[1024];
	size_t cur, add;
	(void)level;
	va_start (ap, fmt);
	vsnprintf (buf, sizeof(buf) - 1, fmt, ap);
	va_end (ap);
	buf[sizeof(buf) - 1] = 0;
	cur = strlen (cap_broadcast);
	add = strlen (buf);
	if (cur + add + 1 < sizeof(cap_broadcast))
		memcpy (cap_broadcast + cur, buf, add + 1);
}

void SV_DropClient (client_t *drop, qboolean notify)
{
	(void)notify;
	if (drop)
	{
		cap_dropped_slot = (int)(drop - svs.clients);
		drop->state = cs_free;
	}
}

void EXPORT Com_Printf (const char *fmt, int logtype, ...)
{
	va_list ap;
	char buf[1024];
	size_t cur, add;
	(void)logtype;
	va_start (ap, logtype);
	vsnprintf (buf, sizeof(buf) - 1, fmt, ap);
	va_end (ap);
	buf[sizeof(buf) - 1] = 0;
	cur = strlen (cap_com_printf);
	add = strlen (buf);
	if (cur + add + 1 < sizeof(cap_com_printf))
		memcpy (cap_com_printf + cur, buf, add + 1);
}

void EXPORT Cbuf_AddText (const char *text)
{
	size_t cur = strlen (cap_cbuf);
	size_t add = text ? strlen (text) : 0;
	if (text && cur + add + 1 < sizeof(cap_cbuf))
		memcpy (cap_cbuf + cur, text, add + 1);
}

char *EXPORT FS_Gamedir (void) { return mock_gamedir; }
void FS_CreatePath (char *path) { (void)path; }
static const char	*mock_file_name = NULL;
static const char	*mock_file_bytes = NULL;
static int			mock_file_len = 0;

int EXPORT FS_LoadFile (const char *path, void **buffer)
{
	if (mock_file_name && path && Q_stricmp (path, mock_file_name) == 0 && mock_file_bytes && mock_file_len > 0)
	{
		if (buffer)
			*buffer = (void *)mock_file_bytes;
		return mock_file_len;
	}
	if (buffer)
		*buffer = NULL;
	return -1;
}
void EXPORT FS_FreeFile (void *buffer) { (void)buffer; }

static char *mock_map_files[] = {
	"kpdm1.bsp", "kpdm2.bsp", "kpdm3.bsp", "kpdm4.bsp", "kpdm5.bsp",
	"team_rc.bsp", "team_sr.bsp", "bom_factory.bsp",
	"kpq2dm1.bsp", "kpq2-team_jf_beta.bsp", NULL
};

static int			mock_read_bsp_calls = 0;
static unsigned int	mock_kpdm1_size = 500000u;
static unsigned int	mock_kpdm1_mtime = 930700800u;
static const char	*mock_kpdm2_title_override = NULL;
static unsigned int	mock_kpdm2_mtime = 1700000000u;
static qboolean		mock_use_catalog_meta = false;

char **FS_ListMapsAll (int *out_num)
{
	int n = 10, i;
	char **arr = (char **)malloc (sizeof(char *) * (size_t)(n + 1));
	for (i = 0; i < n; i++)
		arr[i] = _strdup (mock_map_files[i]);
	arr[n] = NULL;
	if (out_num)
		*out_num = n + 1;
	return arr;
}

qboolean FS_StatBsp (const char *bspname, unsigned int *out_size, unsigned int *out_mtime)
{
	kp_vote_catalog_info_t cat;
	if (!bspname || !bspname[0])
		return false;
	if (Q_stricmp (bspname, "kpdm1") == 0)
	{
		if (out_size) *out_size = mock_kpdm1_size;
		if (out_mtime) *out_mtime = mock_kpdm1_mtime;
		return true;
	}
	if (Q_stricmp (bspname, "kpdm2") == 0)
	{
		if (out_size) *out_size = 600000u;
		if (out_mtime) *out_mtime = mock_kpdm2_mtime;
		return true;
	}
	if (out_size)
		*out_size = 400000u;
	if (out_mtime)
	{
		if (mock_use_catalog_meta && KP_Vote_LookupCatalog (bspname, &cat))
			*out_mtime = cat.base_mtime;
		else
			*out_mtime = 1700000000u;
	}
	return true;
}

qboolean FS_ReadBspMetaEx (const char *bspname, char *out_title, int title_size, int *out_flags, unsigned int *out_mtime)
{
	kp_vote_catalog_info_t cat;
	int cat_ok = KP_Vote_LookupCatalog (bspname, &cat);

	if (!bspname || !bspname[0])
		return false;
	mock_read_bsp_calls++;
	if (out_title && title_size > 0)
	{
		const char *t = bspname;
		if (Q_stricmp (bspname, "kpdm2") == 0 && mock_kpdm2_title_override)
			t = mock_kpdm2_title_override;
		else if (mock_use_catalog_meta && cat_ok)
			t = cat.title;
		strncpy (out_title, t, (size_t)(title_size - 1));
		out_title[title_size - 1] = 0;
	}
	if (out_flags)
	{
		if (strncmp (bspname, "bom_", 4) == 0)
			*out_flags = KP_MAPFLAG_CRASH;
		else if (strncmp (bspname, "team_", 5) == 0 || strstr (bspname, "team_") != NULL)
			*out_flags = KP_MAPFLAG_BAGMAN | KP_MAPFLAG_DM;
		else
			*out_flags = KP_MAPFLAG_DM;
	}
	if (out_mtime)
	{
		if (Q_stricmp (bspname, "kpdm1") == 0)
			*out_mtime = mock_kpdm1_mtime;
		else if (Q_stricmp (bspname, "kpdm2") == 0)
			*out_mtime = mock_kpdm2_mtime;
		else if (mock_use_catalog_meta && cat_ok)
			*out_mtime = cat.base_mtime;
		else
			*out_mtime = 1700000000u;
	}
	return true;
}

qboolean NET_StringToAdr (const char *s, netadr_t *a)
{
	if (!s || !a || !KP_Vote_ServerAddrSafe (s))
		return false;
	memset (a, 0, sizeof(*a));
	a->type = NA_IP;
	a->ip[0] = 10; a->ip[1] = 0; a->ip[2] = 0; a->ip[3] = 1;
	a->port = 31510;
	return true;
}

unsigned int Sys_Milliseconds (void) { return (unsigned int)mock_now_ms; }
void Sys_DebugBreak (void) { abort (); }

static void IMPORT Mock_GameClientCommand (edict_t *ent)
{
	int a;
	char line[128];
	(void)ent;
	line[0] = 0;
	for (a = 0; a < Cmd_Argc (); a++)
	{
		if (a > 0 && strlen (line) + 2 < sizeof(line))
			strcat (line, " ");
		strncat (line, Cmd_Argv (a), sizeof(line) - strlen (line) - 1);
	}
	if (cap_game_cmd_count < 16)
		strcpy (cap_game_cmds[cap_game_cmd_count++], line);
}

/* ---- Helpers ---- */
static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { g_pass++; } \
	else { g_fail++; fprintf(stderr, "FAIL [line %d]: %s\n", __LINE__, (msg)); } \
} while (0)

static qboolean SendCmd (client_t *cl, const char *cmdline)
{
	char buf[256];
	strncpy (buf, cmdline, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;
	sv_client = cl;
	sv_player = cl->edict;
	Cmd_TokenizeString (buf, false);
	if ((unsigned char)buf[0] == 0x7f)
		return SV_Vote_HandlePatchCmd (cl);
	return SV_Vote_HandleClientCmd (cl);
}

static void AssertCenterprintGeometry (const char *cp, const char *ctx)
{
	const char *p = cp;
	int lines = 0;
	int max_cols = 0;
	int cur_cols = 0;

	while (*p)
	{
		if (*p == '\n')
		{
			if (cur_cols > max_cols) max_cols = cur_cols;
			cur_cols = 0;
			lines++;
		}
		else
		{
			cur_cols++;
		}
		p++;
	}
	if (cur_cols > 0)
	{
		if (cur_cols > max_cols) max_cols = cur_cols;
		lines++;
	}
	if (lines > 12 || max_cols > 38)
	{
		g_fail++;
		fprintf (stderr, "FAIL [%s]: centerprint geometry lines=%d (max 12), max_cols=%d (max 38)\n%s\n",
			ctx, lines, max_cols, cp);
	}
	else
	{
		g_pass++;
	}
}

static void SetupWorld (const char *gdir, int dm, int tp, int num_humans, qboolean with_bots)
{
	int i;

	Mock_ClearCvars ();
	Mock_ResetCaptures ();
	memset (&svs, 0, sizeof(svs));
	memset (&sv, 0, sizeof(sv));
	memset (mock_clients, 0, sizeof(mock_clients));
	memset (mock_edicts, 0, sizeof(mock_edicts));
	memset (mock_gclients, 0, sizeof(mock_gclients));
	memset (&mock_ge, 0, sizeof(mock_ge));

	mock_ge.ClientCommand = Mock_GameClientCommand;
	ge = &mock_ge;

	strncpy (mock_gamedir, gdir, sizeof(mock_gamedir) - 1);
	mock_gamedir[sizeof(mock_gamedir) - 1] = 0;
	strcpy (sv.name, "kpdm1");
	sv.state = ss_game;
	svs.clients = mock_clients;
	svs.realtime = 10000;
	mock_now_ms = 10000;

	maxclients = Cvar_Get ("maxclients", "16", 0);
	Cvar_Get ("deathmatch", dm ? "1" : "0", 0);
	Cvar_Get ("teamplay", va ("%d", tp), 0);
	if (with_bots)
	{
		Cvar_Get ("jb_enable", "1", 0);
		Cvar_Get ("jb_skill", "1.00", 0);
		Cvar_Get ("jb_chat", "1", 0);
	}

	SV_Vote_Init ();

	for (i = 0; i < num_humans && i < 16; i++)
	{
		mock_clients[i].state = cs_spawned;
		Com_sprintf (mock_clients[i].name, sizeof(mock_clients[i].name), "Player%d", i);
		mock_clients[i].edict = &mock_edicts[i + 1];
		mock_clients[i].edict->client = &mock_gclients[i];
		mock_clients[i].has_vote_proto = false;
		SV_Vote_ClientBegin (&mock_clients[i]);
	}
}

int main (int argc, char **argv)
{
	qboolean dump = (argc >= 2 && strcmp (argv[1], "--dump") == 0) ? true : false;
	/* 1. Bare 'vote' on KPX client -> stuffs votemenu, does NOT open text menu */
	SetupWorld ("main", 1, 0, 2, false);
	mock_clients[0].has_vote_proto = true;
	CHECK (SendCmd (&mock_clients[0], "vote") == true, "KPX bare vote handled");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "KPX client must not open text menu");
	CHECK (cap_stufftext_count == 1 && strcmp (cap_stufftext[0], "votemenu\n") == 0,
		"KPX bare vote stuffs votemenu");

	/* 2. Bare 'vote' on non-KPX client opens text menu & weapon keys are only swallowed while open */
	SetupWorld ("main", 1, 0, 2, false);
	CHECK (SendCmd (&mock_clients[0], "use pipe") == false, "use pipe NOT swallowed when menu closed");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "vote") == true, "non-KPX bare vote opens menu");
	CHECK (SV_Vote_TextMenuActive (&mock_clients[0]), "non-KPX text menu active");
	CHECK (cap_centerprint_count == 1, "opening menu emits svc_centerprint");
	AssertCenterprintGeometry (cap_centerprint[0], "root DM");
	CHECK (strstr (cap_centerprint[0], "=== VOTE MENU ===") != NULL, "root header present");
	CHECK (strstr (cap_centerprint[0], "1. Change Map (votemap <name>)") != NULL, "root option 1 is Change Map hint");
	CHECK (strstr (cap_centerprint[0], "Bot Options") == NULL, "Bot Options hidden when JoyBots inactive");
	CHECK (strstr (cap_centerprint[0], "Switch Server") == NULL, "Switch Server hidden when sv_vote_servers empty");
	CHECK (strstr (cap_centerprint[0], "8. Close Menu") != NULL, "8. Close Menu present");

	/* 3. Pressing 1 (use pipe) on Root triggers Map Vote console exception */
	SV_Vote_Frame (); /* finishes background map scan */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use pipe") == true, "use pipe swallowed while menu open");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "menu closes after map vote exception");
	CHECK (cap_centerprint_count == 1 && strstr (cap_centerprint[0], "votemap <mapname>") != NULL,
		"map vote centerprint tells player to use votemap <mapname>");
	CHECK (strstr (cap_client_print, "Usage: votemap <mapname>") != NULL, "map vote console usage printed");
	CHECK (strstr (cap_client_print, "kpdm1") != NULL, "sample DM map listed in console");
	CHECK (SendCmd (&mock_clients[0], "use pipe") == false, "use pipe passes through after menu closed");

	/* 4. Server Options pagination (Next/Prev via weapon keys 7/6 & weapnext/weapprev), Toggle, & Choice picker */
	SetupWorld ("crash", 1, 4, 2, true);
	Cvar_Get ("crash_sniper_hs", "0", 0);
	Cvar_Get ("crash_pointblank_2x", "1", 0);
	Cvar_Get ("sv_auto_balance", "1", 0);
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "vote");
	CHECK (strstr (cap_centerprint[0], "3. Bot Options") != NULL, "Bot Options shown when JoyBots active");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use pistol") == true, "key 2 opens Server Options");
	AssertCenterprintGeometry (cap_centerprint[0], "Crash Server Options p1");
	CHECK (strstr (cap_centerprint[0], "=== SERVER OPTIONS (1/9) ===") != NULL, "Crash options page 1/9");
	CHECK (strstr (cap_centerprint[0], "1. Map Time Limit") != NULL, "Crash Map Time Limit listed");
	CHECK (strstr (cap_centerprint[0], "7. Next") != NULL, "Next Page hint on page 1");
	CHECK (strstr (cap_centerprint[0], "6. Prev") == NULL, "No Prev hint on page 1");

	/* Advance to page 2 using Crash weapon 7 ("use sniper") */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use sniper") == true, "Crash weapon 7 (use sniper) -> Next Page");
	AssertCenterprintGeometry (cap_centerprint[0], "Crash Server Options p2");
	CHECK (strstr (cap_centerprint[0], "=== SERVER OPTIONS (2/9) ===") != NULL, "Advanced to page 2/9");
	CHECK (strstr (cap_centerprint[0], "6. Prev  7. Next  8. Back") != NULL, "Middle page shows Prev+Next+Back");
	CHECK (strstr (cap_centerprint[0], "1. Sniper 1-Shot HS [OFF]") != NULL, "Sniper 1-Shot HS [OFF] on page 2 slot 1");
	CHECK (strstr (cap_centerprint[0], "2. Player Kicks [ON]") != NULL, "Player Kicks [ON] on page 2 slot 2");
	CHECK (strstr (cap_centerprint[0], "3. Team Radar Blips [ON]") != NULL, "Team Radar Blips [ON] on page 2 slot 3");
	CHECK (strstr (cap_centerprint[0], "4. Teammate Outlines [OFF]") != NULL, "Teammate Outlines [OFF] on page 2 slot 4");
	CHECK (strstr (cap_centerprint[0], "5. Bots Can Be VIP [OFF]") != NULL, "Bots Can Be VIP [OFF] on page 2 slot 5");

	/* Go back to page 1 via Crash weapon 6 ("use projectile") then forward to page 3 via weapnext */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use projectile") == true, "Crash weapon 6 (use projectile) -> Prev Page");
	CHECK (strstr (cap_centerprint[0], "=== SERVER OPTIONS (1/9) ===") != NULL, "Returned to page 1/9");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "weapnext") == true, "weapnext -> Next Page");
	CHECK (strstr (cap_centerprint[0], "=== SERVER OPTIONS (2/9) ===") != NULL, "weapnext advanced to page 2/9");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "weapnext") == true, "weapnext -> Page 3");
	AssertCenterprintGeometry (cap_centerprint[0], "Crash Server Options p3");
	CHECK (strstr (cap_centerprint[0], "=== SERVER OPTIONS (3/9) ===") != NULL, "weapnext advanced to page 3/9");
	CHECK (strstr (cap_centerprint[0], "1. Bots Carry Bomb [OFF]") != NULL, "Bots Carry Bomb [OFF] on page 3 slot 1");
	CHECK (strstr (cap_centerprint[0], "2. 2x Point Blank [Shotgun]") != NULL, "2x Point Blank [Shotgun] on page 3 slot 2");

	/* Pick Choice option (slot 2 = crash_pointblank_2x) -> opens mini choice picker -> pick 3 (All) */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use pistol") == true, "key 2 opens 2x Point Blank choice picker");
	AssertCenterprintGeometry (cap_centerprint[0], "2x Point Blank choice picker");
	CHECK (strstr (cap_centerprint[0], "2. Shotgun [now]") != NULL, "Current choice marked [now]");
	CHECK (strstr (cap_centerprint[0], "3. All") != NULL, "Option 3 is All");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use shotgun") == true, "picking 3 calls vote for crash_pointblank_2x=2");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "menu closes after calling choice vote");
	CHECK (strstr (cap_client_print, "2x Point Blank Damage: All") != NULL, "vote called for 2x Point Blank = All");

	/* 5. Active vote screen on Player1 + casting via weapon key 1 ("use pipe") passes vote */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[1], "vote") == true, "Player1 opens vote menu while vote active");
	AssertCenterprintGeometry (cap_centerprint[0], "Active Vote screen");
	CHECK (strstr (cap_centerprint[0], "=== ACTIVE VOTE ===") != NULL, "Active vote header shown");
	CHECK (strstr (cap_centerprint[0], "1. Vote YES") != NULL, "1. Vote YES offered");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[1], "use pipe") == true, "Player1 presses weapon 1 to vote YES");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[1]), "Player1 menu closes after voting");
	CHECK (strstr (cap_broadcast, "Vote PASSED") != NULL, "Vote passed on 2/2 YES");
	CHECK (Cvar_IntValue ("crash_pointblank_2x") == 2, "crash_pointblank_2x updated to 2");

	/* 6. Toggle option directly calls voteset with opposite value (1 player -> immediate pass) */
	SetupWorld ("crash", 1, 4, 1, true);
	Cvar_Get ("crash_sniper_hs", "0", 0);
	Cvar_Get ("crash_weap_order", "1", 0);
	Cvar_Get ("crash_round_hold", "1", 0);
	CHECK (KP_Vote_IsSafeServerCvar ("crash_weap_order", "0") == 1, "crash_weap_order allowed by safe cvar filter (0)");
	CHECK (KP_Vote_IsSafeServerCvar ("crash_weap_order", "1") == 1, "crash_weap_order allowed by safe cvar filter (1)");
	CHECK (KP_Vote_IsSafeServerCvar ("crash_round_hold", "0") == 1, "crash_round_hold allowed by safe cvar filter (0)");
	CHECK (KP_Vote_IsSafeServerCvar ("crash_round_hold", "1") == 1, "crash_round_hold allowed by safe cvar filter (1)");
	SendCmd (&mock_clients[0], "vote");
	SendCmd (&mock_clients[0], "2"); /* typed digit 2 -> Server Options */
	SendCmd (&mock_clients[0], "7"); /* typed digit 7 -> Page 2 */
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "use crowbar"); /* crowbar alias -> slot 1 = Sniper 1-Shot HS */
	CHECK (Cvar_IntValue ("crash_sniper_hs") == 1, "Toggle option flipped crash_sniper_hs 0 -> 1");

	/* 6b. Sweep all 9 Crash Server Options pages for <=38 cols / <=12 lines & verify crash_weap_order + crash_round_hold */
	SendCmd (&mock_clients[0], "vote");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "use pistol"); /* 2 = Server Options (page 1/9) */
	{
		int p;
		for (p = 1; p <= 9; p++)
		{
			char hdr[48], ctx[48];
			Com_sprintf (hdr, sizeof(hdr), "=== SERVER OPTIONS (%d/9) ===", p);
			Com_sprintf (ctx, sizeof(ctx), "Crash Server Options p%d", p);
			AssertCenterprintGeometry (cap_centerprint[0], ctx);
			CHECK (strstr (cap_centerprint[0], hdr) != NULL, "Crash options page header matches");
			if (p == 5)
			{
				CHECK (strstr (cap_centerprint[0], "2. Key Weapon Order [ON]") != NULL,
					"Key Weapon Order [ON] on Crash options page 5 slot 2");
				CHECK (strstr (cap_centerprint[0], "3. Pre-Round Hold 3s [ON]") != NULL,
					"Pre-Round Hold 3s [ON] on Crash options page 5 slot 3");
			}
			if (p < 9)
			{
				Mock_ResetCaptures ();
				CHECK (SendCmd (&mock_clients[0], "use sniper") == true, "Crash weapon 7 advances page");
			}
		}
	}
	SendCmd (&mock_clients[0], "use mk98"); /* Back to Root */
	SendCmd (&mock_clients[0], "use mk98"); /* Close Root */

	/* Toggle crash_weap_order (page 5 slot 2 -> weapon key 2 = use pistol) */
	SendCmd (&mock_clients[0], "vote");
	SendCmd (&mock_clients[0], "use pistol"); /* Server Options p1 */
	SendCmd (&mock_clients[0], "use sniper"); /* p2 */
	SendCmd (&mock_clients[0], "use sniper"); /* p3 */
	SendCmd (&mock_clients[0], "use sniper"); /* p4 */
	SendCmd (&mock_clients[0], "use sniper"); /* p5 */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use pistol") == true, "weapon key 2 toggles Key Weapon Order");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "menu closes after toggling Key Weapon Order");
	CHECK (Cvar_IntValue ("crash_weap_order") == 0, "Toggle flipped crash_weap_order 1 -> 0");
	CHECK (strstr (cap_client_print, "Key Weapon Order: OFF") != NULL, "Key Weapon Order friendly call label");
	CHECK (strstr (cap_broadcast, "Key Weapon Order = OFF (crash_weap_order 0)") != NULL,
		"Key Weapon Order friendly pass announcement");

	/* Toggle crash_round_hold (page 5 slot 3 -> weapon key 3 = use shotgun) */
	SendCmd (&mock_clients[0], "vote");
	SendCmd (&mock_clients[0], "use pistol"); /* Server Options p1 */
	SendCmd (&mock_clients[0], "use sniper"); /* p2 */
	SendCmd (&mock_clients[0], "use sniper"); /* p3 */
	SendCmd (&mock_clients[0], "use sniper"); /* p4 */
	SendCmd (&mock_clients[0], "use sniper"); /* p5 */
	CHECK (strstr (cap_centerprint[cap_centerprint_count - 1], "2. Key Weapon Order [OFF]") != NULL,
		"Key Weapon Order reflects updated [OFF] state");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "use shotgun") == true, "weapon key 3 toggles Pre-Round Hold 3s");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "menu closes after toggling Pre-Round Hold 3s");
	CHECK (Cvar_IntValue ("crash_round_hold") == 0, "Toggle flipped crash_round_hold 1 -> 0");
	CHECK (strstr (cap_client_print, "Pre-Round Hold 3s: OFF") != NULL, "Pre-Round Hold 3s friendly call label");
	CHECK (strstr (cap_broadcast, "Pre-Round Hold 3s = OFF (crash_round_hold 0)") != NULL,
		"Pre-Round Hold 3s friendly pass announcement");

	/* Verify console voteset accepts on/off and rejects invalid values for both toggles */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "voteset crash_weap_order on") == true, "voteset crash_weap_order on handled");
	CHECK (Cvar_IntValue ("crash_weap_order") == 1, "voteset crash_weap_order on set cvar to 1");
	CHECK (strstr (cap_broadcast, "Key Weapon Order = ON (crash_weap_order 1)") != NULL,
		"voteset crash_weap_order on pass announcement");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "voteset crash_round_hold maybe") == true, "voteset crash_round_hold invalid handled");
	CHECK (Cvar_IntValue ("crash_round_hold") == 0, "invalid crash_round_hold value rejected");
	CHECK (strstr (cap_client_print, "Invalid crash_round_hold value") != NULL, "invalid value notice printed");

	/* 7. Bot Options submenu (pages 1 & 2, Bot Skill submenu) forwards commands to game DLL */
	SetupWorld ("main", 1, 0, 1, true);
	SendCmd (&mock_clients[0], "vote");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "use shotgun"); /* 3 = Bot Options */
	AssertCenterprintGeometry (cap_centerprint[0], "Bot Options p1");
	CHECK (strstr (cap_centerprint[0], "=== BOT OPTIONS (1/2) ===") != NULL, "Bot Options page 1/2");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "use tommygun"); /* 4 = Bot Skill */
	AssertCenterprintGeometry (cap_centerprint[0], "Bot Skill");
	CHECK (strstr (cap_centerprint[0], "1. Soft (0.65)") != NULL, "Soft tier shown");
	CHECK (strstr (cap_centerprint[0], "2. Easy (0.85)") != NULL, "Easy tier shown");
	CHECK (strstr (cap_centerprint[0], "3. Medium (1.00) [now]") != NULL, "Medium tier marked [now]");
	CHECK (strstr (cap_centerprint[0], "4. Hard (1.25)") != NULL, "Hard tier shown");
	CHECK (strstr (cap_centerprint[0], "5. Real (1.50)") != NULL, "Real tier shown");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "use automatic"); /* Crash alias for 4 = Hard */
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "Menu closes after Bot Skill pick");
	CHECK (cap_game_cmd_count == 1 && strcmp (cap_game_cmds[0], "vote botskill hard") == 0,
		"Forwarded 'vote botskill hard' to game DLL");

	/* Pick Soft (1) and Real (5) to verify Kingpin skill tier args */
	SendCmd (&mock_clients[0], "vote");
	SendCmd (&mock_clients[0], "3");
	SendCmd (&mock_clients[0], "4");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "1");
	CHECK (cap_game_cmd_count == 1 && strcmp (cap_game_cmds[0], "vote botskill soft") == 0,
		"Forwarded 'vote botskill soft' to game DLL");
	SendCmd (&mock_clients[0], "vote");
	SendCmd (&mock_clients[0], "3");
	SendCmd (&mock_clients[0], "4");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "5");
	CHECK (cap_game_cmd_count == 1 && strcmp (cap_game_cmds[0], "vote botskill real") == 0,
		"Forwarded 'vote botskill real' to game DLL");

	/* Bot Options page 2: More Bots (+2) */
	SendCmd (&mock_clients[0], "vote");
	SendCmd (&mock_clients[0], "3");
	SendCmd (&mock_clients[0], "use bazooka"); /* 7 = Next Page */
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "slot1"); /* 1 = More Bots (+2) */
	CHECK (cap_game_cmd_count == 1 && strcmp (cap_game_cmds[0], "vote morebots") == 0,
		"Forwarded 'vote morebots' to game DLL");

	/* 8. Kick Player pagination (7 human players + 2 bots -> 6 kickable humans, 2 pages!) */
	SetupWorld ("main", 1, 0, 7, false);
	mock_clients[7].state = cs_spawned;
	strcpy (mock_clients[7].name, "+BotOne");
	mock_clients[8].state = cs_spawned;
	strcpy (mock_clients[8].name, "+BotTwo");
	SendCmd (&mock_clients[0], "vote");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "use shotgun"); /* 3 = Kick Player (no bots active so 1=Map,2=Opts,3=Kick) */
	AssertCenterprintGeometry (cap_centerprint[0], "Kick Player p1");
	CHECK (strstr (cap_centerprint[0], "=== KICK PLAYER (1/2) ===") != NULL, "Kick Player has 2 pages for 6 targets");
	CHECK (strstr (cap_centerprint[0], "+BotOne") == NULL, "Bots excluded from Kick Player list");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "7"); /* Page 2 */
	AssertCenterprintGeometry (cap_centerprint[0], "Kick Player p2");
	CHECK (strstr (cap_centerprint[0], "1. #6 Player6") != NULL, "Player6 is on page 2 slot 1");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "vote_menu_pick 1");
	CHECK (strstr (cap_client_print, "Kick player: Player6") != NULL, "Kick vote called for Player6");

	/* 9. Switch Server (`sv_vote_servers`) pagination & `voteserver <#>` index command */
	SetupWorld ("main", 1, 0, 2, false);
	Cvar_Set ("sv_vote_servers",
		"10.0.0.1:31510|Boiler DM;10.0.0.2:31511|Boiler Bagman;10.0.0.3:31512|Boiler Crash;"
		"10.0.0.4:31513|Boiler TDM;10.0.0.5:31514|Boiler FFA;10.0.0.6:31515|Boiler Test");
	SendCmd (&mock_clients[0], "vote");
	CHECK (strstr (cap_centerprint[0], "5. Switch Server") != NULL, "Switch Server appears when sv_vote_servers set");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "use heavy machinegun"); /* 5 = Switch Server */
	AssertCenterprintGeometry (cap_centerprint[0], "Switch Server p1");
	CHECK (strstr (cap_centerprint[0], "=== SWITCH SERVER (1/2) ===") != NULL, "Switch Server paginated 1/2");
	SendCmd (&mock_clients[0], "7"); /* Page 2 */
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "1"); /* 10.0.0.6:31515 Boiler Test */
	CHECK (strstr (cap_client_print, "Move server: Boiler Test (10.0.0.6:31515)") != NULL,
		"Switch Server page 2 selection called server-move vote");

	/* 10. Crash key 8 ("use mk98") closes Root, Crash key 9/0 ("use defuse; wait; use bomb") swallows pair */
	SetupWorld ("crash", 1, 4, 2, false);
	SendCmd (&mock_clients[0], "vote");
	CHECK (SendCmd (&mock_clients[0], "use mk98") == true, "Crash weapon 8 (use mk98) closes Root menu");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "menu closed by use mk98");
	SendCmd (&mock_clients[0], "vote");
	CHECK (SendCmd (&mock_clients[0], "use defuse") == true, "Crash use defuse closes menu");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "menu closed by use defuse");
	svs.realtime += 50;
	CHECK (SendCmd (&mock_clients[0], "use bomb") == true, "paired Crash use bomb within 250ms swallowed");
	svs.realtime += 300;
	CHECK (SendCmd (&mock_clients[0], "use bomb") == false, "subsequent use bomb after 250ms passes through");

	/* 11. Refresh timer (centerprint only, no console spam) & 30s inactivity timeout + putaway/drop/reset */
	SetupWorld ("main", 1, 0, 2, false);
	SendCmd (&mock_clients[0], "vote");
	Mock_ResetCaptures ();
	svs.realtime += 1800;
	SV_Vote_Frame ();
	CHECK (cap_centerprint_count == 1, "1.8s refresh re-sends svc_centerprint");
	CHECK (cap_client_print_chunks == 0, "1.8s refresh does NOT spam console");
	Mock_ResetCaptures ();
	svs.realtime += 30000;
	SV_Vote_Frame ();
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "30s inactivity closes menu");
	CHECK (cap_centerprint_count == 1 && cap_centerprint[0][0] == 0, "timeout clears centerprint with empty string");
	CHECK (strstr (cap_client_print, "timed out") != NULL, "timeout prints notice to console");

	/* putaway, disconnect, and map reset */
	SendCmd (&mock_clients[0], "vote");
	CHECK (SendCmd (&mock_clients[0], "putaway") == true && !SV_Vote_TextMenuActive (&mock_clients[0]),
		"putaway closes menu and is swallowed");
	SendCmd (&mock_clients[0], "vote");
	SV_Vote_ClientDrop (&mock_clients[0]);
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "ClientDrop clears menu");
	mock_clients[0].state = cs_spawned;
	SendCmd (&mock_clients[0], "vote");
	SV_Vote_Reset ();
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[0]), "SV_Vote_Reset clears menu");

	/* 12. Existing multi-arg `vote ...` commands never broken (bot votes pass through to game DLL) */
	SetupWorld ("main", 1, 0, 2, true);
	CHECK (SendCmd (&mock_clients[0], "vote bots") == false, "vote bots passes through to game DLL");
	CHECK (SendCmd (&mock_clients[0], "vote nobots") == false, "vote nobots passes through to game DLL");
	CHECK (SendCmd (&mock_clients[0], "vote levelbots") == false, "vote levelbots passes through to game DLL");
	CHECK (SendCmd (&mock_clients[0], "vote set sv_gravity 400") == true, "vote set handled by kpded2");
	CHECK (strstr (cap_client_print, "Set sv_gravity = 400") != NULL, "vote set started cvar vote");

	/* 13. `votecommands` & `votecmds` on KPX and non-KPX (with and without JoyBots) + bare `voteset` */
	SetupWorld ("crash", 1, 4, 2, true);
	mock_clients[0].has_vote_proto = true;
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "votecommands") == true, "votecommands handled on KPX");
	CHECK (cap_client_print_max_chunk < 1000, "all votecommands print chunks safely under MAX_USABLEMSG");
	CHECK (strstr (cap_client_print, "votemap <mapname>") != NULL, "votecommands lists votemap");
	CHECK (strstr (cap_client_print, "votekick <player|#slot>") != NULL, "votecommands lists votekick");
	CHECK (strstr (cap_client_print, "voterestart") != NULL, "votecommands lists voterestart");
	CHECK (strstr (cap_client_print, "voteserver") != NULL && strstr (cap_client_print, "votemove") != NULL,
		"votecommands lists voteserver/votemove");
	CHECK (strstr (cap_client_print, "voteset <cvar> <value>") != NULL, "votecommands lists voteset");
	CHECK (strstr (cap_client_print, "yes / no / abstain") != NULL, "votecommands lists yes/no/abstain");
	CHECK (strstr (cap_client_print, "vote botskill <soft|easy|medium|hard|real>") != NULL,
		"votecommands lists JoyBots Kingpin skill names when enabled");
	CHECK (strstr (cap_client_print, "crash_pointblank_2x") != NULL, "votecommands lists Crash options dynamically");
	CHECK (strstr (cap_client_print, "crash_weap_order") != NULL, "votecommands lists crash_weap_order in Crash");
	CHECK (strstr (cap_client_print, "crash_round_hold") != NULL, "votecommands lists crash_round_hold in Crash");
	CHECK (strstr (cap_client_print, "votecommands / votecmds") != NULL, "votecommands lists itself");

	/* Without JoyBots in DM mode via `votecmds` alias on non-KPX client */
	SetupWorld ("main", 1, 0, 2, false);
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "votecmds") == true, "votecmds alias handled on non-KPX");
	CHECK (strstr (cap_client_print, "vote botskill") == NULL, "votecmds omits JoyBots section when JoyBots absent");
	CHECK (strstr (cap_client_print, "dm_realmode") != NULL, "votecmds lists DM options");
	CHECK (strstr (cap_client_print, "crash_pointblank_2x") == NULL, "votecmds omits Crash-only options in DM");
	CHECK (strstr (cap_client_print, "crash_weap_order") == NULL, "votecmds omits crash_weap_order in DM");
	CHECK (strstr (cap_client_print, "crash_round_hold") == NULL, "votecmds omits crash_round_hold in DM");

	/* Bare `voteset` prints usage + mode-applicable options with live values */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "voteset") == true, "bare voteset handled");
	CHECK (strstr (cap_client_print, "Available Deathmatch options") != NULL, "bare voteset lists DM options");
	CHECK (strstr (cap_client_print, "sv_gravity") != NULL, "bare voteset includes sv_gravity");

	/* 14. Bagman mode options + numeric preset picker (Cash Limit) + voteserver <#> + vote-ended cleanup */
	SetupWorld ("mmod", 1, 1, 2, true);
	Cvar_Set ("sv_vote_servers", "10.0.0.1:31510|Boiler DM;10.0.0.2:31511|Boiler Bagman");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "vote");
	if (dump)
		printf ("--- SAMPLE ROOT MENU (Bagman + Bots + Servers) ---\n%s\n", cap_centerprint[0]);
	AssertCenterprintGeometry (cap_centerprint[0], "Bagman root with bots+servers");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "2"); /* Server Options */
	if (dump)
		printf ("--- SAMPLE SERVER OPTIONS (Bagman p1) ---\n%s\n", cap_centerprint[0]);
	AssertCenterprintGeometry (cap_centerprint[0], "Bagman Server Options p1");
	CHECK (strstr (cap_centerprint[0], "2. Cash Limit [Unlim]") != NULL, "Bagman Cash Limit preset row");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "2"); /* Open Cash Limit numeric preset picker */
	if (dump)
		printf ("--- SAMPLE NUMERIC PRESETS (Cash Limit) ---\n%s\n", cap_centerprint[0]);
	AssertCenterprintGeometry (cap_centerprint[0], "Cash Limit presets");
	CHECK (strstr (cap_centerprint[0], "2. $1000") != NULL, "Cash Limit preset $1000");
	CHECK (strstr (cap_centerprint[0], "3. $2000") != NULL, "Cash Limit preset $2000");
	CHECK (strstr (cap_centerprint[0], "4. $3000") != NULL, "Cash Limit preset $3000");
	CHECK (strstr (cap_centerprint[0], "5. $4000") != NULL, "Cash Limit preset $4000");
	CHECK (strstr (cap_centerprint[0], "6. $5000") != NULL, "Cash Limit preset $5000");
	CHECK (strstr (cap_centerprint[0], "Custom: voteset cashlimit <n>") != NULL, "Custom console hint shown");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "8"); /* Back to Server Options p1 to test Time Limit 5m/7m presets */
	AssertCenterprintGeometry (cap_centerprint[0], "Bagman Server Options back from Cash Limit");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "1"); /* Open Time Limit numeric preset picker */
	AssertCenterprintGeometry (cap_centerprint[0], "Time Limit presets (7 options)");
	CHECK (strstr (cap_centerprint[0], "2. 5 min") != NULL, "Time Limit preset 5 min");
	CHECK (strstr (cap_centerprint[0], "3. 7 min") != NULL, "Time Limit preset 7 min");
	CHECK (strstr (cap_centerprint[0], "7. 30 min") != NULL, "Time Limit preset 30 min on key 7");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "8"); /* Back to Server Options p1 */
	SendCmd (&mock_clients[0], "2"); /* Re-open Cash Limit presets */
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[0], "5"); /* Calls cashlimit=4000 vote */
	CHECK (strstr (cap_client_print, "Set cashlimit = 4000") != NULL, "Numeric preset called cashlimit=4000 vote");

	/* Player1 opens TVM_ACTIVE_VOTE; Player1 votes NO -> fails -> menu closes cleanly */
	SendCmd (&mock_clients[1], "vote");
	CHECK (SV_Vote_TextMenuActive (&mock_clients[1]), "Player1 opened active vote menu");
	Mock_ResetCaptures ();
	SendCmd (&mock_clients[1], "no");
	CHECK (!SV_Vote_TextMenuActive (&mock_clients[1]), "Active vote menu closed on vote end");
	CHECK (strstr (cap_broadcast, "Vote FAILED") != NULL, "Vote failed on 1 Yes / 1 No");

	/* voteserver <#> console index shortcut */
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "voteserver 2") == true, "voteserver 2 handled");
	CHECK (strstr (cap_client_print, "Move server: Boiler Bagman (10.0.0.2:31511)") != NULL,
		"voteserver 2 resolved configured server #2");

	/* 15. KPQ2 map filtering: omitted from non-kpq2 votemap & explicit maplist, allowed on kpq2v3 */
	SetupWorld ("joybots_bm", 1, 1, 1, false);
	Cvar_Set ("sv_vote_maplist", "team_rc kpq2-team_jf_beta team_sr");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "votemap kpq2-team_jf_beta") == true, "votemap kpq2-team_jf_beta handled on joybots_bm");
	CHECK (strstr (cap_client_print, "not allowed") != NULL, "kpq2-team_jf_beta rejected on joybots_bm even if in sv_vote_maplist");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "votemap team_rc") == true, "votemap team_rc handled on joybots_bm");
	CHECK (strstr (cap_broadcast, "Change map: team_rc") != NULL, "non-kpq2 map team_rc still allowed on joybots_bm");

	SetupWorld ("main", 1, 0, 1, false);
	Cvar_Set ("sv_vote_maplist", "");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "votemap kpq2dm1") == true, "votemap kpq2dm1 handled on main");
	CHECK (strstr (cap_client_print, "not allowed") != NULL, "kpq2dm1 rejected on non-kpq2 DM server");

	SetupWorld ("kpq2v3", 1, 0, 1, false);
	Cvar_Set ("sv_vote_maplist", "");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "votemap kpq2dm1") == true, "votemap kpq2dm1 handled on kpq2v3");
	CHECK (strstr (cap_broadcast, "Change map: kpq2dm1") != NULL, "kpq2dm1 allowed on kpq2v3 DM server");

	SetupWorld ("kpq2v3", 1, 1, 1, false);
	Cvar_Set ("sv_vote_maplist", "team_rc kpq2-team_jf_beta");
	Mock_ResetCaptures ();
	CHECK (SendCmd (&mock_clients[0], "votemap kpq2-team_jf_beta") == true, "votemap kpq2-team_jf_beta handled on kpq2v3 Bagman");
	CHECK (strstr (cap_broadcast, "Change map: kpq2-team_jf_beta") != NULL, "kpq2-team_jf_beta allowed on kpq2v3 Bagman");

	/* 16. Disk scan cache (<gamedir>/kpx_mapcache.csv): cold miss, warm hit (0 FS_ReadBspMetaEx), size/mtime invalidation */
	{
		const char *tmp_gdir = "test_mapcache_dir_tmp";
		char cache_file[260], plays_file[260];
		int cold_reads, warm_reads, inv_reads;
		kp_vote_catalog_info_t c_kpdm1;

		CHECK (KP_Vote_LookupCatalog ("kpdm1", &c_kpdm1) == 1, "catalog lookup succeeds for kpdm1 in sv_vote_test");
		_mkdir (tmp_gdir);
		snprintf (cache_file, sizeof(cache_file), "%s/kpx_mapcache.csv", tmp_gdir);
		snprintf (plays_file, sizeof(plays_file), "%s/kpx_mapplays.dat", tmp_gdir);
		remove (cache_file);
		remove (plays_file);

		mock_use_catalog_meta = true;
		mock_kpdm1_size = 500000u;
		mock_kpdm1_mtime = c_kpdm1.base_mtime;
		mock_kpdm2_title_override = "Custom Server Title For KPDM2";
		mock_kpdm2_mtime = 1712345678u;

		/* Cold scan populates disk cache */
		SetupWorld (tmp_gdir, 1, 0, 1, false);
		Cvar_Set ("sv_vote_maplist", "kpdm1 kpdm2 kpdm3");
		mock_read_bsp_calls = 0;
		mock_clients[0].has_vote_proto = true;
		mock_clients[0].has_vote_mapcat = true;
		mock_clients[0].lastframe = 10;
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		SV_Vote_Frame ();
		cold_reads = mock_read_bsp_calls;
		CHECK (cold_reads == 3, "cold scan read all 3 BSPs via FS_ReadBspMetaEx");

		/* Warm re-scan after forcing maplist cache reload (simulate server restart by switching gamedir & back) */
		SetupWorld ("main", 1, 0, 1, false);
		Cvar_Set ("sv_vote_maplist", "kpdm4");
		mock_clients[0].has_vote_proto = true;
		mock_clients[0].lastframe = 10;
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		SV_Vote_Frame ();

		SetupWorld (tmp_gdir, 1, 0, 1, false);
		Cvar_Set ("sv_vote_maplist", "kpdm1 kpdm2 kpdm3");
		mock_read_bsp_calls = 0;
		mock_clients[0].has_vote_proto = true;
		mock_clients[0].has_vote_mapcat = true;
		mock_clients[0].lastframe = 10;
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		SV_Vote_Frame ();
		warm_reads = mock_read_bsp_calls;
		CHECK (warm_reads == 0, "warm scan hit kpx_mapcache.csv with 0 FS_ReadBspMetaEx calls");

		/* Mutate kpdm1 filesize -> invalidates ONLY kpdm1 */
		mock_kpdm1_size = 500123u;
		Cvar_Set ("sv_vote_maplist", "kpdm1 kpdm2 kpdm3 kpdm5"); /* triggers maplist cache refresh */
		mock_read_bsp_calls = 0;
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		SV_Vote_Frame ();
		inv_reads = mock_read_bsp_calls;
		CHECK (inv_reads == 2, "mutated kpdm1 + new kpdm5 read only 2 BSPs (kpdm2 & kpdm3 stayed cached)");

		/* Future BSP mtime (e.g. 2027-03-02) is sanitized to 0 on output without breaking disk cache hits */
		{
			char fut_buf[2048] = "";
			int fi, j;
			mock_kpdm2_mtime = 1804012480u;
			Cvar_Set ("sv_vote_maplist", "kpdm1 kpdm2");
			Mock_ResetCaptures ();
			SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
			for (fi = 0; fi < 6; fi++)
			{
				SV_Vote_Frame ();
				for (j = 0; j < cap_stufftext_count; j++)
					strncat (fut_buf, cap_stufftext[j], sizeof(fut_buf) - strlen (fut_buf) - 1);
				cap_stufftext_count = 0;
			}
			CHECK (strstr (fut_buf, "1804012480") == NULL, "server never transmits bogus future 2027 mtime");
			mock_kpdm2_mtime = 1712345678u;
			Cvar_Set ("sv_vote_maplist", "kpdm1 kpdm2 kpdm3 kpdm5");
			SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
			SV_Vote_Frame ();
		}

		/* 17. Delta wire format, older KPX client backwards-compat, and hash-matched cache skip */
		{
			char all_old[4096] = "", all_new[4096] = "", all_hit[4096] = "";
			unsigned int srv_hash = 0u;
			int k, step;

			Cvar_Set ("sv_vote_maplist", "kpdm1 kpdm2 kpdm3");
			/* 17a. Older KPX client (has_vote_mapcat = false): bare vmaps -> full bsp\ttitle + full vmp */
			mock_clients[0].has_vote_proto = true;
			mock_clients[0].has_vote_mapcat = false;
			mock_clients[0].lastframe = 10;
			Mock_ResetCaptures ();
			SendCmd (&mock_clients[0], "\x7fp vmaps");
			for (step = 0; step < 6; step++)
				SV_Vote_Frame ();
			for (k = 0; k < cap_stufftext_count; k++)
			{
				strncat (all_old, cap_stufftext[k], sizeof(all_old) - strlen (all_old) - 1);
				if (strncmp (cap_stufftext[k], "\x7fp vml0 ", 8) == 0)
					sscanf (cap_stufftext[k] + 8, "%x", &srv_hash);
			}
			CHECK (srv_hash != 0u, "server emitted non-zero maplist CRC32 hash in vml0");
			CHECK (strstr (all_old, "kpdm1\t") != NULL, "legacy KPX client receives explicit kpdm1\\ttitle in vmlb");
			CHECK (strstr (all_old, "kpdm2\tCustom Server Title For KPDM2") != NULL, "legacy KPX client receives custom kpdm2 title");
			CHECK (strstr (all_old, "kpdm1=") != NULL && strstr (all_old, "kpdm3=") != NULL,
				"legacy KPX client receives full Phase-2 vmp entries for catalog maps");
			CHECK (strstr (all_old, "\x7fp vml1") != NULL, "legacy stream terminates with vml1");

			/* 17b. Updated KPX client (vmaps 2 0): omits catalog titles & skips unchanged catalog vmp entries */
			mock_clients[0].has_vote_proto = true;
			mock_clients[0].has_vote_mapcat = false; /* also verifies 'vmaps 2' upgrades capability */
			mock_clients[0].lastframe = 10;
			Mock_ResetCaptures ();
			SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
			for (step = 0; step < 6; step++)
				SV_Vote_Frame ();
			for (k = 0; k < cap_stufftext_count; k++)
				strncat (all_new, cap_stufftext[k], sizeof(all_new) - strlen (all_new) - 1);
			CHECK (mock_clients[0].has_vote_mapcat == true, "vmaps 2 upgraded client has_vote_mapcat");
			CHECK (strstr (all_new, "kpdm1\t") == NULL && strstr (all_new, "kpdm1|") != NULL,
				"delta vmlb omits redundant catalog title for kpdm1");
			CHECK (strstr (all_new, "kpdm2\tCustom Server Title For KPDM2") != NULL,
				"delta vmlb keeps explicit title when server title differs from catalog");
			CHECK (strstr (all_new, "kpdm3=") == NULL,
				"delta vmp skips unchanged catalog map kpdm3 (live_plays==0 && mtime==base_mtime)");
			CHECK (strstr (all_new, "kpdm1=") != NULL,
				"delta vmp transmits kpdm1 because active map recorded live play > 0");
			CHECK (strstr (all_new, "kpdm2=") != NULL && strstr (all_new, "1712345678") != NULL,
				"delta vmp still transmits map with non-catalog mtime");
			CHECK (strstr (all_new, "\x7fp vml1") != NULL, "delta stream terminates with vml1");

			/* 17c. Hash-matched cache skip: vmaps 2 <exact_hash> -> ONLY vmlh, zero vmlb/vmp/vml1 */
			{
				char cmd_hit[64];
				snprintf (cmd_hit, sizeof(cmd_hit), "\x7fp vmaps 2 %08x", srv_hash);
				Mock_ResetCaptures ();
				SendCmd (&mock_clients[0], cmd_hit);
				for (step = 0; step < 4; step++)
					SV_Vote_Frame ();
				for (k = 0; k < cap_stufftext_count; k++)
					strncat (all_hit, cap_stufftext[k], sizeof(all_hit) - strlen (all_hit) - 1);
				CHECK (strstr (all_hit, "\x7fp vmlh ") != NULL, "hash-matched vmaps 2 replies with vmlh");
				CHECK (strstr (all_hit, "\x7fp vmlb ") == NULL && strstr (all_hit, "\x7fp vmp ") == NULL && strstr (all_hit, "\x7fp vml1") == NULL,
					"hash-matched cache hit streams zero vmlb/vmp/vml1 batches");
			}

			/* 17d. Stale hash after live play count increments -> cache miss and fresh delta stream */
			{
				char cmd_stale[64], all_stale[4096] = "";
				unsigned int new_hash = 0u;
				strcpy (sv.name, "kpdm3");
				SV_Vote_Reset ();
				SV_Vote_Frame (); /* counts live play on kpdm3 and refreshes sv_vote_map_hash */
				snprintf (cmd_stale, sizeof(cmd_stale), "\x7fp vmaps 2 %08x", srv_hash);
				Mock_ResetCaptures ();
				SendCmd (&mock_clients[0], cmd_stale);
				for (step = 0; step < 6; step++)
					SV_Vote_Frame ();
				for (k = 0; k < cap_stufftext_count; k++)
				{
					strncat (all_stale, cap_stufftext[k], sizeof(all_stale) - strlen (all_stale) - 1);
					if (strncmp (cap_stufftext[k], "\x7fp vml0 ", 8) == 0)
						sscanf (cap_stufftext[k] + 8, "%x", &new_hash);
				}
				CHECK (new_hash != 0u && new_hash != srv_hash, "live play count change updates server maplist hash");
				CHECK (strstr (all_stale, "\x7fp vmlh ") == NULL && strstr (all_stale, "\x7fp vmlb ") != NULL,
					"stale hash triggers fresh delta stream instead of vmlh");
				CHECK (strstr (all_stale, "kpdm3=") != NULL,
					"newly played kpdm3 now appears in delta vmp");
			}
		}

		remove (cache_file);
		remove (plays_file);
		_rmdir (tmp_gdir);
		mock_use_catalog_meta = false;
		mock_kpdm2_title_override = NULL;
	}

	/* 18. Empty-server option reset to server.cfg defaults (bots ignored, spectators keep session alive) */
	{
		cvar_t *cv_realmode;
		int f;

		/* 18a. Server boots with custom server.cfg defaults + 2 bots connected, 0 humans */
		SetupWorld ("crash", 1, 4, 0, true);
		Cvar_Get ("timelimit", "15", 0);
		Cvar_Get ("map_timelimit", "25", 0);
		Cvar_Get ("fraglimit", "30", 0);
		Cvar_Get ("cashlimit", "3000", 0);
		Cvar_Get ("sv_gravity", "750", 0);
		Cvar_Get ("sv_reload_cancel", "1", 0);
		Cvar_Get ("g_weapon_cancel", "1", 0);
		Cvar_Get ("crash_sniper_hs", "0", 0);
		Cvar_Get ("crash_pointblank_2x", "1", 0);
		Cvar_Get ("bm_cash_transfer", "1", 0);
		Cvar_Get ("sv_auto_balance", "1", 0);
		cv_realmode = Cvar_Get ("dm_realmode", "0", CVAR_LATCH);
		/* Two bots stay connected the entire time: plain '+' and JoyBots high-bit 0xAB prefix */
		mock_clients[8].state = cs_spawned;
		strcpy (mock_clients[8].name, "+BotOne");
		mock_clients[9].state = cs_spawned;
		mock_clients[9].name[0] = (char)0xAB;
		strcpy (mock_clients[9].name + 1, "BotTwo");
		SV_Vote_Frame (); /* captures server.cfg defaults with 0 humans */
		CHECK (cap_com_printf[0] == 0, "empty boot with only bots does not spam reset log");

		/* 18b. Human 0 joins and votes to change multiple options (including latched, paired, late-registered, & mod-changed) */
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "HumanZero");
		mock_clients[0].edict = &mock_edicts[1];
		mock_clients[0].edict->client = &mock_gclients[0];
		SV_Vote_ClientBegin (&mock_clients[0]);
		Cvar_Get ("crash_weap_order", "1", 0); /* late-registered after initial boot frame */

		CHECK (SendCmd (&mock_clients[0], "voteset timelimit 30") == true, "human votes timelimit 30");
		CHECK (SendCmd (&mock_clients[0], "voteset sv_gravity 400") == true, "human votes sv_gravity 400");
		CHECK (SendCmd (&mock_clients[0], "voteset crash_sniper_hs 1") == true, "human votes crash_sniper_hs 1");
		CHECK (SendCmd (&mock_clients[0], "voteset crash_pointblank_2x 2") == true, "human votes crash_pointblank_2x 2");
		CHECK (SendCmd (&mock_clients[0], "voteset sv_reload_cancel 0") == true, "human votes sv_reload_cancel 0");
		CHECK (SendCmd (&mock_clients[0], "voteset dm_realmode 1") == true, "human votes latched dm_realmode 1");
		CHECK (SendCmd (&mock_clients[0], "voteset crash_weap_order 0") == true, "human votes late cvar crash_weap_order 0");
		Cvar_Set ("jb_skill", "1.50"); /* simulates mod-handled bot vote */
		CHECK (strcmp (Cvar_VariableString ("timelimit"), "30") == 0, "timelimit changed to 30");
		CHECK (strcmp (Cvar_VariableString ("sv_gravity"), "400") == 0, "sv_gravity changed to 400");
		CHECK (strcmp (Cvar_VariableString ("g_weapon_cancel"), "0") == 0, "paired g_weapon_cancel changed to 0");
		CHECK (cv_realmode->latched_string && strcmp (cv_realmode->latched_string, "1") == 0, "dm_realmode latched to 1");

		/* 18c. Human 1 joins as spectator; Human 0 disconnects -> spectator counts as human (NO premature reset!) */
		mock_clients[1].state = cs_spawned;
		strcpy (mock_clients[1].name, "SpecHuman");
		strcpy (mock_clients[1].userinfo, "\\name\\SpecHuman\\spectator\\1");
		mock_clients[1].edict = &mock_edicts[2];
		mock_clients[1].edict->client = &mock_gclients[1];
		SV_Vote_ClientBegin (&mock_clients[1]);

		Mock_ResetCaptures ();
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[0]);
		SV_Vote_Frame ();
		CHECK (strcmp (Cvar_VariableString ("timelimit"), "30") == 0, "spectator still connected prevents premature reset");
		CHECK (strcmp (Cvar_VariableString ("sv_gravity"), "400") == 0, "sv_gravity stays 400 while spectator connected");
		CHECK (strcmp (Cvar_VariableString ("crash_sniper_hs"), "1") == 0, "crash_sniper_hs stays 1 while spectator connected");

		/* 18d. Map transition (SV_Vote_Reset) keeps captured defaults & active human tracking
		 * across cs_connected -> cs_spawning (kpded2 download/new state) -> cs_spawned! */
		mock_clients[1].state = cs_connected;
		SV_Vote_Reset ();
		svs.realtime = 0; /* matches SV_SpawnServer clearing svs.realtime */
		SV_Vote_Frame ();
		CHECK (strcmp (Cvar_VariableString ("timelimit"), "30") == 0, "map transition with cs_connected human does not reset");
		mock_clients[1].state = cs_spawning;
		SV_Vote_Frame ();
		CHECK (strcmp (Cvar_VariableString ("timelimit"), "30") == 0, "map transition with cs_spawning human does not reset");
		mock_clients[1].state = cs_spawned;
		SV_Vote_ClientBegin (&mock_clients[1]);

		/* 18e. Spectator disconnects while BOTH bots remain connected -> ALL options reset to server.cfg defaults! */
		Mock_ResetCaptures ();
		mock_clients[1].state = cs_zombie;
		mock_clients[1].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[1]);
		CHECK (strcmp (Cvar_VariableString ("timelimit"), "15") == 0, "timelimit restored to server.cfg default 15");
		CHECK (strcmp (Cvar_VariableString ("sv_gravity"), "750") == 0, "sv_gravity restored to server.cfg default 750");
		CHECK (strcmp (Cvar_VariableString ("crash_sniper_hs"), "0") == 0, "crash_sniper_hs restored to 0");
		CHECK (strcmp (Cvar_VariableString ("crash_pointblank_2x"), "1") == 0, "crash_pointblank_2x restored to 1");
		CHECK (strcmp (Cvar_VariableString ("sv_reload_cancel"), "1") == 0, "sv_reload_cancel restored to 1");
		CHECK (strcmp (Cvar_VariableString ("g_weapon_cancel"), "1") == 0, "paired g_weapon_cancel restored to 1");
		CHECK (strcmp (Cvar_VariableString ("crash_weap_order"), "1") == 0, "late cvar crash_weap_order restored to 1");
		CHECK (strcmp (Cvar_VariableString ("jb_skill"), "1.00") == 0, "mod-changed jb_skill restored to 1.00");
		CHECK (cv_realmode->latched_string && strcmp (cv_realmode->latched_string, "0") == 0, "latched dm_realmode restored to 0");
		CHECK (strstr (cap_com_printf, "restored") != NULL, "empty-server reset logged once");

		/* 18f. Server stays empty (bots still connected) -> zero spam on subsequent frames */
		Mock_ResetCaptures ();
		for (f = 0; f < 10; f++)
			SV_Vote_Frame ();
		CHECK (cap_com_printf[0] == 0, "no repeated reset spam while server stays empty");

		/* 18g. New human reconnects -> receives restored defaults in menu */
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "ReturnPlayer");
		mock_clients[0].edict = &mock_edicts[1];
		mock_clients[0].edict->client = &mock_gclients[0];
		SV_Vote_ClientBegin (&mock_clients[0]);
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "vote");
		SendCmd (&mock_clients[0], "2"); /* Server Options p1 */
		SendCmd (&mock_clients[0], "7"); /* p2 */
		CHECK (strstr (cap_centerprint[cap_centerprint_count - 1], "1. Sniper 1-Shot HS [OFF]") != NULL,
			"reconnecting human sees restored Sniper 1-Shot HS [OFF]");
		SendCmd (&mock_clients[0], "0");

		/* 18h. Disconnect during map transition without ClientDrop -> persists during 20s grace,
		 * then SV_Vote_Frame restores cleanly once reconnect grace expires */
		CHECK (SendCmd (&mock_clients[0], "voteset cashlimit 5000") == true, "human votes cashlimit 5000");
		CHECK (strcmp (Cvar_VariableString ("cashlimit"), "5000") == 0, "cashlimit changed to 5000");
		SV_Vote_Reset ();
		svs.realtime = 0;
		mock_clients[0].state = cs_free;
		mock_clients[0].name[0] = 0;
		Mock_ResetCaptures ();
		SV_Vote_Frame ();
		CHECK (strcmp (Cvar_VariableString ("cashlimit"), "5000") == 0,
			"cashlimit persists at start of post-map-change reconnect grace");
		CHECK (SV_Vote_PendingEmptyReset () == true, "pending empty reset active during reconnect grace");
		mock_now_ms += 19900;
		SV_Vote_Frame ();
		CHECK (strcmp (Cvar_VariableString ("cashlimit"), "5000") == 0,
			"cashlimit still persists at 19.9s (inside 20s reconnect grace)");
		mock_now_ms += 200;
		SV_Vote_Frame ();
		CHECK (strcmp (Cvar_VariableString ("cashlimit"), "3000") == 0,
			"cashlimit restored to 3000 after reconnect grace expires");
		CHECK (SV_Vote_PendingEmptyReset () == false, "pending empty reset cleared after restore");
		CHECK (strstr (cap_com_printf, "restored 1 voteable option") != NULL,
			"exact count (1) restored after map-transition drop");

		/* 18i. Pre-zombie ClientDrop ordering (kingpin engine calls SV_Vote_ClientDrop BEFORE setting cs_zombie) */
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "EngineDropHuman");
		mock_clients[0].edict = &mock_edicts[1];
		mock_clients[0].edict->client = &mock_gclients[0];
		SV_Vote_ClientBegin (&mock_clients[0]);
		CHECK (SendCmd (&mock_clients[0], "voteset fraglimit 50") == true, "human votes fraglimit 50");
		CHECK (strcmp (Cvar_VariableString ("fraglimit"), "50") == 0, "fraglimit changed to 50");
		Mock_ResetCaptures ();
		/* Deliberately keep state==cs_spawned & name intact during SV_Vote_ClientDrop (engine order) */
		SV_Vote_ClientDrop (&mock_clients[0]);
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		CHECK (strcmp (Cvar_VariableString ("fraglimit"), "30") == 0,
			"fraglimit restored to 30 when ClientDrop is called before cs_zombie (engine order)");
		CHECK (strstr (cap_com_printf, "restored 1 voteable option") != NULL,
			"pre-zombie ClientDrop restores immediately and logs once");

		/* 18j. Map worldspawn sv_gravity (e.g. team_embm_b10 = 375) must NOT be clobbered
		 * to the boot map's sv_gravity on empty-server reset, and voted gravity on a low-grav
		 * map must restore back to that map's 375 gravity. */
		SV_Vote_Reset ();
		strcpy (sv.name, "team_embm_b10");
		Cvar_Set ("sv_gravity", "375");
		SV_Vote_OnMapLoaded ();
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "LowGravHuman");
		mock_clients[0].edict = &mock_edicts[1];
		mock_clients[0].edict->client = &mock_gclients[0];
		SV_Vote_ClientBegin (&mock_clients[0]);
		Mock_ResetCaptures ();
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[0]);
		CHECK (strcmp (Cvar_VariableString ("sv_gravity"), "375") == 0,
			"empty server on low-grav map preserves worldspawn sv_gravity 375");
		CHECK (cap_com_printf[0] == 0,
			"no bogus option restore logged when only map worldspawn gravity changed");

		/* Voted gravity change on low-grav map restores back to 375 (not boot map 750) */
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "LowGravHuman");
		SV_Vote_ClientBegin (&mock_clients[0]);
		CHECK (SendCmd (&mock_clients[0], "voteset sv_gravity 200") == true,
			"human votes sv_gravity 200 on low-grav map");
		CHECK (strcmp (Cvar_VariableString ("sv_gravity"), "200") == 0,
			"sv_gravity changed to 200");
		Mock_ResetCaptures ();
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[0]);
		CHECK (strcmp (Cvar_VariableString ("sv_gravity"), "375") == 0,
			"voted sv_gravity on low-grav map restores back to map worldspawn 375");

		/* Returning to normal map (worldspawn 800) updates baseline back to 800 */
		SV_Vote_Reset ();
		strcpy (sv.name, "kpdm1");
		Cvar_Set ("sv_gravity", "800");
		SV_Vote_OnMapLoaded ();
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "NormalGravHuman");
		SV_Vote_ClientBegin (&mock_clients[0]);
		Mock_ResetCaptures ();
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[0]);
		CHECK (strcmp (Cvar_VariableString ("sv_gravity"), "800") == 0,
			"empty server on normal map after low-grav map preserves worldspawn sv_gravity 800");

		/* 18k. Admin password/cheats and active latched cvar (dm_realmode) reset on empty server */
		SetupWorld ("mmod", 1, 1, 0, true);
		Cvar_Get ("password", "", 0);
		cv_realmode = Cvar_Get ("dm_realmode", "0", CVAR_LATCH);
		SV_Vote_OnMapLoaded ();
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "AdminHuman");
		mock_clients[0].edict = &mock_edicts[1];
		mock_clients[0].edict->client = &mock_gclients[0];
		SV_Vote_ClientBegin (&mock_clients[0]);
		CHECK (SendCmd (&mock_clients[0], "voteset password secret") == true
			&& strcmp (Cvar_VariableString ("password"), "") == 0,
			"players still cannot vote password");
		Cvar_Set ("password", "privpass");
		/* Simulate dm_realmode=1 already active after a map change */
		strcpy (cv_realmode->string, "1");
		cv_realmode->value = 1.0f;
		cv_realmode->intvalue = 1;
		cv_realmode->latched_string = NULL;
		Mock_ResetCaptures ();
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[0]);
		CHECK (strcmp (Cvar_VariableString ("password"), "") == 0,
			"admin password restored to default empty string on empty server");
		CHECK (cv_realmode->latched_string && strcmp (cv_realmode->latched_string, "0") == 0,
			"active latched dm_realmode latched back to 0 on empty server");
		CHECK (strstr (cap_cbuf, "map \"") != NULL,
			"empty server reloads map when an active latched cvar must be reverted");
	}

	/* 19. Server option vote persistence across map changes (KPX Beta 12 Item 7) */
	{
		int m;

		/* 19a. Crash mode: Joyeuse & SaintRat vote jb_crash_bot_vip = 1 + crash_team_outline = 1
		 * on vip_no_mercy, then level changes to vip_imswat2 (clients cs_connected -> cs_spawning -> cs_spawned) */
		SetupWorld ("crash", 1, 4, 0, true);
		Cvar_Get ("jb_crash_bot_vip", "0", 0);
		Cvar_Get ("crash_team_outline", "0", 0);
		Cvar_Get ("crash_sniper_hs", "0", 0);
		Cvar_Get ("dm_realmode", "0", CVAR_LATCH);
		strcpy (sv.name, "vip_no_mercy");
		/* Bots active */
		mock_clients[8].state = cs_spawned;
		strcpy (mock_clients[8].name, "+willdeharp");
		mock_clients[9].state = cs_spawned;
		strcpy (mock_clients[9].name, "+Rossi");
		SV_Vote_Frame (); /* capture server.cfg defaults with 0 humans */

		/* Two humans join */
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "Joyeuse");
		mock_clients[0].edict = &mock_edicts[1];
		mock_clients[0].edict->client = &mock_gclients[0];
		SV_Vote_ClientBegin (&mock_clients[0]);
		mock_clients[1].state = cs_spawned;
		strcpy (mock_clients[1].name, "SaintRat");
		mock_clients[1].edict = &mock_edicts[2];
		mock_clients[1].edict->client = &mock_gclients[1];
		SV_Vote_ClientBegin (&mock_clients[1]);

		/* Vote jb_crash_bot_vip = 1 (2 Yes, 0 No) and crash_team_outline = 1 (2 Yes, 0 No) */
		CHECK (SendCmd (&mock_clients[0], "voteset jb_crash_bot_vip 1") == true, "Joyeuse calls jb_crash_bot_vip = 1");
		CHECK (SendCmd (&mock_clients[1], "yes") == true, "SaintRat votes yes for jb_crash_bot_vip");
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1, "jb_crash_bot_vip set to 1 by vote");
		CHECK (SendCmd (&mock_clients[0], "voteset crash_team_outline 1") == true, "Joyeuse calls crash_team_outline = 1");
		CHECK (SendCmd (&mock_clients[1], "yes") == true, "SaintRat votes yes for crash_team_outline");
		CHECK (Cvar_IntValue ("crash_team_outline") == 1, "crash_team_outline set to 1 by vote");

		/* Exact vip_no_mercy -> vip_imswat2 transition: SV_Map sets cs_connected, SV_SpawnServer resets & zeroes realtime,
		 * SV_New_f transitions BOTH humans to cs_spawning (downloading env/londonwinrefl.tga) before SV_Vote_Frame! */
		Mock_ResetCaptures ();
		mock_clients[0].state = cs_connected;
		mock_clients[1].state = cs_connected;
		sv.state = ss_loading;
		SV_Vote_Reset ();
		strcpy (sv.name, "vip_imswat2");
		svs.realtime = 0;
		sv.state = ss_game;
		SV_Vote_Frame ();
		/* Both humans receive reconnect -> send new -> enter cs_spawning (previously caused humans==0 reset!) */
		mock_clients[0].state = cs_spawning;
		mock_clients[1].state = cs_spawning;
		mock_now_ms += 25000; /* even a slow 25s map download in cs_spawning MUST NOT reset */
		SV_Vote_Frame ();
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1,
			"jb_crash_bot_vip PERSISTS across vip_no_mercy -> vip_imswat2 cs_spawning transition");
		CHECK (Cvar_IntValue ("crash_team_outline") == 1,
			"crash_team_outline PERSISTS across vip_no_mercy -> vip_imswat2 cs_spawning transition");
		CHECK (strstr (cap_com_printf, "restored") == NULL,
			"zero false empty-server reset log during cs_spawning map change");
		/* Humans finish spawning on vip_imswat2 */
		mock_clients[0].state = cs_spawned;
		SV_Vote_ClientBegin (&mock_clients[0]);
		mock_clients[1].state = cs_spawned;
		SV_Vote_ClientBegin (&mock_clients[1]);
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1, "jb_crash_bot_vip still 1 after spawning on vip_imswat2");
		CHECK (Cvar_IntValue ("crash_team_outline") == 1, "crash_team_outline still 1 after spawning on vip_imswat2");

		/* 19b. Active vote counts cs_spawning human in voter tally (cannot silently pass 1-of-2 as 1-of-1) */
		mock_clients[1].state = cs_spawning;
		Mock_ResetCaptures ();
		CHECK (SendCmd (&mock_clients[0], "voteset crash_sniper_hs 1") == true, "vote called while 2nd human is cs_spawning");
		CHECK (Cvar_IntValue ("crash_sniper_hs") == 0, "cs_spawning human counted in tally (1/2 Yes does not prematurely pass)");
		mock_clients[1].state = cs_spawned;
		SendCmd (&mock_clients[1], "no"); /* cleanly end vote */

		/* 19c. Human stays across 3 consecutive map changes (including brief full disconnect/reconnect
		 * & SV_InitGame svs.clients reallocation) -> options PERSIST across all 3! */
		for (m = 1; m <= 3; m++)
		{
			Mock_ResetCaptures ();
			sv.state = ss_loading;
			SV_Vote_Reset ();
			Com_sprintf (sv.name, sizeof(sv.name), "vip_map_%d", m);
			svs.realtime = 0;
			sv.state = ss_game;

			if (m == 2)
			{
				/* Simulate latched-cvar SV_InitGame Game DLL reload: new svs.clients buffer, all slots cs_free for 3s */
				memset (mock_clients_alt, 0, sizeof(mock_clients_alt));
				svs.clients = mock_clients_alt;
				SV_Vote_Frame ();
				mock_now_ms += 3000;
				SV_Vote_Frame ();
				CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1,
					"jb_crash_bot_vip persists across SV_InitGame svs.clients reallocation during reconnect");
				CHECK (Cvar_IntValue ("crash_team_outline") == 1,
					"crash_team_outline persists across SV_InitGame svs.clients reallocation during reconnect");
				/* Restore mock_clients pointer & humans reconnect */
				svs.clients = mock_clients;
				mock_clients[0].state = cs_connected;
				mock_clients[1].state = cs_connected;
				SV_Vote_Frame ();
			}
			else
			{
				mock_clients[0].state = cs_connected;
				mock_clients[1].state = cs_connected;
				SV_Vote_Frame ();
				mock_clients[0].state = cs_spawning;
				mock_clients[1].state = cs_spawning;
				mock_now_ms += 1500;
				SV_Vote_Frame ();
			}

			mock_clients[0].state = cs_spawned;
			SV_Vote_ClientBegin (&mock_clients[0]);
			mock_clients[1].state = cs_spawned;
			SV_Vote_ClientBegin (&mock_clients[1]);
			CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1, "jb_crash_bot_vip persists across 3 consecutive map changes");
			CHECK (Cvar_IntValue ("crash_team_outline") == 1, "crash_team_outline persists across 3 consecutive map changes");
			CHECK (strstr (cap_com_printf, "restored") == NULL, "no spurious reset on consecutive map change");
		}

		/* 19d. All humans genuinely disconnect (while bots stay playing) -> options RESET cleanly to defaults! */
		Mock_ResetCaptures ();
		mock_clients[1].state = cs_zombie;
		mock_clients[1].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[1]);
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1, "1 human still left -> jb_crash_bot_vip still 1");
		CHECK (Cvar_IntValue ("crash_team_outline") == 1, "1 human still left -> crash_team_outline still 1");
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[0]);
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 0, "all humans left (bots remain) -> jb_crash_bot_vip reset to 0");
		CHECK (Cvar_IntValue ("crash_team_outline") == 0, "all humans left (bots remain) -> crash_team_outline reset to 0");
		CHECK (strstr (cap_com_printf, "restored 2 voteable option") != NULL,
			"genuinely empty server restored both voted Crash options");

		/* 19e. All humans disconnect DURING a map change (via SV_Vote_ClientDrop while cs_spawning) ->
		 * persists inside 20s reconnect grace, then resets cleanly once grace expires! */
		mock_clients[0].state = cs_spawned;
		strcpy (mock_clients[0].name, "Joyeuse");
		mock_clients[0].edict = &mock_edicts[1];
		mock_clients[0].edict->client = &mock_gclients[0];
		SV_Vote_ClientBegin (&mock_clients[0]);
		CHECK (SendCmd (&mock_clients[0], "voteset jb_crash_bot_vip 1") == true, "re-vote jb_crash_bot_vip = 1");
		CHECK (SendCmd (&mock_clients[0], "voteset crash_team_outline 1") == true, "re-vote crash_team_outline = 1");
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1 && Cvar_IntValue ("crash_team_outline") == 1,
			"both Crash options active before mid-transition disconnect");

		Mock_ResetCaptures ();
		mock_clients[0].state = cs_connected;
		SV_Vote_Reset ();
		svs.realtime = 0;
		mock_clients[0].state = cs_spawning;
		SV_Vote_Frame ();
		/* Human quits during map transition (before SV_Vote_ClientBegin) */
		mock_clients[0].state = cs_zombie;
		mock_clients[0].name[0] = 0;
		SV_Vote_ClientDrop (&mock_clients[0]);
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1 && Cvar_IntValue ("crash_team_outline") == 1,
			"mid-transition drop waits for 20s reconnect grace (protects ClientLoadNewPAK / reconnect)");
		CHECK (SV_Vote_PendingEmptyReset () == true, "SV_Vote_PendingEmptyReset true during grace");
		mock_now_ms += 10000;
		SV_Vote_Frame ();
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 1 && Cvar_IntValue ("crash_team_outline") == 1,
			"options still protected at 10s into reconnect grace");
		mock_now_ms += 10000;
		SV_Vote_Frame ();
		CHECK (Cvar_IntValue ("jb_crash_bot_vip") == 0,
			"jb_crash_bot_vip reset to 0 once 20s reconnect grace expires");
		CHECK (Cvar_IntValue ("crash_team_outline") == 0,
			"crash_team_outline reset to 0 once 20s reconnect grace expires");
		CHECK (SV_Vote_PendingEmptyReset () == false, "SV_Vote_PendingEmptyReset false after grace reset");
		CHECK (strstr (cap_com_printf, "restored 2 voteable option") != NULL,
			"post-grace reset restored both options and logged once");
	}

	/* 20. Server-side vbots sync to KPX clients even when 0 bots are spawned */
	{
		char all_stuff[2048];
		int k;

		/* 20a. JoyBots active with 0 bots spawned -> ClientBegin sends vcfg + vbots (Auto-Fill=0) */
		SetupWorld ("main", 1, 0, 1, true);
		Cvar_Get ("jb_bot_mode", "autofill", 0);
		mock_clients[0].has_vote_proto = true;
		Mock_ResetCaptures ();
		SV_Vote_ClientBegin (&mock_clients[0]);
		all_stuff[0] = 0;
		for (k = 0; k < cap_stufftext_count; k++)
			strncat (all_stuff, cap_stufftext[k], sizeof(all_stuff) - strlen (all_stuff) - 1);
		CHECK (strstr (all_stuff, "\x7fp vcfg ") != NULL, "vbots test: ClientBegin emitted vcfg");
		CHECK (strstr (all_stuff, "\x7fp vbots 0 1.00 1\n") != NULL,
			"vbots test: ClientBegin emitted vbots 0 (Auto-Fill) at 0 spawned bots");

		/* 20b. jb_bot_mode=level + skill=1.50 + chat=0 -> vmaps emits vbots 2 1.50 0 */
		Cvar_Set ("jb_bot_mode", "level");
		Cvar_Set ("jb_skill", "1.50");
		Cvar_Set ("jb_chat", "0");
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		all_stuff[0] = 0;
		for (k = 0; k < cap_stufftext_count; k++)
			strncat (all_stuff, cap_stufftext[k], sizeof(all_stuff) - strlen (all_stuff) - 1);
		CHECK (strstr (all_stuff, "\x7fp vbots 2 1.50 0\n") != NULL,
			"vbots test: vmaps emitted vbots 2 (Level) 1.50 0");

		/* 20c. jb_enable=0 -> vmaps emits vbots 1 (Off) */
		Cvar_Set ("jb_enable", "0");
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		all_stuff[0] = 0;
		for (k = 0; k < cap_stufftext_count; k++)
			strncat (all_stuff, cap_stufftext[k], sizeof(all_stuff) - strlen (all_stuff) - 1);
		CHECK (strstr (all_stuff, "\x7fp vbots 1 1.50 0\n") != NULL,
			"vbots test: jb_enable=0 emitted vbots 1 (Off)");

		/* 20d. Server without JoyBots cvars -> must NOT emit vbots */
		SetupWorld ("main", 1, 0, 1, false);
		mock_clients[0].has_vote_proto = true;
		Mock_ResetCaptures ();
		SV_Vote_ClientBegin (&mock_clients[0]);
		all_stuff[0] = 0;
		for (k = 0; k < cap_stufftext_count; k++)
			strncat (all_stuff, cap_stufftext[k], sizeof(all_stuff) - strlen (all_stuff) - 1);
		CHECK (strstr (all_stuff, "\x7fp vbots ") == NULL,
			"vbots test: non-bot server omits vbots");
	}

	/* 21. Explicit sv_vote_maplist file: bounded non-NUL-terminated read & strict allowlist */
	{
		/* Intentionally NOT NUL-terminated at len; trailing garbage must not corrupt final map entry */
		static const char raw_bmmaps[] = "xmas_combat\r\nxmas_wasted\r\nteam_wpndm1_finalGARBAGE_OVERREAD";
		const int raw_len = (int)(sizeof("xmas_combat\r\nxmas_wasted\r\nteam_wpndm1_final") - 1);
		char all_stuff[4096];
		int k;

		SetupWorld ("bm_xmas", 1, 1, 1, true);
		mock_file_name = "bmmaps.txt";
		mock_file_bytes = raw_bmmaps;
		mock_file_len = raw_len;
		Cvar_Set ("sv_vote_maplist", "bmmaps.txt");
		mock_clients[0].has_vote_proto = true;
		mock_clients[0].lastframe = 1;
		Mock_ResetCaptures ();

		/* vmaps must pump ONLY the 3 allowlisted Xmas Bagman maps (not team_rc/team_sr) */
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		for (k = 0; k < 4; k++)
			SV_Vote_Frame ();
		all_stuff[0] = 0;
		for (k = 0; k < cap_stufftext_count; k++)
			strncat (all_stuff, cap_stufftext[k], sizeof(all_stuff) - strlen (all_stuff) - 1);
		CHECK (strstr (all_stuff, "xmas_combat") != NULL, "sv_vote_maplist: xmas_combat streamed");
		CHECK (strstr (all_stuff, "xmas_wasted") != NULL, "sv_vote_maplist: xmas_wasted streamed");
		CHECK (strstr (all_stuff, "team_wpndm1_final") != NULL,
			"sv_vote_maplist: final line without trailing newline/NUL parsed cleanly");
		CHECK (strstr (all_stuff, "GARBAGE") == NULL,
			"sv_vote_maplist: bounded read did not overread past file length");
		CHECK (strstr (all_stuff, "team_rc") == NULL && strstr (all_stuff, "team_sr") == NULL,
			"sv_vote_maplist: non-Xmas Bagman maps excluded from Vote-O-Matic list");

		/* Direct votemap to non-list Bagman map must be rejected */
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "votemap team_rc");
		CHECK (strstr (cap_client_print, "not allowed") != NULL,
			"sv_vote_maplist: direct votemap team_rc rejected");
		CHECK (cap_broadcast[0] == 0 && cap_cbuf[0] == 0, "sv_vote_maplist: rejected map did not start vote");

		/* Direct votemap to final line in list (team_wpndm1_final) must be accepted */
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "votemap team_wpndm1_final");
		CHECK (strstr (cap_client_print, "not allowed") == NULL,
			"sv_vote_maplist: votemap team_wpndm1_final accepted");
		CHECK (strstr (cap_broadcast, "Change map: team_wpndm1_final") != NULL,
			"sv_vote_maplist: votemap team_wpndm1_final started/passed Change map vote");

		/* Live edit to explicit maplist file must auto-invalidate vote cache with no restart */
		{
			static const char updated_bmmaps[] = "xmas_combat\r\nxmas_wasted\r\nteam_wpndm1_final\r\nteam_stackedwater\r\n";
			mock_file_bytes = updated_bmmaps;
			mock_file_len = (int)strlen (updated_bmmaps);
			mock_clients[0].lastframe = 2;
			Mock_ResetCaptures ();
			SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
			for (k = 0; k < 4; k++)
				SV_Vote_Frame ();
			all_stuff[0] = 0;
			for (k = 0; k < cap_stufftext_count; k++)
				strncat (all_stuff, cap_stufftext[k], sizeof(all_stuff) - strlen (all_stuff) - 1);
			CHECK (strstr (all_stuff, "team_stackedwater") != NULL,
				"sv_vote_maplist: live file edit auto-refreshed vmaps without server restart");

			Mock_ResetCaptures ();
			SendCmd (&mock_clients[0], "votemap team_stackedwater");
			CHECK (strstr (cap_client_print, "not allowed") == NULL,
				"sv_vote_maplist: newly added team_stackedwater accepted by votemap immediately");
			CHECK (strstr (cap_broadcast, "Change map: team_stackedwater") != NULL,
				"sv_vote_maplist: newly added team_stackedwater started/passed Change map vote");
		}

		mock_file_name = NULL;
		mock_file_bytes = NULL;
		mock_file_len = 0;
		Cvar_Set ("sv_vote_maplist", "");
	}

	/* 22. SV_Vote_PurgeTransient(): skips while vote active, frees lazy heap tables on idle, reloads cleanly from disk cache */
	{
		const char *tmp_gdir = "test_mapcache_purge_tmp";
		char cache_file[260], plays_file[260];
		int reads_after_purge;

		_mkdir (tmp_gdir);
		snprintf (cache_file, sizeof(cache_file), "%s/kpx_mapcache.csv", tmp_gdir);
		snprintf (plays_file, sizeof(plays_file), "%s/kpx_mapplays.dat", tmp_gdir);
		remove (cache_file);
		remove (plays_file);

		SetupWorld (tmp_gdir, 1, 0, 2, false);
		Cvar_Set ("sv_vote_maplist", "kpdm1 kpdm2 kpdm3");
		mock_read_bsp_calls = 0;
		mock_clients[0].has_vote_proto = true;
		mock_clients[0].has_vote_mapcat = true;
		mock_clients[0].lastframe = 10;
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		SV_Vote_Frame ();
		CHECK (mock_read_bsp_calls == 3, "purge test: cold scan read 3 BSPs");

		/* Active vote must NOT be disrupted by SV_Vote_PurgeTransient() */
		CHECK (SendCmd (&mock_clients[0], "votemap kpdm2") == true, "purge test: started active vote");
		SV_Vote_PurgeTransient ();
		CHECK (SendCmd (&mock_clients[1], "no") == true, "purge test: active vote stayed intact across PurgeTransient");

		/* Idle purge frees all 5 lazy heap buffers and resets client cursors cleanly */
		mock_clients[0].vote_map_cursor = 1;
		SV_Vote_PurgeTransient ();
		CHECK (mock_clients[0].vote_map_cursor == -1, "purge test: idle PurgeTransient resets vote_map_cursor");

		/* Re-query after idle purge reloads cleanly from kpx_mapcache.csv with 0 BSP reads */
		mock_read_bsp_calls = 0;
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "\x7fp vmaps 2 0");
		SV_Vote_Frame ();
		reads_after_purge = mock_read_bsp_calls;
		CHECK (reads_after_purge == 0, "purge test: post-idle reload hit kpx_mapcache.csv with 0 FS_ReadBspMetaEx calls");
		CHECK (cap_stufftext_count > 0, "purge test: post-idle vmaps streamed cleanly");
		CHECK (SendCmd (&mock_clients[0], "votemap kpdm3") == true, "purge test: votemap works seamlessly after idle purge");

		SV_Vote_Reset ();
		SV_Vote_PurgeTransient ();
		remove (cache_file);
		remove (plays_file);
		_rmdir (tmp_gdir);
	}

	/* 17. Crash v2.3.4 safeguards: joybots_crash detection, sv_antilag excluded in Crash, votemap fallthrough when sv_allow_vote=0 */
	{
		CHECK (KP_Vote_IsCrashGamedir ("crash") == 1, "v2.3.4: crash detected as Crash");
		CHECK (KP_Vote_IsCrashGamedir ("crash_xmas") == 1, "v2.3.4: crash_xmas detected as Crash");
		CHECK (KP_Vote_IsCrashGamedir ("joybots_crash") == 1, "v2.3.4: joybots_crash detected as Crash");
		CHECK (KP_Vote_IsCrashGamedir ("main") == 0, "v2.3.4: main is not Crash");

		SetupWorld ("joybots_crash", 4, 0, 2, false);
		Cvar_Set ("sv_antilag", "0");
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "voteset sv_antilag 1");
		CHECK (cap_broadcast[0] == 0 && strstr (cap_client_print, "Use 'antilag'") != NULL,
			"v2.3.4: sv_antilag vote explicitly rejected in Crash (prevents double-rewind with Crash antilag)");

		Cvar_Set ("sv_allow_vote", "0");
		Mock_ResetCaptures ();
		CHECK (SendCmd (&mock_clients[0], "votemap bom_dust_cz_b7") == false,
			"v2.3.4: votemap falls through to Crash DLL when sv_allow_vote=0");
		Cvar_Set ("sv_allow_vote", "1");
		SV_Vote_Reset ();
	}

	/* 18. Expanded Server Options: teamplay (latched), cashlimit/dmflags in DM, Team DM (tp=4) != Crash, deathmatch blocked */
	{
		cvar_t *cv_tp;
		SetupWorld ("main", 1, 0, 1, false);
		cv_tp = Cvar_FindVar ("teamplay");
		if (cv_tp) cv_tp->flags |= (CVAR_LATCH | CVAR_SERVERINFO);
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "votecommands");
		CHECK (strstr (cap_client_print, "teamplay") != NULL, "expanded opts: teamplay listed in DM");
		CHECK (strstr (cap_client_print, "cashlimit") != NULL, "expanded opts: cashlimit listed in DM");
		CHECK (strstr (cap_client_print, "dmflags") != NULL, "expanded opts: dmflags listed in DM");
		CHECK (strstr (cap_client_print, "timelimit") != NULL, "expanded opts: timelimit listed in DM");
		CHECK (strstr (cap_client_print, "deathmatch") == NULL, "expanded opts: deathmatch omitted from options");

		Mock_ResetCaptures ();
		CHECK (SendCmd (&mock_clients[0], "voteset teamplay 1") == true, "expanded opts: teamplay vote accepted");
		CHECK (cv_tp->latched_string && strcmp (cv_tp->latched_string, "1") == 0, "expanded opts: teamplay latched to 1");

		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "voteset deathmatch 0");
		CHECK (cap_broadcast[0] == 0, "expanded opts: deathmatch vote rejected");

		/* MonkeyMod Team DM (main + teamplay=4) must NOT be classified as Crash */
		SetupWorld ("main", 1, 4, 1, false);
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "votecommands");
		CHECK (strstr (cap_client_print, "crash_sniper_hs") == NULL, "expanded opts: main tp=4 is TDM, not Crash");
		CHECK (strstr (cap_client_print, "teamplay") != NULL, "expanded opts: teamplay listed in TDM");
		SV_Vote_Reset ();
	}

	if (dump)
	{
		Mock_ResetCaptures ();
		SendCmd (&mock_clients[0], "votecommands");
		printf ("--- SAMPLE votecommands (Bagman + Bots) ---\n%s\n", cap_client_print);
	}

	printf ("sv_vote_test: %d passed, %d failed\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : 1;
}
