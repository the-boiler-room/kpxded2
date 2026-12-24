/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// sv_main.c -- server main program

#include "server.h"

#if KINGPIN
// MH: compress a buffer into a svc_cpacket message
qboolean CompressBuffer(byte *in, int inlen, sizebuf_t *out, qboolean multi)
{
	static z_stream zs;
	static unsigned lastblock; // bit position of last block
	unsigned thisblock;
	int res, pending;

	if (!multi || !out->cursize) // start a new compression
	{
		if (inlen < 60 || out->maxsize - out->cursize < 9)
			return false;

		if (sv_compress->intvalue > Z_BEST_COMPRESSION)
			Cvar_Set("sv_compress", va("%d", Z_BEST_COMPRESSION));
		if (!zs.next_out)
			deflateInit2(&zs, sv_compress->intvalue, Z_DEFLATED, -12, 8, Z_DEFAULT_STRATEGY);
		else
		{
			deflateReset(&zs);
			if (sv_compress->modified)
				deflateParams(&zs, sv_compress->intvalue, Z_DEFAULT_STRATEGY);
		}
		sv_compress->modified = false;

		zs.next_out = out->data + out->cursize + 3; // 3 bytes for svc_cpacket header
		zs.avail_out = out->maxsize - out->cursize;
		if (zs.avail_out >= inlen)
			zs.avail_out = inlen - 1; // require size reduction
		zs.avail_out -= 3;
	}
	else // continue a multi-block compression
	{
		int max_in = (out->maxsize > 8192) ? 65532 : 8192;
		if (!zs.avail_out)
			return false; // done
		if ((int)zs.total_in + inlen > max_in)
			return false; // the patch has an 8K limit (64K in KPX)
	}

	zs.next_in = in;
	zs.avail_in = inlen;
	if (!multi) // single compression
	{
		res = deflate(&zs, Z_FINISH);
		if (res != Z_STREAM_END)
			return false;
		SZ_WriteByte(out, svc_cpacket);
		SZ_WriteShort(out, zs.total_out);
		out->cursize += zs.total_out;
	}
	else // multi-block compression
	{
		deflatePending(&zs, NULL, &pending);
		thisblock = zs.total_out * 8 + pending;
		res = deflate(&zs, in ? Z_BLOCK : Z_FINISH);
		if (!in || res != Z_OK || !zs.avail_out)
		{
			if (out->cursize)
				out->data[3 + lastblock / 8] |= 1 << (lastblock & 7); // set BFINAL bit on last block
			zs.avail_out = 0; // accept no more data
			return false;
		}
		deflatePending(&zs, NULL, &pending);
		res = zs.total_out + (pending != 0); // include space for pending bits
		out->data[0] = svc_cpacket;
		out->data[1] = res & 0xff;
		out->data[2] = res >> 8;
		out->cursize = 3 + res;
		lastblock = thisblock;
		zs.avail_out = out->maxsize - 3 - zs.total_out; // expand to full output buffer
	}
	return true;
}
#endif

/*
=============================================================================

Com_Printf redirection

=============================================================================
*/

char	sv_outputbuf[SV_OUTPUTBUF_LENGTH];
extern	int	rd_target;

void SV_FlushRedirect (int sv_redirected, char *outputbuf)
{
	// MH: redirect to a client
	if (sv_redirected & RD_CLIENTNUM)
	{
		int client = sv_redirected - RD_CLIENTNUM;
		if (*outputbuf && client < maxclients->intvalue && svs.clients[client].state >= cs_connected)
		{
			MSG_BeginWriting(svc_print);
			MSG_WriteByte(PRINT_HIGH);
			MSG_WriteString(outputbuf);
			SV_AddMessage(&svs.clients[client], true);
		}
	}
	else
		Netchan_OutOfBandPrint(NS_SERVER, &net_from, "print\n%s", outputbuf);

	//FIXME: this is REALLY nasty
	if (sv_rcon_showoutput->intvalue)
	{
		int	saved_target;
		saved_target = rd_target;
		rd_target = 0;
		Com_Printf("%s", LOG_SERVER, outputbuf);
		rd_target = saved_target;
	}
}


/*
=============================================================================

EVENT MESSAGES

=============================================================================
*/

static void SV_MSGListIntegrityCheck (client_t *cl)
{
#ifndef NDEBUG
	messagelist_t	*msg;

	msg = cl->msgListStart;
	if (!msg)
		return;

	while (msg->next)
		msg = msg->next;

	if (msg != cl->msgListEnd)
		Com_Error (ERR_FATAL, "SV_MSGListIntegrityCheck: messagelist_t corrupted!");
#endif
}

/*
=================
SV_ClientPrintf

Sends text across to be displayed if the level passes
=================
*/
void SV_ClientPrintf (client_t *cl, int level, const char *fmt, ...)
{
	va_list		argptr;
	char		string[MAX_USABLEMSG-3];
	int			msglen;

#if KINGPIN
	if ((level & 3) < cl->messagelevel) // MH: high bits can be used for coloured text with patched clients
#else
	if (level < cl->messagelevel)
#endif
		return;

	va_start (argptr,fmt);
	msglen = Q_vsnprintf (string, sizeof(string)-1, fmt, argptr);
	va_end (argptr);
	string[sizeof(string)-1] = 0;

	if (msglen == -1)
		Com_Printf ("WARNING: SV_ClientPrintf: overflow\n", LOG_SERVER|LOG_WARNING);

	MSG_BeginWriting (svc_print);
	MSG_WriteByte (level);
	MSG_WriteString (string);
	SV_AddMessage (cl, true);
}

/*
=================
SV_BroadcastPrintf

Sends text to all active clients
=================
*/
void EXPORT SV_BroadcastPrintf (int level, const char *fmt, ...)
{
	va_list		argptr;
	char		string[MAX_USABLEMSG-3];
	client_t	*cl;
	int			i;
	int			msglen;

	va_start (argptr,fmt);
	msglen = Q_vsnprintf (string, sizeof(string)-1, fmt,argptr);
	va_end (argptr);
	
	string[sizeof(string)-1] = 0;

	if (msglen == -1)
		Com_Printf ("WARNING: SV_BroadcastPrintf: overflow\n", LOG_SERVER|LOG_WARNING);

	// echo to console
	if (dedicated->intvalue)
	{
#if KINGPIN
		if ((level & 3) == PRINT_CHAT)
#else
		if (level == PRINT_CHAT)
#endif
			Com_Printf ("%s", LOG_SERVER|LOG_CHAT, string);
		else
			Com_Printf ("%s", LOG_SERVER, string);
	}

	for (i=0, cl = svs.clients ; i<maxclients->intvalue; i++, cl++)
	{
		if (level < cl->messagelevel)
			continue;

		if (cl->state != cs_spawned)
			continue;

		MSG_BeginWriting (svc_print);
		MSG_WriteByte (level);
		MSG_WriteString (string);
		SV_AddMessage (cl, true);
	}
}

static messagelist_t * SV_DeleteMessage (client_t *cl, messagelist_t *message, messagelist_t *last)
{
	//only free if it was malloced
	if (message->cursize > MSG_MAX_SIZE_BEFORE_MALLOC)
		free (message->data);

	last->next = message->next;
	
	//end of the list
	if (message == cl->msgListEnd)
		cl->msgListEnd = last;

	// mark slot free for circular reuse
	message->data = NULL;
	message->next = NULL;
	message->cursize = 0;

	return last;
}

void SV_ClearMessageList (client_t *client)
{
	messagelist_t *message, *last;

	if (!client->msgListStart)
	{
		client->msg_ring_cursor = 1;
		return;
	}

	message = client->msgListStart;

	for (;;)
	{
		last = message;
		message = message->next;

		if (!message)
			break;

		message = SV_DeleteMessage (client, message, last);
	}
	client->msg_ring_cursor = 1;
}

