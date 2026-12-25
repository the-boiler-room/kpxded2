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
#include "pmove_rules.h"

#if KINGPIN
#include "../server/server.h"
uint32 pm_rules_mask = PM_RULES_KPDED2_DEFAULT;
#else
uint32 pm_rules_mask = PMR_SNAP_ORDER_FIX;
#endif

#define	STEPSIZE	18

// all of the locals will be zeroed before each
// pmove, just to make damn sure we don't have
// any differences when running on client or server

typedef struct
{
	vec3_t		origin;			// full float precision
	vec3_t		velocity;		// full float precision

	vec3_t		forward, right, up;
	float		frametime;


	csurface_t	*groundsurface;
	cplane_t	groundplane;
	int			groundcontents;

	int			previous_origin[3];
	qboolean	ladder;
	vec3_t		ladder_normal;
	qboolean	ladder_detach;
} pml_t;

static qboolean PM_EasyLaddersEnabled (void)
{
	static cvar_t *cv_easy_ladders = NULL;
	if (!cv_easy_ladders)
		cv_easy_ladders = Cvar_Get ("sv_easy_ladders", "1", 0);
	if (!cv_easy_ladders || cv_easy_ladders->value == 0.0f)
		return false;
#if KINGPIN
	/* Restrict server-side easy ladders to KPX clients (which mirror sv_easy_ladders
	 * in client pmove) and bots (sv_thinking_client == NULL) so non-KPX clients stay
	 * on exact stock ladder physics with zero client/server prediction drift. */
	if (sv_thinking_client
		&& !sv_thinking_client->has_kpxopts
		&& !sv_thinking_client->kpx_capable
		&& sv_thinking_client->protocol != PROTOCOL_KPX)
		return false;
#endif
	return true;
}

static pmove_new_t		*pm;
static pml_t			pml;
static int				pm_origin32[3];
static int				pm_velocity32[3];
static qboolean			pm_has_ex;


// movement parameters
#define		pm_stopspeed 100.0f
#define		pm_maxspeed 300.0f
#define		pm_duckspeed 100.0f
#define		pm_accelerate 10.0f
#if KINGPIN
#define		pm_airaccelerate true
#else
qboolean	pm_airaccelerate = false;
#endif
#define		pm_wateraccelerate 10.0f
#define		pm_friction 6.0f
#define		pm_waterfriction  1.0f
#define		pm_waterspeed 400.0f

/*

  walking up a step should kill some velocity

*/


/*
==================
PM_ClipVelocity

Slide off of the impacting object
returns the blocked flags (1 = floor, 2 = step / wall)
==================
*/
#define	STOP_EPSILON	0.1f

void PM_ClipVelocity (vec3_t in, vec3_t normal, vec3_t out, float overbounce) // MH: no longer static (used in SV_BuildClientFrame)
{
	float	backoff;
	float	change;
	int		i;
	
	backoff = DotProduct (in, normal) * overbounce;

	for (i=0 ; i<3 ; i++)
	{
		change = normal[i]*backoff;
		out[i] = in[i] - change;
		if (out[i] > -STOP_EPSILON && out[i] < STOP_EPSILON)
			out[i] = 0;
	}
}




/*
==================
PM_StepSlideMove

Each intersection will try to step over the obstruction instead of
sliding along it.

Returns a new origin, velocity, and contact entity
Does not modify any world state?
==================
*/
#define	MIN_STEP_NORMAL	0.7f		// can't step up onto very steep slopes
#define	MAX_CLIP_PLANES	5
static void PM_StepSlideMove_ (void)
{
	int			bumpcount, numbumps;
	vec3_t		dir;
	float		d;
	int			numplanes;
	vec3_t		planes[MAX_CLIP_PLANES];
	vec3_t		primal_velocity;
	int			i, j;
	trace_t		trace;
	vec3_t		end;
	float		time_left;
	
	numbumps = 4;
	
	FastVectorCopy (pml.velocity, primal_velocity);
	numplanes = 0;
	
	time_left = pml.frametime;

	for (bumpcount=0 ; bumpcount<numbumps ; bumpcount++)
	{
		end[0] = pml.origin[0] + time_left * pml.velocity[0];
		end[1] = pml.origin[1] + time_left * pml.velocity[1];
		end[2] = pml.origin[2] + time_left * pml.velocity[2];

		trace = pm->trace (pml.origin, pm->mins, pm->maxs, end);

		if (trace.allsolid)
		{	// entity is trapped in another solid
			pml.velocity[2] = 0;	// don't build up falling damage
			return;
		}

		if (FLOAT_GT_ZERO(trace.fraction))
		{	// actually covered some distance
			FastVectorCopy (trace.endpos, pml.origin);
			numplanes = 0;
		}

		if (trace.fraction == 1)
			 break;		// moved the entire distance

		// save entity for contact
		if (pm->numtouch < MAXTOUCH && trace.ent)
		{
			pm->touchents[pm->numtouch] = trace.ent;
			pm->numtouch++;
		}
		
		time_left -= time_left * trace.fraction;

		// slide along this plane
		if (numplanes >= MAX_CLIP_PLANES)
		{	// this shouldn't really happen
			VectorClear (pml.velocity);
			break;
		}

		FastVectorCopy (trace.plane.normal, planes[numplanes]);
		numplanes++;

#if KINGPIN
		if (fabs(trace.plane.normal[2]) < 0.6)
			pm->wall_collision = 1;
#endif

#if 0
	float		rub;

		//
		// modify velocity so it parallels all of the clip planes
		//
		if (numplanes == 1)
		{	// go along this plane
			VectorCopy (pml.velocity, dir);
			VectorNormalize (dir);
			rub = 1.0 + 0.5 * DotProduct (dir, planes[0]);

			// slide along the plane
			PM_ClipVelocity (pml.velocity, planes[0], pml.velocity, 1.01);
			// rub some extra speed off on xy axis
			// not on Z, or you can scrub down walls
			pml.velocity[0] *= rub;
			pml.velocity[1] *= rub;
			pml.velocity[2] *= rub;
		}
		else if (numplanes == 2)
		{	// go along the crease
			VectorCopy (pml.velocity, dir);
			VectorNormalize (dir);
			rub = 1.0 + 0.5 * DotProduct (dir, planes[0]);

			// slide along the plane
			CrossProduct (planes[0], planes[1], dir);
			d = DotProduct (dir, pml.velocity);
			VectorScale (dir, d, pml.velocity);

			// rub some extra speed off
			VectorScale (pml.velocity, rub, pml.velocity);
		}
		else
		{
//			Con_Printf ("clip velocity, numplanes == %i\n",numplanes);
			VectorClear (pml.velocity);
			break;
		}

#else
//
// modify original_velocity so it parallels all of the clip planes
//
		for (i=0 ; i<numplanes ; i++)
		{
			PM_ClipVelocity (pml.velocity, planes[i], pml.velocity, 1.01f);
			for (j=0 ; j<numplanes ; j++)
				if (j != i)
				{
					if (DotProduct (pml.velocity, planes[j]) < 0)
						break;	// not ok
				}
			if (j == numplanes)
				break;
		}
		
		if (i != numplanes)
		{	// go along this plane
		}
		else
		{	// go along the crease
			if (numplanes != 2)
			{
//				Con_Printf ("clip velocity, numplanes == %i\n",numplanes);
				VectorClear (pml.velocity);
				break;
			}
			CrossProduct (planes[0], planes[1], dir);
			d = DotProduct (dir, pml.velocity);
			VectorScale (dir, d, pml.velocity);
		}
#endif
		//
		// if velocity is against the original velocity, stop dead
		// to avoid tiny occilations in sloping corners
		//
		if (DotProduct (pml.velocity, primal_velocity) <= 0)
		{
			VectorClear (pml.velocity);
			break;
		}
	}

	if (pm->s.pm_time)
	{
		FastVectorCopy (primal_velocity, pml.velocity);
	}

#if KINGPIN
	if (pm->groundentity && FLOAT_LE_ZERO(pml.velocity[2]))
	{
		VectorCopy(pml.origin, end);
		end[2] -= pml.frametime * 400;
		trace = pm->trace (pml.origin, pm->mins, pm->maxs, end);
		if (trace.fraction < 1 && !trace.startsolid)
			VectorCopy (trace.endpos, pml.origin);
	}
	if (pm->s.pm_type == PM_BIKE || pm->s.pm_type == PM_CAR)
	{
		float vl = VectorLength(primal_velocity);
		if (vl - VectorLength(pml.velocity) <= 10)
			return;
		VectorAdd(pml.origin, primal_velocity, end);
		trace = pm->trace (pml.origin, pm->mins, pm->maxs, end);
		if (trace.fraction < 1 && trace.plane.normal[2] > -0.8 && trace.plane.normal[2] < 0.5)
		{
			vec3_t v;
			VectorNormalize2(primal_velocity, v);
			VectorAdd(v, trace.plane.normal, v);
			VectorNormalize(v);
			VectorScale(v, vl, pml.velocity);
			if (trace.plane.normal[2] > -0.3)
				pml.velocity[2] += 180;
			pm->groundentity = NULL;
		}
	}
#endif
}

