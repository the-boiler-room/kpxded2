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
#include "server.h"
#include "../qcommon/cl_votecore.h"

/*
=============================================================================

Encode a client frame onto the network channel

=============================================================================
*/

#ifndef NPROFILE
unsigned long r1q2DeltaOptimizedBytes = 0;
#endif

#if KINGPIN
/* Wire-only packing of model_lighting (3x10-bit indices, ignores server-only vecs/orgs). */
Q_INLINE int32 SV_PackModelLighting (const model_lighting_t *ml)
{
	int32 c = 0;
	int a, n = ml->num_dir_lights;
	if (n > MAX_MODEL_DIR_LIGHTS)
		n = MAX_MODEL_DIR_LIGHTS;
	for (a = 0; a < n; a++)
		c += (ml->light_indexes[a] + 1) << (a * 10);
	return c;
}

/* Wire-only comparison of model_part_t (ignores server-only object_bounds/filename/hitpoints). */
Q_INLINE qboolean SV_ModelPartDiff (const model_part_t *a, const model_part_t *b)
{
	return (a->modelindex != b->modelindex
		|| a->invisible_objects != b->invisible_objects
		|| memcmp (a->skinnum, b->skinnum, sizeof(a->skinnum)) != 0);
}
#endif

#if KINGPIN
void SV_WriteDeltaEntity (const entity_state_t *from, const entity_state_t *to, qboolean force, qboolean newentity, qboolean deltaorigin, int protocol_version)
#else
void SV_WriteDeltaEntity (const entity_state_t *from, const entity_state_t *to, qboolean force, qboolean newentity, int cl_protocol, int protocol_version)
#endif
{
	int		bits;
#if KINGPIN
	int		part_mask = 0;
	int32	to_lightbits = 0;
#endif

	if (to == NULL)
	{
		bits = U_REMOVE;
		if (from->number >= 256)
			bits |= U_NUMBER16 | U_MOREBITS1;

		MSG_WriteByte (bits&255 );
		if (bits & 0x0000ff00)
			MSG_WriteByte ((bits>>8)&255 );

		if (bits & U_NUMBER16)
			MSG_WriteShort (from->number);
		else
			MSG_WriteByte (from->number);

		return;
	}

	if (from->number >= (sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS) || from->number < 0)
		Com_Error (ERR_FATAL, "SV_WriteDeltaEntity: Bad 'from' entity number %d", from->number);

	if (to->number >= (sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS) || to->number < 1)
		Com_Error (ERR_FATAL, "SV_WriteDeltaEntity: Bad 'to' entity number %d", to->number);

// send an update
	bits = 0;

// MH: moved below to prevent wasting bandwidth when no other bits are set
/*	if (to->number >= 256)
		bits |= U_NUMBER16;		// number8 is implicit otherwise*/

	if (!Float_RoughCompare (to->origin[0], from->origin[0]))
	{
		if (!Float_ByteCompare (to->origin[0], from->origin[0]))
			bits |= U_ORIGIN1;
#ifndef NPROFILE
		else
			r1q2DeltaOptimizedBytes += 2;
#endif
	}

	if (!Float_RoughCompare (to->origin[1], from->origin[1]))
	{
		if (!Float_ByteCompare (to->origin[1], from->origin[1]))
			bits |= U_ORIGIN2;
#ifndef NPROFILE
		else
			r1q2DeltaOptimizedBytes += 2;
#endif
	}

	if (!Float_RoughCompare (to->origin[2], from->origin[2]))
	{
		if (!Float_ByteCompare (to->origin[2], from->origin[2]))
			bits |= U_ORIGIN3;
#ifndef NPROFILE
		else
			r1q2DeltaOptimizedBytes += 2;
#endif
	}

	/*if (to->origin[0] != from->origin[0])
		bits |= U_ORIGIN1;
	if (to->origin[1] != from->origin[1])
		bits |= U_ORIGIN2;
	if (to->origin[2] != from->origin[2])
		bits |= U_ORIGIN3;*/

#if KINGPIN
	if (deltaorigin && !newentity && (bits & (U_ORIGIN1 | U_ORIGIN2 | U_ORIGIN3)))
	{
		if (fabs(to->origin[0] - from->origin[0]) < 32
			&& fabs(to->origin[1] - from->origin[1]) < 32
			&& fabs(to->origin[2] - from->origin[2]) < 32)
			bits |= U_ORIGINDELTA;
	}
#endif

	if (!Float_RoughCompare (to->angles[0], from->angles[0]))
	{
		if (!Float_AngleCompare (to->angles[0], from->angles[0]))
			bits |= U_ANGLE1;
#ifndef NPROFILE
		else
			r1q2DeltaOptimizedBytes += 1;
#endif
	}

	if (!Float_RoughCompare (to->angles[1], from->angles[1]))
	{
		if (!Float_AngleCompare (to->angles[1], from->angles[1]))
			bits |= U_ANGLE2;
#ifndef NPROFILE
		else
			r1q2DeltaOptimizedBytes += 1;
#endif
	}

	if (!Float_RoughCompare (to->angles[2], from->angles[2]))
	{
		if (!Float_AngleCompare (to->angles[2], from->angles[2]))
			bits |= U_ANGLE3;
#ifndef NPROFILE
		else
			r1q2DeltaOptimizedBytes += 1;
#endif
	}

	/*if ( to->angles[0] != from->angles[0] )
		bits |= U_ANGLE1;		
	if ( to->angles[1] != from->angles[1] )
		bits |= U_ANGLE2;
	if ( to->angles[2] != from->angles[2] )
		bits |= U_ANGLE3;*/
		
	if ( to->skinnum != from->skinnum )
	{
		if ((uint32)to->skinnum < 256)
			bits |= U_SKIN8;
		else if ((uint32)to->skinnum < 0x10000)
			bits |= U_SKIN16;
		else
			bits |= (U_SKIN8|U_SKIN16);
	}

	if ( to->frame != from->frame )
	{
		if (to->frame < 256)
			bits |= U_FRAME8;
		else
			bits |= U_FRAME16;
	}

	if ( to->effects != from->effects )
	{
		if (to->effects < 256)
			bits |= U_EFFECTS8;
		else if (to->effects < 0x8000)
			bits |= U_EFFECTS16;
		else
			bits |= U_EFFECTS8|U_EFFECTS16;
	}
	
#if KINGPIN
	if ( to->renderfx != from->renderfx || to->renderfx2 != from->renderfx2 )
	{
		uint32 v = (uint32)to->renderfx | (uint32)to->renderfx2;
		if (v < 256U)
			bits |= U_RENDERFX8;
		else if (v < 0x8000U)
			bits |= U_RENDERFX16;
		else
			bits |= U_RENDERFX8|U_RENDERFX16;
	}
#else
	if ( to->renderfx != from->renderfx )
	{
		uint32 v = (uint32)to->renderfx;
		if (v < 256U)
			bits |= U_RENDERFX8;
		else if (v < 0x8000U)
			bits |= U_RENDERFX16;
		else
			bits |= U_RENDERFX8|U_RENDERFX16;
	}
#endif

	if ( to->solid != from->solid )
		bits |= U_SOLID;

	// event is not delta compressed, just 0 compressed
	if ( to->event  )
		bits |= U_EVENT;
	
	if ( to->modelindex != from->modelindex )
		bits |= U_MODEL;
#if !KINGPIN
	if ( to->modelindex2 != from->modelindex2 )
		bits |= U_MODEL2;
	if ( to->modelindex3 != from->modelindex3 )
		bits |= U_MODEL3;
	if ( to->modelindex4 != from->modelindex4 )
		bits |= U_MODEL4;
#endif

#if KINGPIN
	if (to->modelindex != 255 || protocol_version < 114)
	{
		int a;
		if (to->num_parts != from->num_parts)
			bits |= U_NUMPARTS;
		for (a = 0; a < MAX_MODEL_PARTS; a++)
		{
			if (SV_ModelPartDiff (&to->model_parts[a], &from->model_parts[a]))
				part_mask |= (1 << a);
		}
		if (part_mask)
			bits |= U_MODELPARTS;
	}
	else
	{
		int a;
//		if (to->model_parts[3].modelindex == 255 || (from->model_parts[3].modelindex == 255 && to->model_parts[3].modelindex != from->model_parts[3].modelindex))
		if (to->model_parts[3].modelindex != from->model_parts[3].modelindex)
			bits |= U_PART3MODEL;
		for (a = 0; a < 3; a++)
		{
			if (to->model_parts[a].invisible_objects != from->model_parts[a].invisible_objects ||
				memcmp (&to->model_parts[a].skinnum, &from->model_parts[a].skinnum, sizeof(to->model_parts[a].skinnum)))
				part_mask |= (1 << a);
		}
		if (part_mask)
			bits |= U_MODELPARTS;
	}
#endif

	if ( to->sound != from->sound )
	{
#if KINGPIN
		if (to->sound > 255)
			bits |= U_SOUND16;
		else
#endif
		bits |= U_SOUND;
	}

	if (
#if KINGPIN
		to->renderfx & RF_BEAM
#else
		(
			to->renderfx & RF_FRAMELERP ||
			(
				(
					(to->renderfx & RF_BEAM) &&
					cl_protocol == PROTOCOL_ORIGINAL
				)
			)
			||
			(
				(to->renderfx & RF_BEAM) &&
				cl_protocol == PROTOCOL_R1Q2 &&
				!VectorCompare (to->old_origin, from->old_origin)
			)
		)
#endif
	   )
	{
		bits |= U_OLDORIGIN;
	}

	//r1: pointless sending this if it matches baseline/old!!
	if (newentity)
	{
		if (!Vec_RoughCompare (to->old_origin, from->old_origin))
		{
			// MH: fixed (these are sent *8 not *4)
			if (!Float_ByteCompare(to->old_origin[0], from->old_origin[0])
				|| !Float_ByteCompare(to->old_origin[1], from->old_origin[1])
				|| !Float_ByteCompare(to->old_origin[2], from->old_origin[2]))
				bits |= U_OLDORIGIN;
#ifndef NPROFILE
		else
			r1q2DeltaOptimizedBytes += 6;
#endif
		}
	}

#if KINGPIN
	if (MSG_GetWriteProtocol () == PROTOCOL_KPX)
	{
		int cnt_to = to->model_lighting.num_dir_lights;
		int cnt_fr = from->model_lighting.num_dir_lights;
		if (cnt_to < 0) cnt_to = 0;
		else if (cnt_to > MAX_MODEL_DIR_LIGHTS) cnt_to = MAX_MODEL_DIR_LIGHTS;
		if (cnt_fr < 0) cnt_fr = 0;
		else if (cnt_fr > MAX_MODEL_DIR_LIGHTS) cnt_fr = MAX_MODEL_DIR_LIGHTS;
		if (cnt_to != cnt_fr || (cnt_to > 0 && memcmp (to->model_lighting.light_indexes, from->model_lighting.light_indexes, (size_t)cnt_to * sizeof(int)) != 0))
			bits |= U_MODELLIGHT;
	}
	else
	{
		to_lightbits = SV_PackModelLighting (&to->model_lighting);
		if (to_lightbits != SV_PackModelLighting (&from->model_lighting))
			bits |= U_MODELLIGHT;
	}

	if (to->scale != from->scale)
		bits |= U_SCALE;
#endif

	//
	// write the message
	//
	if (!bits && !force)
		return;		// nothing to send!

	// MH: moved here from above
	if (to->number >= 256)
		bits |= U_NUMBER16;		// number8 is implicit otherwise

	//----------

	if (bits & 0xff000000)
		bits |= U_MOREBITS3 | U_MOREBITS2 | U_MOREBITS1;
	else if (bits & 0x00ff0000)
		bits |= U_MOREBITS2 | U_MOREBITS1;
	else if (bits & 0x0000ff00)
		bits |= U_MOREBITS1;

	MSG_WriteByte (bits&255 );

	if (bits & 0xff000000)
	{
		MSG_WriteByte ((bits>>8)&255 );
		MSG_WriteByte ((bits>>16)&255 );
		MSG_WriteByte ((bits>>24)&255 );
	}
	else if (bits & 0x00ff0000)
	{
		MSG_WriteByte ((bits>>8)&255 );
		MSG_WriteByte ((bits>>16)&255 );
	}
	else if (bits & 0x0000ff00)
	{
		MSG_WriteByte ((bits>>8)&255 );
	}

	//----------

	if (bits & U_NUMBER16)
		MSG_WriteShort (to->number);
	else
		MSG_WriteByte (to->number);

	if (bits & U_MODEL)
	{
		if (MSG_GetWriteProtocol () == PROTOCOL_KPX)
			MSG_WriteShort (to->modelindex);
		else
			MSG_WriteByte (to->modelindex);
	}
#if !KINGPIN
	if (bits & U_MODEL2)
		MSG_WriteByte (to->modelindex2);
	if (bits & U_MODEL3)
		MSG_WriteByte (to->modelindex3);
	if (bits & U_MODEL4)
		MSG_WriteByte (to->modelindex4);
#endif

#if KINGPIN
	if (bits & U_NUMPARTS)
		MSG_WriteByte (to->num_parts);
	if (bits & U_MODELPARTS)
	{
		int a;
		qboolean custom_player_parts = (to->modelindex == 255 && protocol_version >= 114);
		int max_part = custom_player_parts ? 3 : MAX_MODEL_PARTS;
		MSG_WriteByte (part_mask);
		for (a=0; a<max_part; a++)
		{
			if (part_mask & (1<<a))
			{
				int c2 = 0;
				if (!custom_player_parts && to->model_parts[a].modelindex != from->model_parts[a].modelindex)
					c2 |= 1;
				if (to->model_parts[a].invisible_objects != from->model_parts[a].invisible_objects)
					c2 |= 2;
				if (memcmp(&to->model_parts[a].skinnum, &from->model_parts[a].skinnum, sizeof(to->model_parts[a].skinnum)))
					c2 |= 4;
				MSG_WriteByte (c2);
				if (c2 & 1)
				{
					if (MSG_GetWriteProtocol () == PROTOCOL_KPX)
						MSG_WriteShort (to->model_parts[a].modelindex);
					else
						MSG_WriteByte (to->model_parts[a].modelindex);
				}
				if (c2 & 2)
					MSG_WriteByte (to->model_parts[a].invisible_objects);
				if (c2 & 4)
				{
					int a2, c3 = 0;
					for (a2=0; a2<MAX_MODELPART_OBJECTS; a2++)
						if (to->model_parts[a].skinnum[a2] != from->model_parts[a].skinnum[a2])
							c3 |= 1 << a2;
					MSG_WriteByte (c3);
					for (a2=0; a2<MAX_MODELPART_OBJECTS; a2++)
						if (c3 & (1 << a2))
							MSG_WriteByte (to->model_parts[a].skinnum[a2]);
				}
			}
		}
	}
	if (bits & U_PART3MODEL)
	{
		if (MSG_GetWriteProtocol () == PROTOCOL_KPX)
			MSG_WriteShort (to->model_parts[3].modelindex);
		else
			MSG_WriteByte (to->model_parts[3].modelindex);
	}
#endif

	if (bits & U_FRAME8)
		MSG_WriteByte (to->frame);
	else if (bits & U_FRAME16)
		MSG_WriteShort (to->frame);

	if ((bits & U_SKIN8) && (bits & U_SKIN16))		//used for laser colors
		MSG_WriteLong (to->skinnum);
	else if (bits & U_SKIN8)
		MSG_WriteByte (to->skinnum);
	else if (bits & U_SKIN16)
		MSG_WriteShort (to->skinnum);


	if ( (bits & (U_EFFECTS8|U_EFFECTS16)) == (U_EFFECTS8|U_EFFECTS16) )
		MSG_WriteLong (to->effects);
	else if (bits & U_EFFECTS8)
		MSG_WriteByte (to->effects);
	else if (bits & U_EFFECTS16)
		MSG_WriteShort (to->effects);

	if ( (bits & (U_RENDERFX8|U_RENDERFX16)) == (U_RENDERFX8|U_RENDERFX16) )
		MSG_WriteLong (to->renderfx);
	else if (bits & U_RENDERFX8)
		MSG_WriteByte (to->renderfx);
	else if (bits & U_RENDERFX16)
		MSG_WriteShort (to->renderfx);

#if KINGPIN
	if ((bits & (U_RENDERFX8|U_RENDERFX16)) == (U_RENDERFX8|U_RENDERFX16))
		MSG_WriteLong (to->renderfx2);
	else if (bits & U_RENDERFX8)
		MSG_WriteByte (to->renderfx2);
	else if (bits & U_RENDERFX16)
		MSG_WriteShort (to->renderfx2);

	if (bits & U_ORIGINDELTA)
	{
		if (bits & U_ORIGIN1)
			MSG_WriteByte ((int)((to->origin[0] - from->origin[0]) * 4) + 128);
		if (bits & U_ORIGIN2)
			MSG_WriteByte ((int)((to->origin[1] - from->origin[1]) * 4) + 128);
		if (bits & U_ORIGIN3)
			MSG_WriteByte ((int)((to->origin[2] - from->origin[2]) * 4) + 128);
	}
	else
#endif
	{
		if (bits & U_ORIGIN1)
			MSG_WriteCoord (to->origin[0]);		
		if (bits & U_ORIGIN2)
			MSG_WriteCoord (to->origin[1]);
		if (bits & U_ORIGIN3)
			MSG_WriteCoord (to->origin[2]);
	}

	if (bits & U_ANGLE1)
		MSG_WriteAngle(to->angles[0]);
	if (bits & U_ANGLE2)
		MSG_WriteAngle(to->angles[1]);
	if (bits & U_ANGLE3)
		MSG_WriteAngle(to->angles[2]);

	if (bits & U_OLDORIGIN)
	{
		MSG_WriteCoord (to->old_origin[0]);
		MSG_WriteCoord (to->old_origin[1]);
		MSG_WriteCoord (to->old_origin[2]);
	}

	if (bits & U_SOUND)
		MSG_WriteByte (to->sound);
#if KINGPIN
	else if (bits & U_SOUND16)
		MSG_WriteShort (to->sound);
#endif

	if (bits & U_EVENT)
		MSG_WriteByte (to->event);

	if (bits & U_SOLID)
	{
#if !KINGPIN
		if (protocol_version >= MINOR_VERSION_R1Q2_32BIT_SOLID)
			MSG_WriteLong (svs.entities[to->number].solid2);
		else
#endif
			MSG_WriteShort (to->solid);
	}

#if KINGPIN
	if (bits & U_SCALE)
	{
		if (MSG_GetWriteProtocol () == PROTOCOL_KPX)
		{
			MSG_WriteFloat (to->scale);
		}
		else
		{
			int sb = (int)((to->scale + 1.0f) * 127.0f);
			if (sb < 0)
				sb = 0;
			else if (sb > 255)
				sb = 255;
			MSG_WriteByte (sb);
		}
	}

	if (bits & U_MODELLIGHT)
	{
		if (MSG_GetWriteProtocol () == PROTOCOL_KPX)
		{
			int cnt = to->model_lighting.num_dir_lights, a;
			if (cnt < 0)
				cnt = 0;
			else if (cnt > MAX_MODEL_DIR_LIGHTS)
				cnt = MAX_MODEL_DIR_LIGHTS;
			MSG_WriteByte (cnt);
			for (a = 0; a < cnt; a++)
				MSG_WriteShort (to->model_lighting.light_indexes[a]);
		}
		else
		{
			MSG_WriteLong (to_lightbits);
		}
	}
#endif
}

