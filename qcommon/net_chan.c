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

#include "qcommon.h"

extern cvar_t	*sv_fps;
extern cvar_t	*sv_packetdup_adaptive;
qboolean		netchan_has_deferred_dup = false;

static int Netchan_Popcount64 (uint64 x)
{
	int c = 0;
	while (x)
	{
		x &= (x - 1ULL);
		c++;
	}
	return c;
}

static void Netchan_PushLossSample (netchan_t *chan, int lost)
{
	chan->loss_mask64 = (chan->loss_mask64 << 1) | (lost ? 1ULL : 0ULL);
	if (chan->loss_samples64 < 64u)
		chan->loss_samples64++;
	if (chan->loss_samples64 > 0u)
	{
		uint64 mask = (chan->loss_samples64 >= 64u)
			? ~0ULL
			: ((1ULL << chan->loss_samples64) - 1ULL);
		int pop = Netchan_Popcount64 (chan->loss_mask64 & mask);
		chan->loss_pct64 = (pop * 100) / (int)chan->loss_samples64;
	}
	else
	{
		chan->loss_pct64 = 0;
	}
}

int Netchan_GetLossPct64 (const netchan_t *chan)
{
	if (!chan)
		return 0;
	if (sv_packetdup_adaptive && sv_packetdup_adaptive->intvalue)
		return chan->loss_pct64;
	if (chan->out_total > 0)
		return (int)((chan->out_dropped * 100u) / chan->out_total);
	return 0;
}

int Netchan_PumpDeferredDup (netchan_t *chan, int64 now_us)
{
	int sent_bytes;

	if (!chan || !chan->dup_deferred_pending)
		return 0;
	if (now_us < chan->dup_deferred_send_us)
		return 0;

	chan->dup_deferred_pending = false;
	sent_bytes = chan->dup_deferred_len;
	if (sent_bytes <= 0 || sent_bytes > (int)sizeof(chan->dup_deferred_buf))
		return 0;

	if (NET_SendPacket (chan->sock, sent_bytes, chan->dup_deferred_buf, &chan->remote_address) == -1)
		return -1;
	return sent_bytes;
}

/*

packet header
-------------
31	sequence
1	does this message contain a reliable payload
31	acknowledge sequence
1	acknowledge receipt of even/odd message
16	qport

The remote connection never knows if it missed a reliable message, the
local side detects that it has been dropped by seeing a sequence acknowledge
higher thatn the last reliable sequence, but without the correct evon/odd
bit for the reliable set.

If the sender notices that a reliable message has been dropped, it will be
retransmitted.  It will not be retransmitted again until a message after
the retransmit has been acknowledged and the reliable still failed to get there.

if the sequence number is -1, the packet should be handled without a netcon

The reliable message can be added to at any time by doing
MSG_Write* (&netchan->message, <data>).

If the message buffer is overflowed, either by a single message, or by
multiple frames worth piling up while the last reliable transmit goes
unacknowledged, the netchan signals a fatal error.

Reliable messages are always placed first in a packet, then the unreliable
message is included if there is sufficient room.

To the receiver, there is no distinction between the reliable and unreliable
parts of the message, they are just processed out as a single larger message.

Illogical packet sequence numbers cause the packet to be dropped, but do
not kill the connection.  This, combined with the tight window of valid
reliable acknowledgement numbers provides protection against malicious
address spoofing.


The qport field is a workaround for bad address translating routers that
sometimes remap the client's source port on a packet during gameplay.

If the base part of the net address matches and the qport matches, then the
channel matches even if the IP port differs.  The IP port should be updated
to the new value before sending out any replies.


If there is no information that needs to be transfered on a given frame,
such as during the connection stage while waiting for the client to load,
then a packet only needs to be delivered if there is something in the
unacknowledged reliable
*/

cvar_t		*showpackets;
cvar_t		*showdrop;
cvar_t		*qport;
cvar_t		*net_maxmsglen;

