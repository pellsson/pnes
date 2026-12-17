include build/make.platform

BINDIR=bin

BIN_LIBPNES=$(BINDIR)/$(LIBPNES)
BIN_PNESEMU=$(BINDIR)/$(PNESEMU)

.PHONY: all
.PHONY: libpnes
.PHONY: test
.PHONY: pnesemu
.PHONY: studio studio-test
.PHONY: clean
.PHONY: mcp mcp-test

all: libpnes pnesemu studio test

$(BINDIR):
	@echo Creating output directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(BINDIR)

libpnes: $(BINDIR)
	$(MAKE) -C libpnes

pnesemu: $(BINDIR) libpnes
	$(MAKE) -C pnesemu

studio: $(BINDIR) libpnes
	$(MAKE) -C studio

studio-test: $(BINDIR) libpnes
	$(MAKE) -C studio test

test: $(BINDIR) libpnes
	$(MAKE) -C test

# TAS tooling: bin/pnes-tas, the engine behind mcp/server.py.
mcp: $(BINDIR) libpnes
	$(MAKE) -C mcp

mcp-test: mcp
	$(MAKE) -C mcp test

clean:
	$(MAKE) -C libpnes clean
	$(MAKE) -C pnesemu clean
	$(MAKE) -C studio clean
