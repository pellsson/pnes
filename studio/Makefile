OUTDIR=../bin
OBJDIR=obj

STUDIO_CORE=agent.c bookmarks.c config.c models.c activity_data.c session_store.c term.c
STUDIO_UI=crt_intro.c term_render.c stats_view.c activity_view.c ui.c main.c
EMU_SHARED=../pnesemu/emu_view.c ../pnesemu/session.c

DEFINES=
INCLUDES=../libpnes ../pnesemu

include ../build/make.platform

ifeq ($(platform),windows)
	PLAT_SRC=plat_win.c
	INCLUDES+=../thirdparty/raylib/include
	LIBDIRS=../thirdparty/raylib/lib
	LIBS=gdi32.lib msvcrt.lib winmm.lib shell32.lib user32.lib kernel32.lib raylib.lib
	TEST_LIBS=kernel32.lib
	EXE=.exe
else
	PLAT_SRC=plat_lnx.c
	LIBS=-lraylib -lutil -lm
	TEST_LIBS=-lutil
	EXE=
endif

STUDIO_BIN=$(OUTDIR)/$(PNESSTUDIO)
STUDIO_TEST=$(OUTDIR)/studio-test$(EXE)

CORE_OBJ=$(patsubst %.c,$(OBJDIR)/%$(OBJEXT),$(STUDIO_CORE) $(PLAT_SRC))
UI_OBJ=$(patsubst %.c,$(OBJDIR)/%$(OBJEXT),$(STUDIO_UI))
EMU_OBJ=$(OBJDIR)/emu_view$(OBJEXT) $(OBJDIR)/session$(OBJEXT)
TEST_OBJ=$(OBJDIR)/test_studio$(OBJEXT)

ALL_OBJ=$(CORE_OBJ) $(UI_OBJ) $(EMU_OBJ) $(TEST_OBJ)

CDEFS=$(foreach define, $(DEFINES), $(DFLAG)$(define))
INCS=$(foreach include, $(INCLUDES), -I$(include))
LDDIRS=$(foreach lib, $(LIBDIRS), /LIBPATH:$(lib))

.PHONY: all test clean

all: $(STUDIO_BIN)
	@echo Everything is built.

test: $(STUDIO_TEST)
	cd .. && $(call make_path,bin/studio-test$(EXE))

$(ALL_OBJ): $(wildcard *.h) $(wildcard ../pnesemu/*.h) $(wildcard ../libpnes/*.h) ../libpnes/pnes.hybrid

$(STUDIO_BIN): $(OBJDIR) $(CORE_OBJ) $(UI_OBJ) $(EMU_OBJ) $(OUTDIR)/$(LIBPNES)
	@echo Linking pnes-studio binary...
	$(V)$(LD) $(CORE_OBJ) $(UI_OBJ) $(EMU_OBJ) $(LDFLAGS) $(LDDIRS) $(LIBS) $(OUTDIR)/$(LIBPNES) $(LDOUT)$@

$(STUDIO_TEST): $(OBJDIR) $(CORE_OBJ) $(TEST_OBJ) $(OUTDIR)/$(LIBPNES)
	@echo Linking studio-test binary...
	$(V)$(LD) $(CORE_OBJ) $(TEST_OBJ) $(LDFLAGS) $(TEST_LIBS) $(LDOUT)$@

clean:
	@echo Cleaning up studio build...
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(OBJDIR))
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(STUDIO_BIN) $(STUDIO_TEST))

$(OBJDIR):
	@echo Creating object directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

$(OBJDIR)/emu_view$(OBJEXT): ../pnesemu/emu_view.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

$(OBJDIR)/session$(OBJEXT): ../pnesemu/session.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

-include $(OBJDIR)/*.d