static void SV_AddMessageSingle (client_t *cl, qboolean reliable)
{
	int				index;
	messagelist_t	*next;
	byte			*data; // MH: added
#if KINGPIN
	qboolean		pad_modelskin = false;
	int				orig_msgsize = 0;
#endif

	if (cl->state <= cs_zombie)
	{
		Com_Printf ("WARNING: SV_AddMessage to zombie/free client %d.\n", LOG_SERVER|LOG_WARNING, (int)(cl - svs.clients));
		return;
	}

	//an overflown client
	if (!cl->messageListData || ((cl->notes & NOTE_OVERFLOWED) && !(cl->notes & NOTE_OVERFLOW_DONE)))
		return;

	//doesn't want unreliables (irc bots/etc)
	if (cl->nodata && !reliable)
		return;

	// MH: check layout messages aren't bigger than the client can handle, and drop duplicates
	data = MSG_GetData();
	if (data[0] == svc_layout)
	{
		const sv_codec_t *codec = SV_Codec_ForClient (cl);
		int max_layout = codec->clamp_layout ? codec->clamp_layout (cl, cl->netchan.message.buffsize) : 1024;
		if (MSG_GetLength() > max_layout + 1)
		{
			if (sv_gamedebug->intvalue)
			{
				Com_Printf ("GAME WARNING: Sending a too big (%d bytes) svc_layout message to %s.\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, MSG_GetLength(), cl->name);
				if (sv_gamedebug->intvalue >= 2)
					Sys_DebugBreak ();
			}
			// truncate it to avoid wasting bandwidth
			data[max_layout] = 0;
			MSG_GetRawMsg()->cursize = max_layout + 1;
		}

		if (!strcmp((char *)data + 1, cl->layout) && (!reliable || !cl->layout_unreliable))
			return;
		strncpy(cl->layout, (char *)data + 1, sizeof(cl->layout) - 1);
		cl->layout[sizeof(cl->layout) - 1] = 0;
		if (reliable)
			cl->layout_unreliable = 0;
	}

	//get next free message slot via circular cursor (slot 0 is sentinel msgListStart)
	{
		int start_idx = cl->msg_ring_cursor;
		int idx, tries;

		if (start_idx < 1 || start_idx >= MAX_MESSAGES_PER_LIST)
			start_idx = 1;

		index = -1;
		idx = start_idx;
		for (tries = 0; tries < MAX_MESSAGES_PER_LIST - 1; tries++)
		{
			if (!cl->messageListData[idx].data)
			{
				index = idx;
				cl->msg_ring_cursor = (idx + 1 < MAX_MESSAGES_PER_LIST) ? (idx + 1) : 1;
				break;
			}
			if (++idx >= MAX_MESSAGES_PER_LIST)
				idx = 1;
		}
	}

	//have they overflown?
	if (index < 0)
	{
		Com_Printf ("WARNING: Message list overflow (%d pending) for %s.\n", LOG_SERVER|LOG_WARNING, MAX_MESSAGES_PER_LIST - 1, cl->name);

		//clear the buffer for overflow print and malloc cleanup
		SV_ClearMessageList (cl);

		//drop them
		cl->notes |= NOTE_OVERFLOWED;
		return;
	}

	//set up links
	next = &cl->messageListData[index];
	cl->msgListEnd->next = next;

	cl->msgListEnd = next;
	next->next = NULL;

	SV_MSGListIntegrityCheck (cl);

#if KINGPIN
/*
	MH: CS_MODELSKINS configstring updates have an extra byte that the client will only read after
	spawning. Before then it will be mistaken for the start of a svc_muzzleflash3 message. So pad
	the message with 3 more bytes to satisfy that, and make those 3 bytes valid on their own in
	case the extra byte is read.
	Append before MSG_EndWrite so allocation/localbuff sizing includes the 3 padding bytes.
*/
	if (cl->state != cs_spawned && data[0] == svc_configstring && MSG_GetLength() >= 4)
	{
		uint16 cs;
		int cs_modelskins = sv.kpx_active ? sv.kpx_caps.cs_modelskins : CS_MODELSKINS;
		int max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;
		memcpy(&cs, data + 1, sizeof(cs));
		if (cs > cs_modelskins && cs < cs_modelskins + max_models && data[MSG_GetLength() - 1] == 3)
		{
			sizebuf_t *raw = MSG_GetRawMsg();
			if (raw->cursize + 3 <= raw->maxsize)
			{
				orig_msgsize = raw->cursize;
				MSG_WriteByte(svc_stufftext);
				MSG_WriteByte(0);
				MSG_WriteByte(svc_nop);
				pad_modelskin = true;
			}
		}
	}
#endif

	//write message to this buffer
	MSG_EndWrite (next);

#if KINGPIN
	if (pad_modelskin)
		MSG_GetRawMsg()->cursize = orig_msgsize;
#endif

	SV_MSGListIntegrityCheck (cl);

	//check its sane, should never happen...
	if (next->cursize >= cl->netchan.message.buffsize)
	{
		//uh oh...
		Com_Printf ("ALERT: SV_AddMessageSingle: Message size %d to %s is larger than MAX_USABLEMSG (%d)!!\n", LOG_SERVER|LOG_WARNING, next->cursize, cl->name, cl->netchan.message.buffsize);

		//clear the buffer for overflow print and malloc cleanup
		SV_ClearMessageList (cl);

		//drop them
		cl->notes |= NOTE_OVERFLOWED;
		return;
	}

	//set reliable flag
	next->reliable = reliable;

	// MH: drop any other pending layout messages
	if (next->data[0] == svc_layout)
	{
		messagelist_t	*message, *last;
		message = cl->msgListStart;
		for (;;)
		{
			last = message;
			message = message->next;

			if (message == next)
				break;

			if (message->data[0] == svc_layout)
			{
				if (message->reliable)
					next->reliable = message->reliable;
				message = SV_DeleteMessage (cl, message, last);

				SV_MSGListIntegrityCheck (cl);
			}
		}
	}
	// Step 7 codec temp-entity translation (e.g. TE_SPLASH SPLASH_ARMOR 8 -> SPLASH_SPARKS 1 for legacy)
	// plus MH antilag shift strictly on TE_BLOOD (supporting both P32 int16 and P33 int32 coords)
	else if (next->data[0] == svc_temp_entity)
	{
		const sv_codec_t *codec = SV_Codec_ForClient (cl);
		if (codec->translate_temp_entity)
			codec->translate_temp_entity (cl, next->data, next->cursize);

		if (next->data[1] == TE_BLOOD
			&& sv.antilag_lastclient && !VectorCompare(sv.antilag_lastdelta, vec3_origin)
			&& !((svs.game_features & GMF_CLIENTNUM) && cl->edict && cl->edict->client && cl->edict->client->clientNum == sv.antilag_lastclient - 1 && sv_antilagspec->intvalue))
		{
			if (cl->protocol == PROTOCOL_KPX)
			{
				if (next->cursize >= 14)
				{
					int32 pos[3];
					memcpy(pos, next->data + 2, sizeof(pos));
					pos[0] += (int32)(sv.antilag_lastdelta[0] * 8.0f);
					pos[1] += (int32)(sv.antilag_lastdelta[1] * 8.0f);
					pos[2] += (int32)(sv.antilag_lastdelta[2] * 8.0f);
					memcpy(next->data + 2, pos, sizeof(pos));
				}
			}
			else if (next->cursize >= 8)
			{
				int16 pos[3];
				memcpy(pos, next->data + 2, sizeof(pos));
				pos[0] = (int16)(pos[0] + (int)(sv.antilag_lastdelta[0] * 8.0f));
				pos[1] = (int16)(pos[1] + (int)(sv.antilag_lastdelta[1] * 8.0f));
				pos[2] = (int16)(pos[2] + (int)(sv.antilag_lastdelta[2] * 8.0f));
				memcpy(next->data + 2, pos, sizeof(pos));
			}
		}
	}
}

/*
=================
Overflow Checking
=================
Note that we can't check for overflows in SV_AddMessage* functions as if the client
overflows, we will want to print '%s overflowed / %s disconnected' or such, which in
turn will call SV_AddMessage* again and possibly cause either infinite looping or loss
of whatever data was in the message buffer from the original call (eg, multicasting)
*/
static void SV_CheckForOverflowSingle (client_t *cl)
{
	if (!(cl->notes & NOTE_OVERFLOWED) || (cl->notes & NOTE_OVERFLOW_DONE))
		return;

	cl->notes |= NOTE_OVERFLOW_DONE;

	//drop message
	if (cl->name[0])
	{
		if (cl->state == cs_spawned)
		{
			SV_BroadcastPrintf (PRINT_HIGH, "%s overflowed\n", cl->name);
		}
		else
		{
			//let them know what happened
			SV_ClientPrintf (cl, PRINT_HIGH, "%s overflowed\n", cl->name);
			Com_Printf ("%s overflowed while connecting!\n", LOG_SERVER|LOG_WARNING, cl->name);
		}
	}

	Com_Printf ("Dropping %s, overflowed.\n", LOG_SERVER, cl->name);
	SV_DropClient (cl, true);
}

static void SV_CheckForOverflow ()
{
	int				i;
	client_t		*cl;

	for (i=0,cl=svs.clients ; i<maxclients->intvalue ; i++,cl++)
	{
		if (cl->state <= cs_zombie)
			continue;

		if (!(cl->notes & NOTE_OVERFLOWED) || (cl->notes & NOTE_OVERFLOW_DONE))
			continue;

		SV_CheckForOverflowSingle (cl);
	}
}

void SV_AddMessage (client_t *cl, qboolean reliable)
{
	SV_AddMessageSingle (cl, reliable);
	MSG_FreeData ();
	//SV_CheckForOverflowSingle (cl);
}

/*void SV_AddMessageAll (qboolean reliable)
{
	int				i;
	client_t		*cl;

	for (i=0,cl=svs.clients ; i<maxclients->intvalue ; i++,cl++)
	{
		if (cl->state <= cs_zombie)
			continue;

		SV_AddMessageSingle (cl, reliable);
	}
	MSG_FreeData();
	SV_CheckForOverflow ();
}*/

/*
=================
SV_BroadcastCommand

Sends text to all active clients
=================
*/
void SV_BroadcastCommand (const char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];

	if (!sv.state)
		return;
	
	va_start (argptr,fmt);
	vsnprintf (string, sizeof(string)-1, fmt, argptr);
	va_end (argptr);

	string[sizeof(string)-1] = 0;

	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString (string);
	SV_Multicast (NULL, MULTICAST_ALL_R);
}


