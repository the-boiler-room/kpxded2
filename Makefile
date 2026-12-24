VPATH=game geoip linux qcommon server
KPBUILDPATH=obj/kp

ALLSRC:=cmd.c cmodel.c common.c cvar.c files.c md4.c net_chan.c \
	     mersennetwister.c redblack.c sv_antilag.c sv_ccmds.c sv_ents.c sv_game.c \
	     sv_init.c sv_main.c sv_security.c sv_send.c sv_user.c sv_world.c q_shlinux.c \
	     sys_linux.c glob.c net_udp.c q_shared.c pmove.c \
	     maxminddb.c data-pool.c
KPOBJ:=$(addprefix $(KPBUILDPATH)/, $(ALLSRC:.c=.o))

TARGETS:=kpxded2

# need -fno-associative-math to avoid prediction misses
CFLAGS+=-DKINGPIN=1 -DDEDICATED_ONLY -DNDEBUG -DLINUX -D_FILE_OFFSET_BITS=64 -std=gnu99 -m32 -O2 -flto=auto -ffast-math -fno-associative-math -MMD
kpxded2: CFLAGS+=-MF $(KPBUILDPATH)/$*.d

LDFLAGS=-m32 -Wl,--no-as-needed -lm -Wl,--as-needed -lz -ldl -lpthread -Wl,--gc-sections -Wl,--no-undefined

.PHONY: all clean

all: $(TARGETS)

kpxded2: $(KPOBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

$(KPBUILDPATH)/%.o : %.c
	@mkdir -p $(KPBUILDPATH)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	-rm -f $(TARGETS) $(KPBUILDPATH)/*

-include $(KPBUILDPATH)/*.d