netadr_t	net_from;
sizebuf_t	net_message;
byte		net_message_buffer[MAX_MSGLEN];

/*
===============
Netchan_Init

===============
*/
void Netchan_Init (void)
{
	showpackets = Cvar_Get ("showpackets", "0", 0);
	showdrop = Cvar_Get ("showdrop", "0", 0);

	//-1 = random, 0 = none, other = user set
	qport = Cvar_Get ("qport", "-1", 0);

	net_maxmsglen = Cvar_Get ("net_maxmsglen", "1390", 0);
}

/*
===============
Netchan_OutOfBand

Sends an out-of-band datagram
================
*/
void Netchan_OutOfBand (int net_socket, netadr_t *adr, int length, const byte *data)
{
	sizebuf_t	send;
	byte		send_buf[MAX_MSGLEN];
	//byte		send_buf[MAX_MSGLEN*4+32];

// write the packet header
	SZ_Init (&send, send_buf, sizeof(send_buf));
	
	SZ_WriteLong (&send, -1);	// -1 sequence means out of band
	SZ_Write (&send, data, length);

// send the datagram
	NET_SendPacket (net_socket, send.cursize, send.data, adr);
}

/*
===============
Netchan_OutOfBandPrint

Sends a text message in an out-of-band datagram
================
*/
void Netchan_OutOfBandPrint (int net_socket, netadr_t *adr, const char *format, ...)
{
	va_list		argptr;
	static char		string[MAX_MSGLEN - 4];
	
	va_start (argptr, format);
	if (Q_vsnprintf (string, sizeof(string)-1, format,argptr) < 0)
		Com_Printf ("WARNING: Netchan_OutOfBandPrint: message overflow.\n", LOG_NET);
	va_end (argptr);

	Netchan_OutOfBand (net_socket, adr, (int)strlen(string), (byte *)string);
}

/*
===============
Netchan_OutOfBandProxy

Sends an out-of-band datagram
================
*/
void Netchan_OutOfBandProxy (int net_socket, netadr_t *adr, int length, const byte *data)
{
	sizebuf_t	send;
	byte		send_buf[MAX_MSGLEN];
	//byte		send_buf[MAX_MSGLEN*4+32];

// write the packet header
	SZ_Init (&send, send_buf, sizeof(send_buf));
	
	SZ_WriteLong (&send, -2);	// -1 sequence means out of band
	SZ_Write (&send, data, length);

// send the datagram
	NET_SendPacket (net_socket, send.cursize, send.data, adr);
}

/*
===============
Netchan_OutOfBandProxyPrint

Sends a text message in an out-of-band datagram
================
*/
void Netchan_OutOfBandProxyPrint (int net_socket, netadr_t *adr, const char *format, ...)
{
	va_list		argptr;
	static char		string[MAX_MSGLEN - 4];
	
	va_start (argptr, format);
	if (Q_vsnprintf (string, sizeof(string)-1, format,argptr) < 0)
		Com_Printf ("WARNING: Netchan_OutOfBandProxyPrint: message overflow.\n", LOG_NET);
	va_end (argptr);

	Netchan_OutOfBandProxy (net_socket, adr, (int)strlen(string), (byte *)string);
}

/*
==============
Netchan_Setup

called to open a channel to a remote system
==============
*/
void Netchan_Setup (netsrc_t sock, netchan_t *chan, netadr_t *adr, int protocol, int qport, unsigned msglen)
{
	if (chan->kpx_magic == KPX_NETCHAN_MAGIC)
		Netchan_FreeKPX (chan);
	memset (chan, 0, sizeof(*chan));
	
	chan->sock = sock;
	chan->remote_address = *adr;

	(void)msglen;
	SZ_Init (&chan->message, chan->message_buf, 1390);			//traditional limit

	chan->qport = qport;
	chan->protocol = protocol;
	chan->last_received = curtime;
	chan->incoming_sequence = 0;
	chan->outgoing_sequence = 1;
	chan->message.allowoverflow = true;

	chan->last_sent = curtime; // MH: initialize
}

