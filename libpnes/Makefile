OUTDIR=../bin

SOURCES=pnes.c decode.c emulator.c ppu.c jit.c mapper.c io.c stats.c graph.c graph_dump.c pheap/pheap.c
SOURCES+=mappers/uxrom.c mappers/mmc1.c mappers/mmc2.c
SOURCES+=recording.c recording_fm2.c recording_bk2.c savestate.c render.c debug.c md5.c sha1.c
SOURCES+=jit_build_x64.c jit_exec_x64.asm

GEN_H=gen_types.h gen_decode.h gen_emulator.h gen_lookups.h gen_emit_x64.h

include ../build/make.platform

DEFINES+=PHEAP_LOCK_PRIMITIVE=0 # no locks for pheap

# Objects
OBJDIR=obj

OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(notdir $(basename $(file)))$(OBJEXT))
CDEFS=$(foreach define, $(DEFINES), $(DFLAG)$(define))
ADEFS=$(foreach define, $(DEFINES), -D$(define))

vpath %.c pheap/
vpath %.c mappers/

.PHONY: all
.PHONY: clean

# Targets

all: $(OUTDIR)/$(LIBPNES)
	@echo Everything built.

# Windows has no auto dependency generation (GENDEPS is empty), so a header or pnes.hybrid
# edit would not rebuild the objects that include it. Make every object depend on all
# headers / shared includes so any such edit forces a rebuild. (Must come after `all` so it
# stays the default goal.)
PNES_DEPS=$(wildcard *.h) $(wildcard pheap/*.h) $(wildcard mappers/*.h) $(wildcard asm/*.inc) pnes.hybrid $(GEN_H)
$(OBJECTS): $(PNES_DEPS)

clean:
	@echo Cleaning up build...
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(GEN_H))
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(OBJDIR))
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(OUTDIR))
	@echo Success.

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

$(OUTDIR)/$(LIBPNES): $(GEN_H) $(OBJDIR) $(OBJECTS)
	@echo Creating static library $(LIBPNES)
	$(V)$(RM) $(RMFLAGS) $(LIBPNES)
	$(V)$(AR) $(ARFLAGS) $(AROUT)$(OUTDIR)/$(LIBPNES) $(OBJECTS)

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(CFLAGS) $(GENDEPS) $< $(COUT)$(OBJDIR)/$(notdir $@) -c

$(OBJDIR)/%$(OBJEXT): asm/%.asm asm/types.inc asm/hybrid.inc pnes.hybrid
	@echo Assembling $<
	$(V)$(AS) -I$(call make_path,asm/) $(ADEFS) $(AFLAGS) $< -o $@

-include $(OBJDIR)/*.d


