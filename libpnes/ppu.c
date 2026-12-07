#include "pnes.h"
#include "ppu.h"
#include "emulator.h"
#include "mapper.h"
#include "mappers/mmc2.h"

#define VISIBLE_SCANLINES		240

//
// PPU Cycles are consider:
//
// 0->POST Vis
// POST
// NMI
// PRE (highest scanline)

#define PPU						s->ppu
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

static pnes_inline bool is_rendering(const pnes_state_t *s)
{
	return 0 != (PPU.mask & (MASK_BACKGROUND | MASK_SPRITES));
}

static pnes_inline s64 clks_in_frame(const pnes_state_t *s)
{
	return (s64)(s->cpuclk - s->frame_start_clk);
}

static pnes_inline bool is_visible_scanline(s64 clock)
{
	return (clock >= 0) && (clock < PPU_START_TO_POST_CLKS);
}

static pnes_inline bool in_visible_scanline(const pnes_state_t *s)
{
	s64 frame_clks = clks_in_frame(s);
	return (frame_clks >= 0) && frame_clks < PPU_START_TO_POST_CLKS;
}

static pnes_inline bool entered_visible_scanlines(s64 clks)
{
	return clks >= 0;
}

#define mirror_addr(s, addr) pnes_ciram_index((s)->mirroring, (addr))