/*
==================
PM_StepSlideMove

==================
*/
static void PM_StepSlideMove (void)
{
	vec3_t		start_o, start_v;
	vec3_t		down_o, down_v;
	trace_t		trace;
	float		down_dist, up_dist;
//	vec3_t		delta;
	vec3_t		up, down;

	FastVectorCopy (pml.origin, start_o);
	FastVectorCopy (pml.velocity, start_v);

	PM_StepSlideMove_ ();

	FastVectorCopy (pml.origin, down_o);
	FastVectorCopy (pml.velocity, down_v);

	FastVectorCopy (start_o, up);
	up[2] += STEPSIZE;

	trace = pm->trace (up, pm->mins, pm->maxs, up);
	if (trace.allsolid)
		return;		// can't step up

	// try sliding above
	FastVectorCopy (up, pml.origin);
	FastVectorCopy (start_v, pml.velocity);

	PM_StepSlideMove_ ();

	// push down the final amount
	FastVectorCopy (pml.origin, down);
	down[2] -= STEPSIZE;
	trace = pm->trace (pml.origin, pm->mins, pm->maxs, down);
	if (!trace.allsolid)
	{
		FastVectorCopy (trace.endpos, pml.origin);
	}

#if 0
	VectorSubtract (pml.origin, up, delta);
	up_dist = DotProduct (delta, start_v);

	VectorSubtract (down_o, start_o, delta);
	down_dist = DotProduct (delta, start_v);
#else
	FastVectorCopy(pml.origin, up);

	// decide which one went farther
    down_dist = (down_o[0] - start_o[0])*(down_o[0] - start_o[0])
        + (down_o[1] - start_o[1])*(down_o[1] - start_o[1]);
    up_dist = (up[0] - start_o[0])*(up[0] - start_o[0])
        + (up[1] - start_o[1])*(up[1] - start_o[1]);
#endif

	if (down_dist > up_dist || trace.plane.normal[2] < MIN_STEP_NORMAL)
	{
		FastVectorCopy (down_o, pml.origin);
		FastVectorCopy (down_v, pml.velocity);
		return;
	}
	//!! Special case
	// if we were walking along a plane, then we need to copy the Z over
	pml.velocity[2] = down_v[2];
}


/*
==================
PM_Friction

Handles both ground friction and water friction
==================
*/
static void PM_Friction (void)
{
	float	*vel;
	float	speed, newspeed, control;
	float	friction;
	float	drop;

#if KINGPIN
	if (pm->s.pm_type == PM_CAR)
		return;
#endif

	vel = pml.velocity;
	
	speed = (float)sqrt(vel[0]*vel[0] +vel[1]*vel[1] + vel[2]*vel[2]);
	if (speed < 1)
	{
		vel[0] = 0;
		vel[1] = 0;
		return;
	}

	drop = 0;

// apply ground friction
	if ((pm->groundentity && pml.groundsurface && !(pml.groundsurface->flags & SURF_SLICK) ) || (pml.ladder) )
	{
		friction = pm_friction;
#if KINGPIN
		if (pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_BIKE)
		{
			friction *= 0.1f;
			if (pm->s.pm_type != PM_BIKE && VectorLength(pml.velocity) > 1000)
				friction *= 0.3f;
		}
#endif
		control = speed < pm_stopspeed ? pm_stopspeed : speed;
		drop += control*friction*pml.frametime;
	}

// apply water friction
#if KINGPIN
	if (pm->waterlevel >= 2 && !pml.ladder)
		drop += speed * pm_waterfriction * pm->waterlevel * pml.frametime;
	else if (pm->s.pm_type == PM_NORMAL_WITH_JETPACK)
		drop += 2 * speed * pm_waterfriction * pml.frametime;
#else
	if (pm->waterlevel && !pml.ladder)
		drop += speed*pm_waterfriction*pm->waterlevel*pml.frametime;
#endif

// scale the velocity
	newspeed = speed - drop;
	if (FLOAT_LT_ZERO(newspeed))
	{
		newspeed = 0;
	}
	newspeed /= speed;

	vel[0] = vel[0] * newspeed;
	vel[1] = vel[1] * newspeed;
	vel[2] = vel[2] * newspeed;
}


/*
==============
PM_Accelerate

Handles user intended acceleration
==============
*/
static void PM_Accelerate (vec3_t wishdir, float wishspeed, float accel)
{
	float		addspeed, accelspeed, currentspeed;

#if KINGPIN
	if (pm->s.pm_type == PM_CAR)
		return;
	if (pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_HOVERCAR_GROUND || (pm->s.pm_type == PM_BIKE && pm->cmd.forwardmove >= 0))
	{
//		vec3_t v;
		wishspeed += wishspeed;
		accel *= (float)(VectorLength(pml.velocity) / (2 * pm_maxspeed) * 0.08 + 0.02);
		if (pm->s.pm_type == PM_BIKE)
			accel *= 0.75;
		// MH: Kingpin does this (prevent forward acceleration while moving backwards) but it seems silly
/*		if (VectorNormalize2(pml.velocity, v) > 0 && DotProduct(v, wishdir) < 0)
		{
			wishspeed = 0;
			VectorCopy(pml.forward, wishdir);
		}*/
	}
	if ((pm->s.pm_type != PM_HOVERCAR_GROUND && pm->s.pm_type != PM_BIKE) || pm->groundentity)
	{
#endif

	currentspeed = DotProduct (pml.velocity, wishdir);
	addspeed = wishspeed - currentspeed;

	if (FLOAT_LE_ZERO (addspeed))
#if KINGPIN
		goto skipaccel;
#else
		return;
#endif

	accelspeed = accel*pml.frametime*wishspeed;
	if (accelspeed > addspeed)
		accelspeed = addspeed;
	
	pml.velocity[0] += accelspeed*wishdir[0];
	pml.velocity[1] += accelspeed*wishdir[1];
	pml.velocity[2] += accelspeed*wishdir[2];

#if KINGPIN
		wishspeed = accelspeed;
	}
skipaccel:
	if ((((pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_HOVERCAR_GROUND) && pm->cmd.forwardmove > 0) || pm->s.pm_type == PM_BIKE) && VectorLength(pml.velocity) > 0)
	{
		vec3_t v, v2;
		float len = VectorNormalize2(pml.velocity, v);
		float t = (pm->s.pm_type == PM_BIKE && pm->groundentity ? 1 : 2 * pml.frametime);
		float dp = DotProduct(pml.forward, v);
		if (FLOAT_EQ_ZERO(wishdir[0]) && FLOAT_EQ_ZERO(wishdir[1]))
			VectorScale(pml.forward, dp > 0 ? t : -t, v2);
		else if (dp > 0)
			VectorScale((pm->cmd.forwardmove < 0 ? pml.forward : wishdir), t, v2);
		else if (pm->cmd.forwardmove <= 0)
			return;
		else
#if 0 // MH: Kingpin does this but it leaves v2 uninitialized (also wishspeed is 0 without the "silly" code above commented out)
			VectorMA(pml.velocity, wishspeed * 2, wishdir, pml.velocity);
#else // MH: just returning instead
			return;
#endif
		VectorMA(v2, 1 - t, v, v2);
		VectorNormalize(v2);
		VectorScale(v2, len, pml.velocity);
	}
#endif
}

