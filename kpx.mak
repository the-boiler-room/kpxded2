OUT = build-kpx
OBJ = $(OUT)\obj
KPNPOBJ = $(OUT)\kpnpobj

CFLAGS = /nologo /O2 /Oi /GS- /MD /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG \
	/D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /Ithird_party\kpnp\include /wd4244 /wd4305 /wd4018 /wd4996
KPNP_CFLAGS = /nologo /O2 /Oi /GS- /MD /W3 /arch:SSE2 /fp:precise /std:c11 /permissive- /utf-8 /Gy /MP \
	/D WIN32 /D NDEBUG /D KPNP_BUILDING /Ithird_party\kpnp\include /Ithird_party\kpnp\src
KPNP_CODEC_CFLAGS = /nologo /O2 /Oi /GS- /MD /W4 /WX /arch:SSE2 /fp:precise /std:c11 /permissive- /utf-8 /Gy \
	/D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /Ithird_party\kpnp\include
CPPFLAGS = $(CFLAGS) /EHsc /D __STDC_LIMIT_MACROS
LFLAGS = /nologo /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MACHINE:X86 /SAFESEH:NO /LARGEADDRESSAWARE
LIBS = ..\zlib\zlib.lib kpnp.lib ws2_32.lib winmm.lib kernel32.lib user32.lib advapi32.lib legacy_stdio_definitions.lib

OBJS = \
	$(OBJ)\q_shared.obj \
	$(OBJ)\data-pool.obj $(OBJ)\maxminddb.obj \
	$(OBJ)\cmd.obj $(OBJ)\cl_votecore.obj $(OBJ)\cmodel.obj $(OBJ)\common.obj $(OBJ)\cvar.obj $(OBJ)\files.obj \
	$(OBJ)\md4.obj $(OBJ)\mersennetwister.obj $(OBJ)\net_chan.obj $(OBJ)\pmove.obj $(OBJ)\redblack.obj \
	$(OBJ)\sv_antilag.obj $(OBJ)\sv_antilag_ext.obj $(OBJ)\sv_ccmds.obj $(OBJ)\sv_codec_kpx1.obj $(OBJ)\sv_codec_kpnp.obj $(OBJ)\sv_codec_legacy.obj \
	$(OBJ)\sv_dlpolicy.obj $(OBJ)\sv_ents.obj $(OBJ)\sv_game.obj $(OBJ)\sv_httpdl.obj $(OBJ)\sv_init.obj $(OBJ)\sv_kpnp_bridge.obj $(OBJ)\sv_main.obj $(OBJ)\sv_movers.obj \
	$(OBJ)\sv_plugin.obj $(OBJ)\sv_security.obj $(OBJ)\sv_send.obj $(OBJ)\sv_user.obj $(OBJ)\sv_vote.obj \
	$(OBJ)\sv_watchdog.obj $(OBJ)\sv_watchdog_win.obj $(OBJ)\sv_world.obj \
	$(OBJ)\net_wins.obj $(OBJ)\q_shwin.obj $(OBJ)\sys_win.obj

LINK_OBJS = \
	obj\q_shared.obj \
	obj\data-pool.obj obj\maxminddb.obj \
	obj\cmd.obj obj\cl_votecore.obj obj\cmodel.obj obj\common.obj obj\cvar.obj obj\files.obj \
	obj\md4.obj obj\mersennetwister.obj obj\net_chan.obj obj\pmove.obj obj\redblack.obj \
	obj\sv_antilag.obj obj\sv_antilag_ext.obj obj\sv_ccmds.obj obj\sv_codec_kpx1.obj obj\sv_codec_kpnp.obj obj\sv_codec_legacy.obj \
	obj\sv_dlpolicy.obj obj\sv_ents.obj obj\sv_game.obj obj\sv_httpdl.obj obj\sv_init.obj obj\sv_kpnp_bridge.obj obj\sv_main.obj obj\sv_movers.obj \
	obj\sv_plugin.obj obj\sv_security.obj obj\sv_send.obj obj\sv_user.obj obj\sv_vote.obj \
	obj\sv_watchdog.obj obj\sv_watchdog_win.obj obj\sv_world.obj \
	obj\net_wins.obj obj\q_shwin.obj obj\sys_win.obj

TEST_CFLAGS = /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG \
	/D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /I. /Iserver /Ithird_party\kpnp\include /wd4244 /wd4305 /wd4018 /wd4996

all: dirs $(OUT)\kpxded2.exe plugins

plugins: dirs $(OUT)\ragdoll\sv_plugin.dll