// MH: remove entities with number=0 from frame
static void SV_CleanFrameEntities(client_t *client, client_frame_t *frame)
{
	entity_state_t *state;
	int i, j;
	uint32 entmask = client->num_entities - 1;

	for (j = i = 0; i < frame->num_entities; i++)
	{
		state = &client->entities[(frame->first_entity + i) & entmask];
		if (!state->number)
			continue;
		if (i != j)
			client->entities[(frame->first_entity + j) & entmask] = *state;
		j++;
	}

	frame->num_entities = j;
	client->next_entities -= i - j;
	client->invalid_entities += i - j;
}

/*
=============
SV_EmitPacketEntities

Writes a delta update of an entity_state_t list to the message.
=============
*/
static void SV_EmitPacketEntities (client_t *cl, const client_frame_t /*@null@*/*from, client_frame_t *to, sizebuf_t *msg)
{
	const entity_state_t	*oldent;
	entity_state_t			*newent;

	int				oldindex, newindex;
	int				oldnum, newnum;
	int				from_num_entities;
	int				new_entities = 0; // MH: new entity count

	//r1: pointless waste of byte since this is already inside an svc_frame
#if !KINGPIN
	if (cl->protocol != PROTOCOL_R1Q2)
#endif
	{
		MSG_BeginWriting (svc_packetentities);
	}
#ifndef NPROFILE
	else
	{
		svs.proto35BytesSaved++;
#ifdef _DEBUG
		if (MSG_GetLength())
			Sys_DebugBreak ();
#endif
	}
#endif

	if (!from)
		from_num_entities = 0;
	else
		from_num_entities = from->num_entities;

	newindex = 0;
	oldindex = 0;

	uint32			entmask = cl->num_entities - 1;

	newent = NULL;
	oldent = NULL;

	while (newindex < to->num_entities || oldindex < from_num_entities)
	{
		if (newindex >= to->num_entities)
			newnum = 0x7FFFFFFF;
		else
		{
			newent = &cl->entities[(to->first_entity + newindex) & entmask];
			newnum = newent->number;
		}

		if (oldindex >= from_num_entities)
			oldnum = 0x7FFFFFFF;
		else
		{
			//Com_Printf ("server: its in old entities!\n");
			oldent = &cl->entities[(from->first_entity + oldindex) & entmask];
			oldnum = oldent->number;
		}

		//don't send player to self
		//FIXME: need to do this for s.event on self to work etc...
		/*if (newnum == cl->edict->s.number) {
			//Com_Printf ("didn't send edict %d\n", newnum);
			newindex++;
			oldindex++;
			continue;
		}*/

		if (newnum == oldnum)
		{	// delta update from old position
			// because the force parm is false, this will not result
			// in any bytes being emited if the entity has not changed at all
			// note that players are always 'newentities', this updates their oldorigin always
			// and prevents warping

#if KINGPIN
			SV_WriteDeltaEntity (oldent, newent, false, false, false /*((sv.framenum + newnum) % 20)*/, cl->protocol_version); // MH: never use less accurate delta-origins
#else
			SV_WriteDeltaEntity (oldent, newent, false, newent->number <= maxclients->intvalue, cl->protocol, cl->protocol_version);
#endif

			oldindex++;
			newindex++;
			continue;
		}
	
		if (newnum < oldnum)
		{	// this is a new entity, send it from the baseline
			// MH: limit new entities (except players) for reduced frame size
			if (newnum > maxclients->intvalue && ++new_entities > cl->new_entities)
				newent->number = 0;
			else
#if KINGPIN
				SV_WriteDeltaEntity (&cl->lastlines[newnum], newent, true, true, false, cl->protocol_version);
#else
				SV_WriteDeltaEntity (&cl->lastlines[newnum], newent, true, true, cl->protocol, cl->protocol_version);
#endif
			newindex++;
			continue;
		}

		if (newnum > oldnum)
		{	// the old entity isn't present in the new message
#if KINGPIN
			SV_WriteDeltaEntity (oldent, NULL, true, false, false, cl->protocol_version);
#else
			SV_WriteDeltaEntity (oldent, NULL, true, false, cl->protocol, cl->protocol_version);
#endif
			oldindex++;
			continue;
		}
	}

	MSG_WriteShort (0);	// end of packetentities
	MSG_EndWriting (msg);

	// MH: cleanup entities excluded for reduced frame size
	if (new_entities > cl->new_entities)
		SV_CleanFrameEntities(cl, to);

	// MH: update new entity limit
	if (cl->new_entities > new_entities)
		cl->new_entities = new_entities;
}

#define Vec_RangeCap(x,minv,maxv) \
do { \
	if ((x)[0] > (maxv)) (x)[0] = (maxv); else if ((x)[0] < (minv)) (x)[0] = (minv); \
	if ((x)[1] > (maxv)) (x)[1] = (maxv); else if ((x)[1] < (minv)) (x)[1] = (minv); \
	if ((x)[2] > (maxv)) (x)[2] = (maxv); else if ((x)[2] < (minv)) (x)[2] = (minv); \
} while(0)