static void PM_AirAccelerate (vec3_t wishdir, float wishspeed, float accel)
{
	float		addspeed, accelspeed, currentspeed, wishspd = wishspeed;
		
	if (wishspd > 30)
		wishspd = 30;
	currentspeed = DotProduct (pml.velocity, wishdir);
	addspeed = wishspd - currentspeed;

	if (FLOAT_LE_ZERO(addspeed))
		return;

	accelspeed = accel * wishspeed * pml.frametime;
	if (accelspeed > addspeed)
		accelspeed = addspeed;
	
	pml.velocity[0] += accelspeed*wishdir[0];
	pml.velocity[1] += accelspeed*wishdir[1];
	pml.velocity[2] += accelspeed*wishdir[2];
}

/*
=============
PM_AddCurrents
=============
*/
static void PM_AddCurrents (vec3_t	wishvel)
{
	vec3_t	v;
	float	s;

	//
	// account for ladders
	//

	if (pml.ladder && fabs(pml.velocity[2]) <= 200)
	{
		if (PM_EasyLaddersEnabled ())
		{
			float		nx = pml.ladder_normal[0];
			float		ny = pml.ladder_normal[1];
			float		tx_u = -ny;
			float		ty_u = nx;
			float		away = wishvel[0] * nx + wishvel[1] * ny;
			float		wish_horiz = (float)sqrt (wishvel[0] * wishvel[0] + wishvel[1] * wishvel[1]);

			/* Require a deliberate push away from the ladder (e.g. S backpedal or turning away + W)
			 * so small aim wobbles (away 10..60 u/s) never cause hair-trigger drops. */
			pml.ladder_detach = (away > 80.0f && away > 0.35f * wish_horiz) ? true : false;
			if (pml.ladder_detach)
			{
				if (pm->cmd.upmove > 0)
					wishvel[2] = 200;
				else if (pm->cmd.upmove < 0)
					wishvel[2] = -200;
				else
					wishvel[2] = 0;
			}
			else
			{
				const float	into_limit = -25.0f;
				const float	fwd_tan_limit = 28.0f;
				const float	strafe_tan_limit = 64.0f;
				float		fwd_tan = (pml.forward[0] * tx_u + pml.forward[1] * ty_u) * pm->cmd.forwardmove;
				float		side_tan = (pml.right[0] * tx_u + pml.right[1] * ty_u) * pm->cmd.sidemove;
				float		tan_out, tan_max, clamped_away;

				if ((pm->viewangles[PITCH] <= -5) && (pm->cmd.forwardmove > 0))
					wishvel[2] = 200;
				else if ((pm->viewangles[PITCH] >= 15) && (pm->cmd.forwardmove > 0))
					wishvel[2] = -200;
				else if (pm->cmd.upmove > 0)
					wishvel[2] = 200;
				else if (pm->cmd.upmove < 0)
					wishvel[2] = -200;
				else
					wishvel[2] = 0;

				/* Separate unintentional tangential slide from angled W (tight ~28 u/s rung grip)
				 * from deliberate A/D strafing (controlled ~64 u/s sideways speed). */
				if (fwd_tan > fwd_tan_limit)
					fwd_tan = fwd_tan_limit;
				else if (fwd_tan < -fwd_tan_limit)
					fwd_tan = -fwd_tan_limit;

				if (side_tan > strafe_tan_limit)
					side_tan = strafe_tan_limit;
				else if (side_tan < -strafe_tan_limit)
					side_tan = -strafe_tan_limit;

				tan_out = fwd_tan + side_tan;
				tan_max = (pm->cmd.sidemove != 0) ? strafe_tan_limit : fwd_tan_limit;
				if (tan_out > tan_max)
					tan_out = tan_max;
				else if (tan_out < -tan_max)
					tan_out = -tan_max;

				/* Clamp normal component to [-25, 0] while latched: gentle push into rungs for
				 * clean climb/ledge top-out, and zero outward drift from small aim wobbles. */
				clamped_away = away;
				if (clamped_away < into_limit)
					clamped_away = into_limit;
				else if (clamped_away > 0.0f)
					clamped_away = 0.0f;

				wishvel[0] = clamped_away * nx + tan_out * tx_u;
				wishvel[1] = clamped_away * ny + tan_out * ty_u;
			}
		}
		else
		{
			if ((pm->viewangles[PITCH] <= -15) && (pm->cmd.forwardmove > 0))
				wishvel[2] = 200;
			else if ((pm->viewangles[PITCH] >= 15) && (pm->cmd.forwardmove > 0))
				wishvel[2] = -200;
			else if (pm->cmd.upmove > 0)
				wishvel[2] = 200;
			else if (pm->cmd.upmove < 0)
				wishvel[2] = -200;
			else
				wishvel[2] = 0;

			// limit horizontal speed when on a ladder
			if (wishvel[0] < -25)
				wishvel[0] = -25;
			else if (wishvel[0] > 25)
				wishvel[0] = 25;

			if (wishvel[1] < -25)
				wishvel[1] = -25;
			else if (wishvel[1] > 25)
				wishvel[1] = 25;
		}
	}


	//
	// add water currents
	//

	if (pm->watertype & MASK_CURRENT)
	{
		VectorClear (v);

		if (pm->watertype & CONTENTS_CURRENT_0)
			v[0] += 1;
		if (pm->watertype & CONTENTS_CURRENT_90)
			v[1] += 1;
		if (pm->watertype & CONTENTS_CURRENT_180)
			v[0] -= 1;
		if (pm->watertype & CONTENTS_CURRENT_270)
			v[1] -= 1;
		if (pm->watertype & CONTENTS_CURRENT_UP)
			v[2] += 1;
		if (pm->watertype & CONTENTS_CURRENT_DOWN)
			v[2] -= 1;

		s = pm_waterspeed;
		if ((pm->waterlevel == 1) && (pm->groundentity))
			s /= 2;

		VectorMA (wishvel, s, v, wishvel);
	}

	//
	// add conveyor belt velocities
	//

	if (pm->groundentity)
	{
		VectorClear (v);

		if (pml.groundcontents & CONTENTS_CURRENT_0)
			v[0] += 1;
		if (pml.groundcontents & CONTENTS_CURRENT_90)
			v[1] += 1;
		if (pml.groundcontents & CONTENTS_CURRENT_180)
			v[0] -= 1;
		if (pml.groundcontents & CONTENTS_CURRENT_270)
			v[1] -= 1;
		if (pml.groundcontents & CONTENTS_CURRENT_UP)
			v[2] += 1;
		if (pml.groundcontents & CONTENTS_CURRENT_DOWN)
			v[2] -= 1;

		VectorMA (wishvel, 100 /* pm->groundentity->speed */, v, wishvel);
	}
}