/*
=================
SV_Multicast

Sends the contents of sv.multicast to a subset of the clients,
then clears sv.multicast.

MULTICAST_ALL	same as broadcast (origin can be NULL)
MULTICAST_PVS	send to clients potentially visible from org
MULTICAST_PHS	send to clients potentially hearable from org
=================
*/
void EXPORT SV_Multicast (vec3_t /*@null@*/ origin, multicast_t to)
{
	client_t		*client;
	byte			*mask;
	int				leafnum, src_cluster, cluster;
	int				j;
	qboolean		reliable;
	int				area1, area2;
	byte			msgtype;
	qboolean		is_kpx_patch;
	char			kpx_patch_copy[256];
	client_t		*fallback_clients[MAX_CLIENTS];
	int				num_fallback_clients = 0;

	reliable = false;

	if (to != MULTICAST_ALL_R && to != MULTICAST_ALL)
	{
		if (!origin)
		{
			Com_Printf ("GAME ERROR: SV_Multicast called with NULL origin but not with MULTICAST_ALL, ignored.\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG);
			if (sv_gamedebug->intvalue >= 2)
				Sys_DebugBreak ();
			return;
		}
		leafnum = CM_PointLeafnum (origin);
		src_cluster = CM_LeafCluster (leafnum);
		area1 = CM_LeafArea (leafnum);
	}
	else
	{
		leafnum = 0;	// just to avoid compiler warnings
		src_cluster = -1;
		area1 = 0;
	}

	//r1: check we have data in the multicast buffer
	if (!MSG_GetLength())
	{
		if (sv_gamedebug->intvalue)
		{
			Com_Printf ("GAME WARNING: SV_Multicast called with no data in multicast buffer, ignored.\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG);
			if (sv_gamedebug->intvalue >= 2)
				Sys_DebugBreak ();
		}
		return;
	}

	// if doing a serverrecord, store everything
	if (svs.demofile)
		SZ_Write (&svs.demo_multicast, MSG_GetData(), MSG_GetLength());
	
	switch (to)
	{
	case MULTICAST_ALL_R:
		reliable = true;	// intentional fallthrough
	case MULTICAST_ALL:
		mask = NULL;
		break;

	case MULTICAST_PHS_R:
		reliable = true;	// intentional fallthrough
	case MULTICAST_PHS:
		mask = CM_ClusterPHS (src_cluster);
		break;

	case MULTICAST_PVS_R:
		reliable = true;	// intentional fallthrough
	case MULTICAST_PVS:
		mask = CM_ClusterPVS (src_cluster);
		break;

	default:
		mask = NULL;
		Com_Printf ("GAME ERROR: SV_Multicast called with bad multicast_t to, ignored.\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG);
		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();
		return;
	}

	msgtype = MSG_GetType ();
	is_kpx_patch = SV_IsKPXPatchMsg (MSG_GetData (), MSG_GetLength ());
	kpx_patch_copy[0] = 0;
	if (is_kpx_patch)
	{
		int plen = MSG_GetLength () - 1;
		if (plen > 0)
		{
			if (plen >= (int)sizeof(kpx_patch_copy))
				plen = (int)sizeof(kpx_patch_copy) - 1;
			memcpy (kpx_patch_copy, MSG_GetData () + 1, (size_t)plen);
			kpx_patch_copy[plen] = 0;
		}
	}

	// send the data to all relevent clients
	for (j = 0, client = svs.clients; j < maxclients->intvalue; j++, client++)
	{
		if (client->state <= cs_zombie)
			continue;
		
		if (
				client->state != cs_spawned &&
				(
					!reliable ||
					(
					//r1: don't send these types to connecting clients, they are pointless even if reliable.
						msgtype == svc_muzzleflash ||
						msgtype == svc_muzzleflash2 ||
						msgtype == svc_muzzleflash3 ||
						msgtype == svc_temp_entity ||
						msgtype == svc_print ||
						msgtype == svc_sound ||
						msgtype == svc_centerprint
					)
				)
			)
			continue;

		// MH: don't send image configstring updates while downloadables are in their place
		if (client->state != cs_spawned && msgtype == svc_configstring)
		{
			byte *data = MSG_GetData();
			uint16 cs;
			int cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
			int max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
			memcpy(&cs, data + 1, sizeof(cs));
			if (cs > cs_images && cs < cs_images + max_images)
				continue;
		}

		// MH: don't send temp entities when entities are disabled by the game DLL
		if ((svs.game_features & GMF_CLIENTNOENTS) && client->edict->client->noents)
		{
			if (msgtype == svc_muzzleflash ||
				msgtype == svc_muzzleflash2 ||
				msgtype == svc_muzzleflash3 ||
				msgtype == svc_temp_entity)
				continue;
		}

		if (mask)
		{
			SV_GetClientVis (client, &cluster, &area2);
			if (!CM_AreasConnected (area1, area2))
				continue;
			if (cluster < 0 || !(mask[cluster>>3] & (1<<(cluster&7))))
				continue;
		}

		if (is_kpx_patch)
		{
			const sv_codec_t *codec = SV_Codec_ForClient (client);
			if (!codec->accepts_kpx_patch)
			{
				if (kpx_patch_copy[0] && codec->handle_filtered_kpx_patch && num_fallback_clients < MAX_CLIENTS)
					fallback_clients[num_fallback_clients++] = client;
				continue;
			}
		}

		// MH: delay muzzleflashes until visibility checking for sv_antiwallhack
		if (msgtype == svc_muzzleflash && sv_antiwallhack->intvalue > 0)
		{
			byte *data = MSG_GetData();
			uint16 e;
			memcpy(&e, data + 1, sizeof(e));
			if (e < ge->num_edicts && client->entity_state && (int)e < client->entity_state_count)
			{
				if (!client->entity_state[e].muzzleflash && !client->entity_state[e].event)
					SV_MarkDirtyEntityState (client, e);
				client->entity_state[e].muzzleflash = data[3] + 1;
			}
			continue;
		}

		SV_AddMessageSingle (client, reliable);
	}

	MSG_FreeData();

	/* Run legacy Step 7 fallbacks (e.g. stealth-door sound / autobal notice) AFTER MSG_FreeData() */
	for (j = 0; j < num_fallback_clients; j++)
	{
		const sv_codec_t *codec = SV_Codec_ForClient (fallback_clients[j]);
		if (codec->handle_filtered_kpx_patch)
			codec->handle_filtered_kpx_patch (fallback_clients[j], kpx_patch_copy);
	}
	//SV_CheckForOverflow();
}

#if KINGPIN
typedef struct {
	const char	*cvar;
	const char	*stock_default;
} kpx_sync_opt_t;

static const kpx_sync_opt_t kpx_sync_opts[] = {
	{ "sv_no_weapon_rng",       "0"  },
	{ "sv_melee_balance",       "0"  },
	{ "sv_killer_armor",        "0"  },
	{ "sv_killer_health",       "0"  },
	{ "sv_respawn_time",        "1"  },
	{ "sv_item_timers",         "0"  },
	{ "sv_respawn_armor",       "-1" },
	{ "sv_respawn_health",      "-1" },
	{ "sv_respawn_mods",        "-1" },
	{ "sv_respawn_weapons",     "-1" },
	{ "sv_respawn_ammo",        "-1" },
	{ "sv_respawn_powerups",    "-1" },
	{ "sv_activate_range",      "0"  },
	{ "sv_melee_cone",          "0"  },
	{ "sv_flame_hit",           "0"  },
	{ "sv_magmod_drop_invuln",  "0"  },
	{ "sv_persist_pistol_mods", "0"  },
	{ "sv_allow_dm_entities",   "0"  },
	{ "sv_dm_cutscenes",        "0"  },
	{ "sv_fall_impact",         "0"  },
	{ "bm_cash_transfer",       "0"  },
	{ "bm_team_grenades",       "0"  },
	{ "bm_cash_particles",      "0"  },
	{ "bm_bag_return_near",     "0"  },
	{ "bm_bag_return_auto",     "0"  },
	{ "bm_team_softcoll",       "0"  },
	{ "sv_easy_ladders",        "1"  },
	{ "sv_stealth_doors",       "0"  },
	{ "sv_pull_doors",          "0"  },
	{ "sv_team_outline",        "0"  },
	{ "sv_auto_balance",        "0"  },
	{ "crash_quick_nade",       "0"  },
	{ "crash_fast_equip",       "0"  },
	{ "crash_nade_sync",        "0"  },
	{ "crash_sniper_hs",        "0"  },
	{ "crash_fix_corpses",      "0"  },
	{ "crash_bomb_retract",     "0"  },
	{ "crash_team_outline",     "0"  },
	{ "crash_kick",             "0"  },
	{ "sv_kpx_vr_cmds",         "0"  },
	{ "sv_xmas",                "0"  },
	/* Live vote-menu & bot state cvars (NULL stock_default = only emit when registered on server) */
	{ "timelimit",              NULL },
	{ "map_timelimit",          NULL },
	{ "cashlimit",              NULL },
	{ "fraglimit",              NULL },
	{ "sv_gravity",             NULL },
	{ "sv_reload_cancel",       NULL },
	{ "g_weapon_cancel",        NULL },
	{ "crash_easy_bomb",        NULL },
	{ "crash_extra_models",     NULL },
	{ "crash_pointblank_2x",    NULL },
	{ "crash_melee_50",         NULL },
	{ "crash_backstab",         NULL },
	{ "crash_radar_teammates",  NULL },
	{ "crash_weap_order",       NULL },
	{ "crash_round_hold",       NULL },
	{ "jb_crash_bot_vip",       NULL },
	{ "jb_crash_bot_bomb",      NULL },
	{ "dm_ragdoll_corpses",     NULL },
	{ "dm_gore",                NULL },
	{ "dm_realmode",            NULL },
	{ "dm_props",               NULL },
	{ "dm_lightramp",           NULL },
	{ "dm_cast_bum",            NULL },
	{ "dm_jumppad_lock",        NULL },
	{ "dm_modern_entities",     NULL },
	{ "dm_cast",                NULL },
	{ "bm_cash_models",         NULL },
	{ "sv_antilag",             NULL },
	{ "sv_dm_spawn_fix",        NULL },
	{ "g_props_model",          NULL },
	{ "g_entity_scale",         NULL },
	{ "g_unrestricted_keys",    NULL },
	{ "g_rat_no_damage",        NULL },
	{ "antilag",                NULL },
	{ "props",                  NULL },
	{ "bonus",                  NULL },
	{ "no_zoom",                NULL },
	{ "anti_spawncamp",         NULL },
	{ "jb_skill",               NULL },
	{ "jb_chat",                NULL },
	{ "jb_min_players",         NULL },
	{ "jb_bot_mode",            NULL }
};

#define KPX_SYNC_OPT_COUNT ((int)(sizeof(kpx_sync_opts) / sizeof(kpx_sync_opts[0])))

int SV_KPXSyncOptCount (void)
{
	return KPX_SYNC_OPT_COUNT;
}

const char *SV_KPXSyncOptName (int index)
{
	if (index < 0 || index >= KPX_SYNC_OPT_COUNT)
		return NULL;
	return kpx_sync_opts[index].cvar;
}

static void SV_ItemTimers_NoteDllNative (void);

qboolean SV_IsKPXPatchMsg (const byte *data, int len)
{
	if (!data || len < 4)
		return false;
	if (data[0] == svc_stufftext && data[1] == 0x7f && data[2] == 'p' && data[3] == ' ')
	{
		if (len >= 8 && data[4] == 'i' && data[5] == 't' && data[6] == 'm'
			&& (data[7] == ' ' || (len >= 9 && data[7] == 'c'
				&& (data[8] == ' ' || data[8] == '\n' || data[8] == 0))))
		{
			SV_ItemTimers_NoteDllNative ();
		}
		return true;
	}
	return false;
}

qboolean SV_ClientAcceptsKPXPatch (const client_t *cl)
{
	if (!cl)
		return false;
	return SV_Codec_ForClient (cl)->accepts_kpx_patch;
}

static void SV_GetKPXOptionValue (const kpx_sync_opt_t *opt, cvar_t *v, char *out, int out_size)
{
	const char	*src;
	int			n = 0;

	if (!out || out_size <= 0)
		return;
	out[0] = 0;
	if (v && v->string && v->string[0])
		src = v->string;
	else if (opt->stock_default)
		src = opt->stock_default;
	else
		return;
	while (*src && n < out_size - 1)
	{
		unsigned char c = (unsigned char)*src++;
		if (c == ';' || c == '\n' || c == '\r' || c == ' ' || c == '\t' || c == '"')
			continue;
		out[n++] = (char)c;
	}
	out[n] = 0;
}

static void SV_SendKPXOptsLine (client_t *cl, const char *line)
{
	if (!cl || !line || !line[0])
		return;
	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString (line);
	SV_AddMessage (cl, true);
}

void SV_SendKPXOptionsToClient (client_t *cl)
{
	int		i, len;
	char	line[280];

	if (!cl || !cl->has_kpxopts)
		return;

	strcpy (line, "\x7fp opts ");
	len = (int)strlen (line);

	for (i = 0; i < KPX_SYNC_OPT_COUNT; i++)
	{
		cvar_t	*v = Cvar_FindVar (kpx_sync_opts[i].cvar);
		char	val[32], pair[96];
		int		plen;

		SV_GetKPXOptionValue (&kpx_sync_opts[i], v, val, sizeof(val));
		if (!val[0])
			continue;
		Com_sprintf (pair, sizeof(pair), "%s=%s;", kpx_sync_opts[i].cvar, val);
		plen = (int)strlen (pair);
		if (len + plen + 2 >= (int)sizeof(line))
		{
			line[len++] = '\n';
			line[len] = 0;
			SV_SendKPXOptsLine (cl, line);
			strcpy (line, "\x7fp opts ");
			len = (int)strlen (line);
		}
		memcpy (line + len, pair, (size_t)plen + 1);
		len += plen;
	}
	if (len > 8)
	{
		line[len++] = '\n';
		line[len] = 0;
		SV_SendKPXOptsLine (cl, line);
	}
	SV_SendKPXOptsLine (cl, "\x7fp optsend\n");
}

void SV_CheckKPXOptionsSync (void)
{
	static char		s_last_vals[KPX_SYNC_OPT_COUNT][32];
	static cvar_t	*s_opt_cvars[KPX_SYNC_OPT_COUNT];
	static int		s_last_spawncount = -1;
	int				i, j, len;
	char			line[280];
	qboolean		any_changed = false;
	qboolean		have_kpx_client = false;

	if (sv.state != ss_game)
		return;

	if (s_last_spawncount != svs.spawncount)
	{
		s_last_spawncount = svs.spawncount;
		for (i = 0; i < KPX_SYNC_OPT_COUNT; i++)
		{
			s_opt_cvars[i] = Cvar_FindVar (kpx_sync_opts[i].cvar);
			SV_GetKPXOptionValue (&kpx_sync_opts[i], s_opt_cvars[i], s_last_vals[i], sizeof(s_last_vals[i]));
		}
		return;
	}

	for (j = 0; j < maxclients->intvalue; j++)
	{
		if (svs.clients[j].state == cs_spawned && svs.clients[j].has_kpxopts)
		{
			have_kpx_client = true;
			break;
		}
	}

	strcpy (line, "\x7fp opts ");
	len = (int)strlen (line);

	for (i = 0; i < KPX_SYNC_OPT_COUNT; i++)
	{
		char	val[32], pair[96];
		int		plen;

		if (!s_opt_cvars[i])
			s_opt_cvars[i] = Cvar_FindVar (kpx_sync_opts[i].cvar);
		SV_GetKPXOptionValue (&kpx_sync_opts[i], s_opt_cvars[i], val, sizeof(val));
		if (strcmp (val, s_last_vals[i]) == 0)
			continue;

		strcpy (s_last_vals[i], val);
		if (!val[0])
			continue;
		any_changed = true;
		if (!have_kpx_client)
			continue;

		Com_sprintf (pair, sizeof(pair), "%s=%s;", kpx_sync_opts[i].cvar, val);
		plen = (int)strlen (pair);
		if (len + plen + 2 >= (int)sizeof(line))
		{
			line[len++] = '\n';
			line[len] = 0;
			for (j = 0; j < maxclients->intvalue; j++)
			{
				if (svs.clients[j].state == cs_spawned && svs.clients[j].has_kpxopts)
					SV_SendKPXOptsLine (&svs.clients[j], line);
			}
			strcpy (line, "\x7fp opts ");
			len = (int)strlen (line);
		}
		memcpy (line + len, pair, (size_t)plen + 1);
		len += plen;
	}

	if (any_changed && have_kpx_client)
	{
		if (len > 8)
		{
			line[len++] = '\n';
			line[len] = 0;
			for (j = 0; j < maxclients->intvalue; j++)
			{
				if (svs.clients[j].state == cs_spawned && svs.clients[j].has_kpxopts)
					SV_SendKPXOptsLine (&svs.clients[j], line);
			}
		}
		for (j = 0; j < maxclients->intvalue; j++)
		{
			if (svs.clients[j].state == cs_spawned && svs.clients[j].has_kpxopts)
				SV_SendKPXOptsLine (&svs.clients[j], "\x7fp optsend\n");
		}
	}
}

/*
=================
SV_ItemTimers_*

Dynamic-capacity server-side pickup respawn cooldown tracking for 3rd-party / JoyBots
game DLLs (sized to active max_edicts and purged completely on SV_EnterIdle).
=================
*/
typedef struct {
	short	modelindex;
	byte	state;		/* 0=untracked, 1=visible pickup, 2=active cooldown */
	byte	cat;		/* 0=armor, 1=health, 2=mods, 3=weapons, 4=ammo, 5=powerups */
	int		dur_ms;
	int		end_time_ms;
	vec3_t	origin;
	char	icon[32];
} sv_item_track_t;

static sv_item_track_t	*s_itimer_slots = NULL;
static int				s_itimer_cap = 0;
static int				s_itimer_hi = 0;
static int				s_itimer_spawncount = -1;
static qboolean			s_itimer_dll_native = false;
static qboolean			s_itimer_prev_on = false;

static qboolean SV_ItemTimers_EnsureCap (int need)
{
	sv_item_track_t *grown;
	int newcap;

	if (need <= s_itimer_cap && s_itimer_slots)
		return true;
	newcap = (need < 512) ? 512 : ((need + 255) & ~255);
	grown = (sv_item_track_t *)realloc (s_itimer_slots, (size_t)newcap * sizeof(sv_item_track_t));
	if (!grown)
		return false;
	memset (grown + s_itimer_cap, 0, (size_t)(newcap - s_itimer_cap) * sizeof(sv_item_track_t));
	s_itimer_slots = grown;
	s_itimer_cap = newcap;
	return true;
}

void SV_ItemTimers_Purge (void)
{
	free (s_itimer_slots);
	s_itimer_slots = NULL;
	s_itimer_cap = 0;
	s_itimer_hi = 0;
}

static void SV_ItemTimers_NoteDllNative (void)
{
	if (!s_itimer_dll_native)
	{
		s_itimer_dll_native = true;
		SV_ItemTimers_Purge ();
	}
}

static qboolean SV_HasPrefixCI (const char *s, const char *prefix)
{
	if (!s || !prefix)
		return false;
	while (*prefix)
	{
		unsigned char a = (unsigned char)*s++;
		unsigned char b = (unsigned char)*prefix++;
		if (a == '\\')
			a = '/';
		if (a >= 'A' && a <= 'Z')
			a = (unsigned char)(a - 'A' + 'a');
		if (a != b)
			return false;
	}
	return true;
}

static qboolean SV_ContainsCI (const char *s, const char *needle)
{
	size_t	nlen;

	if (!s || !needle || !needle[0])
		return false;
	nlen = strlen (needle);
	for (; *s; s++)
	{
		size_t	i;
		for (i = 0; i < nlen; i++)
		{
			unsigned char a = (unsigned char)s[i];
			unsigned char b = (unsigned char)needle[i];
			if (!a)
				return false;
			if (a == '\\') a = '/';
			if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
			if (a != b)
				break;
		}
		if (i == nlen)
			return true;
	}
	return false;
}

static qboolean SV_ClassifyPickupModel (const char *model, int *out_cat, int *out_delay_ms, const char **out_icon)
{
	if (!model || !model[0])
		return false;
	while (*model == '/' || *model == '\\')
		model++;

	/* 0: Armor (45s stock) */
	if (SV_HasPrefixCI (model, "models/pu_icon/armor"))
	{
		*out_cat = 0;
		*out_delay_ms = 45000;
		if (out_icon)
		{
			if (SV_HasPrefixCI (model, "models/pu_icon/armor_head"))
				*out_icon = SV_ContainsCI (model, "_hd") ? "h_helmet_hvy" : "h_helmet_lt";
			else if (SV_HasPrefixCI (model, "models/pu_icon/armor_lo"))
				*out_icon = SV_ContainsCI (model, "_hd") ? "h_pants_hvy" : "h_pants_lt";
			else
				*out_icon = SV_ContainsCI (model, "hd") ? "h_chest_hvy" : "h_chest_lt";
		}
		return true;
	}

	/* 1: Health */
	if (SV_HasPrefixCI (model, "models/pu_icon/health")
		|| SV_HasPrefixCI (model, "models/items/healing/"))
	{
		*out_cat = 1;
		*out_delay_ms = 30000;
		if (out_icon)
			*out_icon = SV_HasPrefixCI (model, "models/pu_icon/health_s") ? "h_smed" : "h_lmed";
		return true;
	}
	if (SV_HasPrefixCI (model, "models/items/mega_h/"))
	{
		*out_cat = 1;
		*out_delay_ms = 25000;
		if (out_icon)
			*out_icon = "h_lmed";
		return true;
	}

	/* 2: Weapon/Pistol Mods */
	if (SV_HasPrefixCI (model, "models/pu_icon/coolmod/")
		|| SV_HasPrefixCI (model, "models/pu_icon/modcool/")
		|| SV_HasPrefixCI (model, "models/pu_icon/ro_fire_mod/")
		|| SV_HasPrefixCI (model, "models/pu_icon/reload_mod/")
		|| SV_HasPrefixCI (model, "models/pu_icon/magmod/"))
	{
		*out_cat = 2;
		*out_delay_ms = 30000;
		if (out_icon)
		{
			if (SV_HasPrefixCI (model, "models/pu_icon/ro_fire_mod/"))
				*out_icon = "h_pistol_rof";
			else if (SV_HasPrefixCI (model, "models/pu_icon/reload_mod/"))
				*out_icon = "h_pistol_rl";
			else if (SV_HasPrefixCI (model, "models/pu_icon/magmod/"))
				*out_icon = "h_pistol_mag";
			else
				*out_icon = "h_heavymachinegun_cooling";
		}
		return true;
	}

	/* 3: Weapons */
	if (SV_HasPrefixCI (model, "models/weapons/g_")
		|| SV_HasPrefixCI (model, "models/weapons/e_")
		|| SV_HasPrefixCI (model, "models/weapons/silencer_mdx/")
		|| SV_HasPrefixCI (model, "models/weapons/blakjak/")
		|| SV_HasPrefixCI (model, "models/pu_icon/flame_shell/")
		|| SV_HasPrefixCI (model, "models/pu_icon/crowbar/")
		|| SV_HasPrefixCI (model, "models/pu_icon/silencer/"))
	{
		*out_cat = 3;
		*out_delay_ms = 30000;
		if (out_icon)
		{
			if (SV_ContainsCI (model, "rocket") || SV_ContainsCI (model, "bazooka"))
				*out_icon = "h_bazooka";
			else if (SV_ContainsCI (model, "tomgun") || SV_ContainsCI (model, "tommy"))
				*out_icon = "h_tgun";
			else if (SV_ContainsCI (model, "shotgun"))
				*out_icon = "h_shotgun";
			else if (SV_ContainsCI (model, "hmg"))
				*out_icon = "h_hmg";
			else if (SV_ContainsCI (model, "grenade_launcher") || SV_ContainsCI (model, "glauncher"))
				*out_icon = "h_grenade_l";
			else if (SV_ContainsCI (model, "flame"))
				*out_icon = "h_flamethrower";
			else if (SV_ContainsCI (model, "silencer"))
				*out_icon = "h_silencer";
			else if (SV_ContainsCI (model, "pistol"))
				*out_icon = "h_pistol";
			else if (SV_ContainsCI (model, "crowbar") || SV_ContainsCI (model, "blakjak"))
				*out_icon = "h_cbar";
			else if (SV_ContainsCI (model, "sniper"))
				*out_icon = "h_sniper";
			else
				*out_icon = "h_tgun";
		}
		return true;
	}

	/* 4: Ammo */
	if (SV_HasPrefixCI (model, "models/pu_icon/grenade/")
		|| SV_HasPrefixCI (model, "models/pu_icon/shotgun_shell/")
		|| SV_HasPrefixCI (model, "models/pu_icon/pclip/")
		|| SV_HasPrefixCI (model, "models/pu_icon/rocket/")
		|| SV_HasPrefixCI (model, "models/pu_icon/hmgclip/")
		|| SV_HasPrefixCI (model, "models/pu_icon/tgclip/")
		|| SV_HasPrefixCI (model, "models/pu_icon/flametank/"))
	{
		*out_cat = 4;
		*out_delay_ms = 30000;
		if (out_icon)
		{
			if (SV_HasPrefixCI (model, "models/pu_icon/rocket/"))
				*out_icon = "h_missle";
			else if (SV_HasPrefixCI (model, "models/pu_icon/shotgun_shell/"))
				*out_icon = "h_shots";
			else if (SV_HasPrefixCI (model, "models/pu_icon/pclip/"))
				*out_icon = "h_bullet";
			else if (SV_HasPrefixCI (model, "models/pu_icon/hmgclip/"))
				*out_icon = "h_hmg_clip";
			else if (SV_HasPrefixCI (model, "models/pu_icon/tgclip/"))
				*out_icon = "h_tclip";
			else if (SV_HasPrefixCI (model, "models/pu_icon/flametank/"))
				*out_icon = "h_ftank";
			else
				*out_icon = "h_grenade";
		}
		return true;
	}

	/* 5: Powerups */
	if (SV_HasPrefixCI (model, "models/pu_icon/adrenaline/")
		|| SV_HasPrefixCI (model, "models/pu_icon/head/"))
	{
		*out_cat = 5;
		*out_delay_ms = 60000;
		if (out_icon)
			*out_icon = "h_adrenaline";
		return true;
	}
	if (SV_HasPrefixCI (model, "models/pu_icon/backpack/"))
	{
		*out_cat = 5;
		*out_delay_ms = 180000;
		if (out_icon)
			*out_icon = "h_backpack";
		return true;
	}
	if (SV_HasPrefixCI (model, "models/pu_icon/f_light/")
		|| SV_HasPrefixCI (model, "models/items/misc/jetpack/"))
	{
		*out_cat = 5;
		*out_delay_ms = 30000;
		if (out_icon)
			*out_icon = SV_HasPrefixCI (model, "models/items/misc/jetpack/") ? "h_jetpack" : "h_flashl";
		return true;
	}

	return false;
}

static void SV_ItemTimers_SendAll (const char *line)
{
	int	j, max_cl;

	if (!svs.clients || !maxclients || !line || !line[0])
		return;
	max_cl = maxclients->intvalue;
	for (j = 0; j < max_cl; j++)
	{
		if (svs.clients[j].state == cs_spawned && SV_ClientAcceptsKPXPatch (&svs.clients[j]))
			SV_SendKPXOptsLine (&svs.clients[j], line);
	}
}

void SV_ItemTimers_Reset (void)
{
	if (s_itimer_slots && s_itimer_hi > 0 && s_itimer_hi < s_itimer_cap)
		memset (s_itimer_slots, 0, sizeof(s_itimer_slots[0]) * (size_t)(s_itimer_hi + 1));
	s_itimer_hi = 0;
	s_itimer_spawncount = svs.spawncount;
	s_itimer_dll_native = false;
	s_itimer_prev_on = false;
}

void SV_ItemTimers_SyncClient (client_t *cl)
{
	int		e, now_ms;
	char	cmd[128];

	if (!cl || !SV_ClientAcceptsKPXPatch (cl) || !s_itimer_slots)
		return;
	if (sv.state != ss_game || s_itimer_dll_native)
		return;
	if (Cvar_VariableValue ("deathmatch") == 0.0f || Cvar_VariableValue ("sv_item_timers") == 0.0f)
		return;

	now_ms = (int)sv.time;
	for (e = 1; e <= s_itimer_hi && e < s_itimer_cap; e++)
	{
		sv_item_track_t	*slot = &s_itimer_slots[e];
		int				rem_ms;

		if (slot->state != 2)
			continue;
		rem_ms = slot->end_time_ms - now_ms;
		if (rem_ms <= 50)
			continue;
		if (slot->icon[0])
			Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i %s\n",
				e, slot->origin[0], slot->origin[1], slot->origin[2], rem_ms, (int)slot->cat, slot->icon);
		else
			Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i\n",
				e, slot->origin[0], slot->origin[1], slot->origin[2], rem_ms, (int)slot->cat);
		SV_SendKPXOptsLine (cl, cmd);
	}
}

void SV_ItemTimers_RunFrame (void)
{
	int			e, max_cl, max_e, cs_models, max_models, now_ms, new_hi;
	qboolean	timers_on;
	char		cmd[128];

	if (sv.state != ss_game || !ge || !ge->edicts || !sv.configstrings || !maxclients)
		return;
	if (s_itimer_spawncount != svs.spawncount)
		SV_ItemTimers_Reset ();
	if (s_itimer_dll_native)
		return;
	if (Cvar_VariableValue ("deathmatch") == 0.0f)
		return;

	timers_on = (Cvar_VariableValue ("sv_item_timers") != 0.0f) ? true : false;
	if (timers_on != s_itimer_prev_on)
	{
		s_itimer_prev_on = timers_on;
		if (!timers_on)
		{
			SV_ItemTimers_SendAll ("\x7Fp itmc\n");
		}
		else if (svs.clients)
		{
			int j;
			max_cl = maxclients->intvalue;
			for (j = 0; j < max_cl; j++)
			{
				if (svs.clients[j].state == cs_spawned)
					SV_ItemTimers_SyncClient (&svs.clients[j]);
			}
		}
	}

	max_cl = maxclients->intvalue;
	if (max_cl < 0)
		max_cl = 0;
	max_e = ge->num_edicts;
	if (max_e <= max_cl + 1)
		return;

	if (!SV_ItemTimers_EnsureCap (max_e + 1))
		return;

	cs_models = sv.kpx_active ? (int)sv.kpx_caps.cs_models : CS_MODELS;
	max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;
	now_ms = (int)sv.time;
	new_hi = 0;

	/* Cancel any tracked slots that fell beyond current ge->num_edicts */
	for (e = max_e; e <= s_itimer_hi && e < s_itimer_cap; e++)
	{
		if (s_itimer_slots[e].state == 2 && timers_on)
		{
			Com_sprintf (cmd, sizeof(cmd), "\x7Fp itmc %i\n", e);
			SV_ItemTimers_SendAll (cmd);
		}
		s_itimer_slots[e].state = 0;
	}

	for (e = max_cl + 1; e < max_e; e++)
	{
		edict_t			*ent = EDICT_NUM (e);
		sv_item_track_t	*slot = &s_itimer_slots[e];
		int				m = ent->s.modelindex;
		int				cat, delay_ms;
		const char		*icon = NULL;

		if (ent->inuse && !(ent->svflags & SVF_NOCLIENT) && ent->solid == SOLID_TRIGGER
			&& m > 1 && m < max_models
			&& SV_ClassifyPickupModel (sv.configstrings[cs_models + m], &cat, &delay_ms, &icon))
		{
			if (slot->state == 2 && timers_on)
			{
				Com_sprintf (cmd, sizeof(cmd), "\x7Fp itmc %i\n", e);
				SV_ItemTimers_SendAll (cmd);
			}
			slot->state = 1;
			slot->modelindex = (short)m;
			slot->cat = (byte)cat;
			slot->dur_ms = delay_ms;
			if (icon && icon[0])
			{
				strncpy (slot->icon, icon, sizeof(slot->icon) - 1);
				slot->icon[sizeof(slot->icon) - 1] = 0;
			}
			else
				slot->icon[0] = 0;
			VectorCopy (ent->s.origin, slot->origin);
			new_hi = e;
			continue;
		}

		if (slot->state == 1)
		{
			if (ent->inuse && (ent->svflags & SVF_NOCLIENT) && ent->solid == SOLID_NOT
				&& m == slot->modelindex)
			{
				slot->state = 2;
				slot->end_time_ms = now_ms + slot->dur_ms;
				VectorCopy (ent->s.origin, slot->origin);
				if (timers_on)
				{
					if (slot->icon[0])
						Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i %s\n",
							e, slot->origin[0], slot->origin[1], slot->origin[2],
							slot->dur_ms, (int)slot->cat, slot->icon);
					else
						Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i\n",
							e, slot->origin[0], slot->origin[1], slot->origin[2],
							slot->dur_ms, (int)slot->cat);
					SV_ItemTimers_SendAll (cmd);
				}
				new_hi = e;
			}
			else
			{
				slot->state = 0;
			}
		}
		else if (slot->state == 2)
		{
			if (!ent->inuse || m != slot->modelindex || !(ent->svflags & SVF_NOCLIENT)
				|| (slot->end_time_ms - now_ms) <= 0)
			{
				if (timers_on)
				{
					Com_sprintf (cmd, sizeof(cmd), "\x7Fp itmc %i\n", e);
					SV_ItemTimers_SendAll (cmd);
				}
				slot->state = 0;
			}
			else
			{
				new_hi = e;
			}
		}
	}

	s_itimer_hi = new_hi;
}
#endif