/*
=============
SV_WritePlayerstateToClient

=============
*/
static int SV_WritePlayerstateToClient (const client_frame_t /*@null@*/*from, client_frame_t *to, sizebuf_t *msg, const client_t *client)
{
	int							i;
	int							pflags;
	static player_state_t		null_playerstate;
	int							statbits;
	int							extraflags;
#if KINGPIN
	int							ps_part_mask = 0;
#endif
	qboolean					enhanced;
	player_state_t			*ps;
	const player_state_t		*ops;
	qboolean					needViewAngleDeltas;

	ps = &to->ps;

	extraflags = 0;
#if KINGPIN
	enhanced = 0;
#else
	enhanced = (client->protocol == PROTOCOL_R1Q2);
#endif

	if (!from)
		ops = &null_playerstate;
	else
		ops = &from->ps;

	//r1: cap to byte range for these
#if !KINGPIN
	Vec_RangeCap (ps->viewoffset, -32, 31.75);
#endif
	Vec_RangeCap (ps->kick_angles, -32, 31.75);

	//r1: fix signed char range errors
	Vec_RangeCap (ps->gunoffset, -32, 31.75);
	Vec_RangeCap (ps->gunangles, -32, 31.75);

	//and these are written as bytes too
	if (ps->blend[0] > 1)
		ps->blend[0] = 1;

	if (ps->blend[1] > 1)
		ps->blend[1] = 1;

	if (ps->blend[2] > 1)
		ps->blend[2] = 1;

	if (ps->blend[3] > 1)
		ps->blend[3] = 1;

	//
	// determine what needs to be sent
	//
	pflags = 0;

	if (ps->pmove.pm_type != ops->pmove.pm_type)
		pflags |= PS_M_TYPE;

	//r1
	if (client->protocol == PROTOCOL_KPX)
	{
		if (to->kpx_pm_origin[0] != (from ? from->kpx_pm_origin[0] : 0)
			|| to->kpx_pm_origin[1] != (from ? from->kpx_pm_origin[1] : 0)
			|| to->kpx_pm_origin[2] != (from ? from->kpx_pm_origin[2] : 0))
		{
			pflags |= PS_M_ORIGIN;
			extraflags |= EPS_PMOVE_ORIGIN2;
		}
		if (to->kpx_pm_velocity[0] != (from ? from->kpx_pm_velocity[0] : 0)
			|| to->kpx_pm_velocity[1] != (from ? from->kpx_pm_velocity[1] : 0)
			|| to->kpx_pm_velocity[2] != (from ? from->kpx_pm_velocity[2] : 0))
		{
			pflags |= PS_M_VELOCITY;
			extraflags |= EPS_PMOVE_VELOCITY2;
		}
	}
	else
	{
		if (ps->pmove.origin[0] != ops->pmove.origin[0] || ps->pmove.origin[1] != ops->pmove.origin[1])
		{
			if (!enhanced)
				extraflags |= EPS_PMOVE_ORIGIN2;

			pflags |= PS_M_ORIGIN;
		}

		if (ps->pmove.origin[2] != ops->pmove.origin[2])
		{
			if (!enhanced)
				pflags |= PS_M_ORIGIN;
			extraflags |= EPS_PMOVE_ORIGIN2;
		}

		//r1
		if (ps->pmove.velocity[0] != ops->pmove.velocity[0] || ps->pmove.velocity[1] != ops->pmove.velocity[1])
		{
			if (!enhanced)
				extraflags |= EPS_PMOVE_VELOCITY2;

			pflags |= PS_M_VELOCITY;
		}

		if (ps->pmove.velocity[2] != ops->pmove.velocity[2])
		{
			if (!enhanced)
				pflags |= PS_M_VELOCITY;
			extraflags |= EPS_PMOVE_VELOCITY2;
		}
	}

	if (ps->pmove.pm_time != ops->pmove.pm_time)
		pflags |= PS_M_TIME;

	if (ps->pmove.pm_flags != ops->pmove.pm_flags)
		pflags |= PS_M_FLAGS;

	if (ps->pmove.gravity != ops->pmove.gravity)
		pflags |= PS_M_GRAVITY;

	if (ps->pmove.delta_angles[0] != ops->pmove.delta_angles[0]
		|| ps->pmove.delta_angles[1] != ops->pmove.delta_angles[1]
		|| ps->pmove.delta_angles[2] != ops->pmove.delta_angles[2] )
		pflags |= PS_M_DELTA_ANGLES;


	/*if (ps->viewoffset[0] != ops->viewoffset[0]
		|| ps->viewoffset[1] != ops->viewoffset[1]
		|| ps->viewoffset[2] != ops->viewoffset[2] )*/

	if (!Vec_RoughCompare (ps->viewoffset, ops->viewoffset))
	{
#if !KINGPIN
		if (!Vec_ByteCompare (ps->viewoffset, ops->viewoffset))
#endif
			pflags |= PS_VIEWOFFSET;
#ifndef NPROFILE
		else
			svs.r1q2OptimizedBytes += 3;
#endif
	}

	needViewAngleDeltas =
#if KINGPIN
		true;
#else
		((client->settings[CLSET_RECORDING]) || client->demofile ||
        (sv_optimize_deltas->intvalue == 1 && client->protocol != PROTOCOL_R1Q2) ||
        (ps->pmove.pm_type >= PM_DEAD) ||
		(sv_optimize_deltas->intvalue == 0));
#endif

	//why are we even sending these back to client? optimize.
	if (needViewAngleDeltas)
	{
		/*qboolean	deltaHack;
	
		if (deltaOptimize)
			deltaHack = (ps->pmove.pm_type >= PM_DEAD && ops->pmove.pm_type < PM_DEAD);
		else
			deltaHack = false;*/

		if (!Float_RoughCompare(ps->viewangles[0], ops->viewangles[0]) || !Float_RoughCompare(ps->viewangles[1], ops->viewangles[1]))
		{
			if (ANGLE2SHORT(ps->viewangles[0]) != ANGLE2SHORT(ops->viewangles[0]) || ANGLE2SHORT(ps->viewangles[1]) != ANGLE2SHORT(ops->viewangles[1]))
			{
				if (!enhanced)
					extraflags |= EPS_VIEWANGLE2;
				pflags |= PS_VIEWANGLES;
			}
#ifndef NPROFILE
			else
			{
				if (!enhanced)
					svs.r1q2OptimizedBytes += 6;
				else
					svs.r1q2OptimizedBytes += 4;
			}
#endif
		}
		
		if (!(extraflags & EPS_VIEWANGLE2) && !Float_RoughCompare(ps->viewangles[2], ops->viewangles[2]))
		{
			if (ANGLE2SHORT(ps->viewangles[2]) != ANGLE2SHORT(ops->viewangles[2]))
			{
				if (!enhanced)
					pflags |= PS_VIEWANGLES;

				extraflags |= EPS_VIEWANGLE2;
			}
#ifndef NPROFILE
			else
			{
				if (!enhanced)
					svs.r1q2OptimizedBytes += 6;
				else
					svs.r1q2OptimizedBytes += 2;
			}
#endif
		}
	}
	else
	{
#ifndef NPROFILE
		if (!Float_RoughCompare(ps->viewangles[0], ops->viewangles[0]) || !Float_RoughCompare(ps->viewangles[1], ops->viewangles[1]))
		{
			if (!enhanced)
				svs.r1q2CustomBytes += 6;
			else
				svs.r1q2CustomBytes += 4;
		}
		if (enhanced && !Float_RoughCompare(ps->viewangles[2], ops->viewangles[2]))
			svs.r1q2CustomBytes += 2;
#endif
		//force no delta if condition changes. this is really nasty...
		//*(int *)&ps->viewangles[0] = ~*(int *)&ps->viewangles[0];
		//*(int *)&ps->viewangles[2] = ~*(int *)&ps->viewangles[2];
		ps->viewangles[0] = ops->viewangles[0];
		ps->viewangles[1] = ops->viewangles[1];
		ps->viewangles[2] = ops->viewangles[2];
	}

	/*if (ps->kick_angles[0] != ops->kick_angles[0]
		|| ps->kick_angles[1] != ops->kick_angles[1]
		|| ps->kick_angles[2] != ops->kick_angles[2] )*/

	if (!Vec_RoughCompare (ps->kick_angles, ops->kick_angles))
	{
		if (!Vec_ByteCompare (ps->kick_angles, ops->kick_angles))
			pflags |= PS_KICKANGLES;
#ifndef NPROFILE
		else
			svs.r1q2OptimizedBytes += 3;
#endif
	}


	/*if (ps->blend[0] != ops->blend[0]
		|| ps->blend[1] != ops->blend[1]
		|| ps->blend[2] != ops->blend[2]
		|| ps->blend[3] != ops->blend[3] )*/

	//we can afford to do this as float load/compares below are relatively expensive
	if (!Float_RoughCompare(ps->blend[0], ops->blend[0]) ||
		!Float_RoughCompare(ps->blend[1], ops->blend[1]) ||
		!Float_RoughCompare(ps->blend[2], ops->blend[2]) ||
		!Float_RoughCompare(ps->blend[3], ops->blend[3]))
	{
#if !KINGPIN
		if (!client->settings[CLSET_NOBLEND] || client->settings[CLSET_RECORDING] || client->demofile)
#endif
		{
			//special range checking here since we aren't *4 any more
			if ((int)(ps->blend[0]*255) != (int)(ops->blend[0]*255) ||
				(int)(ps->blend[1]*255) != (int)(ops->blend[1]*255) ||
				(int)(ps->blend[2]*255) != (int)(ops->blend[2]*255) ||
				(int)(ps->blend[3]*255) != (int)(ops->blend[3]*255))
			{
				pflags |= PS_BLEND;
			}
#ifndef NPROFILE
			else
			{
				svs.r1q2OptimizedBytes += 4;
			}
#endif
		}
#ifndef NPROFILE
		else
		{
			svs.r1q2CustomBytes += 4;
		}
#endif
	}

	if ((int)ps->fov != (int)ops->fov)
		pflags |= PS_FOV;

	if (ps->rdflags != ops->rdflags)
		pflags |= PS_RDFLAGS;

#if !KINGPIN
	if (!client->settings[CLSET_NOGUN] || client->settings[CLSET_RECORDING] || client->demofile)
#endif
	{
		if (ps->gunframe != ops->gunframe)
		{
			pflags |= PS_WEAPONFRAME;
			if (!enhanced)
				extraflags |= EPS_GUNANGLES | EPS_GUNOFFSET;
		}
		// MH: allow gunangles/gunoffset updates without a gunframe change
		if (!(extraflags & EPS_GUNANGLES))
		{
			if (!Vec_ByteCompare(ps->gunangles, ops->gunangles))
			{
				extraflags |= EPS_GUNANGLES;
				if (!enhanced)
				{
					pflags |= PS_WEAPONFRAME;
					extraflags |= EPS_GUNOFFSET;
				}
			}
		}
		if (!(extraflags & EPS_GUNOFFSET))
		{
			if (!Vec_ByteCompare(ps->gunoffset, ops->gunoffset))
			{
				extraflags |= EPS_GUNOFFSET;
				if (!enhanced)
				{
					pflags |= PS_WEAPONFRAME;
					extraflags |= EPS_GUNANGLES;
				}
			}
		}
	}
#ifndef NPROFILE
	else
	{
		if (ps->gunframe != ops->gunframe)
			svs.r1q2CustomBytes++;

		if (!Vec_ByteCompare (ps->gunangles, ops->gunangles))
			svs.r1q2CustomBytes += 3;

		if (!Vec_ByteCompare (ps->gunoffset, ops->gunoffset))
			svs.r1q2CustomBytes += 3;
	}
#endif

#if KINGPIN
	for (i = 0; i < MAX_MODEL_PARTS; i++)
	{
		if (SV_ModelPartDiff (&ps->model_parts[i], &ops->model_parts[i]))
			ps_part_mask |= (1 << i);
	}
	if (ps->gunindex != ops->gunindex || ps_part_mask)
		pflags |= PS_WEAPONINDEX;
#else
	if (ps->gunindex != ops->gunindex)
	{
		if (!client->settings[CLSET_NOGUN] || client->settings[CLSET_RECORDING] || client->demofile)
			pflags |= PS_WEAPONINDEX;
#ifndef NPROFILE
		else
			svs.r1q2CustomBytes++;
#endif
	}
#endif

	//
	// write it
	//

	//r1: pointless waste of byte since this is already inside an svc_frame
	if (!enhanced)
	{
		MSG_BeginWriting (svc_playerinfo);
	}
#ifndef NPROFILE
	else
	{
		svs.proto35BytesSaved++;
#ifdef _DEBUG
		if (MSG_GetLength())
			Sys_DebugBreak ();
#endif
	}
#endif

	MSG_WriteShort (pflags);

	//
	// write the pmove_state_t
	//
	if (pflags & PS_M_TYPE)
		MSG_WriteByte (ps->pmove.pm_type);

	if (pflags & PS_M_ORIGIN)
	{
		if (client->protocol == PROTOCOL_KPX)
		{
			MSG_WriteLong (to->kpx_pm_origin[0]);
			MSG_WriteLong (to->kpx_pm_origin[1]);
			MSG_WriteLong (to->kpx_pm_origin[2]);
		}
		else
		{
			MSG_WriteShort (ps->pmove.origin[0]);
			MSG_WriteShort (ps->pmove.origin[1]);
		}
	}

	//r1
	if (client->protocol != PROTOCOL_KPX)
	{
		if (extraflags & EPS_PMOVE_ORIGIN2)
			MSG_WriteShort (ps->pmove.origin[2]);
#ifndef NPROFILE
		else if (pflags & PS_M_ORIGIN)
			svs.proto35BytesSaved += 2;
#endif
	}

	if (pflags & PS_M_VELOCITY)
	{
		if (client->protocol == PROTOCOL_KPX)
		{
			MSG_WriteLong (to->kpx_pm_velocity[0]);
			MSG_WriteLong (to->kpx_pm_velocity[1]);
			MSG_WriteLong (to->kpx_pm_velocity[2]);
		}
		else
		{
			MSG_WriteShort (ps->pmove.velocity[0]);
			MSG_WriteShort (ps->pmove.velocity[1]);
		}
	}

	//r1
	if (client->protocol != PROTOCOL_KPX)
	{
		if (extraflags & EPS_PMOVE_VELOCITY2)
			MSG_WriteShort (ps->pmove.velocity[2]);
#ifndef NPROFILE
		else if (pflags & PS_M_VELOCITY)
			svs.proto35BytesSaved += 2;
#endif
	}

	if (pflags & PS_M_TIME)
		MSG_WriteByte (ps->pmove.pm_time);

	if (pflags & PS_M_FLAGS)
		MSG_WriteByte (ps->pmove.pm_flags);

	if (pflags & PS_M_GRAVITY)
		MSG_WriteShort (ps->pmove.gravity);

	if (pflags & PS_M_DELTA_ANGLES)
	{
		MSG_WriteShort (ps->pmove.delta_angles[0]);
		MSG_WriteShort (ps->pmove.delta_angles[1]);
		MSG_WriteShort (ps->pmove.delta_angles[2]);
	}

	//
	// write the rest of the player_state_t
	//
	if (pflags & PS_VIEWOFFSET)
	{
		MSG_WriteChar ((int)(ps->viewoffset[0]*4));
		MSG_WriteChar ((int)(ps->viewoffset[1]*4));
#if KINGPIN
		MSG_WriteAngle16 (ps->viewoffset[2]);
#else
		MSG_WriteChar ((int)(ps->viewoffset[2]*4));
#endif
	}

	if (pflags & PS_VIEWANGLES)
	{
		MSG_WriteAngle16 (ps->viewangles[0]);
		MSG_WriteAngle16 (ps->viewangles[1]);
	}

	//r1
	if (extraflags & EPS_VIEWANGLE2)
		MSG_WriteAngle16 (ps->viewangles[2]);	//this one rarely changes
#ifndef NPROFILE
	else if (pflags & PS_VIEWANGLES)
		svs.proto35BytesSaved += 2;
#endif

	if (pflags & PS_KICKANGLES)
	{
		//r1: fixed, these are read as chars on client!
		MSG_WriteChar ((int)(ps->kick_angles[0]*4));
		MSG_WriteChar ((int)(ps->kick_angles[1]*4));
		MSG_WriteChar ((int)(ps->kick_angles[2]*4));
	}

	if (pflags & PS_WEAPONINDEX)
	{
		if (client->protocol == PROTOCOL_KPX)
			MSG_WriteShort (ps->gunindex);
		else
			MSG_WriteByte (ps->gunindex);
#if KINGPIN
		{
			int i;
			MSG_WriteByte (ps_part_mask);
			for (i=0; i<MAX_MODEL_PARTS; i++)
			{
				if (ps_part_mask & (1<<i))
				{
					int c2 = 0;
					if (ps->model_parts[i].modelindex != ops->model_parts[i].modelindex)
						c2 |= 1;
					if (ps->model_parts[i].invisible_objects != ops->model_parts[i].invisible_objects)
						c2 |= 2;
					if (memcmp(&ps->model_parts[i].skinnum, &ops->model_parts[i].skinnum, sizeof(ps->model_parts[i].skinnum)))
						c2 |= 4;
					MSG_WriteByte (c2);
					if (c2 & 1)
					{
						if (client->protocol == PROTOCOL_KPX)
							MSG_WriteShort (ps->model_parts[i].modelindex);
						else
							MSG_WriteByte (ps->model_parts[i].modelindex);
					}
					if (c2 & 2)
						MSG_WriteByte (ps->model_parts[i].invisible_objects);
					if (c2 & 4)
					{
						int i2, c3 = 0;
						for (i2=0; i2<MAX_MODELPART_OBJECTS; i2++)
						{
							if (ps->model_parts[i].skinnum[i2]!=ops->model_parts[i].skinnum[i2])
								c3 |= 1 << i2;
						}
						MSG_WriteByte (c3);
						for (i2=0; i2<MAX_MODELPART_OBJECTS; i2++)
							if (c3 & (1 << i2))
								MSG_WriteByte (ps->model_parts[i].skinnum[i2]);
					}
				}
			}
		}
#endif
	}

	if (pflags & PS_WEAPONFRAME)
	{
		if (client->protocol == PROTOCOL_KPX)
			MSG_WriteShort (ps->gunframe);
		else
			MSG_WriteByte (ps->gunframe);
	}
#ifndef NPROFILE
	else if (extraflags & (EPS_GUNOFFSET | EPS_GUNANGLES))
		svs.proto35BytesSaved++;
#endif

	//r1
	if (extraflags & EPS_GUNOFFSET)
	{
		MSG_WriteChar ((int)(ps->gunoffset[0]*4));
		MSG_WriteChar ((int)(ps->gunoffset[1]*4));
		MSG_WriteChar ((int)(ps->gunoffset[2]*4));
	}
#ifndef NPROFILE
	else if (pflags & PS_WEAPONFRAME)
	{
		svs.proto35BytesSaved += 3;
	}
#endif

	//r1
	if (extraflags & EPS_GUNANGLES)
	{
		MSG_WriteChar ((int)(ps->gunangles[0]*4));
		MSG_WriteChar ((int)(ps->gunangles[1]*4));
		MSG_WriteChar ((int)(ps->gunangles[2]*4));
	}
#ifndef NPROFILE
	else if (pflags & PS_WEAPONFRAME)
	{
		svs.proto35BytesSaved += 3;
	}
#endif

	if (pflags & PS_BLEND)
	{
		//r1: fix byte overflow making this lower than it was supposed to be
		MSG_WriteByte ((int)(ps->blend[0]*255));
		MSG_WriteByte ((int)(ps->blend[1]*255));
		MSG_WriteByte ((int)(ps->blend[2]*255));
		MSG_WriteByte ((int)(ps->blend[3]*255));
	}

	if (pflags & PS_FOV)
		MSG_WriteByte ((int)(ps->fov));

	if (pflags & PS_RDFLAGS)
		MSG_WriteByte (ps->rdflags);

	/*if (pflags & PS_BBOX)
	{
		int j, k;
		int solid;

		i = (int)(ps->maxs[0]/8);
		if (i<1)
			i = 1;
		if (i>31)
			i = 31;

		// z is not symetric
		j = (int)((-ps->mins[2])/8);
		if (j<1)
			j = 1;
		if (j>31)
			j = 31;

		// and z maxs can be negative...
		k = (int)((ps->maxs[2]+32)/8);
		if (k<1)
			k = 1;
		if (k>63)
			k = 63;

		solid = (k<<10) | (j<<5) | i;

		MSG_WriteShort (solid);
	}*/

	// send stats
	statbits = 0;
	for (i=0 ; i<MAX_STATS ; i++)
		if (ps->stats[i] != ops->stats[i])
			statbits |= 1<<i;

	if (!enhanced || statbits)
		extraflags |= EPS_STATS;

	if (extraflags & EPS_STATS)
	{
		MSG_WriteLong (statbits);
		for (i=0 ; i<MAX_STATS ; i++)
			if (statbits & (1<<i) )
				MSG_WriteShort (ps->stats[i]);
	}
#ifndef NPROFILE
	else
	{
		svs.proto35BytesSaved += 4;
	}
#endif

	MSG_EndWriting (msg);

	return extraflags;
}

