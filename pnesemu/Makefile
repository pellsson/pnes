OUTDIR=../bin

SOURCES=pnesemu.c
OBJDIR=obj

DEFINES=bool
INCLUDES=../libpnes

ifeq ($(platform),windows)
	INCLUDES+=../thirdparty/raylib/include
	LIBDIRS=../thirdparty/raylib/lib
	LIBS=gdi32.lib msvcrt.lib winmm.lib shell32.lib user32.lib raylib.lib
else
	LIBS=-lraylib
endif

include ../build/make.platform

ifneq ($(verbose),yes)
	V=@
else
	V=
endif

OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(basename $(file))$(OBJEXT))
CDEFS=$(foreach define, $(DEFINES), $(DFLAG)$(define))
INCS=$(foreach include, $(INCLUDES), -I$(include))
ADEFS=$(foreach define, $(DEFINES), -D$(define))
LDDIRS=$(foreach lib, $(LIBDIRS), /LIBPATH:$(lib))

.PHONY: all
.PHONY: clean

all: $(OUTDIR)/$(PNESEMU)
	@echo Everything is built.

$(OUTDIR)/$(PNESEMU): $(OBJDIR) $(OBJECTS) $(OUTDIR)/$(LIBPNES)
	@echo Linking pnes binary...
	$(V)$(LD) $(OBJECTS) $(LDFLAGS) $(LDDIRS) $(LIBS) $(LDOUT)$@

clean:
	@echo Cleaning up build...
	$(V)$(RM) $(RMFLAGS) $(OBJDIR)
	$(V)$(RM) $(RMFLAGS) $(OUTDIR)/$(PNESEMU)

$(OBJDIR):
	@echo Creating object directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

-include $(OBJDIR)/*.d