void Netchan_FreeKPX (netchan_t *chan)
{
	if (!chan)
		return;
	if (chan->kpx_magic == KPX_NETCHAN_MAGIC)
	{
		/* Preserve in-flight reliable/message payloads on live P33 -> P32 downgrade when <= 1390 */
		if (chan->kpx_message_buf && chan->message.data == chan->kpx_message_buf)
		{
			if (chan->message.cursize > 0 && chan->message.cursize <= 1390)
				memcpy (chan->message_buf, chan->kpx_message_buf, (size_t)chan->message.cursize);
			else
				chan->message.cursize = 0;
		}
		if (chan->kpx_reliable_buf)
		{
			if (chan->reliable_length > 0 && chan->reliable_length <= 1390)
				memcpy (chan->reliable_buf, chan->kpx_reliable_buf, (size_t)chan->reliable_length);
			else
				chan->reliable_length = 0;
		}
		free (chan->kpx_message_buf);
		free (chan->kpx_reliable_buf);
		free (chan->kpx_frag_send_buf);
		free (chan->kpx_frag_recv_buf);
	}
	chan->kpx_magic = 0;
	chan->kpx_message_buf = NULL;
	chan->kpx_reliable_buf = NULL;
	chan->kpx_frag_send_buf = NULL;
	chan->kpx_frag_recv_buf = NULL;
	chan->kpx_frag_enabled = false;
	chan->kpx_max_msglen = 0;
	chan->kpx_frag_recv_seq = 0;
	chan->kpx_frag_recv_len = 0;
	chan->kpx_frag_recv_count = 0;
	chan->kpx_frag_recv_time = 0;
	chan->kpx_frag_recv_reliable = false;
	chan->message.data = chan->message_buf;
	chan->message.maxsize = 1390;
	chan->message.buffsize = 1390;
	if (chan->message.cursize < 0 || chan->message.cursize > 1390)
		chan->message.cursize = 0;
	if (chan->reliable_length < 0 || chan->reliable_length > 1390)
		chan->reliable_length = 0;
}

qboolean Netchan_EnableKPX (netchan_t *chan, int max_msglen)
{
	int usable;
	byte *old_msg_data;
	int old_msg_cur;
	byte *new_msg, *new_rel, *new_snd, *new_rcv;

	if (!chan)
		return false;
	if (max_msglen < MAX_MSGLEN)
		max_msglen = MAX_MSGLEN;
	if (max_msglen > 262144)
		max_msglen = 262144;
	if (chan->kpx_magic == KPX_NETCHAN_MAGIC && chan->kpx_frag_enabled && chan->kpx_max_msglen == max_msglen)
		return true;

	old_msg_data = chan->message.data;
	old_msg_cur = chan->message.cursize;
	usable = max_msglen - 16;

	new_msg = (byte *)calloc (1, (size_t)max_msglen);
	new_rel = (byte *)calloc (1, (size_t)max_msglen);
	new_snd = (byte *)calloc (1, (size_t)max_msglen);
	new_rcv = (byte *)calloc (1, (size_t)max_msglen);
	if (!new_msg || !new_rel || !new_snd || !new_rcv)
	{
		free (new_msg);
		free (new_rel);
		free (new_snd);
		free (new_rcv);
		Com_Printf ("WARNING: Netchan_EnableKPX out of memory (%i bytes)\n", LOG_NET|LOG_WARNING, max_msglen);
		return false;
	}
	if (old_msg_data && old_msg_cur > 0 && old_msg_cur <= usable)
		memcpy (new_msg, old_msg_data, (size_t)old_msg_cur);
	if (chan->reliable_length > 0 && chan->reliable_length <= usable)
	{
		byte *src_rel = (chan->kpx_magic == KPX_NETCHAN_MAGIC && chan->kpx_reliable_buf)
			? chan->kpx_reliable_buf : chan->reliable_buf;
		memcpy (new_rel, src_rel, (size_t)chan->reliable_length);
	}
	if (chan->kpx_magic == KPX_NETCHAN_MAGIC)
	{
		free (chan->kpx_message_buf);
		free (chan->kpx_reliable_buf);
		free (chan->kpx_frag_send_buf);
		free (chan->kpx_frag_recv_buf);
	}

	chan->kpx_magic = KPX_NETCHAN_MAGIC;
	chan->kpx_message_buf = new_msg;
	chan->kpx_reliable_buf = new_rel;
	chan->kpx_frag_send_buf = new_snd;
	chan->kpx_frag_recv_buf = new_rcv;
	chan->kpx_frag_enabled = true;
	chan->kpx_max_msglen = max_msglen;
	chan->kpx_frag_recv_seq = 0;
	chan->kpx_frag_recv_len = 0;
	chan->kpx_frag_recv_count = 0;
	chan->kpx_frag_recv_time = 0;
	chan->kpx_frag_recv_reliable = false;

	chan->message.data = chan->kpx_message_buf;
	chan->message.maxsize = usable;
	chan->message.buffsize = usable;
	chan->message.cursize = (old_msg_cur <= usable) ? old_msg_cur : 0;
	return true;
}

