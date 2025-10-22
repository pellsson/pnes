#include "pnes.h"
#include "ppu.h"
#include "emulator.h"

#define VISIBLE_SCANLINES		240

//
// PPU Cycles are consider:
//
// 0->POST Vis
// POST
// NMI
// PRE (highest scanline)

#define PPU						pnes->ppu
#define PPU_SCANLINE_CLKS		PNES_PPU_TO_MASTER(PPU_W)
#define PPU_FRAME_CLKS			(PPU_SCANLINE_CLKS * 262)
#define PPU_START_TO_VIS_CLKS	PPU_SCANLINE_CLKS
#define PPU_START_TO_POST_CLKS	(PPU_SCANLINE_CLKS * 240)
#define PPU_START_TO_NMI_CLKS	(PPU_SCANLINE_CLKS * 241)
#define PPU_NMI_TO_PRE_CLKS		(PPU_SCANLINE_CLKS * (261-241))

//
// Internal Flags
//
#define FLAG_RESET_AT_PRE		0x01
#define FLAG_SPRITE_OF_EVAL		0x04
#define FLAG_SPRITE_HIT_EVAL	0x08
#define FLAG_IS_WAIT_PRE		0x10
#define FLAG_PRE_SKIP			0x20
#define FLAG_IS_WAIT_HIT		0x40

//
// Regs
//
#define CTRL_INCR		0x04

#define NMI_BIT			0x80

#define STATUS_SPROVF	0x20
#define STATUS_SPRHIT	0x40

#define MASK_BACKGROUND	0x08
#define MASK_SPRITES	0x10

static pnes_inline bool is_rendering(void)
{
	return 0 != (PPU.mask & (MASK_BACKGROUND | MASK_SPRITES));
}

static pnes_inline s64 clks_in_frame(void)
{
	return (s64)(pnes->cpuclk - pnes->frame_start_clk);
}

static pnes_inline bool is_visible_scanline(s64 clock)
{
	return (clock >= 0) && (clock < PPU_START_TO_POST_CLKS);
}

static pnes_inline bool in_visible_scanline(void)
{
	s64 frame_clks = clks_in_frame();
	return (frame_clks >= 0) && frame_clks < PPU_START_TO_POST_CLKS;
}

static pnes_inline bool entered_visible_scanlines(s64 clks)
{
	return clks >= 0;
}

static u16 mirror_addr(u16 addr)
{
	if(mirroring_vertical == pnes->mirroring)
	{
		return addr & 0x7FF;
	}
	else if(mirroring_horizontal == pnes->mirroring)
	{
		return ((addr >> 1) & 0x400) + (addr & 0x3FF);
	}

	pnes_fatal("Dont understand mirroring\n");
}

static u16 mirrored_addr(u16 addr)
{
	switch(pnes->mirroring)
	{
		case mirroring_horizontal: 	return ((addr >> 1) & 0x400) + (addr & 0x3FF);
		case mirroring_vertical:	return (addr & 0x7FF);
	}
	//
	// ???
	//
	pnes_fatal("Mmm this need to be looked at. Probably easy\n");
	return addr - 0x2000;
}

static u8 read_u8(u16 addr)
{
	if(addr < 0x2000)
	{
		u32 index = chr_page_idx(addr);
		if(pnes->chr_table[index].flags & PAGE_FLAG_IO_READ)
		{
			pnes_fatal("Fix me io chr?");
		}
		return pnes->chr_table[index].data[chr_page_off(addr)];
	}
	else if(addr < 0x3F00)
	{
		return PPU.ciram[mirror_addr(addr)];
	}
	else if(addr < 0x4000)
	{
		if(0x10 == (addr & 0x13))
		{
			addr ^= 0x10;
		}
		return PPU.palette[addr & 0x1F] & ((PPU.mask & 1) ? 0xF0 : 0xFF);
	}

	pnes_fatal("Reading PPU at 0x%04X\n?", addr);
}