/*  
==================
SV_StartSound

Each entity can have eight independant sound sources, like voice,
weapon, feet, etc.

If cahnnel & 8, the sound will be sent to everyone, not just
things in the PHS.

FIXME: if entity isn't in PHS, they must be forced to be sent or
have the origin explicitly sent.

Channel 0 is an auto-allocate channel, the others override anything
already running on that entity/channel pair.

An attenuation of 0 will play full volume everywhere in the level.
Larger attenuations will drop off.  (max 4 attenuation)

Timeofs can range from 0.0 to 0.1 to cause sounds to be started
later in the frame than they normally would.

If origin is NULL, the origin is determined from the entity origin
or the midpoint of the entity box for bmodels.
==================
*/  
void EXPORT SV_StartSound (vec3_t origin, edict_t *entity, int channel,
					int soundindex, float volume,
					float attenuation, float timeofs)
{       
	int			sendchan;
    int			flags, clientflags;
    int			j;
	int			ent;
	vec3_t		origin_v;
	qboolean	use_phs;
	client_t	*client;
//	sizebuf_t	*to;
	qboolean	force_pos= false;
	qboolean	calc_attn;

	if (volume < 0 || volume > 1.0f)
		Com_Error (ERR_DROP, "SV_StartSound: volume = %f", volume);

	if (attenuation < 0 || attenuation > 4)
		Com_Error (ERR_DROP, "SV_StartSound: attenuation = %f", attenuation);

//	if (channel < 0 || channel > 15)
//		Com_Error (ERR_FATAL, "SV_StartSound: channel = %i", channel);

	if (timeofs < 0 || timeofs > 0.255f)
		Com_Error (ERR_DROP, "SV_StartSound: timeofs = %f", timeofs);

#if KINGPIN
	{
		int max_sounds = sv.kpx_active ? (int)sv.kpx_caps.max_sounds : MAX_SOUNDS;
		if (soundindex < 0 || soundindex >= max_sounds)
		{
			if (sv_gamedebug->intvalue)
			{
				Com_Printf("GAME WARNING: Attempt to play sound with too high index %d.\n", LOG_WARNING | LOG_SERVER | LOG_GAMEDEBUG, soundindex);
				if (sv_gamedebug->intvalue >= 2)
					Sys_DebugBreak();
			}
			return;
		}
	}

	if ((channel & 7) == CHAN_VOICE && entity->voice_pitch != 0 && entity->voice_pitch != 1)
		timeofs = -entity->voice_pitch;
#endif

	ent = NUM_FOR_EDICT(entity);

	if (channel & CHAN_NO_PHS_ADD)	// no PHS flag
	{
		use_phs = false;
		channel &= 7;
	}
	else if (channel & CHAN_PVS) // MH: PVS only flag
		use_phs = 2;
	else
		use_phs = true;

	if (channel & CHAN_SERVER_ATTN_CALC)
	{
		calc_attn = true;
		channel &= ~CHAN_SERVER_ATTN_CALC;
	}
	else
		calc_attn = false;

	sendchan = (ent<<3) | (channel&7);

	flags = 0;

	if (volume != DEFAULT_SOUND_PACKET_VOLUME)
		flags |= SND_VOLUME;

	if (attenuation != DEFAULT_SOUND_PACKET_ATTENUATION)
		flags |= SND_ATTENUATION;

	if (attenuation == ATTN_NONE)
	{
		use_phs = false;
	}
	else
	{
		// the client doesn't know that bmodels have weird origins
		// the origin can also be explicitly set
		if ( (entity->svflags & SVF_NOCLIENT)
			|| (entity->solid == SOLID_BSP) 
			|| origin) {
			flags |= SND_POS;
			force_pos = true;
			}

		// use the entity origin unless it is a bmodel or explicitly specified
		if (!origin)
		{
			origin = origin_v;
			if (entity->solid == SOLID_BSP)
			{
				origin_v[0] = entity->s.origin[0]+0.5f*(entity->mins[0]+entity->maxs[0]);
				origin_v[1] = entity->s.origin[1]+0.5f*(entity->mins[1]+entity->maxs[1]);
				origin_v[2] = entity->s.origin[2]+0.5f*(entity->mins[2]+entity->maxs[2]);
			}
			else
			{
				FastVectorCopy (entity->s.origin, origin_v);
			}
		}
	}

	// always send the entity number for channel overrides
	flags |= SND_ENT;

	if (timeofs)
#if KINGPIN
		flags |= timeofs < 0 ? SND_PITCH : SND_OFFSET;
#else
		flags |= SND_OFFSET;
#endif

	{
		int src_area = 0, src_cluster = -1;
		const byte *src_phs = NULL;
		const byte *src_pvs = NULL;
#if KINGPIN
		int cs_sounds = sv.kpx_active ? sv.kpx_caps.cs_sounds : CS_SOUNDS;
		qboolean is_curse_sound = false;
		{
			const char *path = sv.configstrings[cs_sounds + soundindex];
			if (((!strncmp(path, "actors/male/", 12) || !strncmp(path, "actors/female/", 14)) && strchr(path + 14, '/'))
				|| !strncmp(path, "actors/player/male/profanity/", 29))
				is_curse_sound = true;
		}
#endif

		// hoist source leaf/cluster/PHS/PVS lookup outside the per-client loop
		if (use_phs)
		{
			int src_leaf = CM_PointLeafnum (origin);
			src_area = CM_LeafArea (src_leaf);
			src_cluster = CM_LeafCluster (src_leaf);
			if (src_cluster >= 0)
			{
				if (use_phs == 2)
					src_pvs = CM_ClusterPVS (src_cluster);
				else
				{
					src_phs = CM_ClusterPHS (src_cluster);
					if (!force_pos)
						src_pvs = CM_ClusterPVS (src_cluster);
				}
			}
		}

		for (j = 0, client = svs.clients; j < maxclients->intvalue; j++, client++)
		{
			//r1: do we really want to be sending sounds to clients who have no entity state?
			//if (client->state <= cs_zombie || (client->state != cs_spawned && !(channel & CHAN_RELIABLE)))
			if (client->state != cs_spawned)
				continue;

			// MH: use a copy so that changes don't affect other clients
			clientflags = flags;

			if (use_phs)
			{
				int cl_cluster, cl_area;
#if KINGPIN
				// MH: don't send PHS/PVS sounds when entities are disabled by the game DLL
				if ((svs.game_features & GMF_CLIENTNOENTS) && client->edict->client->noents)
					continue;
#endif
				if (src_cluster < 0)
					continue;

				SV_GetClientVis (client, &cl_cluster, &cl_area);
				if (!CM_AreasConnected (cl_area, src_area))
					continue;
				if (cl_cluster < 0)
					continue;

				// MH: send only to clients in PVS
				if (use_phs == 2)
				{
					if (src_pvs && !(src_pvs[cl_cluster >> 3] & (1 << (cl_cluster & 7))))
						continue;
				}
				else
				{
					if (src_phs && !(src_phs[cl_cluster >> 3] & (1 << (cl_cluster & 7))))
						continue;

					// MH: still check PHS with force_pos
					if (!force_pos)
					{
						if (src_pvs && !(src_pvs[cl_cluster >> 3] & (1 << (cl_cluster & 7))))
							clientflags |= SND_POS;
						else
							clientflags &= ~SND_POS;
					}
				}

				// MH: always send position if entity is hidden because client doesn't know where it is
				if (client->entity_state && ent >= 0 && ent < client->entity_state_count && client->entity_state[ent].hidden == 2)
					clientflags |= SND_POS;

				//server side attenuation calculations, used on doors/plats to avoid multicasting over entire map
				if (calc_attn)
				{
					float	distance;
					float	distance_multiplier;
					vec3_t	source_vec;

					distance_multiplier = attenuation * 0.001f;

					VectorSubtract (origin, client->edict->s.origin, source_vec);

					distance = VectorNormalize(source_vec);
					distance -= 80.0f;

					if (distance < 0)
						distance = 0;

					distance *= distance_multiplier;

					//inaudible, plus 0.5 for lag compensation
					if (distance > 1.5f)
					{
#ifndef NPROFILE
						svs.r1q2AttnBytes += 3;
						if (clientflags & SND_VOLUME)
							svs.r1q2AttnBytes++;
						if (clientflags & SND_ATTENUATION)
							svs.r1q2AttnBytes++;
						if (clientflags & SND_OFFSET)
							svs.r1q2AttnBytes++;
						if (clientflags & SND_ENT)
							svs.r1q2AttnBytes += 2;
						if (clientflags & SND_POS)
							svs.r1q2AttnBytes += 6;
#endif
						Com_DPrintf ("Dropping out of range sound %s to %s, distance = %g.\n", sv.configstrings[CS_SOUNDS+soundindex], client->name, distance);
						continue;
					}
				}
			}

#if KINGPIN
			// MH: drop curse sounds when parental lock is enabled
			if (client->nocurse && is_curse_sound)
				continue;
#endif
			{
				int prev_proto = MSG_GetWriteProtocol ();
				int cf = clientflags;
				qboolean send_ent32 = false;

				if (client->protocol == PROTOCOL_KPX)
				{
					if (soundindex > 255)
						cf |= SND_INDEX16;
					if ((cf & SND_ENT) && ent >= 8192)
					{
						cf |= SND_ENT32;
						send_ent32 = true;
					}
				}
				else if (soundindex > 255)
				{
					continue;
				}

				MSG_SetWriteProtocol (client->protocol);
				MSG_BeginWriting (svc_sound);
				MSG_WriteByte (cf);
				if (cf & SND_INDEX16)
					MSG_WriteShort (soundindex);
				else
					MSG_WriteByte (soundindex);

				if (cf & SND_VOLUME)
					MSG_WriteByte ((int)(volume*255));

				if (cf & SND_ATTENUATION)
				{
					if (attenuation >= 4.0f)
					{
						Com_Printf ("GAME WARNING: Attempt to play sound '%s' with illegal attenuation %f, fixed.\n", LOG_WARNING|LOG_SERVER|LOG_GAMEDEBUG, sv.configstrings[cs_sounds+soundindex], attenuation);
						if (sv_gamedebug->intvalue >= 2)
							Sys_DebugBreak ();
						attenuation = 3.984375f;
					}
					MSG_WriteByte ((int)(attenuation*64));
				}

				if (cf & SND_OFFSET)
					MSG_WriteByte ((int)(timeofs*1000));
				else if (cf & SND_PITCH)
					MSG_WriteByte((int)(timeofs * -64));

				if (cf & SND_ENT)
				{
					if (send_ent32)
						MSG_WriteLong (sendchan);
					else
						MSG_WriteShort (sendchan);
				}

				if (cf & SND_POS)
					MSG_WritePos (origin);

				SV_AddMessage (client, (channel & CHAN_RELIABLE));
				MSG_SetWriteProtocol (prev_proto);
			}
		}
	}
	// if the sound doesn't attenuate,send it to everyone
	// (global radio chatter, voiceovers, etc)
	/*if (attenuation == ATTN_NONE)
		use_phs = false;

	if (channel & CHAN_RELIABLE)
	{
		if (use_phs)
			SV_Multicast (origin, MULTICAST_PHS_R);
		else
			SV_Multicast (origin, MULTICAST_ALL_R);
	}
	else
	{
		if (use_phs)
			SV_Multicast (origin, MULTICAST_PHS);
		else
			SV_Multicast (origin, MULTICAST_ALL);
	}*/
}           