$(OUT)\kpnp.lib: third_party\kpnp\include\kpnp\kpnp.h
	@if not exist $(KPNPOBJ) mkdir $(KPNPOBJ)
	cl $(KPNP_CFLAGS) /Fo$(KPNPOBJ)\ /c third_party\kpnp\src\base\*.c
	cl $(KPNP_CFLAGS) /Fo$(KPNPOBJ)\ /c third_party\kpnp\src\codec\*.c
	cl $(KPNP_CFLAGS) /Fo$(KPNPOBJ)\ /c third_party\kpnp\src\conn\*.c
	cl $(KPNP_CFLAGS) /Fo$(KPNPOBJ)\ /c third_party\kpnp\src\endpoint\*.c
	cl $(KPNP_CFLAGS) /Fo$(KPNPOBJ)\ /c third_party\kpnp\src\sm\*.c
	lib /nologo /out:$@ $(KPNPOBJ)\*.obj

$(OUT)\ragdoll\sv_plugin.dll: plugins\ragdoll_srv\sv_plugin.c game\kp_plugin_api.h game\game.h game\q_shared.h
	@if not exist $(OUT)\ragdoll mkdir $(OUT)\ragdoll
	@if not exist $(OUT)\plugobj mkdir $(OUT)\plugobj
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996 /I. /LD /Fo$(OUT)\plugobj\ /Fe$@ plugins\ragdoll_srv\sv_plugin.c /link /MACHINE:X86 /SAFESEH:NO

tests: dirs plugins $(OUT)\kpnp.lib \
	$(OUT)\test_sv_security.exe \
	$(OUT)\test_sv_perf.exe \
	$(OUT)\test_kpx_contract.exe \
	$(OUT)\test_sv_netcode5a.exe \
	$(OUT)\test_watchdog.exe \
	$(OUT)\test_sv_kpnp.exe \
	$(OUT)\sv_vote_test.exe \
	$(OUT)\kpx_qbsp_test.exe \
	$(OUT)\kpx_net_test.exe \
	$(OUT)\kpx_plugin_test.exe \
	$(OUT)\kpx_dl_test.exe

$(OUT)\test_sv_security.exe: tests\test_sv_security.c server\sv_security.c server\sv_security.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\test_sv_security.c server\sv_security.c advapi32.lib

$(OUT)\test_sv_perf.exe: tests\test_sv_perf.c server\sv_antilag.c server\sv_antilag_ext.c qcommon\cmodel.c server\sv_perf.h server\sv_antilag_ext.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\test_sv_perf.c server\sv_antilag.c server\sv_antilag_ext.c qcommon\cmodel.c

$(OUT)\test_kpx_contract.exe: tests\test_kpx_contract.c server\sv_movers.c server\sv_codec_legacy.c server\sv_codec_kpx1.c qcommon\net_chan.c qcommon\cmodel.c qcommon\common.c qcommon\md4.c game\q_shared.c server\sv_codec.h server\sv_perf.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\test_kpx_contract.c server\sv_movers.c server\sv_codec_legacy.c server\sv_codec_kpx1.c qcommon\net_chan.c qcommon\cmodel.c qcommon\common.c qcommon\md4.c game\q_shared.c winmm.lib

$(OUT)\test_sv_netcode5a.exe: tests\test_sv_netcode5a.c server\sv_antilag.c server\sv_antilag_ext.c server\sv_httpdl.c qcommon\pmove.c server\sv_antilag_ext.h server\sv_httpdl.h qcommon\pmove_rules.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\test_sv_netcode5a.c server\sv_antilag.c server\sv_antilag_ext.c server\sv_httpdl.c qcommon\pmove.c

$(OUT)\test_watchdog.exe: tests\test_watchdog.c server\sv_watchdog.c server\sv_watchdog.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /D WD_UNIT_TEST_ONLY /Fo$(OUT)\testobj\ /Fe$@ tests\test_watchdog.c server\sv_watchdog.c

$(OUT)\test_sv_kpnp.exe: tests\test_sv_kpnp.c server\sv_codec_kpnp.c server\sv_codec_kpnp.h $(OUT)\kpnp.lib
	@if not exist $(OUT)\kpnptestobj mkdir $(OUT)\kpnptestobj
	cl $(KPNP_CODEC_CFLAGS) /Iserver /Fo$(OUT)\kpnptestobj\ /c tests\test_sv_kpnp.c server\sv_codec_kpnp.c
	cd $(OUT) && link /nologo /SUBSYSTEM:CONSOLE /MACHINE:X86 /SAFESEH:NO /out:test_sv_kpnp.exe kpnptestobj\test_sv_kpnp.obj kpnptestobj\sv_codec_kpnp.obj kpnp.lib kernel32.lib legacy_stdio_definitions.lib

$(OUT)\sv_vote_test.exe: tests\sv_vote_test.c server\sv_vote.c qcommon\cl_votecore.c game\q_shared.c server\sv_vote.h qcommon\cl_votecore.h qcommon\kp_vote_baseline.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\sv_vote_test.c server\sv_vote.c qcommon\cl_votecore.c game\q_shared.c