/*
===================
PM_WaterMove

===================
*/
static void PM_WaterMove (void)
{
	vec3_t	wishvel;
	float	wishspeed;
	vec3_t	wishdir;

	int		forwardmove, sidemove, upmove;

	//r1: keep a local version of these values, this prevents a physics exploit where a ridiculously high
	//forwardmove/sidemove can allow player to negate effects of water currents. value of 400 is still higher
	//than maxvel (300), but 400 is the default q2 run speed, so we keep it for compatibility.
	if (pm->cmd.forwardmove > 400)
		forwardmove = 400;
	else if (pm->cmd.forwardmove < -400)
		forwardmove = -400;
	else
		forwardmove = pm->cmd.forwardmove;

	if (pm->cmd.sidemove > 400)
		sidemove = 400;
	else if (pm->cmd.sidemove < -400)
		sidemove = -400;
	else
		sidemove = pm->cmd.sidemove;

	if (pm->cmd.upmove > 400)
		upmove = 400;
	else if (pm->cmd.upmove < -400)
		upmove = -400;
	else
		upmove = pm->cmd.upmove;

//
// user intentions
//
	wishvel[0] = pml.forward[0] * forwardmove + pml.right[0] * sidemove;
	wishvel[1] = pml.forward[1] * forwardmove + pml.right[1] * sidemove;
	wishvel[2] = pml.forward[2] * forwardmove + pml.right[2] * sidemove;

	if (!forwardmove && !sidemove && !upmove)
		wishvel[2] -= 60;		// drift towards bottom
	else
		wishvel[2] += upmove;

	PM_AddCurrents (wishvel);

	FastVectorCopy (wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);

	if (wishspeed > pm_maxspeed)
	{
		VectorScale (wishvel, pm_maxspeed/wishspeed, wishvel);
		wishspeed = pm_maxspeed;
	}

	wishspeed *= 0.5f;

	PM_Accelerate (wishdir, wishspeed, pm_wateraccelerate);

	PM_StepSlideMove ();
}


/*
===================
PM_AirMove

===================
*/
static void PM_AirMove (void)
{
	//int			i;
	vec3_t		wishvel;
	float		fmove, smove;
	vec3_t		wishdir;
	float		wishspeed;
	float		maxspeed;

	fmove = pm->cmd.forwardmove;
	smove = pm->cmd.sidemove;

#if KINGPIN
	if (pm->s.pm_type == PM_BIKE)
	{
		if (fmove < 0)
			fmove *= 0.1f;
		smove = 0;
	}
	if (pm->s.pm_type == PM_HOVERCAR)
	{
		pml.right[2] = 0;
		VectorNormalize (pml.forward);
		VectorNormalize (pml.right);
	}
#endif

//!!!!! pitch should be 1/3 so this isn't needed??!
#if 0
	pml.forward[2] = 0;
	pml.right[2] = 0;
	VectorNormalize (pml.forward);
	VectorNormalize (pml.right);
#endif

	//for (i=0 ; i<2 ; i++)
	wishvel[0] = pml.forward[0]*fmove + pml.right[0]*smove;
	wishvel[1] = pml.forward[1]*fmove + pml.right[1]*smove;
	wishvel[2] = 0;
#if KINGPIN
	if (pm->s.pm_type == PM_HOVERCAR)
		wishvel[2] = pml.forward[2]*fmove + pml.right[2]*smove + pm->cmd.upmove;
#endif

	PM_AddCurrents (wishvel);

	FastVectorCopy (wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);

//
// clamp to server defined max speed
//
	maxspeed = (pm->s.pm_flags & PMF_DUCKED) ? pm_duckspeed : pm_maxspeed;

#if KINGPIN
	if (pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_BIKE)
		maxspeed += maxspeed;
#endif

	if (wishspeed > maxspeed)
	{
		VectorScale (wishvel, maxspeed/wishspeed, wishvel);
		wishspeed = maxspeed;
	}
	
#if KINGPIN
	if (pm->s.pm_type == PM_HOVERCAR)
	{
		PM_Accelerate (wishdir, wishspeed, 3);
		if (FLOAT_NE_ZERO(wishvel[0]) || FLOAT_NE_ZERO(wishvel[1]) || FLOAT_EQ_ZERO(wishvel[2]))
			PM_StepSlideMove ();
		return;
	}
	if (pm->s.pm_type == PM_NORMAL_WITH_JETPACK && !pm->groundentity)
	{
		PM_Accelerate (wishdir, wishspeed, 10.0f/6.0f);
		if (FLOAT_NE_ZERO(wishvel[0]) || FLOAT_NE_ZERO(wishvel[1]) || FLOAT_EQ_ZERO(wishvel[2]))
			PM_StepSlideMove ();
		return;
	}
#endif

	if ( pml.ladder )
	{
		float	ladder_accel = pm_accelerate;
		if (PM_EasyLaddersEnabled () && !pml.ladder_detach && pm->cmd.sidemove != 0
			&& wishspeed > 0.0f && wishspeed < pm_stopspeed)
		{
			/* Compensate for pm_stopspeed friction floor (600 u/s^2) so deliberate stationary
			 * A/D ladder strafing reaches its controlled ~64 u/s cap crisply instead of sluggishly. */
			ladder_accel = pm_accelerate * (pm_stopspeed / wishspeed);
		}
		PM_Accelerate (wishdir, wishspeed, ladder_accel);
		if (FLOAT_EQ_ZERO(wishvel[2]))
		{
			if (pml.ladder_detach && PM_EasyLaddersEnabled ())
			{
				pml.velocity[2] -= pm->s.gravity * pml.frametime;
			}
			else if (FLOAT_GT_ZERO(pml.velocity[2]))
			{
				pml.velocity[2] -= pm->s.gravity * pml.frametime;
				if (FLOAT_LT_ZERO(pml.velocity[2]))
					pml.velocity[2]  = 0;
			}
			else
			{
				pml.velocity[2] += pm->s.gravity * pml.frametime;
				if (FLOAT_GT_ZERO (pml.velocity[2]))
					pml.velocity[2]  = 0;
			}
		}
		PM_StepSlideMove ();
	}
	else if ( pm->groundentity )
	{	// walking on ground
		pml.velocity[2] = 0; //!!! this is before the accel
		PM_Accelerate (wishdir, wishspeed, pm_accelerate);

// PGM	-- fix for negative trigger_gravity fields
//		pml.velocity[2] = 0;
#if !KINGPIN
		if(pm->s.gravity > 0)
			pml.velocity[2] = 0;
		else
#endif
			pml.velocity[2] -= pm->s.gravity * pml.frametime;
// PGM

#if KINGPIN
		if (pm->s.pm_type != PM_HOVERCAR_GROUND && pm->s.pm_type != PM_BIKE)
#endif
		if (FLOAT_EQ_ZERO(pml.velocity[0]) && FLOAT_EQ_ZERO(pml.velocity[1]))
			return;
		PM_StepSlideMove ();
	}
	else
	{	// not on ground, so little effect on velocity
		if (pm_airaccelerate)
			PM_AirAccelerate (wishdir, wishspeed, pm_accelerate);
		else
			PM_Accelerate (wishdir, wishspeed, 1);
		// add gravity
		pml.velocity[2] -= pm->s.gravity * pml.frametime;
		PM_StepSlideMove ();
	}
}