/*
===============
Netchan_Transmit

tries to send an unreliable message to a connection, and handles the
transmition / retransmition of the reliable messages.

A 0 length will still generate a packet and deal with the reliable messages.
================
*/
int Netchan_Transmit (netchan_t *chan, int length, const byte *data)
{
	sizebuf_t	send;
	byte		send_buf[MAX_MSGLEN];
	qboolean	send_reliable;
	uint32		w1, w2;
	unsigned	i;
	byte		*rel_buf;

	// check for message overflow (this is only for client now ?)
	if (chan->message.overflowed)
	{
		//chan->fatal_error = true;
		Com_Printf ("%s:Outgoing message overflow (o:%d, %d bytes)\n", LOG_NET
			, NET_AdrToString (&chan->remote_address), chan->message.overflowed, chan->message.cursize);
		return -2;
	}

	rel_buf = chan->kpx_frag_enabled ? chan->kpx_reliable_buf : chan->reliable_buf;
	send_reliable =
		(
			(	chan->incoming_acknowledged > chan->last_reliable_sequence &&
				chan->incoming_reliable_acknowledged != chan->reliable_sequence
			)
			||
			(
				!chan->reliable_length && chan->message.cursize
			)
		);

	if (!chan->reliable_length && chan->message.cursize)
	{
		byte *msg_src = chan->kpx_frag_enabled ? chan->kpx_message_buf : chan->message_buf;
		memcpy (rel_buf, msg_src, chan->message.cursize);
		chan->reliable_length = chan->message.cursize;
		chan->message.cursize = 0;
		chan->reliable_sequence ^= 1;
	}

	{
		int rel_len = send_reliable ? chan->reliable_length : 0;
		int total_len = rel_len + length;

		if (chan->kpx_frag_enabled && total_len > KPX_FRAG_MTU)
		{
			uint32	seq = chan->outgoing_sequence;
			int		offset = 0;

			if (total_len > chan->kpx_max_msglen)
			{
				length = chan->kpx_max_msglen - rel_len;
				if (length < 0)
					length = 0;
				total_len = rel_len + length;
			}
			if (rel_len > 0)
			{
				memcpy (chan->kpx_frag_send_buf, rel_buf, (size_t)rel_len);
				chan->last_reliable_sequence = seq;
			}
			if (length > 0 && data)
				memcpy (chan->kpx_frag_send_buf + rel_len, data, (size_t)length);

			chan->outgoing_sequence++;
			chan->last_sent = curtime;

			w1 = (seq & 0x3FFFFFFFu) | NETCHAN_FRAG_BIT | (send_reliable << 31);
			w2 = (chan->incoming_sequence & 0x3FFFFFFFu) | (chan->incoming_reliable_sequence << 31);

			chan->last_tx_wire_bytes = 0;
			while (offset < total_len)
			{
				int chunk = total_len - offset;
				int more = 0;

				if (chunk > KPX_FRAG_MTU)
				{
					chunk = KPX_FRAG_MTU;
					more = 0x8000;
				}
				SZ_Init (&send, send_buf, sizeof(send_buf));
				SZ_WriteLong (&send, (int)w1);
				SZ_WriteLong (&send, (int)w2);
				if (chan->sock == NS_CLIENT)
					SZ_WriteShort (&send, (int)chan->qport);
				SZ_WriteLong (&send, offset);
				SZ_WriteShort (&send, chunk | more);
				SZ_Write (&send, chan->kpx_frag_send_buf + offset, chunk);
				for (i = 0; i <= chan->packetdup; i++)
				{
					if (NET_SendPacket (chan->sock, send.cursize, send_buf, &chan->remote_address) == -1)
						return -1;
					chan->last_tx_wire_bytes += send.cursize;
					if (sv_packetdup_adaptive && sv_packetdup_adaptive->intvalue)
						break;
					if (!chan->out_dropped)
						break;
				}
				offset += chunk;
			}

			if (showpackets->intvalue)
			{
				Com_Printf ("send frag %4i : s=%i reliable=%i ack=%i rack=%i\n", LOG_NET
					, total_len
					, seq
					, send_reliable ? chan->reliable_sequence : 0
					, chan->incoming_sequence
					, chan->incoming_reliable_sequence);
			}
			return 0;
		}
	}


// write the packet header
	SZ_Init (&send, send_buf, 1400);

	w1 = ( chan->outgoing_sequence & 0x3FFFFFFFu ) | (send_reliable<<31);
	w2 = ( chan->incoming_sequence & 0x3FFFFFFFu ) | (chan->incoming_reliable_sequence<<31);

	chan->outgoing_sequence++;
	chan->last_sent = curtime;

	SZ_WriteLong (&send, w1);
	SZ_WriteLong (&send, w2);

#if !DEDICATED_ONLY // MH: not needed in dedicated server
	// send the qport if we are a client
	if (chan->sock == NS_CLIENT)
	{
		SZ_WriteShort (&send, chan->qport);
	}
#endif

// copy the reliable message to the packet first
	if (send_reliable)
	{
		if (chan->reliable_length)
			SZ_Write (&send, rel_buf, chan->reliable_length);
		else
			Com_DPrintf ("Netchan_Transmit: send_reliable with empty buffer to %s!\n", NET_AdrToString (&chan->remote_address));
		// MH: fixed to stop waiting for an extra packet before retransmitting
		chan->last_reliable_sequence = chan->outgoing_sequence - 1;
	}
	
// add the unreliable part if space is available
	if (send.maxsize - send.cursize >= length)
	{
		if (length)
		{
			SZ_Write (&send, data, length);
		}
	}
	else
	{
		//Com_Printf ("Netchan_Transmit: dumped unreliable to %s (max %d - cur %d >= un %d (r=%d))\n", LOG_NET, NET_AdrToString(&chan->remote_address), send.maxsize, send.cursize, length, chan->reliable_length);
		Com_Error (ERR_DROP, "Netchan_Transmit: reliable %d + unreliable %d > maxsize %d (this should not happen!)", send.cursize, length, send.maxsize);
	}

// send the datagram
	chan->last_tx_wire_bytes = 0;
	if (sv_packetdup_adaptive && sv_packetdup_adaptive->intvalue)
	{
		if (NET_SendPacket (chan->sock, send.cursize, send_buf, &chan->remote_address) == -1)
			return -1;
		chan->last_tx_wire_bytes = send.cursize;

		/* Wave 2 A2: temporally spaced adaptive duplicate (min(35 ms, tick/2)) ONLY after 24-pkt warmup
		 * with hysteresis (enter >=7% / exit <4% non-KPX; enter >=8% / exit <5% when EVRED+RING64 active)
		 * so clean jittery EU/AU links stay near 0% waste while real fades get spaced rescue, and
		 * reliable packets get lightweight spaced protection whenever live loss >= 1%! */
		chan->dup_deferred_pending = false;
		{
			int enter_thresh = chan->dup_reliable_only ? 8 : 7;
			int exit_thresh = chan->dup_reliable_only ? 5 : 4;
			if (chan->loss_samples64 < 24u)
				chan->dup_active = false;
			else if (!chan->dup_active && chan->loss_pct64 >= enter_thresh)
				chan->dup_active = true;
			else if (chan->dup_active && chan->loss_pct64 < exit_thresh)
				chan->dup_active = false;

			if (chan->packetdup > 0
				&& chan->loss_samples64 >= 24u
				&& send.cursize > 0 && send.cursize <= (int)sizeof(chan->dup_deferred_buf)
				&& (chan->dup_active || (send_reliable && chan->loss_pct64 >= 1)))
			{
				int s2c_ms = chan->s2c_tick_ms > 0 ? chan->s2c_tick_ms : (sv_fps && sv_fps->intvalue > 0 ? 1000 / sv_fps->intvalue : 100);
				int64 spacing_us = (int64)s2c_ms * 500LL;
				if (spacing_us > 35000LL)
					spacing_us = 35000LL;
				if (spacing_us < 6000LL)
					spacing_us = 6000LL;
				memcpy (chan->dup_deferred_buf, send_buf, (size_t)send.cursize);
				chan->dup_deferred_len = send.cursize;
				chan->dup_deferred_send_us = Sys_Microseconds () + spacing_us;
				chan->dup_deferred_pending = true;
				netchan_has_deferred_dup = true;
			}
		}
	}
	else
	{
		for (i = 0; i <= chan->packetdup; i++)
		{
			if (NET_SendPacket (chan->sock, send.cursize, send_buf, &chan->remote_address) == -1)
				return -1;
			chan->last_tx_wire_bytes += send.cursize;
			// MH: don't send duplicates if there is no recent packet loss
			if (!chan->out_dropped)
				break;
		}
	}

	if (showpackets->intvalue)
	{
		if (send_reliable)
			Com_Printf ("send %4i : s=%i reliable=%i ack=%i rack=%i\n", LOG_NET
				, send.cursize
				, chan->outgoing_sequence - 1
				, chan->reliable_sequence
				, chan->incoming_sequence
				, chan->incoming_reliable_sequence);
		else
			Com_Printf ("send %4i : s=%i ack=%i rack=%i\n", LOG_NET
				, send.cursize
				, chan->outgoing_sequence - 1
				, chan->incoming_sequence
				, chan->incoming_reliable_sequence);
	}

	return 0;
}

