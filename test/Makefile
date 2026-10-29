OUTDIR=../bin

SOURCES=test.c
OBJDIR=obj

DEFINES=
INCLUDES=../libpnes

include ../build/make.platform

OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(basename $(file))$(OBJEXT))
CDEFS=$(foreach define, $(DEFINES), $(DFLAG)$(define))
INCS=$(foreach include, $(INCLUDES), -I$(include))
ADEFS=$(foreach define, $(DEFINES), -D$(define))
LDDIRS=$(foreach lib, $(LIBDIRS), /LIBPATH:$(lib))

.PHONY: all
.PHONY: clean

all: $(OUTDIR)/$(TESTBIN)
	@echo Everything is built.

# Rebuild on any header change (Windows has no auto dependency generation). After `all` so
# it stays the default goal.
$(OBJECTS): $(wildcard *.h) $(wildcard ../libpnes/*.h) ../libpnes/pnes.hybrid

$(OUTDIR)/$(TESTBIN): $(OBJDIR) $(OBJECTS) $(OUTDIR)/$(LIBPNES)
	@echo Linking test binary...
	$(V)$(LD) $(OBJECTS) $(LDFLAGS) $(LDDIRS) $(LIBS) $(OUTDIR)/$(LIBPNES) $(LDOUT)$@

clean:
	@echo Cleaning up build...
	$(V)$(RM) $(RMFLAGS) $(OBJDIR)
	$(V)$(RM) $(RMFLAGS) $(OUTDIR)/$(TESTBIN)

$(OBJDIR):
	@echo Creating object directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

-include $(OBJDIR)/*.d