static void write_u8(u16 addr, u8 val)
{
	if(addr < 0x2000)
	{
		pnes_fatal("Writing to CHR (from PPU...?)\n");
	}
	else if(addr < 0x3F00)
	{
		PPU.ciram[mirror_addr(addr)] = val;
	}
	else if(addr < 0x4000)
	{
		if(0x10 == (addr & 0x13))
		{
			addr ^= 0x10;
		}
		PPU.palette[addr & 0x1F] = val;
	}
	else
	{
		pnes_fatal("Writing where now (from PPU)?\n");
	}
}

static pnes_inline void get_t_at(u64 clk, ppu_addr_t *addr, u32 *x)
{
	const t_update_t *tu = 0;

	for(u32 i = 0; i < PPU.num_t_updates; ++i)
	{
		if(clk < PPU.t_updates[i].clk)
		{
			tu = PPU.t_updates + i;
		}
		else
		{
			break;
		}
	}

	if(!tu)
	{
		addr->reg = PPU.t.reg;
		*x = PPU.x;
	}
	else
	{
		addr->reg = tu->t.reg;
		*x = tu->x;
	}
}

static u64 get_coll(u16 chr_addr)
{
	u64 coll = 0;
	for(u16 i = 0; i < 16; ++i)
	{
		coll |= ((u64)read_u8(chr_addr + i)) << (8 * (7-(i&7)));
	}
	return coll;
}

static u64 get_spr_coll(u8 pattern)
{
	return get_coll(((pnes->ppu.ctrl & 0x08) ? 0x1000 : 0x0000) + ((u16)pattern) * 16);
}

static u64 get_bg_coll(u8 pattern)
{
	return get_coll(((pnes->ppu.ctrl & 0x10) ? 0x1000 : 0x0000) + ((u16)pattern) * 16);
}

static const u64 left_x_coll_mask[] =
{
	0xFFFFFFFFFFFFFFFF,
	0x7F7F7F7F7F7F7F7F,
	0x3F3F3F3F3F3F3F3F,
	0x1F1F1F1F1F1F1F1F,
	0x0F0F0F0F0F0F0F0F,
	0x0707070707070707,
	0x0303030303030303,
	0x0101010101010101,
	0x0000000000000000
};

static pnes_inline u64 bg_collision_map(u16 nt_pos, u32 sx, u32 sy)
{
	if(0 == sx && 0 == sy)
	{
		return get_bg_coll(read_u8(nt_pos));
	}

	if(0 == sy)
	{
		u64 left = get_bg_coll(read_u8(nt_pos));
		// todo - THIS is wrong if your on the edge of the screen? surely it wont collide with something ofscreen
		u64 right = get_bg_coll(read_u8(nt_pos + 1));

		u64 mask = left_x_coll_mask[sx];
		left &= mask;
		left <<= sx;
		left |= (right & (~mask)) >> (8-sx);

		return left;
	}

	pnes_fatal("Fix fine y scroll collision stuff.\n");
}