$(OUT)\kpx_qbsp_test.exe: tests\kpx_qbsp_test.c qcommon\cmodel.c game\q_shared.c qcommon\md4.c qcommon\qcommon.h qcommon\qfiles.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\kpx_qbsp_test.c qcommon\cmodel.c game\q_shared.c qcommon\md4.c

$(OUT)\kpx_net_test.exe: tests\kpx_net_test.c qcommon\common.c qcommon\net_chan.c qcommon\pmove.c game\q_shared.c qcommon\kpx_proto.h game\game.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\kpx_net_test.c qcommon\common.c qcommon\net_chan.c qcommon\pmove.c game\q_shared.c winmm.lib

$(OUT)\kpx_plugin_test.exe: tests\kpx_plugin_test.c server\sv_plugin.c server\sv_plugin.h qcommon\files.c qcommon\cl_votecore.c qcommon\redblack.c game\q_shared.c game\kp_plugin_api.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl $(TEST_CFLAGS) /D TEST_PLUGIN_A /LD /Fo$(OUT)\testobj\ /Fe$(OUT)\test_plug_a.dll tests\kpx_plugin_test.c /link /MACHINE:X86 /SAFESEH:NO
	cl $(TEST_CFLAGS) /D TEST_PLUGIN_B /LD /Fo$(OUT)\testobj\ /Fe$(OUT)\test_plug_b.dll tests\kpx_plugin_test.c /link /MACHINE:X86 /SAFESEH:NO
	cl $(TEST_CFLAGS) /Fo$(OUT)\testobj\ /Fe$@ tests\kpx_plugin_test.c server\sv_plugin.c qcommon\files.c qcommon\cl_votecore.c qcommon\redblack.c game\q_shared.c

$(OUT)\kpx_dl_test.exe: tests\kpx_dl_test.c server\sv_dlpolicy.c server\sv_dlpolicy.h
	@if not exist $(OUT)\dltestobj mkdir $(OUT)\dltestobj
	cl /nologo /O2 /Oi /GS- /MD /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /I. /wd4244 /wd4305 /wd4018 /wd4996 /Fo$(OUT)\dltestobj\ /c tests\kpx_dl_test.c server\sv_dlpolicy.c
	cd $(OUT) && link /nologo /SUBSYSTEM:CONSOLE /MACHINE:X86 /SAFESEH:NO /out:kpx_dl_test.exe dltestobj\kpx_dl_test.obj dltestobj\sv_dlpolicy.obj ..\zlib\zlib.lib kernel32.lib legacy_stdio_definitions.lib

dirs:
	@if not exist $(OBJ) mkdir $(OBJ)

$(OUT)\kpxded2.exe: $(OBJS) $(OUT)\kpnp.lib $(OUT)\kpxded2.res
	cd $(OUT) && link $(LFLAGS) /out:kpxded2.exe $(LINK_OBJS) kpxded2.res $(LIBS)

$(OUT)\kpxded2.res: win32\kpxded2.rc win32\kpxded2.ico
	rc /nologo /D KINGPIN /fo $@ win32\kpxded2.rc

$(OBJ)\sv_codec_kpnp.obj: server\sv_codec_kpnp.c server\sv_codec_kpnp.h third_party\kpnp\include\kpnp\kpnp.h
	cl $(KPNP_CODEC_CFLAGS) /Fo$@ /c server\sv_codec_kpnp.c

$(OBJ)\q_shared.obj: game\q_shared.c
	cl $(CFLAGS) /Fo$@ /c game\q_shared.c

$(OBJ)\data-pool.obj: geoip\data-pool.c
	cl $(CPPFLAGS) /TP /Fo$@ /c geoip\data-pool.c

$(OBJ)\maxminddb.obj: geoip\maxminddb.c
	cl $(CPPFLAGS) /TP /Fo$@ /c geoip\maxminddb.c

HDRS = \
	build.h game\q_shared.h game\game.h game\kp_plugin_api.h \
	qcommon\qcommon.h qcommon\qfiles.h qcommon\kpx_proto.h qcommon\cl_votecore.h qcommon\kp_vote_baseline.h qcommon\pmove_rules.h \
	server\server.h server\sv_antilag_ext.h server\sv_codec.h server\sv_codec_kpnp.h server\sv_dlpolicy.h server\sv_httpdl.h \
	server\sv_kpnp_bridge.h server\sv_perf.h server\sv_plugin.h server\sv_security.h server\sv_vote.h server\sv_watchdog.h

$(OBJS): $(HDRS)

{qcommon}.c{$(OBJ)}.obj::
	cl $(CFLAGS) /Fo$(OBJ)\ /c $<

{server}.c{$(OBJ)}.obj::
	cl $(CFLAGS) /Fo$(OBJ)\ /c $<

{win32}.c{$(OBJ)}.obj::
	cl $(CFLAGS) /Fo$(OBJ)\ /c $<

clean:
	@if exist $(OUT) rmdir /s /q $(OUT)
