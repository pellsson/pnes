OUTDIR=../bin

SOURCES=pnesemu.c session.c emu_view.c emu_input.c text_edit.c text_field.c
OBJDIR=obj

DEFINES=
INCLUDES=../libpnes

ifeq ($(platform),windows)
	# The icon of the executable, which its windows have too (res/pnes.rc).
	ICON_RES=$(OBJDIR)/pnes.res
	INCLUDES+=../thirdparty/raylib/include
	LIBDIRS=../thirdparty/raylib/lib
	LIBS=gdi32.lib msvcrt.lib winmm.lib shell32.lib user32.lib raylib.lib
else
	LIBS=-lraylib
endif

include ../build/make.platform

OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(basename $(file))$(OBJEXT))
CDEFS=$(foreach define, $(DEFINES), $(DFLAG)$(define))
INCS=$(foreach include, $(INCLUDES), -I$(include))
ADEFS=$(foreach define, $(DEFINES), -D$(define))
LDDIRS=$(foreach lib, $(LIBDIRS), /LIBPATH:$(lib))

.PHONY: all
.PHONY: clean

all: $(OUTDIR)/$(PNESEMU)
	@echo Everything is built.

# Rebuild on any header change (Windows has no auto dependency generation). After `all` so
# it stays the default goal.
$(OBJECTS): $(wildcard *.h) $(wildcard ../libpnes/*.h) ../libpnes/pnes.hybrid

$(OUTDIR)/$(PNESEMU): $(OBJDIR) $(OBJECTS) $(ICON_RES) $(OUTDIR)/$(LIBPNES)
	@echo Linking pnes binary...
	$(V)$(LD) $(OBJECTS) $(ICON_RES) $(LDFLAGS) $(LDDIRS) $(LIBS) $(OUTDIR)/$(LIBPNES) $(LDOUT)$@

clean:
	@echo Cleaning up build...
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(OBJDIR))
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(OUTDIR))

$(OBJDIR):
	@echo Creating object directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(OBJDIR)/pnes.res: ../res/pnes.rc ../res/pnes.ico
	@echo Compiling $<
	$(V)rc.exe /nologo /i $(call make_path,../res) /fo $(call make_path,$@) $(call make_path,$<)

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

-include $(OBJDIR)/*.d


