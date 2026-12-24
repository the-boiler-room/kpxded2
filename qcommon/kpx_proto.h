/*
 * kpx_proto.h: Kingpin Extended Limits (KPX Layer B) protocol & capabilities contract for kpxded2.
 * Preserves Protocol 32 and stock 1.21 limits whenever a map does not require KPX extended limits.
 */
#ifndef KPX_PROTO_H
#define KPX_PROTO_H

#include <string.h>

#define PROTOCOL_KPX                    33
#define GAME_API_VERSION_KPX            4
#define KPX_CAPS_VERSION                1
#define KPX_VERSION_STR                 "0.4.28"
#define KPX_UPDATE_SITE_URL             "https://theboilerroom.party/"

#ifndef MAX_MSGLEN
#define KPX_STOCK_MAX_MSGLEN            1400
#else
#define KPX_STOCK_MAX_MSGLEN            MAX_MSGLEN
#endif

/* Default Layer B runtime limits */
#define KPX_DEFAULT_MAX_EDICTS          16384
#define KPX_DEFAULT_MAX_MODELS          4096
#define KPX_DEFAULT_MAX_SOUNDS          4096
#define KPX_DEFAULT_MAX_IMAGES          4096
#define KPX_DEFAULT_MAX_LIGHTFLARES     4096
#define KPX_DEFAULT_MAX_JUNIORS         16384
#define KPX_DEFAULT_MAX_CLIENTS         256
#define KPX_DEFAULT_MAX_OBJECT_BOUNDS   16384

#define KPX_MAX_MSGLEN                  65536
#define KPX_MAX_LAYOUT                  16384
#define KPX_FRAG_MTU                    1300
#define KPX_MAX_FRAGS_PER_MSG           64
#define KPX_FRAG_STALE_MS               5000
#define NETCHAN_FRAG_BIT                (1u << 30)

/* New svc_sound flags */
#define SND_INDEX16                     (1 << 6)
#define SND_ENT32                       (1 << 7)

/* Reserved custom player modelindex sentinel in CS_MODELS */
#define KPX_RESERVED_PLAYER_MODEL_INDEX 255
#define KPX_RESERVED_PLAYER_MODEL_NAME  "#kpx_reserved_player"

/* Wire capabilities flags */
enum {
	KPX_CAP_FRAG       = (1u << 0),
	KPX_CAP_COORD32    = (1u << 1),
	KPX_CAP_EXTLIMITS  = (1u << 2),
	KPX_CAP_CPACKET64K = (1u << 3)
};

#ifndef GMF_KPX_LIMITS
#define GMF_KPX_LIMITS                  0x00010000u
#endif
#ifndef GMF_KPX_COORD32
#define GMF_KPX_COORD32                 0x00020000u
#endif

typedef struct {
	uint16	version;
	uint16	coord_bits;
	uint32	max_edicts;
	uint32	max_models;
	uint32	max_sounds;
	uint32	max_images;
	uint32	max_lightflares;
	uint32	max_juniors;
	uint32	max_clients;
	uint32	max_msglen;
	uint32	flags;

	/* Derived configstring bases */
	int		cs_models;
	int		cs_sounds;
	int		cs_images;
	int		cs_modelskins;
	int		cs_lights;
	int		cs_items;
	int		cs_playerskins;
	int		cs_lightflares;
	int		cs_juniors;
	int		cs_general;
	int		max_configstrings;
} kpx_caps_t;

static __inline void KPX_CapsComputeOffsets (kpx_caps_t *caps)
{
	if (!caps)
		return;
	caps->cs_models         = 32;
	caps->cs_sounds         = caps->cs_models + (int)caps->max_models;
	caps->cs_images         = caps->cs_sounds + (int)caps->max_sounds;
	caps->cs_modelskins     = caps->cs_images + (int)caps->max_images;
	caps->cs_lights         = caps->cs_modelskins + (int)caps->max_models;
	caps->cs_items          = caps->cs_lights + MAX_LIGHTSTYLES;
	caps->cs_playerskins    = caps->cs_items + MAX_ITEMS;
	caps->cs_lightflares    = caps->cs_playerskins + (int)caps->max_clients;
	caps->cs_juniors        = caps->cs_lightflares + (int)caps->max_lightflares;
	caps->cs_general        = caps->cs_juniors + (int)caps->max_juniors;
	caps->max_configstrings = caps->cs_general + MAX_GENERAL;
}

static __inline void KPX_CapsInitStock (kpx_caps_t *caps)
{
	memset (caps, 0, sizeof(*caps));
	caps->version         = KPX_CAPS_VERSION;
	caps->coord_bits      = 16;
	caps->max_edicts      = MAX_EDICTS;
	caps->max_models      = MAX_MODELS;
	caps->max_sounds      = MAX_SOUNDS;
	caps->max_images      = MAX_IMAGES;
	caps->max_lightflares = MAX_LIGHTFLARES;
	caps->max_juniors     = MAX_JUNIOR_STRINGS;
	caps->max_clients     = MAX_CLIENTS;
	caps->max_msglen      = KPX_STOCK_MAX_MSGLEN;
	caps->flags           = 0;
	KPX_CapsComputeOffsets (caps);
}

static __inline void KPX_CapsInitExtended (kpx_caps_t *caps)
{
	memset (caps, 0, sizeof(*caps));
	caps->version         = KPX_CAPS_VERSION;
	caps->coord_bits      = 32;
	caps->max_edicts      = KPX_DEFAULT_MAX_EDICTS;
	caps->max_models      = KPX_DEFAULT_MAX_MODELS;
	caps->max_sounds      = KPX_DEFAULT_MAX_SOUNDS;
	caps->max_images      = KPX_DEFAULT_MAX_IMAGES;
	caps->max_lightflares = KPX_DEFAULT_MAX_LIGHTFLARES;
	caps->max_juniors     = KPX_DEFAULT_MAX_JUNIORS;
	caps->max_clients     = KPX_DEFAULT_MAX_CLIENTS;
	caps->max_msglen      = KPX_MAX_MSGLEN;
	caps->flags           = KPX_CAP_FRAG | KPX_CAP_COORD32 | KPX_CAP_EXTLIMITS | KPX_CAP_CPACKET64K;
	KPX_CapsComputeOffsets (caps);
}

static __inline int KPX_CapsValidate (kpx_caps_t *caps)
{
	if (!caps)
		return 0;
	if (caps->version != KPX_CAPS_VERSION)
		return 0;
	if (caps->coord_bits != 16 && caps->coord_bits != 32)
		return 0;
	if (caps->max_edicts < MAX_EDICTS || caps->max_edicts > 65534u)
		return 0;
	if (caps->max_models < MAX_MODELS || caps->max_models > 16384u)
		return 0;
	if (caps->max_sounds < MAX_SOUNDS || caps->max_sounds > 16384u)
		return 0;
	if (caps->max_images < MAX_IMAGES || caps->max_images > 16384u)
		return 0;
	if (caps->max_lightflares < MAX_LIGHTFLARES || caps->max_lightflares > 16384u)
		return 0;
	if (caps->max_juniors < MAX_JUNIOR_STRINGS || caps->max_juniors > 32768u)
		return 0;
	if (caps->max_clients < MAX_CLIENTS || caps->max_clients > 1024u)
		return 0;
	if (caps->max_msglen < KPX_STOCK_MAX_MSGLEN || caps->max_msglen > 262144u)
		return 0;
	KPX_CapsComputeOffsets (caps);
	if (caps->max_configstrings > 65534)
		return 0;
	return 1;
}

#endif /* KPX_PROTO_H */
