/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_vote.h: Server-side authoritative on-demand voting engine (kpded2).
 */
#ifndef SV_VOTE_H
#define SV_VOTE_H

void SV_Vote_Init (void);
void SV_Vote_Reset (void);
void SV_Vote_PurgeTransient (void);
void SV_Vote_Frame (void);
void SV_Vote_ClientBegin (client_t *cl);
void SV_Vote_ClientDrop (client_t *cl);
qboolean SV_Vote_HandlePatchCmd (client_t *cl);
qboolean SV_Vote_HandleClientCmd (client_t *cl);
qboolean SV_Vote_TextMenuActive (const client_t *cl);
qboolean SV_Vote_PendingEmptyReset (void);

#endif /* SV_VOTE_H */
