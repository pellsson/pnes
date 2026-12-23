OUTDIR=../bin
OBJDIR=obj

STUDIO_CORE=agent.c bookmarks.c config.c models.c activity_data.c session_store.c term.c
STUDIO_UI=crt_intro.c term_render.c stats_view.c activity_view.c ui.c main.c
EMU_SHARED=../pnesemu/emu_view.c ../pnesemu/emu_input.c ../pnesemu/session.c ../pnesemu/text_edit.c ../pnesemu/text_field.c

DEFINES=
INCLUDES=../libpnes ../pnesemu

include ../build/make.platform

ifeq ($(platform),windows)
	# The icon of the executable, which its windows have too (res/pnes.rc).
	ICON_RES=$(OBJDIR)/pnes.res
	PLAT_SRC=plat_win.c
	INCLUDES+=../thirdparty/raylib/include
	LIBDIRS=../thirdparty/raylib/lib
	# raylib first: it has a CloseWindow and a ShowCursor of its own, and user32 must not be asked before it.
	LIBS=$(RAYLIB_LIB) gdi32.lib winmm.lib shell32.lib user32.lib kernel32.lib
	TEST_LIBS=kernel32.lib shell32.lib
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
EMU_OBJ=$(OBJDIR)/emu_view$(OBJEXT) $(OBJDIR)/emu_input$(OBJEXT) $(OBJDIR)/session$(OBJEXT) $(OBJDIR)/text_edit$(OBJEXT) $(OBJDIR)/text_field$(OBJEXT)
TEST_OBJ=$(OBJDIR)/test_studio$(OBJEXT) $(OBJDIR)/test_text_edit$(OBJEXT) $(OBJDIR)/test_text_field$(OBJEXT)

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

$(STUDIO_BIN): $(OBJDIR) $(CORE_OBJ) $(UI_OBJ) $(EMU_OBJ) $(ICON_RES) $(OUTDIR)/$(LIBPNES)
	@echo Linking pnes-studio binary...
	$(V)$(LD) $(CORE_OBJ) $(UI_OBJ) $(EMU_OBJ) $(ICON_RES) $(LDDIRS) $(LIBS) $(LDFLAGS) $(OUTDIR)/$(LIBPNES) $(LDOUT)$@

$(STUDIO_TEST): $(OBJDIR) $(CORE_OBJ) $(TEST_OBJ) $(OBJDIR)/session$(OBJEXT) $(OBJDIR)/emu_input$(OBJEXT) $(OBJDIR)/text_edit$(OBJEXT) $(OBJDIR)/text_field$(OBJEXT) $(OUTDIR)/$(LIBPNES)
	@echo Linking studio-test binary...
	$(V)$(LD) $(CORE_OBJ) $(TEST_OBJ) $(OBJDIR)/session$(OBJEXT) $(OBJDIR)/emu_input$(OBJEXT) $(OBJDIR)/text_edit$(OBJEXT) $(OBJDIR)/text_field$(OBJEXT) $(LDFLAGS) $(TEST_LIBS) $(OUTDIR)/$(LIBPNES) $(LDOUT)$@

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

$(OBJDIR)/pnes.res: ../res/pnes.rc ../res/pnes.ico
	@echo Compiling $<
	$(V)rc.exe /nologo /i $(call make_path,../res) /fo $(call make_path,$@) $(call make_path,$<)

$(OBJDIR)/emu_input$(OBJEXT): ../pnesemu/emu_input.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

$(OBJDIR)/text_edit$(OBJEXT): ../pnesemu/text_edit.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

$(OBJDIR)/text_field$(OBJEXT): ../pnesemu/text_field.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

-include $(OBJDIR)/*.d
