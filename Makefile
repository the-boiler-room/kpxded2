VPATH=game geoip linux qcommon server
KPBUILDPATH=obj/kp
KPNPBUILDPATH=obj/kpnp

ALLSRC:=cmd.c cl_votecore.c cmodel.c common.c cvar.c files.c md4.c net_chan.c \
	     mersennetwister.c redblack.c sv_antilag.c sv_antilag_ext.c sv_ccmds.c sv_codec_kpx1.c sv_codec_legacy.c \
	     sv_dlpolicy.c sv_ents.c sv_game.c sv_httpdl.c sv_init.c sv_kpnp_bridge.c sv_main.c sv_movers.c sv_plugin.c sv_security.c \
	     sv_send.c sv_user.c sv_vote.c sv_watchdog.c sv_watchdog_linux.c sv_world.c q_shlinux.c \
	     sys_linux.c glob.c net_udp.c q_shared.c pmove.c \
	     maxminddb.c data-pool.c
KPOBJ:=$(addprefix $(KPBUILDPATH)/, $(ALLSRC:.c=.o)) $(KPBUILDPATH)/sv_codec_kpnp.o

KPNPSRC:=$(sort $(wildcard third_party/kpnp/src/*/*.c))
KPNPOBJ:=$(addprefix $(KPNPBUILDPATH)/, $(notdir $(KPNPSRC:.c=.o)))
KPNPLIB:=$(KPNPBUILDPATH)/libkpnp.a

vpath %.c third_party/kpnp/src/base third_party/kpnp/src/codec third_party/kpnp/src/conn third_party/kpnp/src/endpoint third_party/kpnp/src/sm

PLUGIN_SO:=plugins/ragdoll_srv/sv_plugin.so
TARGETS:=kpxded2 $(PLUGIN_SO)

# need -fno-associative-math to avoid prediction misses
CFLAGS+=-DKINGPIN=1 -DDEDICATED_ONLY -DNDEBUG -DLINUX -D_FILE_OFFSET_BITS=64 -std=gnu99 -m32 -O2 -flto=auto -ffast-math -fno-associative-math -Ithird_party/kpnp/include -MMD
KPNP_CFLAGS:=-std=c11 -m32 -O2 -ffp-contract=off -ffunction-sections -fdata-sections -DNDEBUG -DKPNP_BUILDING -Ithird_party/kpnp/include -Ithird_party/kpnp/src
KPNP_CODEC_CFLAGS:=-std=c11 -m32 -O2 -ffp-contract=off -ffunction-sections -fdata-sections -Wall -Wextra -Werror -DNDEBUG -Ithird_party/kpnp/include
kpxded2: CFLAGS+=-MF $(KPBUILDPATH)/$*.d

LDFLAGS=-m32 -rdynamic -Wl,--no-as-needed -lm -Wl,--as-needed -lz -ldl -lpthread -Wl,--gc-sections -Wl,--no-undefined

.PHONY: all plugins kpnp clean

all: $(TARGETS)

plugins: $(PLUGIN_SO)

kpnp: $(KPNPLIB)

$(KPNPLIB): $(KPNPOBJ)
	$(AR) rcs $@ $^

$(KPNPBUILDPATH)/%.o : %.c
	@mkdir -p $(KPNPBUILDPATH)
	$(CC) $(KPNP_CFLAGS) -c -o $@ $<

$(KPBUILDPATH)/sv_codec_kpnp.o: server/sv_codec_kpnp.c server/sv_codec_kpnp.h
	@mkdir -p $(KPBUILDPATH)
	$(CC) $(KPNP_CODEC_CFLAGS) -c -o $@ $<

kpxded2: $(KPOBJ) $(KPNPLIB)
	$(CC) -o $@ $(KPOBJ) $(KPNPLIB) $(LDFLAGS)

$(PLUGIN_SO): plugins/ragdoll_srv/sv_plugin.c game/kp_plugin_api.h game/game.h game/q_shared.h
	$(CC) -DKINGPIN=1 -DNDEBUG -DLINUX -D_FILE_OFFSET_BITS=64 -std=gnu99 -m32 -O2 -fPIC -shared -fvisibility=hidden -o $@ plugins/ragdoll_srv/sv_plugin.c

$(KPBUILDPATH)/%.o : %.c
	@mkdir -p $(KPBUILDPATH)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	-rm -f $(TARGETS) $(KPBUILDPATH)/* $(KPNPBUILDPATH)/*

-include $(KPBUILDPATH)/*.d
