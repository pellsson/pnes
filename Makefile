include build/make.platform

BINDIR=bin

BIN_LIBPNES=$(BINDIR)/$(LIBPNES)
BIN_PNESEMU=$(BINDIR)/$(PNESEMU)

.PHONY: all
.PHONY: libpnes
.PHONY: pnesemu
.PHONY: clean

all: libpnes pnesemu

$(BINDIR):
	@echo Creating output directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(BINDIR)

libpnes: $(BINDIR)
	(cd libpnes && $(MAKE))

pnesemu: $(BINDIR)
	(cd pnesemu && $(MAKE))

clean:
	(cd libpnes && $(MAKE) clean)
	(cd pnesemu && $(MAKE) clean)