/*
=============
PM_CatagorizePosition
=============
*/
static void PM_CatagorizePosition (void)
{
	vec3_t		point;
	int			cont;
	trace_t		trace;
	float		sample1;
	float		sample2;

// if the player hull point one unit down is solid, the player
// is on ground

// see if standing on something solid	
	point[0] = pml.origin[0];
	point[1] = pml.origin[1];
	point[2] = pml.origin[2] - 0.25f;

#if KINGPIN
	if (pml.velocity[2] > (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_BIKE ? 360 : 180))
#else
	if (pml.velocity[2] > 180) //!!ZOID changed from 100 to 180 (ramp accel)
#endif
	{
		pm->s.pm_flags &= ~PMF_ON_GROUND;
		pm->groundentity = NULL;
	}
	else
	{
		trace = pm->trace (pml.origin, pm->mins, pm->maxs, point);
		pml.groundplane = trace.plane;
		pml.groundsurface = trace.surface;
		pml.groundcontents = trace.contents;

#if KINGPIN
		pm->footsteptype = 0;
		if (!(trace.surface->flags & SURF_CONCRETE))
		{
			if (trace.surface->flags & SURF_FABRIC)
				pm->footsteptype = 1;
			else if (trace.surface->flags & SURF_GRAVEL)
				pm->footsteptype = 2;
			else if (trace.surface->flags & SURF_METAL)
				pm->footsteptype = 3;
			else if (trace.surface->flags & SURF_METAL_L)
				pm->footsteptype = 4;
			else if (trace.surface->flags & SURF_SNOW)
				pm->footsteptype = 5;
			else if (trace.surface->flags & SURF_TILE)
				pm->footsteptype = 6;
			else if (trace.surface->flags & SURF_WOOD)
				pm->footsteptype = 7;
			else if (trace.surface->flags & SURF_WATER)
				pm->footsteptype = 8;
		}
#endif

		if (!trace.ent || (trace.plane.normal[2] < 0.7f && !trace.startsolid) )
		{
			pm->groundentity = NULL;
			pm->s.pm_flags &= ~PMF_ON_GROUND;
		}
		else
		{
			pm->groundentity = trace.ent;

			// hitting solid ground will end a waterjump
			if (pm->s.pm_flags & PMF_TIME_WATERJUMP)
			{
				pm->s.pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_TELEPORT);
				pm->s.pm_time = 0;
			}

			if (! (pm->s.pm_flags & PMF_ON_GROUND) )
			{	// just hit the ground
				pm->s.pm_flags |= PMF_ON_GROUND;
				// don't do landing time if we were just going down a slope
#if KINGPIN
				if (pml.velocity[2] < -200)
#else
				if (pml.velocity[2] < -200 && !pm->strafehack)
#endif
				{
					//Com_Printf ("Zoink! ms=%d vel = %f\n", LOG_GENERAL, pm->cmd.msec, pml.velocity[2]);
					pm->s.pm_flags |= PMF_TIME_LAND;
					// don't allow another jump for a little while
					if (pml.velocity[2] < -400)
						pm->s.pm_time = 25;	
					else
						pm->s.pm_time = 18;
				}
			}
		}

#if 0
		if (trace.fraction < 1.0f && trace.ent && FLOAT_LT_ZERO(pml.velocity[2]))
			pml.velocity[2] = 0;
#endif

		if (pm->numtouch < MAXTOUCH && trace.ent)
		{
			pm->touchents[pm->numtouch] = trace.ent;
			pm->numtouch++;
		}
	}

//
// get waterlevel, accounting for ducking
//
	pm->waterlevel = 0;
	pm->watertype = 0;

	sample2 = pm->viewheight - pm->mins[2];
	if (pm_rules_mask & PMR_WATERLEVEL_FIX)
		sample1 = sample2 * 0.6f; // MH: weapon is higher than half way up
	else
		sample1 = sample2 * 0.5f;

	point[2] = pml.origin[2] + pm->mins[2] + 1;	
	cont = pm->pointcontents (point);

	if (cont & MASK_WATER)
	{
		pm->watertype = cont;
		pm->waterlevel = 1;
		point[2] = pml.origin[2] + pm->mins[2] + sample1;
		cont = pm->pointcontents (point);
		if (cont & MASK_WATER)
		{
			pm->waterlevel = 2;
			point[2] = pml.origin[2] + pm->mins[2] + sample2;
			cont = pm->pointcontents (point);
			if (cont & MASK_WATER)
				pm->waterlevel = 3;
		}
	}

#if KINGPIN
	if (pm->waterlevel == 1)
		pm->footsteptype = 8;
#endif
}


/*
=============
PM_CheckJump
=============
*/
static void PM_CheckJump (void)
{
#if KINGPIN
	if (pm->s.pm_type == PM_NORMAL_WITH_JETPACK)
	{
		if (!pm->cmd.upmove)
			return;
		if (pm->cmd.upmove > 0)
		{
			pml.velocity[2] += 3 * pm->cmd.upmove * pml.frametime;
			if (pml.velocity[2] > 500)
				pml.velocity[2] = 500;
		}
		else if (pml.velocity[2] < 300)
			pml.velocity[2] = -300;
		pm->groundentity = NULL;
		return;
	}
	if (pm->s.pm_type == PM_BIKE)
		return;
#endif

	if (pm->s.pm_flags & PMF_TIME_LAND)
	{	// hasn't been long enough since landing to jump again
		return;
	}

	if (pm->cmd.upmove < 10)
	{	// not holding jump
		pm->s.pm_flags &= ~PMF_JUMP_HELD;
		return;
	}

	// must wait for jump to be released
	if (pm->s.pm_flags & PMF_JUMP_HELD)
		return;

	if (pm->s.pm_type == PM_DEAD)
		return;

	if (pm->waterlevel >= 2)
	{	// swimming, not jumping
		pm->groundentity = NULL;

		if (pml.velocity[2] <= -300)
			return;

		if (pm->watertype == CONTENTS_WATER)
			pml.velocity[2] = 100;
		else if (pm->watertype == CONTENTS_SLIME)
			pml.velocity[2] = 80;
		else
			pml.velocity[2] = 50;
		return;
	}

#if KINGPIN
		if (pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_HOVERCAR_GROUND)
		{
//todo
			return;
		}
#endif

	if (pm->groundentity == NULL)
		return;		// in air, so no effect

	pm->s.pm_flags |= PMF_JUMP_HELD;

	pm->groundentity = NULL;
	pml.velocity[2] += 270;
	if (pml.velocity[2] < 270)
		pml.velocity[2] = 270;
}