/*
===============================================================================

FRAME UPDATES

===============================================================================
*/

void SV_WriteReliableMessages (client_t *client, int buffSize)
{
	//shouldn't happen...
	if (client->state == cs_free)
	{
		Com_Printf ("SV_WriteReliableMessages: Writing to free client!!\n", LOG_SERVER|LOG_WARNING);
		return;
	}

	//writing to overflowed client, don't bother trying to get any final messages through
	if (client->messageListData == NULL)
		return;

	//if the reliable is free, let's fill it up
	if (!client->netchan.reliable_length)
	{
		messagelist_t	*message, *last;
		int				lastmsg = -1; // MH: position of last message
		qboolean		wrote_serverdata = false;

#if KINGPIN
		static byte		kpx_comp_buf[KPX_MAX_MSGLEN];
		byte			comp_buf[MAX_USABLEMSG];
		byte			*use_comp_buf = (client->protocol == PROTOCOL_KPX) ? kpx_comp_buf : comp_buf;
		int				comp_buf_cap = (client->protocol == PROTOCOL_KPX) ? (int)sizeof(kpx_comp_buf) : (int)sizeof(comp_buf);
		sizebuf_t		comp = { 0 }; // MH: compressed packet buffer
		int				compstart = client->netchan.message.cursize; // MH: start position for compressed packet
#endif

		client->netchan.message.maxsize = buffSize;

		message = client->msgListStart;

		for (;;)
		{
			last = message;
			message = message->next;

			if (!message)
				break;

			//its a reliable message
			if (message->reliable)
			{
				// KPX: always send svc_serverdata in an unfragmented packet (<= KPX_FRAG_MTU)
				if (client->protocol == PROTOCOL_KPX &&
					((wrote_serverdata && client->netchan.message.cursize + message->cursize > KPX_FRAG_MTU) ||
					 (message->data[0] == svc_serverdata && client->netchan.message.cursize > 0 &&
					  client->netchan.message.cursize + message->cursize > KPX_FRAG_MTU)))
				{
					break;
				}
recheck:
				//but it wouldn't fit.
				if (message->cursize + client->netchan.message.cursize > client->netchan.message.maxsize)
				{
#if KINGPIN
					// MH: try compressing for patched clients
					if (sv_compress->intvalue > 0 && client->compress && message->data[0] != svc_cpacket)
					{
						if (!comp.data)
						{
							int avail = client->netchan.message.maxsize - compstart;
							if (avail > comp_buf_cap)
								avail = comp_buf_cap;
							SZ_Init(&comp, use_comp_buf, avail);
						}
						if (client->netchan.message.cursize > compstart + comp.cursize)
						{
							if (CompressBuffer(client->netchan.message.data + compstart + comp.cursize, client->netchan.message.cursize - (compstart + comp.cursize), &comp, true))
							{
								client->netchan.message.cursize = compstart + comp.cursize; // reserve space for compressed packet
								lastmsg = -1;
								goto recheck;
							}
						}
						else if (CompressBuffer(message->data, message->cursize, &comp, true))
						{
							client->netchan.message.cursize = compstart + comp.cursize; // reserve space for compressed packet
							lastmsg = -1;
							goto donemsg;
						}
					}
#endif

					if (!client->netchan.message.cursize)
					{
						Com_Printf("SV_WriteReliableMessages: Reliable message of type %s (%d bytes) too big for maxsize %d!\n", LOG_SERVER | LOG_WARNING, svc_strings[message->data[0]], message->cursize, client->netchan.message.maxsize);
						SV_DropClient(client, false);
						return;
					}
					break;
				}

				//it fits, write it in
				// MH: append text to previous message if possible to save a few bytes
				if (lastmsg >= 0 && message->data[0] == svc_print && (message->data[1] & 3) < PRINT_CHAT
					&& client->netchan.message.data[lastmsg] == message->data[0] && client->netchan.message.data[lastmsg + 1] == message->data[1] && client->netchan.message.cursize - lastmsg + message->cursize < 2048)
				{
					client->netchan.message.cursize--; // remove terminator
					SZ_Write (&client->netchan.message, message->data + 2, message->cursize - 2);
				}
				else
				{
					lastmsg = client->netchan.message.cursize; // MH: update position of last message
					SZ_Write (&client->netchan.message, message->data, message->cursize);
					if (message->data[0] == svc_serverdata)
						wrote_serverdata = true;
#if KINGPIN
					// MH: may be a compressed packet from SV_SendClientDatagram at the head of the list
					if (message->data[0] == svc_cpacket)
						compstart = client->netchan.message.cursize; // update start position for new compressed packet
#endif
				}
donemsg:
				//and delete from the message list
				message = SV_DeleteMessage (client, message, last);
			}
		}

#if KINGPIN
		// MH: finalise and write compressed packet
		if (comp.cursize)
		{
			CompressBuffer(0, 0, &comp, true);
			memcpy(client->netchan.message.data + compstart, comp.data, comp.cursize);
		}
#endif

		SV_MSGListIntegrityCheck (client);

		//something very bad happened if this occurs
		if (client->netchan.message.overflowed)
			Com_Error (ERR_DROP, "SV_SendClientDatagram: netchan message overflow! (this should never happen)");
	}
}