static u8 read_u8(const pnes_state_t *s, u16 addr)
{
	if(addr < 0x2000)
	{
		u32 index = chr_page_idx(addr);
		if(s->chr_table[index].flags & PAGE_FLAG_IO_READ)
		{
			pnes_fatal("Fix me io chr?");
		}
		return s->chr_table[index].data[chr_page_off(addr)];
	}
	else if(addr < 0x3F00)
	{
		return PPU.ciram[mirror_addr(s, addr)];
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

static void write_u8(pnes_state_t *s, u16 addr, u8 val)
{
	if(addr < 0x2000)
	{
		// CHR RAM takes the write, CHR ROM ignores it.
		const page_info_t *pg = s->chr_table + chr_page_idx(addr);
		if(pg->flags & PAGE_FLAG_VOLATILE)
		{
			pg->data[chr_page_off(addr)] = val;
		}
	}
	else if(addr < 0x3F00)
	{
		PPU.ciram[mirror_addr(s, addr)] = val;
	}
	else if(addr < 0x4000)
	{
		if(0x10 == (addr & 0x13))
		{
			addr ^= 0x10;
		}
		PPU.palette[addr & 0x1F] = val & 0x3F; // palette RAM is 6 bits wide
	}
	else
	{
		pnes_fatal("Writing where now (from PPU)?\n");
	}
}

static pnes_inline void get_t_at(const pnes_state_t *s, u64 clk, ppu_addr_t *addr, u32 *x)
{
	const t_update_t *tu = 0;

	for(u32 i = 0; i < PPU.num_t_updates; ++i)
	{
		if(clk < PPU.t_updates[i].clk)
		{
			tu = PPU.t_updates + i;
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

//
// Collision bits of one 8x8 tile: both bit planes or'ed, row r in bits 8*(7-r), i.e. the
// big endian value of each 8 byte plane. A tile never crosses a CHR page.
//
static u64 tile_coll(const u8 *tile)
{
	u64 plane0;
	u64 plane1;
	memcpy(&plane0, tile, 8);
	memcpy(&plane1, tile + 8, 8);
	return pnes_bswap64(plane0) | pnes_bswap64(plane1);
}

static u64 get_coll(const pnes_state_t *s, u16 chr_addr)
{
	u32 index = chr_page_idx(chr_addr);
	if(s->chr_table[index].flags & PAGE_FLAG_IO_READ)
	{
		pnes_fatal("Fix me io chr?");
	}
	return tile_coll(s->chr_table[index].data + chr_page_off(chr_addr));
}

//
// Nametable address of the tile col columns right of and row rows below the one t points at,
// stepping the way the PPU does: past column 31 into the nametable beside, past row 29 into
// the one below.
//
static pnes_inline u16 nt_addr_from(ppu_addr_t t, u32 col, u32 row)
{
	u32 nt = t.nt;
	u32 cx = t.cx + col;
	u32 cy = t.cy + row;

	nt ^= (cx >> 5) & 1;
	cx &= 31;
	if((t.cy < 30) && (cy >= 30))
	{
		cy -= 30;
		nt ^= 2;
	}
	return (u16)(0x2000 + (nt * 0x400) + ((cy & 31) * 32) + cx);
}

//
// MMC2 (mapper 9) sets a CHR latch whenever the PPU fetches tile $FD or $FE, and the latch
// picks the bank a pattern table shows from the next fetch on (mappers/mmc2.h). The fetches
// are not emulated one by one, so what a latch holds is worked out where it decides
// something: for the sprite 0 hit, from the tiles and sprites the PPU went through before.
//
// The background's table, when the PPU is about to fetch the tile col columns right of and
// row rows below t: a scanline fetches 34 tiles, two of them past the right edge of the
// picture, so the last $FD/$FE before this one is looked for back along this row, round to
// its other end (fetched on the scanline above), and then in the row above.
//
static u32 mmc2_bg_latch(const pnes_state_t *s, u32 table, ppu_addr_t t, u32 col, u32 row)
{
	for(u32 back = 0; back <= ((row > 0) ? 1u : 0u); ++back)
	{
		for(u32 i = 1; i <= 34; ++i)
		{
			const u32 c = back ? (34 - i) : ((col + 34 - i) % 34);
			const u8 tile = PPU.ciram[pnes_ciram_index(s->mirroring, nt_addr_from(t, c, row - back))];
			if((0xFD == tile) || (0xFE == tile))
			{
				return (u32)tile - 0xFD;
			}
		}
	}
	return mmc2_latch(s, table);
}

//
// The sprites' table, when the PPU fetches sprite patterns on scanline line: set by the last
// sprite with tile $FD/$FE fetched on a scanline above (the table at $0000 only reacts to a
// tile's first row). 8x8 sprites only.
//
static u32 mmc2_sprite_latch(const pnes_state_t *s, u32 table, u32 line)
{
	u32 latch = mmc2_latch(s, table);
	u32 best = 0;

	for(u32 i = 0; i < 64; ++i)
	{
		const u8 tile = PPU.oam[i].tile;
		if(((0xFD != tile) && (0xFE != tile)) || (PPU.oam[i].y >= 0xEF))
		{
			continue;
		}

		// 1 + the last scanline its fetch moves the latch
		const u32 when = 1 + PPU.oam[i].y + ((table || (PPU.oam[i].attr & 0x80)) ? 7u : 0u);
		if((when <= line) && (when >= best))
		{
			best = when;
			latch = (u32)tile - 0xFD;
		}
	}
	return latch;
}

static u64 get_spr_coll(const pnes_state_t *s, u8 pattern)
{
	const u32 table = (s->ppu.ctrl & 0x08) ? 1 : 0;
	if(9 == s->mapper_id)
	{
		return tile_coll(mmc2_pattern_table(s, table, mmc2_sprite_latch(s, table, PPU.oam[0].y)) + (((u32)pattern) * 16));
	}
	return get_coll(s, (u16)((table * 0x1000) + (((u16)pattern) * 16)));
}

// The background tile col columns right of and row rows below the one t points at.
static u64 get_bg_coll(const pnes_state_t *s, ppu_addr_t t, u32 col, u32 row)
{
	const u32 table = (s->ppu.ctrl & 0x10) ? 1 : 0;
	const u8 pattern = read_u8(s, nt_addr_from(t, col, row));
	if(9 == s->mapper_id)
	{
		return tile_coll(mmc2_pattern_table(s, table, mmc2_bg_latch(s, table, t, col, row)) + (((u32)pattern) * 16));
	}
	return get_coll(s, (u16)((table * 0x1000) + (((u16)pattern) * 16)));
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

// Collision bits of the 8 pixel wide strip that starts sx pixels into that tile.
static pnes_inline u64 bg_collision_strip(const pnes_state_t *s, ppu_addr_t t, u32 col, u32 row, u32 sx)
{
	u64 left = get_bg_coll(s, t, col, row);
	if(0 == sx)
	{
		return left;
	}

	u64 right = get_bg_coll(s, t, col + 1, row);

	u64 mask = left_x_coll_mask[sx];
	left &= mask;
	left <<= sx;
	left |= (right & (~mask)) >> (8-sx);

	return left;
}

// The 8x8 pixels of background that start sx, sy pixels into that tile (sx, sy < 8).
static pnes_inline u64 bg_collision_map(const pnes_state_t *s, ppu_addr_t t, u32 col, u32 row, u32 sx, u32 sy)
{
	const u64 top = bg_collision_strip(s, t, col, row, sx);
	if(0 == sy)
	{
		return top;
	}

	// Rows sy..7 of this tile row, then rows 0..sy-1 of the one below.
	const u64 bottom = bg_collision_strip(s, t, col, row + 1, sx);
	return (top << (8 * sy)) | (bottom >> (8 * (8 - sy)));
}

//
// Sprite 0 against the background at its position. Returns the collision bits (see
// tile_coll) and the clock of the sprite's top left corner as stored in OAM.
//
static pnes_inline u64 spr0_collision(const pnes_state_t *s, u64 *out_clk)
{
	ppu_addr_t t;
	u32 fx;

	const u64 clk = s->frame_start_clk + (s64)PNES_PPU_TO_MASTER(((u64)PPU.oam[0].x) + (((u64)PPU.oam[0].y) * PPU_W));
	*out_clk = clk;

	//
	// TODO XXX - This is probably wrong if sprite 0 is cut at the left edge of the screen.
	//
	get_t_at(s, clk, &t, &fx);

	// Where the sprite's top left pixel is, in pixels from the tile t points at.
	const u32 x = fx + PPU.oam[0].x;
	const u32 y = t.y + PPU.oam[0].y;

	u64 bg_coll = bg_collision_map(s, t, x >> 3, y >> 3, x & 0x07, y & 0x07); // TODO XXX y+1?
	u64 spr_coll = get_spr_coll(s, PPU.oam[0].tile);

	// Nothing hits past the right edge of the picture, nor in its last column (x 255).
	if(PPU.oam[0].x > 247)
	{
		spr_coll &= ~left_x_coll_mask[255 - PPU.oam[0].x];
	}

	return bg_coll & spr_coll;
}

//
// When the sprite 0 hit flag gets set this frame. The flag is raised at the first pixel
// where sprite 0 and the background are both opaque: the sprite is drawn one line below
// its OAM y, and the first overlap can be several rows into the tile. Games time their
// frame from this (SMB starts its game logic at the hit), so being a few lines early is
// enough to miss a real lag frame. Without an overlap: the sprite's OAM position.
//
static pnes_inline u64 spr0_hit_clk(const pnes_state_t *s, bool *out_hit)
{
	u64 clk;
	const u64 coll = spr0_collision(s, &clk);

	*out_hit = (0 != coll);

	for(u32 row = 0; row < 8; ++row)
	{
		const u8 bits = (u8)(coll >> (8 * (7 - row)));
		if(bits)
		{
			u32 col = 0;
			while(0 == (bits & (0x80 >> col)))
			{
				++col;
			}
			return clk + PNES_PPU_TO_MASTER((u64)col + ((u64)(row + 1) * PPU_W));
		}
	}
	return clk;
}

//
// Fast-forward the CPU past a poll loop: the NMI gets as much closer.
//
static pnes_inline void ffwd_cpuclk(pnes_state_t *s, u64 clk)
{
	s->intclk -= (s32)((s64)clk - (s64)s->cpuclk);
	s->cpuclk = clk;
}

static pnes_inline void update_2002(pnes_state_t *s, s64 clks)
{
	if(0 == (PPU.flags & FLAG_PRE_SKIP))
	{
		// A poll loop (same read twice) waiting for the pre-render line: skip the wait.
		if((PPU.flags & FLAG_IS_WAIT_PRE) && (s->pc == PPU.wait_pre_pc))
		{
			ffwd_cpuclk(s, s->frame_start_clk);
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
				PPU.wait_pre_pc = s->pc;
			}
			
			if(!entered_visible_scanlines(clks))
			{
				return;
			}
		}
	}

	pnes_trap_assert(0 == (PPU.flags & FLAG_RESET_AT_PRE), "Wat? PRE not seen yet?");

	if(!is_rendering(s))
	{
		return;
	}

	if(0 == (FLAG_SPRITE_OF_EVAL & PPU.flags))
	{
		/*
		printf("NOF: %04x\n", s->pc);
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
		bool hit;
		const u64 eval_spr0 = spr0_hit_clk(s, &hit);

		if(FLAG_IS_WAIT_HIT & PPU.flags)
		{
			if(s->pc == PPU.wait_hit_pc)
			{
				if(s->cpuclk < eval_spr0)
				{
					ffwd_cpuclk(s, eval_spr0);
				}
			}
			PPU.flags &= ~FLAG_IS_WAIT_HIT;
		}

		if(s->cpuclk >= eval_spr0)
		{
			if(hit)
			{
				PPU.status |= STATUS_SPRHIT;
			}

			PPU.flags |= FLAG_SPRITE_HIT_EVAL;
		}
		else
		{
			PPU.wait_hit_pc = s->pc;
			PPU.flags |= FLAG_IS_WAIT_HIT;
		}
	}
}

//
// Any other register access means the $2002 reads are not a poll loop.
//
static pnes_inline void end_wait(pnes_state_t *s)
{
	PPU.flags &= ~(FLAG_IS_WAIT_PRE | FLAG_IS_WAIT_HIT);
}

//
// Per register handlers. ppu_read_u8 / ppu_write_u8 dispatch to them, the JIT calls them
// directly when the register is known at translation time (ppu_read_regs / ppu_write_regs).
// Each one serves a single register and takes no address (fixed), except the open bus read.
//
static u8 ppu_read_open(pnes_state_t *s, u16 addr) // $2000/1/3/5/6: open bus
{
	end_wait(s);
	(void)addr;
	PNES_STAT(pnes_stats->io_read[addr]++);
	return PPU.last;
}

static u8 ppu_read_2002(pnes_state_t *s)
{
	PNES_STAT(pnes_stats->io_read[0x2002]++);
	pnes_sync_clocks(s);
	update_2002(s, clks_in_frame(s));
	u8 ret = (PPU.last & 0x1F) | (PPU.status & 0xE0);
	PPU.status &= 0x7F;
	PPU.latch = 0;
	return ret;
}

static u8 ppu_read_2004(pnes_state_t *s)
{
	end_wait(s);
	PNES_STAT(pnes_stats->io_read[0x2004]++);
	return *(((uint8_t *)PPU.oam) + PPU.oam_addr);
}

static u8 ppu_read_2007(pnes_state_t *s)
{
	u8 ret;
	end_wait(s);
	PNES_STAT(pnes_stats->io_read[0x2007]++);
	if(PPU.v.addr >= 0x3F00)
	{
		ret = read_u8(s, PPU.v.addr);
		PPU.readbuf = ret;
	}
	else
	{
		ret = PPU.readbuf;
		PPU.readbuf = read_u8(s, PPU.v.addr);
	}
	PPU.v.addr += (PPU.ctrl & CTRL_INCR) ? 32 : 1;
	return ret;
}

#define FIXED(fn)	{ (io_fn_t)(fn), io_arg_fixed }
#define OPEN(fn)	{ (io_fn_t)(fn), io_arg_open }

const io_handler_t ppu_read_regs[8] =
{
	OPEN(ppu_read_open),	OPEN(ppu_read_open),	FIXED(ppu_read_2002),	OPEN(ppu_read_open),
	FIXED(ppu_read_2004),	OPEN(ppu_read_open),	OPEN(ppu_read_open),	FIXED(ppu_read_2007)
};

u8 ppu_read_u8(pnes_state_t *s, u16 addr)
{
	switch(addr & 0x07)
	{
		case 2:		return ppu_read_2002(s);
		case 4:		return ppu_read_2004(s);
		case 7:		return ppu_read_2007(s);
		default:	return ppu_read_open(s, addr);
	}
}

static pnes_inline void push_t_update(pnes_state_t *s)
{
	pnes_sync_clocks(s);
	if(!in_visible_scanline(s))
	{
		return;	
	}

	// The list is only there for the renderer. A game (or a glitched one) that writes more
	// often than it holds must not take the emulator down: the last entry is reused, so the
	// newest write still wins from there on.
	if(PPU.num_t_updates >= pnes_countof(PPU.t_updates))
	{
		--PPU.num_t_updates;
	}

	t_update_t *tu = (PPU.t_updates + PPU.num_t_updates++);

	tu->clk = s->cpuclk;
	tu->t.reg = PPU.t.reg;
	tu->x = PPU.x;
}

static void ppu_write_2000(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2000]++);
	PPU.ctrl = val;
	PPU.t.nt = val & 3;
	// TODO : Immediately raise NMI if (PPU.ctrl & PPU.status & NMI_BIT)
}

static void ppu_write_2001(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2001]++);
	PPU.mask = val;
}

static void ppu_write_2002(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2002]++);
}

static void ppu_write_2003(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2003]++);
	PPU.oam_addr = val;
}

static void ppu_write_2004(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2004]++);
	*(((uint8_t *)PPU.oam) + PPU.oam_addr++) = val;
}

static void ppu_write_2005(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2005]++);
	push_t_update(s);
	//
	// t is updated as a whole. cx: bits 0-4, cy: bits 5-9, y: bits 12-14.
	//
	u16 t = PPU.t.reg;
	if(!PPU.latch)
	{
		PPU.x = val & 7;
		t = (u16)((t & ~0x001F) | (val >> 3));
	}
	else
	{
		t = (u16)((t & ~0x73E0) | ((val & 7) << 12) | ((val >> 3) << 5));
	}
	PPU.t.reg = t;
	PPU.latch ^= 1;
}

static void ppu_write_2006(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2006]++);
	//
	// TODO This commits V=T, but its a bit too frequent. Ignore for now.
	//
	// t is updated as a whole. hi: bits 8-14, lo: bits 0-7.
	u16 t = PPU.t.reg;
	if(!PPU.latch)
	{
		t = (u16)((t & 0x80FF) | ((val & 0x3F) << 8));
	}
	else
	{
		t = (u16)((t & 0xFF00) | val);
		PPU.v.reg = t;
	}
	PPU.t.reg = t;
	PPU.latch ^= 1;
}

static void ppu_write_2007(pnes_state_t *s, u8 val)
{
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2007]++);
	write_u8(s, PPU.v.addr, val);
	PPU.v.addr += (PPU.ctrl & CTRL_INCR) ? 32 : 1;
}

const io_handler_t ppu_write_regs[8] =
{
	FIXED(ppu_write_2000),	FIXED(ppu_write_2001),	FIXED(ppu_write_2002),	FIXED(ppu_write_2003),
	FIXED(ppu_write_2004),	FIXED(ppu_write_2005),	FIXED(ppu_write_2006),	FIXED(ppu_write_2007)
};

#undef FIXED
#undef OPEN

void ppu_write_u8(pnes_state_t *s, u16 addr, u8 val)
{
	switch(addr & 0x07)
	{
		case 0x00: ppu_write_2000(s, val); break;
		case 0x01: ppu_write_2001(s, val); break;
		case 0x02: ppu_write_2002(s, val); break;
		case 0x03: ppu_write_2003(s, val); break;
		case 0x04: ppu_write_2004(s, val); break;
		case 0x05: ppu_write_2005(s, val); break;
		case 0x06: ppu_write_2006(s, val); break;
		case 0x07: ppu_write_2007(s, val); break;
	}
}

void ppu_raise_nmi(void)
{
	pnes_state_t *s = pnes;
	// pnes_trap_assert(clks_in_frame() >= PPU_START_TO_NMI_CLKS, "NMI too early?");

	// A frame in which the game never read the controller is a lag frame (FCEUX's
	// definition). On such a frame a replay still advances, so its input is dropped.
	if(!s->pad_polled)
	{
		s->lag_frames++;
	}
	s->pad_polled = 0;

	// Dead frames after power/reset end silently; the boundary that ends the last one is
	// the first real vblank (see ppu_reset).
	bool live = true;
	if(PPU.dead_frames)
	{
		live = (0 == --PPU.dead_frames);
	}

	if(live)
	{
		PPU.status |= NMI_BIT;

		if(PPU.ctrl & NMI_BIT)
		{
			emu_raise_nmi();
		}
	}

	if(s->end_of_frame_callback)
	{
		s->end_of_frame_callback(s, s->end_of_frame_context);
	}

	PPU.flags = FLAG_RESET_AT_PRE;
	s->frame_start_clk += PPU_FRAME_CLKS;
	s->intclk = (u32)((s->frame_start_clk + PPU_START_TO_NMI_CLKS) - s->cpuclk);
	// v is reloaded from t at the pre-render line only while rendering. With it off, v is
	// the game's $2007 address and must stay (CHR RAM uploads span several frames).
	if(is_rendering(s))
	{
		PPU.v.reg = PPU.t.reg;
	}
	PPU.num_t_updates = 0;
}

void ppu_ffwd_nmi(void)
{
	pnes_state_t *s = pnes;
	s64 clks = clks_in_frame(s);

	pnes_trap_assert(clks < PPU_START_TO_NMI_CLKS, "wat? ahead of NMI @ forward?");

	u64 advance = (u64)(((s64)PPU_START_TO_NMI_CLKS) - clks);
	s->cpuclk += advance;

	ppu_raise_nmi();
}

//
// Power-on / reset timing. FCEUX (which FM2 movies are recorded against) runs two "dead"
// frames after power-on and after a reset: 262 scanlines each, with no vblank flag and no
// NMI. The first vblank is the start of the frame after them. We do the same: the frame
// boundaries still happen every 262 lines (callbacks, replay input), but the first
// PPU_DEAD_FRAMES boundaries raise neither the flag nor the NMI. Games that spin on $2002
// at boot (SMB) then leave their wait loops on the same movie frame as FCEUX.
//
#define PPU_DEAD_FRAMES			2

void ppu_reset(void)
{
	pnes_state_t *s = pnes;

	PPU.ctrl = 0;
	PPU.mask = 0;
	PPU.status = 0;
	PPU.latch = 0;
	PPU.flags = 0;
	PPU.num_t_updates = 0;
	PPU.dead_frames = PPU_DEAD_FRAMES;

	// The first boundary (the "NMI point") is exactly one frame from now.
	s->frame_start_clk = s->cpuclk + (PPU_FRAME_CLKS - PPU_START_TO_NMI_CLKS);
	s->intclk = (u32)((s->frame_start_clk + PPU_START_TO_NMI_CLKS) - s->cpuclk);
}

void ppu_power(void)
{
	ppu_reset();
}

