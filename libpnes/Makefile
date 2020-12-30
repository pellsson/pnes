SOURCES=pnes.c emulator.c joy.c apu.c ppu.c cart.c

include make.platform

# Objects
OBJDIR=obj

CFLAGS+=$(DEFINES)

ifneq ($(verbose),yes)
	V=@
else
	V=
endif

OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(basename $(file))$(OBJEXT))
$(info$(OBJECTS))

.PHONY: all
.PHONY: clean

# Targets

all: test $(LIBPNES)

test: $(LIBPNES) test.c
	$(V)$(CC) $(CFLAGS) test.c -L. -lpnes $(COUT)$@

clean:
	$(V)$(RM) $(RMFLAGS) $(OBJDIR)
	$(V)$(RM) $(RMFLAGS) $(LIBPNES)

gen_emulator.h: gen/gen_emulator.py gen/opcodes.json
	$(V)$(PYTHON) gen/gen_emulator.py gen/opcodes.json > gen_emulator.h

emulator.c: gen_emulator.h

$(OBJDIR):
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(LIBPNES): $(OBJDIR) $(OBJECTS)
	$(V)$(RM) $(RMFLAGS) $(LIBPNES)
	$(V)$(AR) $(ARFLAGS) $(AROUT)$(LIBPNES) $(OBJDIR)/*$(OBJEXT)

$(OBJDIR)/%$(OBJEXT): %.c
	$(V)$(CC) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

-include $(OBJDIR)/*.d