/*
=======================
SV_SendClientDatagram
=======================
*/
static qboolean SV_SendClientDatagram (client_t *client)
{
	static byte		kpx_msg_buf[KPX_MAX_MSGLEN];
	byte			msg_buf[MAX_USABLEMSG];
	byte			*use_msg_buf;
	sizebuf_t		msg;
	int				ret;
	messagelist_t	*message, *last;
#if KINGPIN
	messagelist_t	*rmessage = NULL;
#endif

#ifndef NDEBUG
	byte			*wanted;
#endif

	// MH: stop sending frames if not received anything for 5 seconds (and not recording a client demo)
	if (curtime - client->netchan.last_received > 5000 && !client->demofile)
	{
		message = client->msgListStart;
		for (;;)
		{
			last = message;
			message = message->next;

			if (!message)
				break;

			if (!message->reliable)
			{
				// MH: reset stored layout if not sending it
				if (message->data[0] == svc_layout)
					client->layout[0] = 0;

				message = SV_DeleteMessage (client, message, last);
			}
		}
		return true;
	}

	//init unreliable portion
	use_msg_buf = (client->protocol == PROTOCOL_KPX) ? kpx_msg_buf : msg_buf;
	SZ_Init (&msg, use_msg_buf, client->netchan.message.buffsize);

	msg.allowoverflow = true;

	if (client->netchan.reliable_length)
	{
		//fix up maxsize for how much space we can fill up safely.
		//reliable is full, so we can fill up remainder of the packet.
		// MH: only deduct if a retransmit is needed
		if (client->netchan.incoming_acknowledged > client->netchan.last_reliable_sequence && client->netchan.incoming_reliable_acknowledged != client->netchan.reliable_sequence)
			msg.maxsize -= client->netchan.reliable_length;
	}
	else
	{
		//reliable is empty - we must allow for at least one reliable message, set available space appropriately.
		message = client->msgListStart;
		for (;;)
		{
			message = message->next;

			if (!message)
				break;

			if (message->reliable)
			{
#if KINGPIN
				rmessage = message;
#endif
#ifndef NDEBUG
				//for debugging, keep track of this message so we can ensure it was delivered. if not, error out.
				wanted = message->data;
#endif
				msg.maxsize -= message->cursize;
				//Com_Printf ("SV_SendClientDatagram: Reserving %d bytes of buffer space for %s. Have %d for unreliable.\n", LOG_GENERAL, message->cursize, client->name, msg.maxsize);
				break;
			}
		}
	}

	//this will write an unreliable svc_frame to the message list
	if (!client->nodata)
	{
		static byte	kpx_frame_buf[KPX_MAX_MSGLEN];
		byte		std_frame_buf[4096];
		byte		*frame_buf = (client->protocol == PROTOCOL_KPX) ? kpx_frame_buf : std_frame_buf;
		int			frame_buf_size = (client->protocol == PROTOCOL_KPX) ? (int)sizeof(kpx_frame_buf) : (int)sizeof(std_frame_buf);
		sizebuf_t	frame;
		qboolean	reduced = false;

		SV_BuildClientFrame (client);

		//we write svc_frame to it's own buffer to allow for compression
		SZ_Init (&frame, frame_buf, frame_buf_size);
		frame.allowoverflow = true;

		client->new_entities = 0x7FFFFFFF; // MH: reset new entity limit

#if !KINGPIN
		if (client->protocol == PROTOCOL_ORIGINAL)
			frame.maxsize = msg.maxsize;
#endif

retryframe:

		// send over all the relevant entity_state_t
		// and the player_state_t
		SV_WriteFrameToClient (client, &frame);

#if KINGPIN
		if (!frame.overflowed)
		{
			// MH: compress for patched clients if necessary
			if (sv_compress->intvalue > 0 && client->compress)
			{
				int unreliable_size = frame.cursize;
				int cfps = (int)client->settings[CLSET_FPS];
				if (cfps <= 0)
					cfps = (sv_fps->intvalue > 0 && client->framediv > 0) ? (sv_fps->intvalue / client->framediv) : 10;
				if (cfps < 1)
					cfps = 10;
				message = client->msgListStart;
				for (;;)
				{
					message = message->next;
					if (!message)
						break;
					if (!message->reliable)
						unreliable_size += message->cursize;
				}
recheck:
				if (unreliable_size > msg.maxsize || unreliable_size + msg.buffsize - msg.maxsize > client->rate / cfps)
				{
					int framesize = frame.cursize;
					// first try compressing the reliable message
					if (rmessage)
					{
						if (rmessage->data[0] != svc_cpacket)
						{
							int maxsize = msg.maxsize;
							msg.maxsize = msg.buffsize;
							if (CompressBuffer(rmessage->data, rmessage->cursize, &msg, false))
							{
								memcpy(rmessage->data, msg.data, msg.cursize);
								rmessage->cursize = msg.cursize;
								msg.maxsize -= msg.cursize;
								SZ_Clear(&msg);
								goto recheck;
							}
							msg.maxsize = maxsize;
						}
					}
					else if (msg.maxsize < msg.buffsize)
					{
						byte *rel_buf = client->netchan.kpx_frag_enabled ? client->netchan.kpx_reliable_buf : client->netchan.reliable_buf;
						if (rel_buf && rel_buf[0] != svc_cpacket)
						{
							int maxsize = msg.maxsize;
							msg.maxsize = msg.buffsize;
							if (CompressBuffer(rel_buf, client->netchan.reliable_length, &msg, false))
							{
								memcpy(rel_buf, msg.data, msg.cursize);
								client->netchan.reliable_length = msg.cursize;
								msg.maxsize -= msg.cursize;
								SZ_Clear(&msg);
								goto recheck;
							}
							msg.maxsize = maxsize;
						}
					}
					message = client->msgListStart;
					for (;;)
					{
						message = message->next;
						if (!message)
							break;
						if (!message->reliable)
						{
							if (frame.cursize + message->cursize > frame.maxsize)
								break;
							SZ_Write (&frame, message->data, message->cursize);
						}
					}
					if (CompressBuffer(frame_buf, frame.cursize, &msg, false))
					{
						messagelist_t *end = message;
						message = client->msgListStart;
						for (;;)
						{
							last = message;
							message = message->next;
							if (message == end)
								break;
							if (!message->reliable)
							{
								// MH: record unreliable layout message to detect loss
								if (message->data[0] == svc_layout)
									client->layout_unreliable = client->netchan.outgoing_sequence;
								message = SV_DeleteMessage (client, message, last);
							}
						}
						goto doneframe;
					}
					frame.cursize = framesize;
					if (CompressBuffer(frame_buf, frame.cursize, &msg, false))
						goto doneframe;
				}
			}
			if (frame.cursize <= msg.maxsize)
				SZ_Write (&msg, frame_buf, frame.cursize);
			else
				frame.overflowed = true;
		}
#else
		//if frame overflowed, we're screwed either way :)
		if (!frame.overflowed)
		{
			//try to fit it into one udp packet if at all possible
			if (frame.cursize > msg.maxsize || frame.cursize > 1490)
			{
#ifndef NO_ZLIB
				//r1q2 clients get compressed frame, normal clients get nothing
				byte	compressed_frame[4096];
				int		compressed_frame_len;

				compressed_frame_len = ZLibCompressChunk (frame_buf, frame.cursize, compressed_frame, sizeof(compressed_frame), Z_DEFAULT_COMPRESSION, -15);

				if (compressed_frame_len != -1 && compressed_frame_len <= msg.maxsize - 5)
				{
					Com_DPrintf ("SV_SendClientDatagram: svc_frame for %s: %d -> %d\n", client->name, frame.cursize, compressed_frame_len);
					SZ_WriteByte (&msg, svc_zpacket);
					SZ_WriteShort (&msg, compressed_frame_len);
					SZ_WriteShort (&msg, frame.cursize);
					SZ_Write (&msg, compressed_frame, compressed_frame_len);
#ifndef NPROFILE
					svs.proto35CompressionBytes += frame.cursize - compressed_frame_len;
#endif
				}
				else
					frame.overflowed = true; // MH: trigger reduced frame (replaces sv_packetentities_hack)
#endif
			}
			else
			{
				//it fits as-is, write it out
				SZ_Write (&msg, frame_buf, frame.cursize);
			}
		}
#endif
		// MH: try reducing new entities if frame is too big
		if (frame.overflowed)
		{
			if (client->new_entities)
			{
				client->new_entities = reduced ? 0 : client->new_entities / 2; // first try half, and then none
				reduced = true;
				SZ_Clear(&frame);
				goto retryframe;
			}
			Com_Printf("WARNING: Dropped frame for %s (exceeded %d bytes).\n", LOG_SERVER | LOG_WARNING, client->name, msg.maxsize);
			reduced = false;
		}
doneframe:
		if (reduced)
			Com_Printf("WARNING: Reduced frame for %s (exceeded %d bytes).\n", LOG_SERVER | LOG_WARNING, client->name, msg.maxsize);
	}

	if (msg.overflowed)
	{
		Com_Printf ("WARNING: Message overflow for %s after frame. Shouldn't happen!!\n", LOG_SERVER|LOG_WARNING, client->name);
		SZ_Clear (&msg);
	}

	//msg at this point now contains the svc_frame
	//now we fill it up with all the other unreliable messages, starting with the most "obvious"
	//effects - these are tempents (except ones which make no sound - waste), sounds, then the rest.

	//first we check if we have enough room for even bothering - packetentities may have filled it up!
	if (msg.cursize + 8 < msg.maxsize)
	{
		message = client->msgListStart;
		for (;;)
		{
			last = message;
			message = message->next;

			if (!message)
				break;

			if (!message->reliable)
			{
				if (message->data[0] == svc_temp_entity)
				{
					//don't include trivial in this part
#if KINGPIN
					if (message->data[1] == TE_BLOOD || message->data[1] == TE_SPLASH || message->data[1] == TE_SURFACE_SPRITE_ENTITY)
#else
					if (message->data[1] == TE_BLOOD || message->data[1] == TE_SPLASH)
#endif
						continue;

					//drop some semi-useless repeated effects
#if KINGPIN
					if (message->data[1] == TE_GUNSHOT || message->data[1] == TE_BULLET_SPARKS || message->data[1] == TE_SHOTGUN || message->data[1] == TE_GUNSHOT_VISIBLE)
#else
					if (message->data[1] == TE_GUNSHOT || message->data[1] == TE_BULLET_SPARKS || message->data[1] == TE_SHOTGUN)
#endif
					{
						//randomly drop some of these
						if (randomMT() & 1)
							continue;
					}
				}
				// MH: do sounds in the same pass, including svc_muzzleflash (gunshot sound) and stuffed "play" messages
				else if (message->data[0] == svc_sound || message->data[0] == svc_muzzleflash || (message->data[0] == svc_stufftext && !Q_strncasecmp(message->data + 1, "play ", 5)))
				{
				}
#if KINGPIN
				// MH: svc_muzzleflash3 too
				else if (message->data[0] == svc_muzzleflash3)
				{
				}
#endif
				else
					continue;

				//not gonna fit, try another one
				if (msg.cursize + message->cursize > msg.maxsize)
				{
// MH: the message will be nuked below with logging
//						message = SV_DeleteMessage (client, message, last);
					continue;
				}

				//write it in
				SZ_Write (&msg, message->data, message->cursize);

				//free it
				message = SV_DeleteMessage (client, message, last);
			}
		}

		SV_MSGListIntegrityCheck (client);

		//recheck how much space is available
		if (msg.cursize + 8 < msg.maxsize)
		{
			//everything else we can fit
			message = client->msgListStart;
			for (;;)
			{
				last = message;
				message = message->next;

				if (!message)
					break;

				if (!message->reliable)
				{
					//not gonna fit, try another one
					if (msg.cursize + message->cursize > msg.maxsize)
					{
// MH: the message will be nuked below with logging
//							message = SV_DeleteMessage (client, message, last);
						continue;
					}

					// MH: record unreliable layout message to detect loss
					if (message->data[0] == svc_layout)
						client->layout_unreliable = client->netchan.outgoing_sequence;

					//write it in
					SZ_Write (&msg, message->data, message->cursize);

					//free it
					message = SV_DeleteMessage (client, message, last);
				}
			}

			SV_MSGListIntegrityCheck (client);
		}
	}

	//another "should never happen"...
	if (msg.overflowed)
		Com_Error (ERR_DROP, "SV_SendClientDatagram: unreliable message overflow!");

	//now we nuke all remaining unreliable content
	//unreliable is by nature time sensitive - no point queueing it.
	message = client->msgListStart;
	for (;;)
	{
		last = message;
		message = message->next;

		if (!message)
			break;

		// MH: keep unreliable stufftext messages (not very time sensitive)
		if (!message->reliable && message->data[0] != svc_stufftext)
		{
			// MH: reset stored layout if not sending it
			if (message->data[0] == svc_layout)
				client->layout[0] = 0;

			Com_DPrintf ("SCD: Dropped an unreliable %s (%d bytes) to %s.\n", svc_strings[*message->data], message->cursize, client->name);
			message = SV_DeleteMessage (client, message, last);
		}
	}

	SV_MSGListIntegrityCheck (client);

	//now we fill the reliable portion if it's empty -- but not too much so we can hopefully always
	//fit an svc_frame so we measure using hacks and frameSize. however we must commit to delivering
	//one reliable message at least to avoid getting stuck on never sending large messages.

	SV_WriteReliableMessages (client, client->netchan.message.buffsize - msg.cursize);

#ifndef NDEBUG
	if (!client->netchan.reliable_length)
	{
		message = client->msgListStart;
		for (;;)
		{
			message = message->next;

			if (!message)
				break;

			if (message->reliable)
			{
				if (message->data == wanted)
					Com_Error (ERR_FATAL, "SV_SendClientDatagram: wanted to send message but it never got written!");
				break;
			}
		}
	}
#endif

	// MH: client demo
	if (client->demofile)
		SV_WriteClientDemoMessage (client, msg.cursize, msg.data);

	{
		// MH: limit duplicates according to client's rate
		int packetdup = client->netchan.packetdup;
		if (packetdup && client->message_total > 0 && client->message_total * (1 + packetdup) > client->rate)
		{
			int allowed = client->rate / client->message_total - 1;
			client->netchan.packetdup = allowed > 0 ? allowed : 0;
		}

		// send the datagram
		ret = Netchan_Transmit (&client->netchan, msg.cursize, msg.data);
		if (ret == -1)
		{
			SV_KickClient (client, "connection reset by peer", NULL);
			SV_CleanClient (client);
			client->state = cs_free;	// don't bother with zombie state
			return false;
		}

		// MH: restore packetdup setting
		client->netchan.packetdup = packetdup;
	}

	// debit wall-clock token bucket and update rolling 1-second byte rate
	SV_RateBucket_Debit (client, msg.cursize, Sys_Microseconds ());

	// keep legacy slot updated for diagnostics
	client->message_size[sv.framenum % RATE_MESSAGES] = msg.cursize;

	return true;
}


