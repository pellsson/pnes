SOURCES=emulator.c 

# Tool-chain
RM=rm
MKDIR=mkdir
PYTHON=python

# Objects
OBJDIR=obj
BINARY=pnes

# Defines
CFLAGS+=-Wall -Wextra

ifeq ($(debug),yes)
	CFLAGS+=-O0 -g
else
	CFLAGS+=-O2
endif

ifneq ($(verbose),yes)
	V=@
else
	V=
endif


OBJECTS:=$(foreach file, $(SOURCES), $(OBJDIR)/$(basename $(file)).o)
$(info$(OBJECTS))

.PHONY: all
.PHONY: clean

# Targets

all: $(BINARY)

clean:
	$(V)$(RM) -fr $(OBJDIR)

gen_emulator.h: gen/gen_emulator.py gen/opcodes.json
	$(V)$(PYTHON) gen/gen_emulator.py gen/opcodes.json > gen_emulator.h

emulator.c: gen_emulator.h

$(OBJDIR):
	$(V)$(MKDIR) -p $(OBJDIR)

$(BINARY): $(OBJDIR) $(OBJECTS)

$(OBJDIR)/%.o: %.c
	$(V)$(CC) $(CFLAGS) -MD -MF $(OBJDIR)/$<.d $< -o $@ -c

-include $(OBJDIR)/*.d


