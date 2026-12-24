/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * server/sv_kpnp_bridge.h -- Engine integration bridge between kpxded2
 * (server/sv_*.c) and the Carbon-approved sv_codec_kpnp adapter + libkpnp.
 */
#ifndef SV_KPNP_BRIDGE_H
#define SV_KPNP_BRIDGE_H

#include "sv_codec_kpnp.h"

struct client_s;

typedef enum
{
	SV_KPNP_CONNECT_FALLBACK_P32 = 0,	/* Not a KPNP request (or sv_kpnp 0) -> continue P32/P33 */
	SV_KPNP_CONNECT_ACCEPTED,			/* KPNP client accepted & bound to client_t slot */
	SV_KPNP_CONNECT_REJECTED			/* KPNP handshake refused/silenced (caller must abort connect) */
} sv_kpnp_connect_res_t;

extern cvar_t	*sv_kpnp;

/* Lifecycle */
void		SV_KPNP_Init (void);
void		SV_KPNP_Shutdown (void);
void		SV_KPNP_OnIdle (void);
void		SV_KPNP_OnLevelStart (void);
void		SV_KPNP_OnConfigstring (int index, const char *value);

/* Zero-cost fast-path query (O(1), 0 allocations) */
qboolean	SV_KPNP_HasLivePeers (void);
uint32		SV_KPNP_ActiveClients (void);
qboolean	SV_KPNP_IsAllocated (void);

/* Same-UDP-port coexistence connect & datagram demux */
qboolean	SV_KPNP_RequestMentionsKPNP (const byte *raw_req, int raw_len);
qboolean	SV_KPNP_RetryPendingConnect (struct client_s *cl, const netadr_t *adr,
										 const byte *raw_req, int raw_len);
sv_kpnp_connect_res_t SV_KPNP_TryAcceptConnect (struct client_s *cl, const netadr_t *adr,
												const byte *raw_req, int raw_len,
												unsigned edictnum);
sv_kpnp_demux_t SV_KPNP_RouteDatagram (const netadr_t *from, const byte *data, int len);

/* Disconnect cleanup */
void		SV_KPNP_CloseClient (struct client_s *cl, kpnp_close_reason reason, const char *text);

/* Per-tick state push, per-client snapshot, outbound poll, sound & sideband intercept */
void		SV_KPNP_BeginTick (void);
void		SV_KPNP_SendSnapshotForClient (struct client_s *cl);
void		SV_KPNP_PollTx (void);
void		SV_KPNP_SendSoundForClient (struct client_s *cl, int soundindex, int entnum,
										int channel, int flags, const vec3_t origin,
										float volume, float attenuation, float timeofs,
										qboolean reliable);
void		SV_KPNP_InterceptEngineMessage (struct client_s *cl, const byte *data, int len,
											qboolean reliable);

#endif /* SV_KPNP_BRIDGE_H */