/*
==================
SV_DemoCompleted
==================
*/
static void SV_DemoCompleted (void)
{
	if (sv.demofile)
	{
		fclose (sv.demofile);
		sv.demofile = NULL;
	}
	SV_Nextserver ();
}


/*
=======================
SV_RateDrop

Wall-clock token-bucket rate limiter (sv_fps-independent) with proportional
burst clamp(rate / 5, 1400, 4096). Returns true if the client is over budget
and this snapshot should be suppressed.
=======================
*/
static qboolean SV_RateDrop (client_t *c)
{
	// never drop over the loopback
	if (NET_IsLocalHost (&c->netchan.remote_address))
		return false;

	return SV_RateBucket_ShouldDrop (c, Sys_Microseconds ());
}

static int	*sv_event_ents = NULL;
static byte	*sv_event_vals = NULL;
static int	sv_event_cap = 0;

void SV_Send_PurgeTransient (void)
{
	free (sv_event_ents);
	sv_event_ents = NULL;
	free (sv_event_vals);
	sv_event_vals = NULL;
	sv_event_cap = 0;
	SV_ItemTimers_Purge ();
}

static int SV_CollectActiveEntityEvents (void)
{
	edict_t	*e;
	int		i, count = 0;
	int		need = ge ? ge->num_edicts : 0;

	if (need <= 0)
		return 0;
	if (need > sv_event_cap)
	{
		int newcap = (need + 255) & ~255;
		int *ne = (int *)realloc (sv_event_ents, (size_t)newcap * sizeof(int));
		byte *nv = (byte *)realloc (sv_event_vals, (size_t)newcap * sizeof(byte));
		if (!ne || !nv)
			return 0;
		sv_event_ents = ne;
		sv_event_vals = nv;
		sv_event_cap = newcap;
	}

	for (i = 0; i < need; i++)
	{
		e = EDICT_NUM(i);
		if (!e->inuse || !e->s.event)
			continue;
		sv_event_ents[count] = i;
		sv_event_vals[count] = (byte)e->s.event;
		count++;
	}
	return count;
}

