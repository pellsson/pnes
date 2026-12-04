include build/make.platform

BINDIR=bin

BIN_LIBPNES=$(BINDIR)/$(LIBPNES)
BIN_PNESEMU=$(BINDIR)/$(PNESEMU)

.PHONY: all
.PHONY: libpnes
.PHONE: test
.PHONY: pnesemu
.PHONY: clean
.PHONY: mcp mcp-test

all: libpnes pnesemu test

$(BINDIR):
	@echo Creating output directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(BINDIR)

libpnes: $(BINDIR)
	$(MAKE) -C libpnes

pnesemu: $(BINDIR) libpnes
	$(MAKE) -C pnesemu

test: $(BINDIR) libpnes
	$(MAKE) -C test

# TAS tooling (Linux): bin/pnes-tas, the engine behind mcp/server.py. See MCPPLAN.md.
mcp: $(BINDIR) libpnes
	$(MAKE) -C mcp

mcp-test: mcp
	$(MAKE) -C mcp test

clean:
	$(MAKE) -C libpnes clean
	$(MAKE) -C pnesemu clean