/*
=============
PM_CheckSpecialMovement
=============
*/
static void PM_CheckSpecialMovement (void)
{
	vec3_t	spot;
	int		cont;
	vec3_t	flatforward;
	trace_t	trace;

	// MH: don't do ladders or waterjumps if dead
	if (pm->s.pm_type >= PM_DEAD)
		return;

	if (pm->s.pm_time)
		return;

	pml.ladder = false;
	pml.ladder_detach = false;
	VectorClear (pml.ladder_normal);

	// check for ladder
	flatforward[0] = pml.forward[0];
	flatforward[1] = pml.forward[1];
	flatforward[2] = 0;
	VectorNormalize (flatforward);

	VectorMA (pml.origin, 1, flatforward, spot);
	trace = pm->trace (pml.origin, pm->mins, pm->maxs, spot);
	if (!((trace.fraction < 1) && (trace.contents & CONTENTS_LADDER))
		&& PM_EasyLaddersEnabled () && !pm->groundentity && fabs (pml.velocity[2]) <= 200.0)
	{
		/* Airborne side-glance / angled-approach retention: probe 1.5u at +/-45 deg from flatforward
		 * so glancing sideways mid-climb never drops you, while never grabbing ladders behind your back. */
		static const float	diag_s = 0.70710678f;
		vec3_t				flatright, probe_dir;
		int					k;

		flatright[0] = flatforward[1];
		flatright[1] = -flatforward[0];
		flatright[2] = 0;

		for (k = 0; k < 2; k++)
		{
			float	sgn = (k == 0) ? 1.0f : -1.0f;
			trace_t	dtrace;

			probe_dir[0] = (flatforward[0] + sgn * flatright[0]) * diag_s;
			probe_dir[1] = (flatforward[1] + sgn * flatright[1]) * diag_s;
			probe_dir[2] = 0;
			VectorMA (pml.origin, 1.5f, probe_dir, spot);
			dtrace = pm->trace (pml.origin, pm->mins, pm->maxs, spot);
			if ((dtrace.fraction < 1) && (dtrace.contents & CONTENTS_LADDER))
			{
				float	hnx = dtrace.plane.normal[0];
				float	hny = dtrace.plane.normal[1];
				float	hlen = (float)sqrt (hnx * hnx + hny * hny);
				if (hlen >= 0.001f)
				{
					hnx /= hlen;
					hny /= hlen;
					/* Front-hemisphere check: ladder face must not be behind the player's back */
					if (flatforward[0] * hnx + flatforward[1] * hny <= 0.05f)
					{
						trace = dtrace;
						break;
					}
				}
			}
		}
	}
	if ((trace.fraction < 1) && (trace.contents & CONTENTS_LADDER))
	{
		pml.ladder = true;
		pml.ladder_normal[0] = trace.plane.normal[0];
		pml.ladder_normal[1] = trace.plane.normal[1];
		pml.ladder_normal[2] = 0;
		if (VectorNormalize (pml.ladder_normal) < 0.001f)
		{
			pml.ladder_normal[0] = -flatforward[0];
			pml.ladder_normal[1] = -flatforward[1];
			pml.ladder_normal[2] = 0;
		}
		if (PM_EasyLaddersEnabled () && pm->groundentity)
		{
			float		raw_x = flatforward[0] * pm->cmd.forwardmove + pml.right[0] * pm->cmd.sidemove;
			float		raw_y = flatforward[1] * pm->cmd.forwardmove + pml.right[1] * pm->cmd.sidemove;
			float		away = raw_x * pml.ladder_normal[0] + raw_y * pml.ladder_normal[1];
			float		tx = raw_x - away * pml.ladder_normal[0];
			float		ty = raw_y - away * pml.ladder_normal[1];
			float		side = (float)sqrt (tx * tx + ty * ty);
			qboolean	want_up = ((pm->viewangles[PITCH] <= -5) && (pm->cmd.forwardmove > 0)) || (pm->cmd.upmove > 0);
			qboolean	want_down = ((pm->viewangles[PITCH] >= 15) && (pm->cmd.forwardmove > 0)) || (pm->cmd.upmove < 0);
			qboolean	push_into = (-away > 40.0f && -away >= side * 0.7f) ? true : false;
			qboolean	walking_away = (away > 20.0f) ? true : false;
			qboolean	passing_sideways = (side > 25.0f && -away < side * 0.85f) ? true : false;

			/* On the ground, latch cleanly when actively pressing into the ladder face to climb,
			 * while refusing to glue when walking away, brushing past sideways, or walking level. */
			if (walking_away)
				pml.ladder = false;
			else if (push_into && (want_up || want_down))
				pml.ladder = true;
			else if (passing_sideways || (!want_up && !want_down))
				pml.ladder = false;
		}
	}

	// check for water jump
	if (pm->waterlevel != 2)
		return;

	VectorMA (pml.origin, 30, flatforward, spot);
	spot[2] += (pm_rules_mask & PMR_WATERLEVEL_FIX) ? 10 : 4;
	cont = pm->pointcontents (spot);
	if (!(cont & CONTENTS_SOLID))
		return;

	spot[2] += (pm_rules_mask & PMR_WATERLEVEL_FIX) ? 22 : 16;
	cont = pm->pointcontents (spot);
	if (cont)
		return;
	// jump out of water
	VectorScale (flatforward, 50, pml.velocity);
	pml.velocity[2] = 350;

	pm->s.pm_flags |= PMF_TIME_WATERJUMP;
	pm->s.pm_time = 255;
}


/*
===============
PM_FlyMove
===============
*/
//void PM_FlyMove (qboolean doclip)
static void PM_FlyMove (void)
{
	float	speed, drop, friction, control, newspeed;
	float	currentspeed, addspeed, accelspeed;
	vec3_t		wishvel;
	float		fmove, smove;
	vec3_t		wishdir;
	float		wishspeed;
	//vec3_t		end;
	//trace_t	trace;

#if KINGPIN
	float maxspeed = pm_maxspeed;

	pm->viewheight = (pm_rules_mask & PMR_FLYVIEW_36) ? 36.0f : 40.0f;
#else
	pm->viewheight = 22;
#endif

	// friction

	speed = VectorLength (pml.velocity);
	if (speed < 1)
	{
		VectorClear (pml.velocity);
	}
	else
	{
		drop = 0;

		friction = pm_friction*1.5f;	// extra friction
		control = speed < pm_stopspeed ? pm_stopspeed : speed;
		drop += control*friction*pml.frametime;

		// scale the velocity
		newspeed = speed - drop;
		if (FLOAT_LT_ZERO(newspeed))
			newspeed = 0;
		newspeed /= speed;

		VectorScale (pml.velocity, newspeed, pml.velocity);
	}

	// accelerate
	fmove = pm->cmd.forwardmove;
	smove = pm->cmd.sidemove;

	VectorNormalize (pml.forward);
	VectorNormalize (pml.right);

#if KINGPIN
	if (pm->s.pm_type == PM_SPECTATOR)
	{
		fmove *= 3;
		maxspeed *= 3;
	}
#endif

	wishvel[0] = pml.forward[0]*fmove + pml.right[0]*smove;
	wishvel[1] = pml.forward[1]*fmove + pml.right[1]*smove;
	wishvel[2] = pml.forward[2]*fmove + pml.right[2]*smove;

	wishvel[2] += pm->cmd.upmove;

	FastVectorCopy (wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);

	//
	// clamp to server defined max speed
	//
#if KINGPIN
	if (wishspeed > maxspeed)
	{
		VectorScale (wishvel, maxspeed/wishspeed, wishvel);
		wishspeed = maxspeed;
	}
#else
	if (wishspeed > pm_maxspeed)
	{
		VectorScale (wishvel, pm_maxspeed/wishspeed, wishvel);
		wishspeed = pm_maxspeed;
	}
#endif


	currentspeed = DotProduct(pml.velocity, wishdir);
	addspeed = wishspeed - currentspeed;
	if (FLOAT_LE_ZERO (addspeed))
		return;
	accelspeed = pm_accelerate*pml.frametime*wishspeed;
	if (accelspeed > addspeed)
		accelspeed = addspeed;
	
	pml.velocity[0] += accelspeed*wishdir[0];
	pml.velocity[1] += accelspeed*wishdir[1];
	pml.velocity[2] += accelspeed*wishdir[2];

	VectorMA (pml.origin, pml.frametime, pml.velocity, pml.origin);
}


/*
==============
PM_CheckDuck

Sets mins, maxs, and pm->viewheight
==============
*/
static void PM_CheckDuck (void)
{
	trace_t	trace;

#if !KINGPIN
	if (!pm->enhanced)
#endif
	{

		pm->mins[0] = -16;
		pm->mins[1] = -16;

		pm->maxs[0] = 16;
		pm->maxs[1] = 16;


		if (pm->s.pm_type == PM_GIB)
		{
			pm->mins[2] = 0;
			pm->maxs[2] = 16;
			pm->viewheight = 8;
			return;
		}

		pm->mins[2] = -24;

#if KINGPIN
		if (pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_BIKE)
		{
			pm->mins[2] = -2;
		}
		else
#endif
		if (pm->s.pm_type == PM_DEAD)
		{
			if (pm_rules_mask & PMR_DEADHEIGHT_FIX)
			{
				pm->maxs[2] = -4;
				pm->viewheight = -8;
				return;
			}
			else
			{
				pm->s.pm_flags |= PMF_DUCKED;
			}
		}
		else if (pm->cmd.upmove < 0 && (pm->s.pm_flags & PMF_ON_GROUND) )
		{	// duck
			pm->s.pm_flags |= PMF_DUCKED;
		}
		else
		{	// stand up if possible
			if (pm->s.pm_flags & PMF_DUCKED)
			{
				// try to stand up
#if KINGPIN
				pm->maxs[2] = 48;
#else
				pm->maxs[2] = 32;
#endif
				trace = pm->trace (pml.origin, pm->mins, pm->maxs, pml.origin);
				if (!trace.allsolid)
					pm->s.pm_flags &= ~PMF_DUCKED;
			}
		}

		if (pm->s.pm_flags & PMF_DUCKED)
		{
#if KINGPIN
			pm->maxs[2] = 24;
			pm->viewheight = 18;
#else
			pm->maxs[2] = 4;
			pm->viewheight = -2;
#endif
		}
		else
		{
#if KINGPIN
			pm->maxs[2] = 48;
			pm->viewheight = 36;
#else
			pm->maxs[2] = 32;
			pm->viewheight = 22;
#endif
		}

#if KINGPIN
		if (pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_BIKE)
		{
			pm->mins[0] = -32;
			pm->mins[1] = -32;

			pm->maxs[0] = 32;
			pm->maxs[1] = 32;
		}
#endif
	}
#if !KINGPIN
	else
	{
		if (pm->s.pm_type == PM_GIB)
		{
			pm->mins[2] = 0;
			pm->maxs[2] = 16;
			pm->viewheight = 8;
			return;
		}

		pm->mins[2] = -24;

		if (pm->s.pm_type == PM_DEAD)
		{
			pm->s.pm_flags |= PMF_DUCKED;
		}
		else if (pm->cmd.upmove < 0 && (pm->s.pm_flags & PMF_ON_GROUND) )
		{	// duck
			pm->s.pm_flags |= PMF_DUCKED;
		}
		else
		{	// stand up if possible
			if (pm->s.pm_flags & PMF_DUCKED)
			{
				vec3_t up;
				FastVectorCopy (pm->maxs, up);

				// try to stand up
				up[2] *= 2;
				trace = pm->trace (pml.origin, pm->mins, up, pml.origin);
				if (!trace.allsolid)
					pm->s.pm_flags &= ~PMF_DUCKED;
			}
		}
	}
#endif
}


