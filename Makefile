include build/make.platform

BINDIR=bin

BIN_LIBPNES=$(BINDIR)/$(LIBPNES)
BIN_PNESEMU=$(BINDIR)/$(PNESEMU)

.PHONY: all
.PHONY: libpnes
.PHONE: test
.PHONY: pnesemu
.PHONY: clean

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

clean:
	$(MAKE) -C libpnes clean
	$(MAKE) -C pnesemu clean
