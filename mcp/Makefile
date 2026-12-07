# TAS engine: bin/pnes-tas (what server.py drives) and bin/tas-test.
# Builds on top of the libpnes static library (run make in the repo root first).
OUTDIR=../bin
OBJDIR=obj

ENGINE=tas.c expr.c search.c
TESTS=test_core.c test_expr.c test_debug.c test_search.c test_mapper.c

DEFINES=
INCLUDES=../libpnes engine

include ../build/make.platform

ifeq ($(platform),windows)
	ENGINE+=plat_win.c
	EXE=.exe
	# stdatomic.h and _Alignas need C11; MSVC still has its atomics behind a switch.
	CFLAGS+=/std:c11 /experimental:c11atomics
	# warning C4324: structure was padded due to alignment specifier (that is the point)
	CWARNFLAGS+=/wd4324
	# The main thread gets the 8 MB of stack it has on Linux.
	LDFLAGS+=/STACK:8388608
else
	EXE=
endif

TAS_TEST=$(OUTDIR)/tas-test$(EXE)
PNES_TAS=$(OUTDIR)/pnes-tas$(EXE)

ENGINE_OBJ=$(ENGINE:%.c=$(OBJDIR)/%$(OBJEXT))
TEST_OBJ=$(TESTS:%.c=$(OBJDIR)/%$(OBJEXT))
MAIN_OBJ=$(OBJDIR)/main$(OBJEXT)
OBJECTS=$(ENGINE_OBJ) $(TEST_OBJ) $(MAIN_OBJ)

CDEFS=$(foreach define, $(DEFINES), $(DFLAG)$(define))
INCS=$(foreach include, $(INCLUDES), -I$(include))

vpath %.c engine test

.PHONY: all test clean

all: $(TAS_TEST) $(PNES_TAS)
	@echo Everything is built.

# Rebuild on any header change (Windows has no auto dependency generation). After `all` so
# it stays the default goal.
$(OBJECTS): $(wildcard engine/*.h) $(wildcard test/*.h) $(wildcard ../libpnes/*.h) ../libpnes/pnes.hybrid

# Run from the repo root: the tests look for smb.nes there.
test: all
	cd .. && $(call make_path,bin/tas-test$(EXE))
	cd .. && $(PYTHON) mcp/test/test_server.py

$(TAS_TEST): $(OBJDIR) $(ENGINE_OBJ) $(TEST_OBJ) $(OUTDIR)/$(LIBPNES)
	@echo Linking tas-test...
	$(V)$(LD) $(ENGINE_OBJ) $(TEST_OBJ) $(LDFLAGS) $(OUTDIR)/$(LIBPNES) $(LDOUT)$@

$(PNES_TAS): $(OBJDIR) $(ENGINE_OBJ) $(MAIN_OBJ) $(OUTDIR)/$(LIBPNES)
	@echo Linking pnes-tas...
	$(V)$(LD) $(ENGINE_OBJ) $(MAIN_OBJ) $(LDFLAGS) $(OUTDIR)/$(LIBPNES) $(LDOUT)$@

$(OBJDIR):
	@echo Creating object directory...
	$(V)$(MKDIR) $(MKDIRFLAGS) $(OBJDIR)

$(OBJDIR)/%$(OBJEXT): %.c
	@echo Compiling $<
	$(V)$(CC) $(CDEFS) $(CWARNFLAGS) $(INCS) $(CFLAGS) $(GENDEPS) $< $(COUT)$@ -c

clean:
	@echo Cleaning up build...
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(OBJDIR))
	$(V)$(RM) $(RMFLAGS) $(call make_path,$(TAS_TEST) $(PNES_TAS))

-include $(OBJDIR)/*.d
