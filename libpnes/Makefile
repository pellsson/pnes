SOURCES=window.c

# Tool-chain
RM=rm
MKDIR=mkdir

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

$(OBJDIR):
	$(V)$(MKDIR) -p $(OBJDIR)

$(BINARY): $(OBJDIR) $(OBJECTS)

$(OBJDIR)/%.o: %.c
	$(V)$(CC) $(CFLAGS) -MD -MF $(OBJDIR)/$<.d $< -o $@ -c

-include $(OBJDIR)/*.d


