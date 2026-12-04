#include "../pnes.h"
#include "../mapper.h"
#include "uxrom.h"

// regs[0]: bank at $8000, written anywhere in $8000-$FFFF. Bus conflicts are not emulated.
#define BANK(s) ((s)->mapper_regs[0])

static void apply(void)
{
	mapper_map_prg16(0, BANK(pnes), false);
	mapper_map_prg16(1, pnes->num_prg_banks - 1, true);
	mapper_map_chr(0, 8, 0);
}

static void write_fixed(pnes_state_t *s, u8 v)
{
	PNES_STAT(pnes_stats->io_write[ROM_BASE]++);
	if(v != BANK(s))
	{
		BANK(s) = v;
		mapper_apply();
	}
}

static void write(pnes_state_t *s, u16 addr, u8 v)
{
	(void)addr;
	write_fixed(s, v);
}

static io_handler_t direct_write(u16 addr)
{
	(void)addr;
	return (io_handler_t){ (io_fn_t)write_fixed, io_arg_fixed };
}

const mapper_ops_t uxrom_ops = { NULL, apply, write, direct_write };