static void SV_SetClientEntityEvents (client_t *cl, const int *event_ents, const byte *event_vals, int num_events)
{
	int		i;

	// MH: don't set events when entities are disabled by the game DLL
	if ((svs.game_features & GMF_CLIENTNOENTS) && cl->edict->client->noents)
		return;

	if (!cl->entity_state || !event_ents || !event_vals)
		return;

	for (i = 0; i < num_events; i++)
	{
		int entnum = event_ents[i];
		if (entnum < 0 || entnum >= cl->entity_state_count)
			continue;
		// MH: prioritise teleport events
		if (cl->entity_state[entnum].event < event_vals[i])
		{
			if (!cl->entity_state[entnum].event && !cl->entity_state[entnum].muzzleflash)
				SV_MarkDirtyEntityState (cl, entnum);
			cl->entity_state[entnum].event = event_vals[i];
		}
	}
}

void SV_PumpReadyDownloads (void)
{
	int			i;
	client_t	*c;

	if (!svs.clients || !maxclients)
		return;

	for (i = 0, c = svs.clients; i < maxclients->intvalue; i++, c++)
	{
		if (c->state != cs_spawning)
			continue;
		if (c->downloadcache && CheckCachedDownload (c->downloadcache) && c->downloadsize != c->downloadcache->compsize)
		{
			PushDownload (c, true);
			SV_WriteReliableMessages (c, c->netchan.message.buffsize);
			if (c->netchan.message.cursize)
				Netchan_Transmit (&c->netchan, 0, NULL);
		}
	}
}

/*
=======================
SV_SendClientMessages
=======================
*/
void SV_SendClientMessages (void)
{
	int			i;
	client_t	*c;
	int			msglen;
	byte		msgbuf[MAX_MSGLEN];
	size_t		r;
	qboolean	events_collected = false;
	int			num_events = 0;

	msglen = 0;

	SV_CheckForOverflow ();

	// Build shared canonical per-tick entity prep array ONCE before the client snapshot loop
	if (sv.state == ss_game)
		SV_PrepareTickEntities ();

	// read the next demo message if needed
	if (sv.demofile && sv.state == ss_demo)
	{
		if (!sv_paused->intvalue)
		{
			// get the next message
			r = fread (&msglen, 4, 1, sv.demofile);
			if (r != 1)
			{
				SV_DemoCompleted ();
				return;
			}
			msglen = LittleLong (msglen);
			if (msglen == -1)
			{
				SV_DemoCompleted ();
				return;
			}

			if (msglen > MAX_MSGLEN)
				Com_Error (ERR_DROP, "SV_SendClientMessages: msglen %d > MAX_MSGLEN (%d)", msglen, MAX_MSGLEN);
			else if (msglen == 0)
				Com_DPrintf ("WARNING: Demo file contains zero byte message at 0x%lx, ignored.\n", ftell (sv.demofile) - 4);
			else
			{
				r = fread (msgbuf, msglen, 1, sv.demofile);
				if (r != 1)
				{
					SV_DemoCompleted ();
					return;
				}
			}
		}
	}

	// send a message to each connected client (batched via sendmmsg on Linux)
	NET_BeginSendBatch ();
	for (i=0, c = svs.clients ; i<maxclients->intvalue; i++, c++)
	{
		if (c->state == cs_free)
			continue;

		// client requested / needs lower frame rate, skip this frame
		if (c->state == cs_spawned && sv.framenum % c->framediv) // MH: use client's framenum divisor
		{
			if (!events_collected)
			{
				num_events = SV_CollectActiveEntityEvents ();
				events_collected = true;
			}
			SV_SetClientEntityEvents (c, sv_event_ents, sv_event_vals, num_events);
			continue;
		}

#if !KINGPIN
		c->last_incoming_sequence = c->netchan.incoming_sequence;
		c->player_updates_sent = 0;
#endif

		//r1: totally rewrote how reliable/datagram works. concept of overflow
		//is now obsolete.

		if (sv.state == ss_cinematic || sv.state == ss_demo || sv.state == ss_pic)
		{
			SV_WriteReliableMessages (c, c->netchan.message.buffsize);
			Netchan_Transmit (&c->netchan, msglen, msgbuf);
		}
		else if (c->state == cs_spawned)
		{
			// don't overrun bandwidth
			if (SV_RateDrop (c))
				continue;

			SV_SendClientDatagram (c);
		}
		else
		{
#if KINGPIN
			// MH: begin sending if finished caching/compressing file for download
			if (c->downloadcache && CheckCachedDownload(c->downloadcache) && c->downloadsize != c->downloadcache->compsize)
				PushDownload(c, true);
#endif

			SV_WriteReliableMessages (c, c->netchan.message.buffsize);
			// just update reliable	if needed
#if KINGPIN
			if (c->netchan.message.cursize || curtime - c->netchan.last_sent > 950)
#else
			// r1: write if pending reliable buffer too.
			if ((!c->netchan.reliable_length && c->netchan.message.cursize) || c->netchan.reliable_length || (unsigned)(curtime - c->netchan.last_sent) > 100)
#endif
				Netchan_Transmit (&c->netchan, 0, NULL);
		}
	}
	NET_FlushSendBatch ();
}

