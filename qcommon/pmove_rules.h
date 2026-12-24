/*
 * qcommon/pmove_rules.h -- Shared player-movement rules bitmask for exact
 *                          client/server prediction parity (Step 5a).
 *
 * Negotiated between kpxded2 and KPX client via kpxopts (pm_rules_mask) so
 * both ends execute bit-identical pmove logic with zero rubber-banding.
 */
#ifndef _PMOVE_RULES_H
#define _PMOVE_RULES_H

/* Bit 0: Waterlevel 2 threshold at 0.6*height & waterjump probes (+10/+22) vs stock (0.5, +4/+16) */
#define PMR_WATERLEVEL_FIX		(1u << 0)

/* Bit 1: PM_DEAD bbox maxs[2]=-4, viewheight=-8 vs stock PMF_DUCKED */
#define PMR_DEADHEIGHT_FIX		(1u << 1)

/* Bit 2: PM_InitialSnapPosition search order {0,-1,1} vs stock {1,0,-1} */
#define PMR_SNAP_ORDER_FIX		(1u << 2)

/* Bit 3: PM_FlyMove spectator/fly viewheight 36 vs stock 40 (Kingpin) */
#define PMR_FLYVIEW_36			(1u << 3)

/* Bit 4: PM_SnapPosition round velocity to nearest 1/8 instead of truncating toward 0 */
#define PMR_ROUND_VELOCITY		(1u << 4)

#define PMR_ALL_KNOWN_MASK		(PMR_WATERLEVEL_FIX | PMR_DEADHEIGHT_FIX | PMR_SNAP_ORDER_FIX | PMR_FLYVIEW_36 | PMR_ROUND_VELOCITY)

/* Preset masks */
#define PM_RULES_STOCK_121		0u
#define PM_RULES_KPDED2_DEFAULT	(PMR_WATERLEVEL_FIX | PMR_DEADHEIGHT_FIX | PMR_SNAP_ORDER_FIX | PMR_FLYVIEW_36)
#define PM_RULES_KPX_5A			(PM_RULES_KPDED2_DEFAULT | PMR_ROUND_VELOCITY)

extern uint32 pm_rules_mask;

Q_INLINE uint32 PM_DefaultRulesMask (void)
{
#if KINGPIN
	return PM_RULES_KPDED2_DEFAULT;
#else
	return PMR_SNAP_ORDER_FIX;
#endif
}

Q_INLINE uint32 PM_GetRulesMask (void)
{
	return pm_rules_mask;
}

Q_INLINE void PM_SetRulesMask (uint32 mask)
{
	pm_rules_mask = mask & PMR_ALL_KNOWN_MASK;
}

#endif /* _PMOVE_RULES_H */