#if !KINGPIN
void SV_SendPlayerUpdates (int msec_to_next_frame)
{
	client_t		*cl, *target;
	client_frame_t	*frame;
	entity_state_t	*ent;
	int				framenum, i, interval;
	unsigned		requested;
	sizebuf_t		buff;
	byte			playerbuff[1024];
	qboolean		wrote;

	if (!sv_max_player_updates->intvalue)
		return;

	framenum = sv.framenum + sv.randomframe;

	SZ_Init (&buff, playerbuff, sizeof(playerbuff));
	buff.allowoverflow = true;

	for (cl = svs.clients; cl < svs.clients + maxclients->intvalue; cl++)
	{
		if (cl->state != cs_spawned)
			continue;

		if (cl->protocol != PROTOCOL_R1Q2)
			continue;

		requested = cl->settings[CLSET_PLAYERUPDATE_REQUESTS];

		if (!requested)
			continue;

		if (requested > sv_max_player_updates->intvalue)
			requested = sv_max_player_updates->intvalue;

		//due to timer inaccuracies this can happen
		if (cl->player_updates_sent == requested)
			continue;

		requested++;

		interval = 100 / requested; 
		if ((100 - msec_to_next_frame) / interval > cl->player_updates_sent)
		{
			cl->player_updates_sent = (100 - msec_to_next_frame) / interval;

			Com_DPrintf ("sending update to %s (%d for %d)\n", cl->name, msec_to_next_frame, cl->player_updates_sent);

			buff.cursize = 0;
			wrote = false;

			frame = &cl->frames[framenum & SV_ClientUpdateMask (cl)];

			for (i = 0; i < frame->num_entities; i++)
			{
				ent = &cl->entities[(frame->first_entity + i) & (cl->num_entities - 1)];
				if (ent->number <= maxclients->intvalue)
				{
					target = svs.clients + ent->number - 1;
					if (target != cl)
					{
						if (!wrote)
						{
							MSG_BeginWriting (svc_playerupdate);
							MSG_WriteLong (framenum);
							wrote = true;
						}
						MSG_WritePos (target->edict->s.origin);
					}
				}
			}

			if (wrote)
				MSG_EndWriting (&buff);

			if (buff.cursize && !buff.overflowed)
			{
				unsigned	real_sequence;

				//im so very sorry... but we can't let the client know we've received their usercmd
				//until we send out the playerstate to them, or cl prediction screws up since it
				//acts on stuff we've never sent
				real_sequence = cl->netchan.incoming_sequence;
				cl->netchan.incoming_sequence = cl->last_incoming_sequence;
				Netchan_Transmit (&cl->netchan, buff.cursize, buff.data);
				cl->netchan.incoming_sequence = real_sequence;
			}
		}
	}
}
#endif

