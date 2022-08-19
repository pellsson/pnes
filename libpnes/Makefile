SOURCES=pnes.c decode.c emulator.c joy.c apu.c ppu.c cart.c jit.c mapper.c
SOURCES+=jit_build_x64.c jit_exec_x64.asm

GEN_H=gen_types.h gen_decode.h gen_emulator.h gen_lookups.h gen_emit_x64.h

include make.platform

DEFINES+=USE_MEMCPY=1 USE_MALLOC_LOCK USE_DL_PREFIX

# Objects
OBJDIR=obj

ifneq ($(verbose),yes)
	V=@
else
	V=
endif

OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(basename $(file))$(OBJEXT))
CDEFS=$(foreach define, $(DEFINES), $(DFLAG)$(define))
ADEFS=$(foreach define, $(DEFINES), -D$(define))

# liballoc
OBJECTS+=$(OBJDIR)/liballoc.obj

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
	$(V)$(RM) $(RMFLAGS) $(GEN_H)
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
	$(V)$(PYTHON) gen/gen_lookups.py gen/opcodes.json > gen_lookups.h

gen_emit_x64.h: gen/gen_emit_x64.py
	@echo Generating lookup tables...
	$(V)$(PYTHON) gen/gen_emit_x64.py > gen_emit_x64.h

$(OBJDIR):
	@echo Creating object directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(LIBPNES): $(GEN_H) $(OBJDIR) $(OBJECTS)
	@echo Creating static library $(LIBPNES)
	$(V)$(RM) $(RMFLAGS) $(LIBPNES)
	$(V)$(AR) $(ARFLAGS) $(AROUT)$(LIBPNES) $(OBJDIR)/*$(OBJEXT)

$(OBJDIR)/liballoc.obj: thirdparty/liballoc-1.1/liballoc.c
	@echo Compiling liballoc...
	$(V)$(CC) $(CDEFS) $(CNOWARN) $(CFLAGS) $< $(COUT)$@ -c

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c


$(OBJDIR)/%$(OBJEXT): asm/%.asm
	@echo Assembling $<
	$(V)$(AS) $(ADEFS) $(AFLAGS) $< -o $@

-include $(OBJDIR)/*.d