static pnes_inline void update_2002(s64 clks)
{
	if(0 == (PPU.flags & FLAG_PRE_SKIP))
	{
		if(PPU.flags & FLAG_IS_WAIT_PRE)
		{
			pnes->cpuclk = pnes->frame_start_clk;
			PPU.status &= ~(STATUS_SPROVF | STATUS_SPRHIT);
			PPU.flags &= ~(FLAG_IS_WAIT_PRE | FLAG_RESET_AT_PRE);
			PPU.flags |= FLAG_PRE_SKIP;
		}
		else
		{
			if(PPU.flags & FLAG_RESET_AT_PRE)
			{
				//
				// Reset when we enter the pre-scanline
				//
				if(clks >= -PPU_SCANLINE_CLKS)
				{
					PPU.status &= ~(STATUS_SPROVF | STATUS_SPRHIT);
					PPU.flags &= ~FLAG_RESET_AT_PRE;
				}

				PPU.flags |= FLAG_IS_WAIT_PRE;
			}
			
			if(!entered_visible_scanlines(clks))
			{
				return;
			}
		}
	}

	pnes_trap_assert(0 == (PPU.flags & FLAG_RESET_AT_PRE), "Wat? PRE not seen yet?");

	if(!is_rendering())
	{
		return;
	}

	if(0 == (FLAG_SPRITE_OF_EVAL & PPU.flags))
	{
		/*
		printf("NOF: %04x\n", pnes->pc);
		u8 spr_on_scanline[VISIBLE_SCANLINES + 7] = {0};
		for(u32 i = 0; i < 64; ++i)
		{
			if(PPU.oam[i].y >=(VISIBLE_SCANLINES-1))
			{
				continue;
			}
			//
			// Use actual SSE here instead of this homemade hack?
			//
			u64 *lines = (u64 *)(spr_on_scanline + PPU.oam[i].y);
			*lines += 0x0101010101010101ULL;
			u64 v = *lines;
			if(v != (v & 0x0707070707070707ULL))
			{
				//
				// TODO XXX - Determine the exact scanline + x clock where to set the flag.
				// TODO XXX - At the very least set it in the future...?
				//
				PPU.status |= STATUS_SPROVF;
				break;
			}
		}

		PPU.flags |= FLAG_SPRITE_OF_EVAL;
		*/
	}
	if(0 == (FLAG_SPRITE_HIT_EVAL & PPU.flags))
	{
		u64 eval_spr0 = pnes->frame_start_clk + (s64)PNES_PPU_TO_MASTER(((u64)PPU.oam[0].x) + (((u64)PPU.oam[0].y) * PPU_W));

		if(FLAG_IS_WAIT_HIT & PPU.flags)
		{
			if(pnes->pc == PPU.wait_hit_pc)
			{
				// printf("XX - %04X vs %04X\n", pnes->pc, PPU.wait_hit_pc);
				if(pnes->cpuclk < eval_spr0)
				{
					// printf("Do CPU (hit wait) ffwd...\n");
					pnes->cpuclk = eval_spr0;
				}

				// printf("now at %lld, spr0 at %lld\n", pnes->cpuclk, eval_spr0);
			}
			PPU.flags &= ~FLAG_IS_WAIT_HIT;
		}

		if(pnes->cpuclk >= eval_spr0)
		{
			ppu_addr_t t;

			u32 fx;
			u32 cx;
			u32 x;
			u32 cy;
			u32 fy;

			//
			// TODO XXX - All this logic is probably wrong if sprite 0 is cut at the left or right edge of the screen.
			//
			get_t_at(eval_spr0, &t, &fx);

			x = fx + PPU.oam[0].x + (t.cx * 8);
			cx = x >> 3;
			fx = x & 0x07;
			cy = t.cy + (PPU.oam[0].y >> 3);
			fy = t.y + (PPU.oam[0].y & 0x07);
			//
			// Get background pixels
			//
			u32 nt_pos = 0x2000 + (t.nt * 0x400) + cx + (cy * 32);
			u64 bg_coll = bg_collision_map((u16)nt_pos, fx, fy); // TODO XXX y+1?
			u64 spr_coll = get_spr_coll(PPU.oam[0].tile);

			//printf("%llx vs %llx (%02X, %02X, %02X)\n",
			//	bg_coll, spr_coll,
			//	PPU.oam[0].x, PPU.oam[0].y, PPU.oam[0].tile);

			if(bg_coll & spr_coll)
			{
				PPU.status |= STATUS_SPRHIT;				
			}

			PPU.flags |= FLAG_SPRITE_HIT_EVAL;
		}
		else
		{
			PPU.wait_hit_pc = pnes->pc;
			PPU.flags |= FLAG_IS_WAIT_HIT;
		}
	}
}

u8 ppu_read_u8(u16 addr)
{
	u8 ret = PPU.last;

	switch(addr & 0x07)
	{
		case 0:
		case 1: // todo log?
			break;
		case 2:
			update_2002(clks_in_frame());
			ret = (ret & 0x1F) | (PPU.status & 0xE0);
			PPU.status &= 0x7F;
			PPU.latch = 0;
			break;
		case 3: // todo log?
			break;
		case 4:
			ret = *(((uint8_t *)PPU.oam) + PPU.oam_addr);
			break;
		case 5:
		case 6: // todo log?
			break;
		case 7:
			if(PPU.v.addr >= 0x3F00)
			{
				ret = read_u8(PPU.v.addr);
				PPU.readbuf = ret;
			}
			else
			{
				ret = PPU.readbuf;
				PPU.readbuf = read_u8(PPU.v.addr);
			}
			PPU.v.addr += (PPU.ctrl & CTRL_INCR) ? 32 : 1;
			break;
    }
   return ret;
}

