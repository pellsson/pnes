#include "../pnes.h"
#include "../mapper.h"
#include "mmc1.h"

//
// regs: 0 control, 1 CHR bank 0, 2 CHR bank 1, 3 PRG bank, 4 shift register, 5 bits in it.
// Not emulated: the PRG RAM disable bit (prg bit 4) and the ignored second write of two
// consecutive-cycle writes (only matters for a few games using RMW on the registers).
//
#define CTRL(s)		((s)->mapper_regs[0])
#define CHR0(s)		((s)->mapper_regs[1])
#define CHR1(s)		((s)->mapper_regs[2])
#define PRG(s)		((s)->mapper_regs[3])
#define SHIFT(s)	((s)->mapper_regs[4])
#define COUNT(s)	((s)->mapper_regs[5])

static void power(void)
{
	CTRL(pnes) = 0x0C; // $8000 switchable, last bank fixed at $C000
}

static void apply(void)
{
	const u8 ctrl = CTRL(pnes);
	const u8 chr0 = CHR0(pnes);
	const u8 chr1 = CHR1(pnes);
	const u32 prg = PRG(pnes) & 0x0F;
	const bool big = pnes->num_prg_banks > 16;	// SUROM: chr0 bit 4 picks the 256K half
	const u32 hi = big ? (chr0 & 0x10) : 0;
	const u32 last = big ? (hi | 0x0F) : (u32)(pnes->num_prg_banks - 1);

	switch((ctrl >> 2) & 3)
	{
		case 0:
		case 1:	// 32K
			mapper_map_prg16(0, hi | (prg & 0x0E), false);
			mapper_map_prg16(1, hi | (prg & 0x0E) | 1, false);
			break;
		case 2:	// first bank fixed at $8000
			mapper_map_prg16(0, hi, true);
			mapper_map_prg16(1, hi | prg, false);
			break;
		default: // last bank fixed at $C000
			mapper_map_prg16(0, hi | prg, false);
			mapper_map_prg16(1, last, true);
			break;
	}

	if(ctrl & 0x10)
	{
		mapper_map_chr(0, 4, chr0 * 4);
		mapper_map_chr(4, 4, chr1 * 4);
	}
	else
	{
		mapper_map_chr(0, 8, (chr0 & 0x1E) * 4);
	}

	static const mirroring_t mirr[4] =
	{
		mirroring_one_lower, mirroring_one_upper, mirroring_vertical, mirroring_horizontal
	};
	mapper_set_mirroring(mirr[ctrl & 3]);
}

static void write_reg(pnes_state_t *s, u32 reg, u8 v)
{
	PNES_STAT(pnes_stats->io_write[ROM_BASE + (reg * 0x2000)]++);

	if(v & 0x80)
	{
		SHIFT(s) = 0;
		COUNT(s) = 0;
		CTRL(s) |= 0x0C;
		mapper_apply();
		return;
	}

	SHIFT(s) |= (v & 1) << COUNT(s);
	if(++COUNT(s) < 5)
	{
		return;
	}

	s->mapper_regs[reg] = SHIFT(s);
	SHIFT(s) = 0;
	COUNT(s) = 0;
	mapper_apply();
}

static void write_8000(pnes_state_t *s, u8 v) { write_reg(s, 0, v); }
static void write_a000(pnes_state_t *s, u8 v) { write_reg(s, 1, v); }
static void write_c000(pnes_state_t *s, u8 v) { write_reg(s, 2, v); }
static void write_e000(pnes_state_t *s, u8 v) { write_reg(s, 3, v); }

static void write(pnes_state_t *s, u16 addr, u8 v)
{
	write_reg(s, (addr >> 13) & 3, v);
}

static io_handler_t direct_write(u16 addr)
{
	static const io_fn_t fn[4] =
	{
		(io_fn_t)write_8000, (io_fn_t)write_a000, (io_fn_t)write_c000, (io_fn_t)write_e000
	};
	return (io_handler_t){ fn[(addr >> 13) & 3], io_arg_fixed };
}

const mapper_ops_t mmc1_ops = { power, apply, write, direct_write };