/*
==================
SV_WriteFrameToClient
==================
*/
void SV_WriteFrameToClient (client_t *client, sizebuf_t *msg)
{
	client_frame_t		*frame, *oldframe;
	int					lastframe, framenum;
	int					extraDataIndex, extraflags, serverByteIndex;
	int					prev_proto;
	const sv_codec_t	*codec = SV_Codec_ForClient (client);
	uint32				max_vis = (uint32)codec->max_visible_entities;
	unsigned int		upd_backup = SV_ClientUpdateBackup (client);
	unsigned int		upd_mask = upd_backup - 1u;

	framenum = sv.randomframe;
	framenum += sv.framenum / client->framediv; // MH: use client's framenum divisor

//Com_Printf ("%i -> %i\n", client->lastframe, sv.framenum);
	// this is the frame we are creating
	frame = &client->frames[framenum & upd_mask];

	// MH: client demo needs to start with a non-delta frame
	if (client->demofile && client->demostart > client->lastframe)
	{
		if (client->demostart > framenum)
			client->demostart = framenum;
		oldframe = NULL;
		lastframe = -1;
	}
	else if (client->lastframe <= 0)
	{	// client is asking for a retransmit
		oldframe = NULL;
		lastframe = -1;
	}
	// MH: use all available frames, and detect too high lastframe (possibly from cl_updaterate changes)
	else if ((unsigned)(framenum - client->lastframe) >= upd_backup)
	{	// client hasn't gotten a good message through in a long time
//		Com_Printf ("%s: Delta request from out-of-date packet.\n", client->name);
		oldframe = NULL;
		lastframe = -1;
	}
	else
	{	// we have a valid message to delta from
		oldframe = &client->frames[client->lastframe & upd_mask];
		// MH: check that we still have the old frame's entities
		if (frame->first_entity - oldframe->first_entity > client->num_entities - max_vis
			|| client->next_entities - oldframe->first_entity > client->num_entities - client->invalid_entities)
		{
			oldframe = NULL;
			lastframe = -1;
		}
		else
			lastframe = client->lastframe;
	}

	/* Wave 2 C3b: Lean recovery anchor when a non-KPX P32 client falls off UPDATE_BACKUP mid-game.
	 * Trims far static props so the uncompressed recovery anchor stays ~450-600 B and restores
	 * clean delta compression in 1 RTT instead of cascading dropped 1380 B nodelta frames! */
	if (!oldframe && client->lastframe > 0 && client->protocol != PROTOCOL_KPX
		&& sv_nodelta_lean && sv_nodelta_lean->intvalue && frame->num_entities > 28)
	{
		uint32	entmask = client->num_entities - 1;
		vec3_t	cl_org;
		int		i, kept_noncrit = 0;

		cl_org[0] = frame->kpx_pm_origin[0] * 0.125f;
		cl_org[1] = frame->kpx_pm_origin[1] * 0.125f;
		cl_org[2] = frame->kpx_pm_origin[2] * 0.125f;

		for (i = 0; i < frame->num_entities; i++)
		{
			entity_state_t *st = &client->entities[(frame->first_entity + i) & entmask];
			edict_t *ent = EDICT_NUM (st->number);
			qboolean crit = (st->number <= maxclients->intvalue
				|| (st->effects & (EF_ROCKET | EF_GRENADE))
				|| st->event
#if KINGPIN
				|| (st->renderfx2 & RF2_FLAMETHROWER)
#endif
				|| ent->solid == SOLID_BSP);
			if (crit)
				continue;
			{
				vec3_t dv;
				VectorSubtract (st->origin, cl_org, dv);
				if (DotProduct (dv, dv) < (1024.0f * 1024.0f) && kept_noncrit < 12)
				{
					kept_noncrit++;
					continue;
				}
			}
			st->number = 0;
		}
		SV_CleanFrameEntities (client, frame);
	}

#if KINGPIN
	// MH: workaround for facing ceiling/floor after spawning/teleporting bug in client
	if (client->protocol_version <= 121 && !client->patched && oldframe && abs(frame->ps.pmove.delta_angles[0] - oldframe->ps.pmove.delta_angles[0]) > 0x8000 && !frame->ps.viewangles[0])
	{
		MSG_BeginWriting(svc_stufftext);
		MSG_WriteString("centerview\n");
		MSG_EndWriting(msg);
	}
#endif

	serverByteIndex = msg->cursize;
	SZ_WriteByte (msg, 0);

#if !KINGPIN
	//pack pack pack....
	if (client->protocol == PROTOCOL_R1Q2)
	{
		uint32		offset;
		uint32		encodedFrame;

		//we don't need full 32bits for framenum - 27 gives enough for 155 days on the same map :)
		//could even go lower if we need more bits later
		encodedFrame = framenum & 0x07FFFFFF;

		if (lastframe == -1)
			offset = 31;		//special case
		else
			offset = framenum - lastframe;

		//first 5 bits of framenum = offset for delta
		encodedFrame += (offset << 27);

		SZ_WriteLong (msg, encodedFrame);
#ifndef NPROFILE
		svs.proto35BytesSaved += 4;
#endif
	}
	else
#endif
	{
		SZ_WriteLong (msg, framenum);
		SZ_WriteLong (msg, lastframe);	// what we are delta'ing from
	}
	extraDataIndex = msg->cursize;
	SZ_WriteByte (msg, 0);
	//SZ_WriteByte (msg, client->surpressCount);	// rate dropped packets
	

	// send over the areabits
	SZ_WriteByte (msg, frame->areabytes);
	SZ_Write (msg, frame->areabits, frame->areabytes);

	prev_proto = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (client->protocol);

	// delta encode the playerstate
	extraflags = SV_WritePlayerstateToClient (oldframe, frame, msg, client);

	msg->data[serverByteIndex] = svc_frame;
	msg->data[extraDataIndex] = client->surpressCount;

	client->surpressCount = 0;

	// delta encode the entities
	SV_EmitPacketEntities (client, oldframe, frame, msg);
	MSG_SetWriteProtocol (prev_proto);
} 


/*
=============================================================================

Build a client frame structure

=============================================================================
*/

static byte		*fatpvs;
static int		fatpvs_cap;

static sv_tick_ent_t	*sv_tick_ents = NULL;
static int				sv_tick_ents_cap = 0;
static int				sv_tick_ents_count = 0;
static int				sv_tick_ents_frame = -1;
static int				sv_tick_ents_spawncount = -1;
static qboolean			sv_tick_team_outline_pvs = false;

void SV_PurgeTickEntities (void)
{
	free (sv_tick_ents);
	sv_tick_ents = NULL;
	sv_tick_ents_cap = 0;
	sv_tick_ents_count = 0;
	sv_tick_ents_frame = -1;
	SV_ResetMoverTrack ();
}

void SV_Ents_PurgeTransient (void)
{
	free (fatpvs);
	fatpvs = NULL;
	fatpvs_cap = 0;
	SV_PurgeTickEntities ();
}

const sv_tick_ent_t *SV_GetTickEntities (int *out_count)
{
	if (out_count)
		*out_count = sv_tick_ents_count;
	return sv_tick_ents;
}

/*
============
SV_FatPVS

The client will interpolate the view position,
so we can't use a single PVS point
===========
*/
static void SV_FatPVS (vec3_t org)
{
	int		leafs[64];
	int		i, j, count;
	int		longs;
	byte	*src;
	vec3_t	mins, maxs;

	mins[0] = org[0] - 8;
	maxs[0] = org[0] + 8;
	mins[1] = org[1] - 8;
	maxs[1] = org[1] + 8;
	mins[2] = org[2] - 8;
	maxs[2] = org[2] + 8;

	count = CM_BoxLeafnums (mins, maxs, leafs, 64, NULL);
	if (count < 1)
		Com_Error (ERR_FATAL, "SV_FatPVS: count < 1");
	longs = (CM_NumClusters+31)>>5;
	if (longs < 1)
		longs = 1;
	if ((longs << 2) > fatpvs_cap)
	{
		int		newcap = (longs << 2);
		byte	*p = (byte *)realloc (fatpvs, (size_t)newcap);
		if (!p)
			Com_Error (ERR_FATAL, "SV_FatPVS: out of memory");
		fatpvs = p;
		fatpvs_cap = newcap;
	}

	// convert leafs to clusters
	for (i=0 ; i<count ; i++)
		leafs[i] = CM_LeafCluster(leafs[i]);

	memcpy (fatpvs, CM_ClusterPVS(leafs[0]), longs<<2);
	// or in all the other leaf bits
	for (i=1 ; i<count ; i++)
	{
		for (j=0 ; j<i ; j++)
			if (leafs[i] == leafs[j])
				break;
		if (j != i)
			continue;		// already have the cluster we want
		src = CM_ClusterPVS(leafs[i]);
		for (j=0 ; j<longs ; j++)
			((int32 *)fatpvs)[j] |= ((int32 *)src)[j];
	}
}

const byte *SV_ComputeFatPVS (vec3_t org)
{
	SV_FatPVS (org);
	return fatpvs;
}

// MH: get the predicted position for a client after some time
static float SV_PredictClientPosition(const edict_t *ent, float time, vec3_t out)
{
	int i;
	vec3_t start, vel;
	trace_t	trace;

	for (i = 0; i < 3; i++)
		vel[i] = ent->client->ps.pmove.velocity[i] * 0.125f;
	if (vel[2] < 0 && (ent->client->ps.pmove.pm_flags & PMF_ON_GROUND))
		vel[2] = 0; // ignore gravity when on ground
	FastVectorCopy(ent->s.origin, start);
	VectorMA(start, time, vel, out);

	// MH: check for an obstacle
	trace = SV_Trace(start, (vec_t*)ent->mins, (vec_t*)ent->maxs, out, NULL, CONTENTS_SOLID);
	if (trace.fraction < 1)
	{
		// MH: slide along the obstacle
		PM_ClipVelocity(vel, trace.plane.normal, vel, 1.01f);
		for (i = 0; i < 3; i++)
			out[i] = trace.endpos[i] + vel[i] * time * (1 - trace.fraction);
		trace = SV_Trace(trace.endpos, (vec_t*)ent->mins, (vec_t*)ent->maxs, out, NULL, CONTENTS_SOLID);
		FastVectorCopy(trace.endpos, out);
	}

	// return the distance moved
	VectorSubtract(out, start, start);
	return VectorLength(start);
}

/* Per-tick symmetric eye-to-eye positive visibility cache (A->B clear implies B->A clear). */
#define SV_EYE_CACHE_MAX	64
static int		vis_eye_cache_frame = -1;
static byte		vis_eye_cache[SV_EYE_CACHE_MAX][SV_EYE_CACHE_MAX];

static qboolean SV_TraceCornerVisible (vec3_t start, vec3_t end)
{
	trace_t	trace;
#if KINGPIN
	int		j;
#endif

	trace = SV_TraceSolidLine (start, end, NULL);
	if (trace.fraction == 1.0f)
		return true;

#if KINGPIN
	// MH: handle see-thru obstacles
	j = 0;
	while ((trace.contents & CONTENTS_ALPHA) || (trace.ent && (trace.ent->s.renderfx2 & RF2_SURF_ALPHA)))
	{
		trace = SV_TraceSolidLine (trace.endpos, end, trace.ent);
		if (trace.fraction == 1.0f)
			return true;
		if (!trace.fraction || ++j == 8)
			break;
	}
#endif
	return false;
}

// MH: don't bother predict the entity's position now that its hidden position is retained and restored when visible
static qboolean SV_CheckPlayerVisible(client_t *viewer, vec3_t start, const edict_t *ent, qboolean fullCheck)
{
	int		i;
	vec3_t	ends[9];
	vec3_t	entOrigin;
	int		num;
	int		hint = 0;
	int		viewer_idx = -1, target_idx = -1;
	qboolean use_eye_cache = false;

	if (fullCheck && viewer && viewer->state == cs_spawned
		&& viewer->edict && viewer->edict->client
		&& !(viewer->edict->svflags & SVF_NOCLIENT)
		&& ent->client && !(ent->svflags & SVF_NOCLIENT)
		&& !AntiLag_IsActive ())
	{
		viewer_idx = (int)(viewer - svs.clients);
		target_idx = ent->s.number - 1;
		if (viewer_idx >= 0 && viewer_idx < maxclients->intvalue && viewer_idx < SV_EYE_CACHE_MAX
			&& target_idx >= 0 && target_idx < maxclients->intvalue && target_idx < SV_EYE_CACHE_MAX
			&& viewer_idx != target_idx
			&& svs.clients[target_idx].state == cs_spawned
			&& svs.clients[target_idx].edict == ent
			&& (!(svs.game_features & GMF_CLIENTNUM)
				|| ((viewer->edict->client->clientNum < 0 || viewer->edict->client->clientNum == viewer_idx)
					&& (ent->client->clientNum < 0 || ent->client->clientNum == target_idx))))
		{
			qboolean viewer_eye_in_box = true;
			for (i = 0; i < 3; i++)
			{
				float vmin = viewer->edict->s.origin[i] + viewer->edict->mins[i];
				float vmax = viewer->edict->s.origin[i] + viewer->edict->maxs[i];
				if (start[i] < vmin || start[i] > vmax)
				{
					viewer_eye_in_box = false;
					break;
				}
			}
			if (viewer_eye_in_box)
			{
				use_eye_cache = true;
				if (vis_eye_cache_frame != sv.framenum)
				{
					memset (vis_eye_cache, 0, sizeof(vis_eye_cache));
					vis_eye_cache_frame = sv.framenum;
				}
				if (vis_eye_cache[viewer_idx][target_idx])
					return true;
			}
		}
	}

	// symmetric eye-to-eye fast test: if clear (and target eye lies inside target bbox), cache (A,B) and (B,A)
	if (use_eye_cache)
	{
		vec3_t target_eye;
		qboolean target_eye_in_box = true;
		for (i = 0; i < 3; i++)
		{
			float tmin = ent->s.origin[i] + ent->mins[i];
			float tmax = ent->s.origin[i] + ent->maxs[i];
			target_eye[i] = ent->client->ps.pmove.origin[i] * 0.125f + ent->client->ps.viewoffset[i];
			if (target_eye[i] < tmin || target_eye[i] > tmax)
				target_eye_in_box = false;
		}
		if (target_eye_in_box && SV_TraceCornerVisible (start, target_eye))
		{
			vis_eye_cache[viewer_idx][target_idx] = 1;
			vis_eye_cache[target_idx][viewer_idx] = 1;
			return true;
		}
	}

	FastVectorCopy (ent->s.origin, entOrigin);
	FastVectorCopy (entOrigin, ends[0]);

	// MH: get mid-point
	ends[0][0] += (ent->mins[0]+ent->maxs[0])/2;
	ends[0][1] += (ent->mins[1]+ent->maxs[1])/2;
	ends[0][2] += (ent->mins[2]+ent->maxs[2])/2;

	if ( fullCheck )
	{
		for (i = 1; i < 9; i++)
			FastVectorCopy (entOrigin, ends[i]);

		ends[1][0] += ent->mins[0];
		ends[2][0] += ent->mins[0];
		ends[3][0] += ent->mins[0];
		ends[4][0] += ent->mins[0];
		ends[1][1] += ent->maxs[1];
		ends[2][1] += ent->maxs[1];
		ends[3][1] += ent->mins[1];
		ends[4][1] += ent->mins[1];
		ends[1][2] += ent->maxs[2];
		ends[2][2] += ent->mins[2];
		ends[3][2] += ent->maxs[2];
		ends[4][2] += ent->mins[2];

		ends[5][0] += ent->maxs[0];
		ends[6][0] += ent->maxs[0];
		ends[7][0] += ent->maxs[0];
		ends[8][0] += ent->maxs[0];
		ends[5][1] += ent->maxs[1];
		ends[6][1] += ent->maxs[1];
		ends[7][1] += ent->mins[1];
		ends[8][1] += ent->mins[1];
		ends[5][2] += ent->maxs[2];
		ends[6][2] += ent->mins[2];
		ends[7][2] += ent->maxs[2];
		ends[8][2] += ent->mins[2];

		num = 9;
	}
	else
	{
		// MH: check the top too when not doing all corners
		ends[1][0] = ends[0][0];
		ends[1][1] = ends[0][1];
		ends[1][2] = entOrigin[2] + ent->maxs[2];

		num = 2;
	}

	// temporal coherence: test the last-visible corner first
	if (viewer && fullCheck)
	{
		hint = viewer->awh_last_corner[ent->s.number & 63];
		if (hint > 0 && hint < num)
		{
			if (SV_TraceCornerVisible (start, ends[hint]))
				return true;
		}
		else
			hint = 0;
	}

	for (i = 0; i < num; i++)
	{
		if (hint && i == hint)
			continue;
		if (SV_TraceCornerVisible (start, ends[i]))
		{
			if (viewer && fullCheck)
				viewer->awh_last_corner[ent->s.number & 63] = (byte)i;
			return true;
		}
	}

	return false;
}

