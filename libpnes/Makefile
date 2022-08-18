SOURCES=pnes.c decode.c emulator.c joy.c apu.c ppu.c cart.c jit.c jit_alloc.c mapper.c
SOURCES+=jit_build_x64.c jit_exec_x64.asm

include make.platform

# Objects
OBJDIR=obj

ifneq ($(verbose),yes)
	V=@
else
	V=
endif

OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(basename $(file))$(OBJEXT))

.PHONY: all
.PHONY: clean

# Targets

all: $(LIBPNES) $(TESTBIN)
	@echo Test binary successfully built.

$(TESTBIN): $(LIBPNES) $(OBJDIR)/test$(OBJEXT)
	@echo Linking test binary...
	$(V)$(LD) $(OBJDIR)/test$(OBJEXT) $(OBJECTS) $(LDFLAGS) $(LDOUT)$@

clean:
	@echo Cleaning up build...
	$(V)$(RM) $(RMFLAGS) $(OBJDIR)
	$(V)$(RM) $(RMFLAGS) $(LIBPNES)

gen_types.h: gen/gen_types.py gen/opcodes.json
	@echo Generating types...
	$(V)$(PYTHON) gen/gen_types.py gen/opcodes.json > gen_types.h

gen_decode.h: gen/gen_decode.py gen/opcodes.json
	@echo Generating disassembly tables...
	$(V)$(PYTHON) gen/gen_decode.py gen/opcodes.json > gen_decode.h

gen_emulator.h: gen/gen_emulator.py gen/opcodes.json
	@echo Generating emulator tables...
	$(V)$(PYTHON) gen/gen_emulator.py gen/opcodes.json > gen_emulator.h

gen_lookups.h: gen/gen_lookups.py gen/opcodes.json
	@echo Generating lookup tables...
	$(V)$(PYTHON) gen/gen_emulator.py gen/opcodes.json > gen_emulator.h

pnes.h: gen_types.h
decode.c: gen_decode.h
emulator.c: gen_emulator.h gen_lookups.h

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

$(OBJDIR)/%$(OBJEXT): asm/%.asm
	@echo Assembling $<
	$(V)$(AS) $(AFLAGS) $< -o $@

-include $(OBJDIR)/*.d