/*
==============
PM_DeadMove
==============
*/
static void PM_DeadMove (void)
{
	float	forward;

	if (!pm->groundentity)
		return;

	// extra friction

	forward = VectorLength (pml.velocity);
	forward -= 20;
	if (FLOAT_LE_ZERO(forward))
	{
		VectorClear (pml.velocity);
	}
	else
	{
		VectorNormalize (pml.velocity);
		VectorScale (pml.velocity, forward, pml.velocity);
	}
}


static int16 PM_ClampShort32 (int v)
{
	if (v < -32768)
		return -32768;
	if (v > 32767)
		return 32767;
	return (int16)v;
}

static qboolean	PM_GoodPosition (void)
{
	trace_t	trace;
	vec3_t	origin, end;

	if (pm->s.pm_type == PM_SPECTATOR)
		return true;

	origin[0] = end[0] = (pm_has_ex ? pm_origin32[0] : pm->s.origin[0])*0.125f;
	origin[1] = end[1] = (pm_has_ex ? pm_origin32[1] : pm->s.origin[1])*0.125f;
	origin[2] = end[2] = (pm_has_ex ? pm_origin32[2] : pm->s.origin[2])*0.125f;
	trace = pm->trace (origin, pm->mins, pm->maxs, end);

	return !trace.allsolid;
}

/*
================
PM_SnapPosition

On exit, the origin will have a value that is pre-quantized to the 0.125
precision of the network channel and in a valid position.
================
*/
static void PM_SnapPosition (void)
{
	int		sign[3];
	int		i, j, bits;
	int		base[3];
	// try all single bits first
	static const int jitterbits[8] = {0,4,1,2,3,5,6,7};

	qboolean fix = false;
	if (sv_thinking_client && sv_thinking_client->edict && sv_thinking_client->edict->inuse
		&& (pm_has_ex ? pm_origin32[0] : pm->s.origin[0]) * 0.125f == sv_thinking_client->edict->s.origin[0]
		&& (pm_has_ex ? pm_origin32[1] : pm->s.origin[1]) * 0.125f == sv_thinking_client->edict->s.origin[1]
		&& (pm_has_ex ? pm_origin32[2] : pm->s.origin[2]) * 0.125f == sv_thinking_client->edict->s.origin[2])
	{
		fix = sv_thinking_client->has_snapfix;
	}
	else if (svs.clients && maxclients)
	{
		client_t *cl;
		for (i = 0, cl = svs.clients; i < maxclients->intvalue; i++, cl++)
		{
			if (cl->edict && cl->edict->inuse
				&& (pm_has_ex ? pm_origin32[0] : pm->s.origin[0]) * 0.125f == cl->edict->s.origin[0]
				&& (pm_has_ex ? pm_origin32[1] : pm->s.origin[1]) * 0.125f == cl->edict->s.origin[1]
				&& (pm_has_ex ? pm_origin32[2] : pm->s.origin[2]) * 0.125f == cl->edict->s.origin[2])
			{
				fix = cl->has_snapfix;
				break;
			}
		}
	}

	// snap velocity to eigths
	if (pm_rules_mask & PMR_ROUND_VELOCITY)
	{
		pm_velocity32[0] = (int)(pml.velocity[0] * 8.0f + (pml.velocity[0] < 0.0f ? -0.5f : 0.5f));
		pm_velocity32[1] = (int)(pml.velocity[1] * 8.0f + (pml.velocity[1] < 0.0f ? -0.5f : 0.5f));
		pm_velocity32[2] = (int)(pml.velocity[2] * 8.0f + (pml.velocity[2] < 0.0f ? -0.5f : 0.5f));
	}
	else
	{
		pm_velocity32[0] = (int)(pml.velocity[0]*8);
		pm_velocity32[1] = (int)(pml.velocity[1]*8);
		pm_velocity32[2] = (int)(pml.velocity[2]*8);
	}
	pm->s.velocity[0] = PM_ClampShort32 (pm_velocity32[0]);
	pm->s.velocity[1] = PM_ClampShort32 (pm_velocity32[1]);
	pm->s.velocity[2] = PM_ClampShort32 (pm_velocity32[2]);

	for (i=0 ; i<3 ; i++)
	{
		if (fix)
			pm_origin32[i] = (int)(pml.origin[i] * 8 + (pml.origin[i] < 0 ? -0.5f : 0.5f)); // MH: round to nearest instead of 0
		else
			pm_origin32[i] = (int)(pml.origin[i] * 8);
		pm->s.origin[i] = PM_ClampShort32 (pm_origin32[i]);
		// MH: rounding-agnostic jitter
		if (pm_origin32[i] * 0.125f == pml.origin[i])
			sign[i] = 0;
		else if (pm_origin32[i] * 0.125f < pml.origin[i])
			sign[i] = 1;
		else
			sign[i] = -1;
	}
	base[0] = pm_origin32[0];
	base[1] = pm_origin32[1];
	base[2] = pm_origin32[2];

	// try all combinations
	for (j=0 ; j<8 ; j++)
	{
		bits = jitterbits[j];
		VectorCopy (base, pm_origin32);
		for (i=0 ; i<3 ; i++)
			if (bits & (1<<i) )
				pm_origin32[i] += sign[i];
		pm->s.origin[0] = PM_ClampShort32 (pm_origin32[0]);
		pm->s.origin[1] = PM_ClampShort32 (pm_origin32[1]);
		pm->s.origin[2] = PM_ClampShort32 (pm_origin32[2]);

		if (PM_GoodPosition ())
			return;
	}

	// go back to the last position
	pm_origin32[0] = pml.previous_origin[0];
	pm_origin32[1] = pml.previous_origin[1];
	pm_origin32[2] = pml.previous_origin[2];
	pm->s.origin[0] = PM_ClampShort32 (pm_origin32[0]);
	pm->s.origin[1] = PM_ClampShort32 (pm_origin32[1]);
	pm->s.origin[2] = PM_ClampShort32 (pm_origin32[2]);
}