#ifdef KPX_ENABLE_VISUAL_ARMOR
static unsigned int SV_ArmorWearCodeFromStat (int raw)
{
	int	v, base;

	if (raw > 0 && raw < 1024)
	{
		v = raw;
		base = 1;
	}
	else if (raw > 1024 && raw < 2000)
	{
		v = raw - 1024;
		base = 4;
	}
	else
		return 0;

	if (v >= 67)
		return (unsigned int)base;
	if (v >= 34)
		return (unsigned int)(base + 1);
	return (unsigned int)(base + 2);
}
#endif

static int SV_TeamFromSkinString (const char *skin_cs)
{
	const char	*p, *slash;
	const char	*body, *legs;

	if (!skin_cs || !skin_cs[0])
		return 0;
	p = strchr (skin_cs, '\\');
	if (!p)
		return 0;
	slash = strchr (p + 1, '/');
	if (!slash || strlen (slash) < 12)
		return 0;

	body = slash + 5;
	legs = slash + 9;

	if (legs[0] == '0' && legs[1] == '5' && legs[2] >= '6' && legs[2] <= '8')
		return 1;
	if (legs[0] == '0' && legs[1] == '3' && legs[2] >= '0' && legs[2] <= '3')
		return 2;
	if (body[0] == '0' && body[1] == '5' && body[2] >= '6' && body[2] <= '8')
		return 1;
	if (body[0] == '0' && body[1] == '9' && body[2] == '1')
		return 1;
	if (body[0] == '0' && body[1] == '3' && (body[2] == '0' || body[2] == '1' || body[2] == '2' || body[2] == '5'))
		return 2;
	return 0;
}

/*
=============
SV_PrepareTickEntities

Build the shared canonical per-tick entity prep table ONCE before iterating
over clients in SV_SendClientMessages (~32 KB for 1024 active edicts).
=============
*/
void SV_PrepareTickEntities (void)
{
	int			e, num_edicts, max_cl, cs_ps;
	qboolean	is_crash_srv, teamplay_on;
#ifdef KPX_ENABLE_VISUAL_ARMOR
	qboolean	visual_armor_on;
#endif

	if (sv.state != ss_game || !ge || !ge->edicts || !maxclients)
	{
		sv_tick_ents_count = 0;
		return;
	}

	if (sv_tick_ents_frame == sv.framenum && sv_tick_ents_spawncount == svs.spawncount && sv_tick_ents)
		return;

	num_edicts = ge->num_edicts;
	if (num_edicts < 1)
	{
		sv_tick_ents_count = 0;
		return;
	}

	if (num_edicts > sv_tick_ents_cap)
	{
		int newcap = (num_edicts + 255) & ~255;
		sv_tick_ent_t *grown = (sv_tick_ent_t *)realloc (sv_tick_ents, (size_t)newcap * sizeof(sv_tick_ent_t));
		if (!grown)
			Com_Error (ERR_FATAL, "SV_PrepareTickEntities: out of memory (%d)", newcap);
		sv_tick_ents = grown;
		sv_tick_ents_cap = newcap;
	}

	/* Wave 2 Part 1 CPU win: cache cvar pointers once per map instead of 6 Cvar_FindVar scans/tick */
	{
		static int		s_prep_spawncount = -1;
		static qboolean	s_is_crash_srv = false;
		static cvar_t	*s_cv_crash_outline = NULL;
		static cvar_t	*s_cv_sv_outline = NULL;
		static cvar_t	*s_cv_visual_armor = NULL;
		static cvar_t	*s_cv_teamplay = NULL;

		if (s_prep_spawncount != svs.spawncount)
		{
			s_prep_spawncount = svs.spawncount;
			s_is_crash_srv = (KP_Vote_IsCrashGamedir (Cvar_VariableString ("game"))
				|| KP_Vote_IsCrashGamedir (Cvar_VariableString ("gamedir"))) ? true : false;
			s_cv_crash_outline = Cvar_FindVar ("crash_team_outline");
			s_cv_sv_outline = Cvar_FindVar ("sv_team_outline");
			s_cv_visual_armor = Cvar_FindVar ("sv_visual_armor");
			s_cv_teamplay = Cvar_FindVar ("teamplay");
		}
		is_crash_srv = s_is_crash_srv;
		sv_tick_team_outline_pvs = is_crash_srv
			? (s_cv_crash_outline && s_cv_crash_outline->value != 0.0f)
			: (s_cv_sv_outline && s_cv_sv_outline->value != 0.0f);
#ifdef KPX_ENABLE_VISUAL_ARMOR
		visual_armor_on = (s_cv_visual_armor && s_cv_visual_armor->value != 0.0f) ? true : false;
#endif
		teamplay_on = (!is_crash_srv && s_cv_teamplay && s_cv_teamplay->value != 0.0f) ? true : false;
	}
	max_cl = maxclients->intvalue;
	cs_ps = sv.kpx_active ? (int)sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;

	memset (&sv_tick_ents[0], 0, sizeof(sv_tick_ents[0]));
	sv_tick_ents[0].skip_all = 1;

	for (e = 1; e < num_edicts; e++)
	{
		edict_t			*ent = EDICT_NUM (e);
		sv_tick_ent_t	*te = &sv_tick_ents[e];
		uint32			rf2_fb = 0;
		uint32			tbit = (uint32)ent->s.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);

		te->skip_all = 0;
		te->is_player = 0;
		te->alive_player = 0;
		te->team = 0;
		te->rf2_fallback = 0;
		te->team_bit = tbit;
		FastVectorCopy (ent->absmin, te->absmin);
		FastVectorCopy (ent->absmax, te->absmax);

		if (ent->svflags & SVF_NOCLIENT)
		{
			te->skip_all = 1;
			continue;
		}
		if (!ent->inuse && sv_entity_inuse_hack->intvalue)
		{
			te->skip_all = 1;
			continue;
		}

		if (e <= max_cl && ent->inuse && ent->client)
		{
			te->is_player = 1;
			if (ent->client->ps.stats[STAT_HEALTH] > 0)
			{
				te->alive_player = 1;
				if (ent->s.modelindex == 255 || ent->s.num_parts > 0)
				{
#ifdef KPX_ENABLE_VISUAL_ARMOR
					if (visual_armor_on
						&& ((uint32)ent->s.renderfx2 & (RF2_ARMOR_HEAD_MASK | RF2_ARMOR_BODY_MASK | RF2_ARMOR_LEGS_MASK)) == 0)
					{
						unsigned int ah = SV_ArmorWearCodeFromStat (ent->client->ps.stats[STAT_ARMOR1]);
						unsigned int ab = SV_ArmorWearCodeFromStat (ent->client->ps.stats[STAT_ARMOR2]);
						unsigned int al = SV_ArmorWearCodeFromStat (ent->client->ps.stats[STAT_ARMOR3]);
						if (ah || ab || al)
						{
							rf2_fb |= (ah << RF2_ARMOR_HEAD_SHIFT)
								| (ab << RF2_ARMOR_BODY_SHIFT)
								| (al << RF2_ARMOR_LEGS_SHIFT);
						}
					}
#endif
					if (teamplay_on && tbit == 0)
					{
						int t = 0;
						if (svs.game_features & GMF_CLIENTTEAM)
							t = ent->client->team;
						if (t != 1 && t != 2 && sv.configstrings)
							t = SV_TeamFromSkinString (sv.configstrings[cs_ps + (e - 1)]);
						if (t == 1)
						{
							rf2_fb |= RF2_TEAM1;
							tbit = RF2_TEAM1;
							te->team = 1;
						}
						else if (t == 2)
						{
							rf2_fb |= RF2_TEAM2;
							tbit = RF2_TEAM2;
							te->team = 2;
						}
					}
				}
			}
			if (!te->team)
			{
				if (tbit & RF2_TEAM1)
					te->team = 1;
				else if (tbit & RF2_TEAM2)
					te->team = 2;
			}
			te->rf2_fallback = rf2_fb;
			te->team_bit = tbit;
		}
	}

	sv_tick_ents_count = num_edicts;
	sv_tick_ents_frame = sv.framenum;
	sv_tick_ents_spawncount = svs.spawncount;
}

