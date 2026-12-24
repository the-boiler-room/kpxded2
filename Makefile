VPATH=game geoip linux qcommon server
KPBUILDPATH=obj/kp

ALLSRC:=cmd.c cl_votecore.c cmodel.c common.c cvar.c files.c md4.c net_chan.c \
	     mersennetwister.c redblack.c sv_antilag.c sv_antilag_ext.c sv_ccmds.c sv_codec_kpx1.c sv_codec_legacy.c \
	     sv_dlpolicy.c sv_ents.c sv_game.c sv_httpdl.c sv_init.c sv_main.c sv_plugin.c sv_security.c \
	     sv_send.c sv_user.c sv_vote.c sv_watchdog.c sv_watchdog_linux.c sv_world.c q_shlinux.c \
	     sys_linux.c glob.c net_udp.c q_shared.c pmove.c \
	     maxminddb.c data-pool.c
KPOBJ:=$(addprefix $(KPBUILDPATH)/, $(ALLSRC:.c=.o))

PLUGIN_SO:=plugins/ragdoll_srv/sv_plugin.so
TARGETS:=kpxded2 $(PLUGIN_SO)

# need -fno-associative-math to avoid prediction misses
CFLAGS+=-DKINGPIN=1 -DDEDICATED_ONLY -DNDEBUG -DLINUX -D_FILE_OFFSET_BITS=64 -std=gnu99 -m32 -O2 -flto=auto -ffast-math -fno-associative-math -MMD
kpxded2: CFLAGS+=-MF $(KPBUILDPATH)/$*.d

LDFLAGS=-m32 -rdynamic -Wl,--no-as-needed -lm -Wl,--as-needed -lz -ldl -lpthread -Wl,--gc-sections -Wl,--no-undefined

.PHONY: all plugins clean

all: $(TARGETS)

plugins: $(PLUGIN_SO)

kpxded2: $(KPOBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

$(PLUGIN_SO): plugins/ragdoll_srv/sv_plugin.c game/kp_plugin_api.h game/game.h game/q_shared.h
	$(CC) -DKINGPIN=1 -DNDEBUG -DLINUX -D_FILE_OFFSET_BITS=64 -std=gnu99 -m32 -O2 -fPIC -shared -fvisibility=hidden -o $@ plugins/ragdoll_srv/sv_plugin.c

$(KPBUILDPATH)/%.o : %.c
	@mkdir -p $(KPBUILDPATH)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	-rm -f $(TARGETS) $(KPBUILDPATH)/*

-include $(KPBUILDPATH)/*.d