/*
=================
Netchan_Process

called when the current net_message is from remote_address
modifies net_message so that it points to the packet payload
=================
*/
qboolean Netchan_Process (netchan_t *chan, sizebuf_t *msg)
{
	uint32		sequence, sequence_ack;
	int32		reliable_ack;
	uint32		reliable_message;
	qboolean	is_frag;

	// get sequence numbers		
	MSG_BeginReading (msg);

	sequence = MSG_ReadLong (msg);
	sequence_ack = MSG_ReadLong (msg);

	// read the qport if we are a server
	if (chan->sock == NS_SERVER)
	{
		MSG_ReadShort (msg);
	}

	reliable_message = sequence >> 31;
	reliable_ack = sequence_ack >> 31;
	is_frag = (sequence & NETCHAN_FRAG_BIT) != 0;

	chan->got_reliable = reliable_message;

	sequence &= 0x3FFFFFFFu;
	sequence_ack &= 0x3FFFFFFFu;

	if (showpackets->intvalue)
	{
		if (reliable_message)
			Com_Printf ("recv %4i : s=%i reliable=%i ack=%i rack=%i\n", LOG_NET
				, msg->cursize
				, sequence
				, chan->incoming_reliable_sequence ^ 1
				, sequence_ack
				, reliable_ack);
		else
			Com_Printf ("recv %4i : s=%i ack=%i rack=%i\n", LOG_NET
				, msg->cursize
				, sequence
				, sequence_ack
				, reliable_ack);
	}

//
// discard stale or duplicated packets
//

	if (sequence <= chan->incoming_sequence)
	{
		if (showdrop->intvalue)
			Com_Printf ("%s:Out of order packet %i at %i\n", LOG_NET
				, NET_AdrToString (&chan->remote_address)
				,  sequence
				, chan->incoming_sequence);
		return false;
	}

	if (is_frag)
	{
		uint32		frag_off;
		uint16		frag_hdr;
		int			frag_len;
		qboolean	more;

		if (!chan->kpx_frag_enabled || !chan->kpx_frag_recv_buf)
			return false;

		/* #14 hardening: verify 6-byte fragment header fits before reading */
		if (msg->readcount + 6 > msg->cursize)
		{
			if (showdrop->intvalue)
				Com_Printf ("%s:Truncated fragment header\n", LOG_NET, NET_AdrToString (&chan->remote_address));
			return false;
		}

		frag_off = (uint32)MSG_ReadLong (msg);
		frag_hdr = (uint16)MSG_ReadShort (msg);
		frag_len = (int)(frag_hdr & 0x7FFFu);
		more = (frag_hdr & 0x8000u) != 0;

		/* #14 hardening: overflow-safe bounds check (prevents uint32 wrap) */
		if (frag_len <= 0
			|| msg->readcount + frag_len > msg->cursize
			|| frag_off > (uint32)chan->kpx_max_msglen
			|| (uint32)frag_len > (uint32)chan->kpx_max_msglen - frag_off)
		{
			if (showdrop->intvalue)
				Com_Printf ("%s:Bad fragment header\n", LOG_NET, NET_AdrToString (&chan->remote_address));
			return false;
		}

		/* #14 hardening: reset stale incomplete reassembly (>5s) or on new sequence */
		if (sequence != chan->kpx_frag_recv_seq
			|| (chan->kpx_frag_recv_seq != 0 && (curtime - chan->kpx_frag_recv_time) > KPX_FRAG_STALE_MS))
		{
			chan->kpx_frag_recv_seq = sequence;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			chan->kpx_frag_recv_time = curtime;
			chan->kpx_frag_recv_reliable = reliable_message ? true : false;
		}

		if (frag_off < (uint32)chan->kpx_frag_recv_len)
			return false;	/* duplicate fragment */

		if (frag_off != (uint32)chan->kpx_frag_recv_len)
		{
			if (showdrop->intvalue)
				Com_Printf ("%s:Out-of-order fragment (%u != %i)\n", LOG_NET, NET_AdrToString (&chan->remote_address), frag_off, chan->kpx_frag_recv_len);
			chan->kpx_frag_recv_seq = 0;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			return false;
		}

		/* #14 hardening: enforce maximum fragment count per message */
		if (chan->kpx_frag_recv_count >= KPX_MAX_FRAGS_PER_MSG)
		{
			if (showdrop->intvalue)
				Com_Printf ("%s:Too many fragments for sequence %u\n", LOG_NET, NET_AdrToString (&chan->remote_address), sequence);
			chan->kpx_frag_recv_seq = 0;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			return false;
		}

		memcpy (chan->kpx_frag_recv_buf + frag_off, msg->data + msg->readcount, (size_t)frag_len);
		chan->kpx_frag_recv_len += frag_len;
		chan->kpx_frag_recv_count++;
		chan->kpx_frag_recv_time = curtime;

		if (more)
			return false;

		msg->data = chan->kpx_frag_recv_buf;
		msg->maxsize = chan->kpx_max_msglen;
		msg->cursize = chan->kpx_frag_recv_len;
		msg->readcount = 0;
		chan->kpx_frag_recv_seq = 0;
		chan->kpx_frag_recv_count = 0;
	}

//
// dropped packets don't keep the message from being used
//
	chan->dropped = sequence - (chan->incoming_sequence+1);

	if (chan->dropped > 0 && showdrop->intvalue)
	{
		Com_Printf ("%s:Dropped %i packets at %i\n", LOG_NET
		, NET_AdrToString (&chan->remote_address)
		, chan->dropped
		, sequence);
	}

	//r1: pl stats
	// MH: fixed total
	chan->in_total += sequence - chan->incoming_sequence;
	chan->in_dropped += chan->dropped;

	// MH: use acknowledgements to measure server->client packet loss (replaces sv_lag_stats option)
	if (sequence_ack > chan->incoming_acknowledged)
	{
		unsigned int ack_delta = sequence_ack - chan->incoming_acknowledged;
		unsigned int c2s_dt = (curtime >= chan->last_received) ? (curtime - chan->last_received) : 0u;
		int sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
		int s2c_ms = chan->s2c_tick_ms > 0 ? chan->s2c_tick_ms : (1000 / sfps);
		if (s2c_ms < 1)
			s2c_ms = 1;

		/* Wave 2 A2 (CD-1): 64-pkt sliding S2C loss window with half-tick phase jitter margin
		 * so 10 Hz MH idle packets arriving at 98-99ms never trigger KUBA18i false-positive loss! */
		if (chan->countacks)
		{
			unsigned int max_natural_delta = ((c2s_dt + (unsigned int)(s2c_ms / 2)) / (unsigned int)s2c_ms) + 1u;
			unsigned int excess_lost = (ack_delta > max_natural_delta) ? (ack_delta - max_natural_delta) : 0u;
			unsigned int k;
			if (excess_lost > 8u)
				excess_lost = 8u;
			for (k = 0; k < excess_lost; k++)
				Netchan_PushLossSample (chan, 1);
			Netchan_PushLossSample (chan, 0);
		}
		if (chan->reliable_length && sequence_ack >= chan->last_reliable_sequence && reliable_ack != chan->reliable_sequence)
			Netchan_PushLossSample (chan, 1);

		/* Keep legacy MH counters updated for ablation parity when sv_packetdup_adaptive=0 */
		if (chan->countacks && (c2s_dt < (unsigned int)(900 / sfps) || ack_delta == 1u))
		{
			chan->out_total += ack_delta;
			chan->out_dropped += ack_delta - 1u;
		}
		else if (chan->reliable_length && sequence_ack >= chan->last_reliable_sequence)
		{
			chan->out_total++;
			if (reliable_ack != chan->reliable_sequence)
				chan->out_dropped++;
		}

		// MH: decay PL counters to make current data more significant
		if (chan->out_total >= (chan->out_dropped == 1 ? 2000 : 600))
		{
			chan->out_total >>= 1;
			chan->out_dropped >>= 1;
			chan->in_total >>= 1;
			chan->in_dropped >>= 1;
		}
	}

//
// if the current outgoing reliable message has been acknowledged
// clear the buffer to make way for the next
//
	if (reliable_ack == chan->reliable_sequence)
		chan->reliable_length = 0;	// it has been received
	
//
// if this message contains a reliable message, bump incoming_reliable_sequence 
//
	chan->incoming_sequence = sequence;
	chan->incoming_acknowledged = sequence_ack;
	chan->incoming_reliable_acknowledged = reliable_ack;
	if (reliable_message)
	{
		chan->incoming_reliable_sequence ^= 1;
	}

//
// the message can now be read from the current message pointer
//

	chan->last_received = curtime;

	return true;
}
