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
// sv_security.h -- server input validation, stateless challenges & anti-DoS

#ifndef SV_SECURITY_H
#define SV_SECURITY_H

qboolean SV_ConstTimeStrEqual (const char *input, const char *secret);
qboolean SV_IsSafeRelPath (const char *path, qboolean allow_subdirs);
void SV_SanitizeFormatString (char *s);

#endif /* SV_SECURITY_H */
