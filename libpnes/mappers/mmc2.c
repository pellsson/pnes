#include "../pnes.h"
#include "../mapper.h"
#include "mmc2.h"

//
// regs: 0 PRG bank ($A000), 1-2 CHR bank of table 0 for latch $FD / $FE ($B000, $C000),
// 3-4 the same for table 1 ($D000, $E000), 5 mirroring ($F000), 6-7 the latches of table 0
// and 1 (0: $FD, 1: $FE). Writes to $8000-$9FFF do nothing.
//
#define PRG(s)					((s)->mapper_regs[0])
#define CHR(s, table, latch)	((s)->mapper_regs[1 + ((table) * 2) + (latch)])
#define MIRRORING(s)			((s)->mapper_regs[5])
#define LATCH(s, table)			((s)->mapper_regs[6 + (table)])

const u8 *mmc2_pattern_table(const pnes_state_t *s, u32 table, u32 latch)
{
	const u32 bank = CHR(s, table, latch);
	if(s->num_chr_banks)
	{
		return s->chr + ((bank % ((u32)s->num_chr_banks * 2)) * 0x1000);
	}
	return s->chr_ram + ((bank & 1) * 0x1000);
}

u32 mmc2_latch(const pnes_state_t *s, u32 table)
{
	return LATCH(s, table);
}

static void power(void)
{
	LATCH(pnes, 0) = 1;
	LATCH(pnes, 1) = 1;
}

static void apply(void)
{
	const u32 last = ((u32)pnes->num_prg_banks * 2) - 1;

	mapper_map_prg8(0, PRG(pnes), false);
	mapper_map_prg8(1, last - 2, true);
	mapper_map_prg8(2, last - 1, true);
	mapper_map_prg8(3, last, true);

	for(u32 table = 0; table < 2; ++table)
	{
		mapper_map_chr(table * 4, 4, (u32)CHR(pnes, table, LATCH(pnes, table)) * 4);
	}

	mapper_set_mirroring(MIRRORING(pnes) ? mirroring_horizontal : mirroring_vertical);
}

static void write_reg(pnes_state_t *s, u32 reg, u8 v)
{
	PNES_STAT(pnes_stats->io_write[0xA000 + (reg * 0x1000)]++);

	// 4 bits of PRG bank, 5 of CHR bank, 1 of mirroring.
	v &= (0 == reg) ? 0x0F : (5 == reg) ? 0x01 : 0x1F;
	if(v != s->mapper_regs[reg])
	{
		s->mapper_regs[reg] = v;
		mapper_apply();
	}
}

static void write_ignored(pnes_state_t *s, u8 v)
{
	(void)s;
	(void)v;
}

static void write_a000(pnes_state_t *s, u8 v) { write_reg(s, 0, v); }
static void write_b000(pnes_state_t *s, u8 v) { write_reg(s, 1, v); }
static void write_c000(pnes_state_t *s, u8 v) { write_reg(s, 2, v); }
static void write_d000(pnes_state_t *s, u8 v) { write_reg(s, 3, v); }
static void write_e000(pnes_state_t *s, u8 v) { write_reg(s, 4, v); }
static void write_f000(pnes_state_t *s, u8 v) { write_reg(s, 5, v); }

static void write(pnes_state_t *s, u16 addr, u8 v)
{
	if(addr >= 0xA000)
	{
		write_reg(s, (u32)(addr >> 12) - 0x0A, v);
	}
}

static io_handler_t direct_write(u16 addr)
{
	static const io_fn_t fn[8] =
	{
		(io_fn_t)write_ignored, (io_fn_t)write_ignored, (io_fn_t)write_a000, (io_fn_t)write_b000,
		(io_fn_t)write_c000, (io_fn_t)write_d000, (io_fn_t)write_e000, (io_fn_t)write_f000
	};
	return (io_handler_t){ fn[(addr >> 12) & 7], io_arg_fixed };
}

const mapper_ops_t mmc2_ops = { power, apply, write, direct_write };