static pnes_inline void push_t_update(void)
{
	if(!in_visible_scanline())
	{
		return;	
	}

	if(PPU.num_t_updates >= pnes_countof(PPU.t_updates))
	{
		pnes_fatal("Too many scroll updates in one frame.\n");
	}

	t_update_t *tu = (PPU.t_updates + PPU.num_t_updates++);

	tu->clk = pnes->cpuclk;
	tu->t.reg = PPU.t.reg;
	tu->x = PPU.x;
}

void ppu_write_u8(u16 addr, u8 val)
{
	PPU.last = val;

	switch(addr & 0x07)
	{
		case 0x00:
			PPU.ctrl = val;
			PPU.t.nt = val & 3;
			if(PPU.ctrl & PPU.status & NMI_BIT)
			{
				// TODO : Immediately raise NMI
			}
			break;
		case 0x01:
			PPU.mask = val;
			break;
		case 0x02:
			break; //?
		case 0x03:
			PPU.oam_addr = val;
			break;
		case 0x04:
			*(((uint8_t *)PPU.oam) + PPU.oam_addr++) = val;
			break;
		case 0x05:
			//pnes_logf("[%04X]: Scroll (%d, %lld) = %02X\n",
			//	pnes->pc, in_visible_scanline(), pnes->cpuclk, val);
			push_t_update();
			if(!PPU.latch)
			{
				PPU.x = val & 7;
				PPU.t.cx = val >> 3;
			}
			else
			{
				PPU.t.y = val & 7;
				PPU.t.cy = (val >> 3);
			}
			PPU.latch ^= 1;
			break;
		case 0x06:
			//pnes_logf("[%04X]: Address (%d, %lld) = %02X\n",
			//	pnes->pc, in_visible_scanline(), pnes->cpuclk, val);
			//
			// TODO This commits V=T, but its a bit too frequent. Ignore for now.
			//
			if(!PPU.latch)
			{
				PPU.t.hi = val & 0x3F;
			}
			else
			{
				PPU.t.lo = val;
				PPU.v.reg = PPU.t.reg;
			}
			PPU.latch ^= 1;
			break;
		case 0x07:
			write_u8(PPU.v.addr, val);
			PPU.v.addr += (PPU.ctrl & CTRL_INCR) ? 32 : 1;
			break;
	}
}

void ppu_raise_nmi(void)
{
	// pnes_trap_assert(clks_in_frame() >= PPU_START_TO_NMI_CLKS, "NMI too early?");

	PPU.status |= NMI_BIT;

	if(PPU.ctrl & NMI_BIT)
	{
		emu_raise_nmi();
	}

	if(pnes->on_frame_callback) // TODO XXX REMOVE THIS
	{
		pnes->on_frame_callback(pnes, pnes->on_frame_context);
	}

	PPU.flags = FLAG_RESET_AT_PRE;
	pnes->frame_start_clk += PPU_FRAME_CLKS;
	pnes->intclk = (u32)((pnes->frame_start_clk + PPU_START_TO_NMI_CLKS) - pnes->cpuclk);
	PPU.v.reg = PPU.t.reg;
	PPU.num_t_updates = 0;
}

void ppu_ffwd_nmi(void)
{
	s64 clks = clks_in_frame();

	pnes_trap_assert(clks < PPU_START_TO_NMI_CLKS, "wat? ahead of NMI @ forward?");

	u64 advance = (u64)(((s64)PPU_START_TO_NMI_CLKS) - clks);
	pnes->cpuclk += advance;

	ppu_raise_nmi();
}

void ppu_power(void)
{
	pnes->frame_start_clk = 0;
	pnes->intclk = (u32)(pnes->frame_start_clk + PPU_START_TO_NMI_CLKS);
}