#if 0
//NO LONGER USED
/*
================
PM_InitialSnapPosition

================
*/
static void PM_InitialSnapPosition (void)
{
	int		x, y, z;
	int16	base[3];

	VectorCopy (pm->s.origin, base);

	for (z=1 ; z>=-1 ; z--)
	{
		pm->s.origin[2] = base[2] + z;
		for (y=1 ; y>=-1 ; y--)
		{
			pm->s.origin[1] = base[1] + y;
			for (x=1 ; x>=-1 ; x--)
			{
				pm->s.origin[0] = base[0] + x;
				if (PM_GoodPosition ())
				{
					pml.origin[0] = pm->s.origin[0]*0.125;
					pml.origin[1] = pm->s.origin[1]*0.125;
					pml.origin[2] = pm->s.origin[2]*0.125;
					VectorCopy (pm->s.origin, pml.previous_origin);
					return;
				}
			}
		}
	}

	Com_DPrintf ("Bad InitialSnapPosition\n");
}
#else
/*
================
PM_InitialSnapPosition

================
*/
static void PM_InitialSnapPosition(void)
{
	int        x, y, z;
	int        base[3];
	static const int offset_fix[3] = { 0, -1, 1 };
	static const int offset_stock[3] = { 1, 0, -1 };
	const int *offset = (pm_rules_mask & PMR_SNAP_ORDER_FIX) ? offset_fix : offset_stock;

	VectorCopy (pm_origin32, base);

	for ( z = 0; z < 3; z++ )
	{
		pm_origin32[2] = base[2] + offset[ z ];
		pm->s.origin[2] = PM_ClampShort32 (pm_origin32[2]);
		for ( y = 0; y < 3; y++ )
		{
			pm_origin32[1] = base[1] + offset[ y ];
			pm->s.origin[1] = PM_ClampShort32 (pm_origin32[1]);
			for ( x = 0; x < 3; x++ )
			{
				pm_origin32[0] = base[0] + offset[ x ];
				pm->s.origin[0] = PM_ClampShort32 (pm_origin32[0]);
				if (PM_GoodPosition ())
				{
					pml.origin[0] = pm_origin32[0]*0.125f;
					pml.origin[1] = pm_origin32[1]*0.125f;
					pml.origin[2] = pm_origin32[2]*0.125f;
					VectorCopy (pm_origin32, pml.previous_origin);
					return;
				}
			}
		}
	}

	Com_DPrintf ("Bad InitialSnapPosition\n");
}

#endif

/*
================
PM_ClampAngles

================
*/
static void PM_ClampAngles (void)
{
	int16	temp;
	int		i;

	if (pm->s.pm_flags & PMF_TIME_TELEPORT)
	{
		pm->viewangles[YAW] = SHORT2ANGLE(pm->cmd.angles[YAW] + pm->s.delta_angles[YAW]);
		pm->viewangles[PITCH] = 0;
		pm->viewangles[ROLL] = 0;
	}
	else
	{
		// circularly clamp the angles with deltas
		for (i=0 ; i<3 ; i++)
		{
			temp = pm->cmd.angles[i] + pm->s.delta_angles[i];
			pm->viewangles[i] = SHORT2ANGLE(temp);
		}

		// don't let the player look up or down more than 90 degrees
		if (pm->viewangles[PITCH] > 89 && pm->viewangles[PITCH] < 180)
			pm->viewangles[PITCH] = 89;
		else if (pm->viewangles[PITCH] < 271 && pm->viewangles[PITCH] >= 180)
			pm->viewangles[PITCH] = 271;
	}
	AngleVectors (pm->viewangles, pml.forward, pml.right, pml.up);
}

/*
================
Pmove

Can be called by either the server or the client
================
*/
void PmoveEx (pmove_new_t *pmove, int origin32[3], int velocity32[3])
{
	pm = pmove;
	pm_has_ex = origin32 && velocity32;

	// clear results
	pm->numtouch = 0;
	VectorClear (pm->viewangles);
	pm->viewheight = 0;
	pm->groundentity = 0;
	pm->watertype = 0;
	pm->waterlevel = 0;
	pm->footsteptype = 0;
	pm->wall_collision = 0;

	// clear all pmove local vars
	memset (&pml, 0, sizeof(pml));

	if (pm_has_ex)
	{
		pm_origin32[0] = origin32[0];
		pm_origin32[1] = origin32[1];
		pm_origin32[2] = origin32[2];
		pm_velocity32[0] = velocity32[0];
		pm_velocity32[1] = velocity32[1];
		pm_velocity32[2] = velocity32[2];
	}
	else
	{
		pm_origin32[0] = pm->s.origin[0];
		pm_origin32[1] = pm->s.origin[1];
		pm_origin32[2] = pm->s.origin[2];
		pm_velocity32[0] = pm->s.velocity[0];
		pm_velocity32[1] = pm->s.velocity[1];
		pm_velocity32[2] = pm->s.velocity[2];
	}

	// convert origin and velocity to float values
	pml.origin[0] = pm_origin32[0]*0.125f;
	pml.origin[1] = pm_origin32[1]*0.125f;
	pml.origin[2] = pm_origin32[2]*0.125f;

	pml.velocity[0] = pm_velocity32[0]*0.125f;
	pml.velocity[1] = pm_velocity32[1]*0.125f;
	pml.velocity[2] = pm_velocity32[2]*0.125f;

	// save old org in case we get stuck
	pml.previous_origin[0] = pm_origin32[0];
	pml.previous_origin[1] = pm_origin32[1];
	pml.previous_origin[2] = pm_origin32[2];

	pml.frametime = pm->cmd.msec * 0.001f;

	PM_ClampAngles ();

	if (pm->s.pm_type == PM_SPECTATOR)
	{
		PM_FlyMove ();
		PM_SnapPosition ();
		if (pm_has_ex)
		{
			VectorCopy (pm_origin32, origin32);
			VectorCopy (pm_velocity32, velocity32);
		}
		return;
	}

	if (pm->s.pm_type >= PM_DEAD)
	{
		pm->cmd.forwardmove = 0;
		pm->cmd.sidemove = 0;
		pm->cmd.upmove = 0;
	}

	if (pm->s.pm_type == PM_FREEZE)
	{
		if (pm_has_ex)
		{
			VectorCopy (pm_origin32, origin32);
			VectorCopy (pm_velocity32, velocity32);
		}
		return;		// no movement at all
	}

	// set mins, maxs, and viewheight
	PM_CheckDuck ();

	if (pm->snapinitial)
		PM_InitialSnapPosition ();

	// set groundentity, watertype, and waterlevel
	PM_CatagorizePosition ();

	if (pm->s.pm_type == PM_DEAD)
		PM_DeadMove ();

	PM_CheckSpecialMovement ();

	// drop timing counter
	if (pm->s.pm_time)
	{
		int		msec;

		msec = pm->cmd.msec >> 3;
		if (!msec)
			msec = 1;
		if ( msec >= pm->s.pm_time) 
		{
			pm->s.pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_TELEPORT);
			pm->s.pm_time = 0;
		}
		else
			pm->s.pm_time -= msec;
	}

	if (pm->s.pm_flags & PMF_TIME_TELEPORT)
	{	
		// teleport pause stays exactly in place
	}
	else if (pm->s.pm_flags & PMF_TIME_WATERJUMP)
	{	
		// waterjump has no control, but falls
		pml.velocity[2] -= pm->s.gravity * pml.frametime;
		if (FLOAT_LT_ZERO(pml.velocity[2]))
		{	// cancel as soon as we are falling down again
			pm->s.pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_TELEPORT);
			pm->s.pm_time = 0;
		}

		PM_StepSlideMove ();
	}
	else
	{
		PM_CheckJump ();

		PM_Friction ();

		if (pm->waterlevel >= 2)
			PM_WaterMove ();
		else {
			vec3_t	angles;

			FastVectorCopy (pm->viewangles, angles);
			if (angles[PITCH] > 180)
				angles[PITCH] = angles[PITCH] - 360;
			angles[PITCH] /= 3;

			AngleVectors (angles, pml.forward, pml.right, pml.up);

			PM_AirMove ();
		}
	}

	// set groundentity, watertype, and waterlevel for final spot
	PM_CatagorizePosition ();

	PM_SnapPosition ();
	if (pm_has_ex)
	{
		VectorCopy (pm_origin32, origin32);
		VectorCopy (pm_velocity32, velocity32);
	}
}

void Pmove (pmove_new_t *pmove)
{
	PmoveEx (pmove, NULL, NULL);
}

