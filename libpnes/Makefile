START:=$(shell date '+%s')
SOURCES=pnes.c disasm.c emulator.c joy.c apu.c ppu.c cart.c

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
.PHONY: benchmark

# Targets

all: test $(LIBPNES)
	@echo Build took $$(( $(shell date '+%s') - $(START) )) seconds

test: $(LIBPNES) test.c
	@echo Linking test binary...
	$(V)$(CC) $(CFLAGS) test.c -L. -lpnes $(COUT)$@

clean:
	@echo Cleaning up build...
	$(V)$(RM) $(RMFLAGS) $(OBJDIR)
	$(V)$(RM) $(RMFLAGS) $(LIBPNES)


gen_types.h: gen/gen_types.py gen/opcodes.json
	@echo Generating types...
	$(V)$(PYTHON) gen/gen_types.py gen/opcodes.json > gen_types.h

gen_disasm.h: gen/gen_disasm.py gen/opcodes.json
	@echo Generating disassembly tables...
	$(V)$(PYTHON) gen/gen_disasm.py gen/opcodes.json > gen_disasm.h

gen_emulator.h: gen/gen_emulator.py gen/opcodes.json
	@echo Generating emulator tables...
	$(V)$(PYTHON) gen/gen_emulator.py gen/opcodes.json > gen_emulator.h

pnes.h: gen_types.h
disasm.c: gen_disasm.h
emulator.c: gen_emulator.h

$(OBJDIR):
	@echo Creating object directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(LIBPNES): $(OBJDIR) $(OBJECTS)
	@echo Creating static library $(LIBPNES)
	$(V)$(RM) $(RMFLAGS) $(LIBPNES)
	$(V)$(AR) $(ARFLAGS) $(AROUT)$(LIBPNES) $(OBJDIR)/*$(OBJEXT)

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

-include $(OBJDIR)/*.d