/*
=============
SV_BuildClientFrame

Decides which entities are going to be visible to the client, and
copies off the playerstat and areabits.
=============
*/
void SV_BuildClientFrame (client_t *client)
{
	int						e, i, j;
	vec3_t					org;
	edict_t					*ent;
	const edict_t			*clent;
	client_frame_t			*frame;
	entity_state_t			*state;
	const sv_codec_t		*codec;
	int						max_vis, collect_cap, max_edicts, es_cap;
	uint32					cl_team_bit;
	qboolean				allow_outline;

	int						l;
	int						clientarea, clientcluster;
	int						leafnum, framenum;
	const byte				*clientphs;
	const byte				*bitvector;

	// *********** NiceAss Start ************
	qboolean	visible;
	vec3_t		start;
	// ***********  NiceAss End  ************

	// MH: predicted position stuff
	vec3_t					pred_start;
	int						got_pred = 0;

	// MH: was hidden in the last frame?
	byte					was_hidden;
	uint32					entmask;
	uint64					prev_vis[(KPX_DEFAULT_MAX_EDICTS + 63) / 64];

	clent = client->edict;
	if (!clent->client || !client->entity_state)
		return;		// not in game yet

	codec = SV_Codec_ForClient (client);
	max_vis = codec->max_visible_entities;
	collect_cap = (max_vis == 128) ? 192 : (max_vis + 64);
	max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	if (max_edicts > KPX_DEFAULT_MAX_EDICTS)
		max_edicts = KPX_DEFAULT_MAX_EDICTS;
	es_cap = client->entity_state_count > 0 ? client->entity_state_count : MAX_EDICTS;

	/* Ensure shared per-tick prep array is populated for this frame */
	SV_PrepareTickEntities ();

	entmask = client->num_entities - 1;

	// this is the frame we are creating

	framenum = sv.randomframe;
	framenum += sv.framenum / client->framediv; // MH: use client's framenum divisor

	{
		unsigned int upd_mask = SV_ClientUpdateMask (client);
		frame = &client->frames[framenum & upd_mask];

		// O(1) lookup bitset for entities visible in the previous frame
		memset (prev_vis, 0, (size_t)((max_edicts + 63) / 64) * sizeof(uint64));
		{
			client_frame_t *oldframe = &client->frames[(framenum - 1) & upd_mask];
			for (i = 0; i < oldframe->num_entities; i++)
			{
				int oldnum = client->entities[(oldframe->first_entity + i) & entmask].number;
				if ((unsigned)oldnum < (unsigned)max_edicts)
					prev_vis[oldnum >> 6] |= (uint64)1ULL << (oldnum & 63);
			}
		}
	}

	frame->senttime = curtime; // save it for ping calc later (MH: using wall clock (not server time))

	// find the client's PVS
	SV_GetClientPmoveEx (clent, frame->kpx_pm_origin, frame->kpx_pm_velocity);
	for (i=0 ; i<3 ; i++)
	{
		org[i] = frame->kpx_pm_origin[i]*0.125f + clent->client->ps.viewoffset[i];
	}

	leafnum = CM_PointLeafnum (org);
	clientarea = CM_LeafArea (leafnum);
	clientcluster = CM_LeafCluster (leafnum);

	// calculate the visible areas
	frame->areabytes = CM_WriteAreaBits (frame->areabits, clientarea);

	// grab the current player_state_t
	frame->ps = clent->client->ps;

	SV_FatPVS (org);
	clientphs = CM_ClusterPHS (clientcluster);

	// build up the list of visible entities
	frame->num_entities = 0;
	frame->first_entity = client->next_entities;

#if KINGPIN
	// MH: don't send any entities if disabled by game DLL
	if ((svs.game_features & GMF_CLIENTNOENTS) && clent->client->noents)
		return;
#endif

	// MH: apply antilag for eyecam spectators so they see what their target is aiming at
	if ((svs.game_features & GMF_CLIENTNUM) && clent->client->clientNum >= 0 && sv_antilag->intvalue && sv_antilagspec->intvalue)
		AntiLag_Start(EDICT_NUM(clent->client->clientNum + 1), true);

	allow_outline = (codec->allow_team_outline_pvs && client->has_kpxopts && sv_tick_team_outline_pvs) ? true : false;
	cl_team_bit = (uint32)clent->s.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
	if (!cl_team_bit && clent->s.number > 0 && clent->s.number < sv_tick_ents_count)
		cl_team_bit = sv_tick_ents[clent->s.number].team_bit;

	for (e=1 ; e<ge->num_edicts && e<es_cap ; e++)
	{
		qboolean keep_team_outline = false;
		const sv_tick_ent_t *te = (e < sv_tick_ents_count) ? &sv_tick_ents[e] : NULL;
		ent = EDICT_NUM(e);

		// MH: was hidden in the last frame?
		was_hidden = client->entity_state[e].hidden;
		client->entity_state[e].hidden = 0;

		// ignore ents without visible models
		if (te ? te->skip_all : ((ent->svflags & SVF_NOCLIENT) != 0))
			continue;

		// ignore ents without visible models unless they have an effect
		if (!ent->s.modelindex && !ent->s.num_parts && !ent->s.effects && !ent->s.sound
			&& !ent->s.event && !client->entity_state[e].event && !client->entity_state[e].muzzleflash)
			continue;

		if (!ent->inuse)
		{
			if (sv_gamedebug->intvalue)
				Com_Printf ("GAME WARNING: Entity %d is marked as unused but still contains state and thus may be sent to clients!\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, e);

			if (sv_entity_inuse_hack->intvalue)
				continue;
		}

		// KPX: replicate alive same-team teammates across PVS walls ONLY for KPX clients with kpxopts=1
		if (allow_outline && cl_team_bit && ent != clent && te && te->alive_player
			&& ent->solid == SOLID_BBOX && te->team_bit == cl_team_bit)
		{
			keep_team_outline = true;
		}

		// ignore if not touching a PV leaf
		if (ent != clent && !keep_team_outline)
		{
			// check area
			if (!CM_AreasConnected (clientarea, ent->areanum))
			{	// doors can legally straddle two areas, so
				// we may need to check another one
				if (!ent->areanum2
					|| !CM_AreasConnected (clientarea, ent->areanum2))
					continue;		// blocked by a door
			}

			// beams just check one point for PHS
			if (ent->s.renderfx & RF_BEAM)
			{
				l = ent->clusternums[0];
				if ( !(clientphs[l >> 3] & (1 << (l&7) )) )
					continue;
			}
			else
			{
				// FIXME: if an ent has a model and a sound, but isn't
				// in the PVS, only the PHS, clear the model

				//r1: will this even happen? ent->s.sound attenuates rapidly, it's very unlikely
				//something with a sound and not in PVS would still be hearable...

				/*if (ent->s.sound)
				{
					bitvector = fatpvs;	//clientphs;
				}
				else*/
					bitvector = fatpvs;

				if (ent->num_clusters == -1)
				{	// too many leafs for individual check, go by headnode
					if (!CM_HeadnodeVisible (ent->headnode, bitvector))
						continue;
				}
				else
				{	// check individual leafs
					for (i=0 ; i < ent->num_clusters ; i++)
					{
						l = ent->clusternums[i];
						if (bitvector[l >> 3] & (1 << (l&7) ))
							break;
					}
					if (i == ent->num_clusters)
						continue;		// not visible
				}

#if KINGPIN
				if (!ent->s.modelindex && !ent->s.num_parts) // KP doesn't check sound/effects/event - should it?
#else
				if (ent->s.sound && !ent->s.modelindex && !ent->s.effects && !ent->s.event)
#endif
				{	
					// don't send sounds if they will be attenuated away
					vec3_t	delta;
					float	len;

					VectorSubtract (org, ent->s.origin, delta);
					len = VectorLength (delta);
					if (len > 400)
						continue;
				}
			}
		}

		visible = true;

		if (svs.game_features & GMF_CLIENTNUM)
		{
			//send player to himself when he's current POV, but not otherwise
			if (e == clent->client->clientNum + 1 && clent != ent)
				visible = false;
		}

		// MH: exclude entities that shouldn't be visible, except for spectators (KPX: keep same-team wall-outline teammates)
		if (visible && !keep_team_outline && sv_antiwallhack->intvalue > 0 && !(sv_antiwallhack->intvalue == 1 && !ent->client)
			&& clent != ent && !(clent->svflags & SVF_NOCLIENT) && ent->solid != SOLID_BSP && ent->solid != SOLID_NOT
			&& !((ent->svflags & SVF_DEADMONSTER) && !was_hidden)) // MH: keep dead bodies because their bbox may be too small
		{
			// *********** NiceAss Start ************
			FastVectorCopy (org, start);
			visible = SV_CheckPlayerVisible (client, start, ent, true);
		
			if (!visible)
			{
				// If the first direct check didn't see the player, check a little ahead
				// of yourself based on your current velocity, lag, frame update speed (100ms). 
				// This will compensate for clients predicting where they will be due to lag
				// (cl_predict)

				// MH: calculate client's predicted position only once and don't recheck if they haven't moved
				if (!got_pred)
				{
					int cfps = (int)client->settings[CLSET_FPS];
					int sfps_v = sv_fps->intvalue > 0 ? sv_fps->intvalue : 10;
					int fdiv_v = client->framediv > 0 ? client->framediv : 1;
					float lookahead;
					if (cfps <= 0)
					{
						/* Wave 2 A1/A5: fix Stock 1.21 cfps fallback (sfps / framediv, not sfps!) */
						cfps = sfps_v / fdiv_v;
						if (cfps < 1)
							cfps = 1;
					}
					// MH: look ahead the number of frames nearest their ping (rounded up)
					lookahead = (float)ceil(clent->client->ping / 1000.f * cfps) / cfps;
					if (SV_PredictClientPosition(clent, lookahead, pred_start) >= 1)
					{
						VectorAdd(pred_start, clent->client->ps.viewoffset, pred_start);
						got_pred = 1;
					} else
						got_pred = -1;
				}
				if (got_pred > 0)
					visible = SV_CheckPlayerVisible(client, pred_start, ent, false);

				/* Wave 2 A5: Target-peeker horizontal velocity lookahead (wall-clipped so stationary behind-wall enemies NEVER leak!) */
				if (!visible && ent->client && sv_antiwallhack_peeker && sv_antiwallhack_peeker->intvalue > 0)
				{
					vec3_t tvel, tpred;
					float hspd_sq;
					tvel[0] = ent->client->ps.pmove.velocity[0] * 0.125f;
					tvel[1] = ent->client->ps.pmove.velocity[1] * 0.125f;
					tvel[2] = 0.0f;
					hspd_sq = tvel[0] * tvel[0] + tvel[1] * tvel[1];
					if (hspd_sq >= (40.0f * 40.0f))
					{
						int sfps_v = sv_fps->intvalue > 0 ? sv_fps->intvalue : 10;
						int tick_ms_v = (1000 * (client->framediv > 0 ? client->framediv : 1)) / sfps_v;
						int ping_v = client->ping_net_ms > 0 ? client->ping_net_ms : clent->client->ping;
						int max_la = sv_antiwallhack_peeker->intvalue;
						int la_ms = (ping_v / 2) + tick_ms_v;
						trace_t ttr;
						if (max_la > 150)
							max_la = 150;
						if (la_ms < 25)
							la_ms = 25;
						if (la_ms > max_la)
							la_ms = max_la;
						VectorMA (ent->s.origin, la_ms * 0.001f, tvel, tpred);
						ttr = SV_Trace (ent->s.origin, ent->mins, ent->maxs, tpred, NULL, CONTENTS_SOLID);
						VectorAdd (ttr.endpos, ent->client->ps.viewoffset, tpred);
						if (SV_TraceCornerVisible (start, tpred)
							|| (got_pred > 0 && SV_TraceCornerVisible (pred_start, tpred)))
							visible = true;
					}
				}

				// MH: keep the entity for an extra frame while they move out of view
				if (!visible && !was_hidden)
				{
					if (prev_vis[e >> 6] & ((uint64)1ULL << (e & 63)))
					{
						visible = true;
						client->entity_state[e].hidden = 1; // not really hidden but prevents another frame after this one
					}
				}
			}

			// Don't send them at all IF there are no events/sounds/etc (like footsteps!)
			if (!visible && !ent->s.effects && !ent->s.sound && !ent->s.event && !client->entity_state[e].event && !client->entity_state[e].muzzleflash)
			{
				// MH: retain origin for restoring when visible (Wave 2 A5: stamp framenum so stale origin expires!)
				FastVectorCopy(ent->s.origin, client->entity_state[e].hidden_origin);
				client->entity_state[e].hidden = 2;
				client->entity_state[e].hidden_framenum = sv.framenum;
				continue;
			}
		}
		// ***********  NiceAss End  ************

		/* Wave 2 A3.2: Never drop high-edict Tier-1 threats (players, rockets/grenades, flamethrowers, events, doors)
		 * when collect_cap is full; shift-evict a Tier-2 prop while preserving strict ascending state->number order! */
		if (frame->num_entities >= collect_cap)
		{
			qboolean is_tier1;
			int evict_idx = -1;
			if (!sv_ent_priority || !sv_ent_priority->intvalue)
				break;
			is_tier1 = (ent->client != NULL
				|| (ent->s.effects & (EF_ROCKET | EF_GRENADE))
				|| ent->s.event
#if KINGPIN
				|| (ent->s.renderfx2 & RF2_FLAMETHROWER)
#endif
				|| ent->solid == SOLID_BSP);
			if (!is_tier1)
				continue;
			/* Find the last non-Tier-1 prop slot in the current frame */
			for (i = frame->num_entities - 1; i >= 0; i--)
			{
				entity_state_t *cand = &client->entities[(frame->first_entity + i) & entmask];
				edict_t *ce = EDICT_NUM (cand->number);
				if (ce->client || (cand->effects & (EF_ROCKET | EF_GRENADE)) || cand->event
#if KINGPIN
					|| (cand->renderfx2 & RF2_FLAMETHROWER)
#endif
					|| ce->solid == SOLID_BSP)
					continue;
				evict_idx = i;
				break;
			}
			if (evict_idx < 0)
				continue;
			/* Shift [evict_idx+1 .. num_entities-1] left by 1 to maintain strict ascending state->number order */
			for (i = evict_idx; i < frame->num_entities - 1; i++)
			{
				client->entities[(frame->first_entity + i) & entmask] =
					client->entities[(frame->first_entity + i + 1) & entmask];
			}
			frame->num_entities--;
			client->next_entities--;
		}

		// add it to the circular client_entities array
		state = &client->entities[client->next_entities & entmask];

		if (ent->s.number != e)
		{
			//Com_DPrintf ("FIXING ENT->S.NUMBER!!!\n");
			//Com_Error (ERR_DROP, "Bad entity state on entity %d", e);
			if (sv_gamedebug->intvalue)
				Com_Printf ("GAME WARNING: Entity state on entity %d corrupted (bad ent->s.number %d)\n", LOG_SERVER|LOG_GAMEDEBUG|LOG_WARNING, e, ent->s.number);

			ent->s.number = e;
		}

		*state = ent->s;

		// KPX: apply precomputed RF2_TEAM* / RF2_ARMOR_* fallback bits for KPX clients
		if (visible && te && te->rf2_fallback && codec->keep_rf2_high_bits && client->has_kpxopts)
			state->renderfx2 |= (int)te->rf2_fallback;

		// apply virtual eyecam antilag origin (or skip hidden) without SV_LinkEdict
		if (e <= maxclients->intvalue && AntiLag_IsActive())
		{
			const antilag_virtual_t *v = AntiLag_GetVirtualClient(e - 1);
			if (v && v->active)
			{
				if (v->hidden)
					continue;
				FastVectorCopy(v->origin, state->origin);
			}
		}

		// *********** NiceAss Start ************
		if (!visible)
		{
			// MH: use another entity to hide who it is, except when current POV
			if (ent->client && !((svs.game_features & GMF_CLIENTNUM) && e == clent->client->clientNum + 1))
			{
#if KINGPIN
				// don't use another entity if they were visible and using the flamethrower, to avoid a break in the flames
				if ((ent->s.renderfx2 & RF2_FLAMETHROWER) && was_hidden != 2)
				{
					if (prev_vis[e >> 6] & ((uint64)1ULL << (e & 63)))
						goto hidemodel;
				}
#endif

				// find an unused entity for it
				for (i = 0, j = -1; i < MAX_HIDDEN_ENTITIES; i++)
				{
					if (EDICT_NUM(ge->max_edicts - MAX_HIDDEN_ENTITIES + i)->inuse)
						continue;
					if ((unsigned)(sv.framenum - client->hidden_entities[i].framenum) >= sv_fps->intvalue)
						j = i;
					else if (client->hidden_entities[i].entnum == e)
					{
						j = i;
						break;
					}
				}
				if (j >= 0)
				{
					client->hidden_entities[j].entnum = e;
					client->hidden_entities[j].framenum = sv.framenum;
					client->entity_state[e].hidden = 2;
					client->entity_state[e].hidden_framenum = sv.framenum;
					// retain origin for restoring when visible
					FastVectorCopy(ent->s.origin, client->entity_state[e].hidden_origin);
					continue;
				}
			}
hidemodel:
			// Remove any model associations. Invisible.
#if KINGPIN
			state->modelindex = state->num_parts = 0;

			// MH: prevent their name possibly appearing in crosshair (needed for chasecam target at least)
			state->solid = 0;
#else
			state->modelindex = state->modelindex2 = state->modelindex3 = state->modelindex4 = 0;
	
			// I think this holds the weapon for VWEP
			state->skinnum = 0;
#endif
			// MH: mark as hidden
			client->entity_state[e].hidden = 1;
		}
		// ***********  NiceAss End  ************

		// MH: check pending events and prioritise teleports
		if (state->event < client->entity_state[e].event)
			state->event = client->entity_state[e].event;

		// MH: if the entity was being hidden then restore the old origin so they move into view
		// Wave 2 A5: expire stale hidden_origin after >2 ticks or >192 u so enemies NEVER streak across rooms!
		if (was_hidden == 2 && state->event != EV_PLAYER_TELEPORT)
		{
			vec3_t hdiff;
			VectorSubtract (state->origin, client->entity_state[e].hidden_origin, hdiff);
			if ((sv.framenum - client->entity_state[e].hidden_framenum) <= 2
				&& DotProduct (hdiff, hdiff) < (192.0f * 192.0f))
			{
				FastVectorCopy (client->entity_state[e].hidden_origin, state->old_origin);
			}
		}

		// don't mark players missiles as solid
		if (ent->owner == clent)
			state->solid = 0;

#if KINGPIN
		// MH: EF_COLOR_SHELL + RF2_MONEYBAG = r_cullaliasmodel errors
		if (client->protocol_version <= 121 && client->patched < 4 && (state->effects & EF_COLOR_SHELL) && (state->renderfx2 & RF2_MONEYBAG))
			state->renderfx2 &= ~RF2_MONEYBAG;

		// Protocol boundary adapter: strip RF2 high bits & clamp scale for legacy clients
		if (codec->sanitize_entity_state)
			codec->sanitize_entity_state (client, state);

		// MH: underwater sound (cached index per map)
		if (sv_underwater_sound->intvalue && (ent == clent || ((svs.game_features & GMF_CLIENTNUM) && e == clent->client->clientNum + 1))
			 && (clent->client->ps.rdflags & RDF_UNDERWATER) && state->sound != sv.snd_fry)
		{
			if (!sv.snd_underwater)
				sv.snd_underwater = SV_SoundIndex("world/watr_un.wav");
			state->sound = sv.snd_underwater;
		}
#endif

		client->next_entities++;
		frame->num_entities++;

		// Legacy cutoff when sv_ent_priority=0 (when =1, high-edict Tier-1 eviction runs at top of loop!)
		if (frame->num_entities >= collect_cap && (!sv_ent_priority || !sv_ent_priority->intvalue))
			break;
	}

	// MH: add any hidden entities
	for (i = 0; i < MAX_HIDDEN_ENTITIES && frame->num_entities < collect_cap; i++)
	{
		if (client->hidden_entities[i].framenum == sv.framenum)
		{
			e = client->hidden_entities[i].entnum;
			ent = EDICT_NUM(e);
			state = &client->entities[client->next_entities & entmask];
			memset(state, 0, sizeof(*state));
			state->number = ge->max_edicts - MAX_HIDDEN_ENTITIES + i;
			FastVectorCopy(ent->s.origin, state->origin);
			FastVectorCopy(ent->s.origin, state->old_origin);
			state->effects = ent->s.effects;
			state->sound = ent->s.sound;
			state->event = ent->s.event;
			if (state->event < client->entity_state[e].event)
				state->event = client->entity_state[e].event;
#if KINGPIN
			state->renderfx2 = ent->s.renderfx2 & RF2_FLAMETHROWER;
			if (state->renderfx2)
				FastVectorCopy(ent->s.angles, state->angles); // need angles for flames
#endif
			client->next_entities++;
			frame->num_entities++;
			// transfer any muzzleflash to the new entity
			if (client->entity_state[e].muzzleflash && state->number < es_cap)
			{
				if (!client->entity_state[state->number].muzzleflash && !client->entity_state[state->number].event)
					SV_MarkDirtyEntityState (client, state->number);
				client->entity_state[state->number].muzzleflash = client->entity_state[e].muzzleflash;
				client->entity_state[e].muzzleflash = 0;
			}
		}
	}

	// MH: update invalidated entity slot count
	client->invalid_entities -= frame->num_entities;
	if (client->invalid_entities < 0)
		client->invalid_entities = 0;

	// MH: reduce entities to codec->max_visible_entities (128 legacy / 192 KPX P32 / 512 KPX P33) by removing the most distant
	if (frame->num_entities > max_vis)
	{
		struct
		{
			int index;
			float dist;
		} sorted[64];
		int excess = frame->num_entities - max_vis;
		int j, k;
		vec3_t front, v;

		if (excess > 64)
			excess = 64;
		AngleVectors(clent->client->ps.viewangles, front, NULL, NULL);
		for (k = i = 0; i < frame->num_entities; i++)
		{
			float d, dp;
			state = &client->entities[(frame->first_entity + i) & entmask];
			ent = EDICT_NUM(state->number);
			// keep players, projectiles, flamethrowers, and active event emitters
			if (ent->client || (state->effects & (EF_ROCKET | EF_GRENADE)) || state->event)
				continue;
#if KINGPIN
			if (state->renderfx2 & RF2_FLAMETHROWER)
				continue;
#endif
			if (!ent->inuse) // a hidden entity
				VectorSubtract(state->origin, org, v);
			else
			{
				v[0] = (ent->absmax[0] + ent->absmin[0]) / 2 - org[0];
				v[1] = (ent->absmax[1] + ent->absmin[1]) / 2 - org[1];
				v[2] = (ent->absmax[2] + ent->absmin[2]) / 2 - org[2];
			}
			d = VectorNormalize(v);
			dp = DotProduct(v, front);
			// keep bmodels that are in front
			if (dp > 0 && ent->solid == SOLID_BSP)
				continue;
			d *= 2 - dp;
			for (j = k; j > 0; j--)
				if (sorted[j - 1].dist >= d)
					break;
			if (j < excess)
			{
				if (k < excess)
					k++;
				if (j < k - 1)
					memmove(&sorted[j + 1], &sorted[j], (size_t)(k - 1 - j) * sizeof(sorted[0]));
				sorted[j].index = i;
				sorted[j].dist = d;
			}
		}
		// mark the chosen entities for removal
		for (i = 0; i < k; i++)
			client->entities[(frame->first_entity + sorted[i].index) & entmask].number = 0;
		// remove them
		SV_CleanFrameEntities(client, frame);
	}

	// MH: undo eyecam antilag changes
	if ((svs.game_features & GMF_CLIENTNUM) && clent->client->clientNum >= 0 && sv_antilag->intvalue && sv_antilagspec->intvalue)
		AntiLag_Finish(NULL);

	// MH: send muzzleflashes and clear buffered events (dirty-list fast path)
	if (client->num_dirty_ents <= SV_DIRTY_ENT_LIST_MAX)
	{
		for (i = 0; i < client->num_dirty_ents; i++)
		{
			e = client->dirty_ents[i];
			if (e < es_cap)
			{
				if (client->entity_state[e].muzzleflash)
				{
					MSG_BeginWriting(svc_muzzleflash);
					MSG_WriteShort(e);
					MSG_WriteByte(client->entity_state[e].muzzleflash - 1);
					SV_AddMessage(client, false);
				}
				client->entity_state[e].muzzleflash = client->entity_state[e].event = 0;
			}
		}
	}
	else
	{
		for (e = 0; e < es_cap; e++)
		{
			if (client->entity_state[e].muzzleflash)
			{
				MSG_BeginWriting(svc_muzzleflash);
				MSG_WriteShort(e);
				MSG_WriteByte(client->entity_state[e].muzzleflash - 1);
				SV_AddMessage(client, false);
			}
			client->entity_state[e].muzzleflash = client->entity_state[e].event = 0;
		}
	}
	client->num_dirty_ents = 0;
}


/*
==================
SV_RecordDemoMessage

Save everything in the world out without deltas.
Used for recording footage for merged or assembled demos
==================
*/
void SV_RecordDemoMessage (void)
{
	static byte	kpx_demo_buf[KPX_MAX_MSGLEN + 4];
	int			e, prev_proto, num_edicts;
	edict_t		*ent;
	sizebuf_t	buf;
	byte		std_buf[32768 + 4];
	byte		*raw_base;
	int			len;
	qboolean	have_tick_ents;

	if (!svs.demofile)
		return;

	/* Wave 2 Part 1: reserve 4 bytes at offset 0 for single-fwrite length prefix + reuse sv_tick_ents skip_all */
	raw_base = sv.kpx_active ? kpx_demo_buf : std_buf;
	SZ_Init (&buf, raw_base + 4, (sv.kpx_active ? KPX_MAX_MSGLEN : 32768));

	// write a frame message that doesn't contain a player_state_t
	SZ_WriteByte (&buf, svc_frame);
	SZ_WriteLong (&buf, sv.framenum);

	SZ_WriteByte (&buf, svc_packetentities);

	prev_proto = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_ORIGINAL);
	num_edicts = ge->num_edicts;
	have_tick_ents = (sv_tick_ents && sv_tick_ents_frame == sv.framenum && sv_tick_ents_spawncount == svs.spawncount);
	for (e = 1; e < num_edicts; e++)
	{
		if (have_tick_ents && e < sv_tick_ents_count && sv_tick_ents[e].skip_all)
			continue;
		ent = EDICT_NUM (e);
		// ignore ents without visible models unless they have an effect
		if (ent->inuse &&
			ent->s.number && 
			(ent->s.modelindex || ent->s.effects || ent->s.sound || ent->s.event || ent->s.num_parts) && 
			!(ent->svflags & SVF_NOCLIENT))
		{
			SV_WriteDeltaEntity (&null_entity_state, &ent->s, false, true, false, 100);
			MSG_EndWriting (&buf);
		}
	}
	MSG_SetWriteProtocol (prev_proto);

	SZ_WriteShort (&buf, 0);		// end of packetentities

	// now add the accumulated multicast information
	SZ_Write (&buf, svs.demo_multicast.data, svs.demo_multicast.cursize);
	SZ_Clear (&svs.demo_multicast);

	// single buffered fwrite (length prefix + message body)
	len = LittleLong (buf.cursize);
	memcpy (raw_base, &len, 4);
	fwrite (raw_base, (size_t)buf.cursize + 4, 1, svs.demofile);
}
