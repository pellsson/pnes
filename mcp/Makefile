# Linux only. Builds on top of ../bin/libpnes.a (run `make` in the repo root first).
OUTDIR=../bin
OBJDIR=obj

CC?=cc
CFLAGS=-Wall -Wextra -Wno-unused-function -Wno-attributes -fPIE -pthread
CFLAGS+=-D_GNU_SOURCE -DPNES_LNX -DPNES_X64 -I../libpnes -Iengine -MD

ifeq ($(debug),yes)
	CFLAGS+=-O0 -g -DPNES_DEBUG
else
	CFLAGS+=-O3
endif

ENGINE=tas.c expr.c search.c
TESTS=test_core.c test_expr.c test_debug.c test_search.c test_mapper.c

ENGINE_OBJ=$(ENGINE:%.c=$(OBJDIR)/%.o)
TEST_OBJ=$(TESTS:%.c=$(OBJDIR)/%.o)

vpath %.c engine test

.PHONY: all test clean

all: $(OUTDIR)/tas-test $(OUTDIR)/pnes-tas

# Run from the repo root: the tests look for smb.nes there.
test: all
	cd .. && ./bin/tas-test
	cd .. && python3 mcp/test/test_server.py

$(OUTDIR)/tas-test: $(ENGINE_OBJ) $(TEST_OBJ) $(OUTDIR)/libpnes.a
	$(CC) $(ENGINE_OBJ) $(TEST_OBJ) $(OUTDIR)/libpnes.a -pthread -o $@

$(OUTDIR)/pnes-tas: $(ENGINE_OBJ) $(OBJDIR)/main.o $(OUTDIR)/libpnes.a
	$(CC) $(ENGINE_OBJ) $(OBJDIR)/main.o $(OUTDIR)/libpnes.a -pthread -o $@

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR):
	mkdir -p $(OBJDIR)

clean:
	rm -rf $(OBJDIR) $(OUTDIR)/tas-test $(OUTDIR)/pnes-tas

-include $(OBJDIR)/*.d
