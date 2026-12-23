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
#define PPU_START_TO_POST_CLKS	(PPU_SCANLINE_CLKS * 240)
#define PPU_START_TO_NMI_CLKS	(PPU_SCANLINE_CLKS * 241)
#define PPU_VBL_LEAD_CLKS		PNES_PPU_TO_MASTER(12)
// Taken off intclk while a late NMI is due: whatever runs the CPU stops as at the end of a frame.
#define LATE_NMI_BIAS			0x40000000

//
// Internal Flags
//
#define FLAG_RESET_AT_PRE		0x01
#define FLAG_SPRITE_OF_EVAL		0x04
#define FLAG_SPRITE_HIT_EVAL	0x08
#define FLAG_IS_WAIT_PRE		0x10
#define FLAG_PRE_SKIP			0x20
#define FLAG_IS_WAIT_HIT		0x40
#define FLAG_VBL_READ			0x80	// the vblank flag of the coming NMI was read, and so cleared, before it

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

static pnes_inline u8 read_u8(const pnes_state_t *s, u16 addr)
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

static pnes_inline void write_u8(pnes_state_t *s, u16 addr, u8 val)
{
	if(addr < 0x2000)
	{
		const page_info_t *pg = s->chr_table + chr_page_idx(addr);
		if(pg->flags & PAGE_FLAG_VOLATILE)
		{
			pg->data[chr_page_off(addr)] = val;
			s->spr0_chr_gen++;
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
		PPU.palette[addr & 0x1F] = val & 0x3F;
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

// Collision bits of an 8x8 tile: both planes or'ed, row r in bits 8*(7-r).
static pnes_inline u64 tile_coll(const u8 *tile)
{
	u64 plane0;
	u64 plane1;
	memcpy(&plane0, tile, 8);
	memcpy(&plane1, tile + 8, 8);
	return pnes_bswap64(plane0 | plane1);
}

static pnes_inline u64 get_coll(const pnes_state_t *s, u16 chr_addr)
{
	u32 index = chr_page_idx(chr_addr);
	if(pnes_unlikely(s->chr_table[index].flags & PAGE_FLAG_IO_READ))
	{
		pnes_fatal("Fix me io chr?");
	}
	return tile_coll(s->chr_table[index].data + chr_page_off(chr_addr));
}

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

// MMC2: a latch is worked out from the tiles and sprites fetched before (mappers/mmc2.h).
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

// The table at $0000 only reacts to a tile's first row. 8x8 sprites only.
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

		const u32 when = 1 + PPU.oam[i].y + ((table || (PPU.oam[i].attr & 0x80)) ? 7u : 0u);
		if((when <= line) && (when >= best))
		{
			best = when;
			latch = (u32)tile - 0xFD;
		}
	}
	return latch;
}

// Sprite 0 as it is drawn, flipped as its attributes say: its top 8 rows, or with half = 1 the lower tile of an 8x16 sprite.
static pnes_inline u64 get_spr_coll(const pnes_state_t *s, u8 pattern, u32 half)
{
	const u8 attr = PPU.oam[0].attr;
	u32 table = (s->ppu.ctrl & 0x08) ? 1 : 0;
	u64 coll;

	if(pnes_unlikely(s->ppu.ctrl & 0x20))
	{
		// 8x16: the tile number picks the table, and a vertical flip puts the lower tile on top.
		table = pattern & 1;
		pattern = (u8)((pattern & 0xFE) | (((attr & 0x80) ? 1 : 0) ^ half));
	}

	if(pnes_unlikely(9 == s->mapper_id))
	{
		coll = tile_coll(mmc2_pattern_table(s, table, mmc2_sprite_latch(s, table, PPU.oam[0].y)) + (((u32)pattern) * 16));
	}
	else
	{
		coll = get_coll(s, (u16)((table * 0x1000) + (((u16)pattern) * 16)));
	}

	if(pnes_unlikely(attr & 0x80))
	{
		coll = pnes_bswap64(coll);
	}
	if(pnes_unlikely(attr & 0x40))
	{
		coll = ((coll & 0xF0F0F0F0F0F0F0F0ULL) >> 4) | ((coll & 0x0F0F0F0F0F0F0F0FULL) << 4);
		coll = ((coll & 0xCCCCCCCCCCCCCCCCULL) >> 2) | ((coll & 0x3333333333333333ULL) << 2);
		coll = ((coll & 0xAAAAAAAAAAAAAAAAULL) >> 1) | ((coll & 0x5555555555555555ULL) << 1);
	}
	return coll;
}

static pnes_inline u64 get_bg_coll(const pnes_state_t *s, ppu_addr_t t, u32 col, u32 row)
{
	const u32 table = (s->ppu.ctrl & 0x10) ? 1 : 0;
	const u8 pattern = PPU.ciram[mirror_addr(s, nt_addr_from(t, col, row))];
	if(pnes_unlikely(9 == s->mapper_id))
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

static pnes_inline u64 bg_collision_map(const pnes_state_t *s, ppu_addr_t t, u32 col, u32 row, u32 sx, u32 sy)
{
	const u64 top = bg_collision_strip(s, t, col, row, sx);
	if(0 == sy)
	{
		return top;
	}

	const u64 bottom = bg_collision_strip(s, t, col, row + 1, sx);
	return (top << (8 * sy)) | (bottom >> (8 * (8 - sy)));
}

static pnes_no_inline u64 spr0_collision(const pnes_state_t *s, u32 half, u64 *out_clk)
{
	ppu_addr_t t;
	u32 fx;

	const u32 top = ((u32)PPU.oam[0].y) + (8 * half);
	const u64 clk = s->frame_start_clk + (s64)PNES_PPU_TO_MASTER(((u64)PPU.oam[0].x) + (((u64)top) * PPU_W));
	*out_clk = clk;

	// No hit without both layers, nor from a sprite below the picture.
	if(((MASK_BACKGROUND | MASK_SPRITES) != (PPU.mask & (MASK_BACKGROUND | MASK_SPRITES))) || (top >= 239))
	{
		return 0;
	}

	//
	// TODO XXX - This is probably wrong if sprite 0 is cut at the left edge of the screen.
	//
	get_t_at(s, clk, &t, &fx);

	const u32 x = fx + PPU.oam[0].x;
	const u32 y = t.y + top;

	u64 bg_coll = bg_collision_map(s, t, x >> 3, y >> 3, x & 0x07, y & 0x07); // TODO XXX y+1?
	u64 spr_coll = get_spr_coll(s, PPU.oam[0].tile, half);

	// Nothing hits past the right edge, nor at x 255.
	if(PPU.oam[0].x > 247)
	{
		spr_coll &= ~left_x_coll_mask[255 - PPU.oam[0].x];
	}

	// Nor in the left 8 pixels while either layer is hidden there.
	if((0x06 != (PPU.mask & 0x06)) && (PPU.oam[0].x < 8))
	{
		spr_coll &= left_x_coll_mask[8 - PPU.oam[0].x];
	}

	return bg_coll & spr_coll;
}

#define SPR0_HIT_BIT (1ULL << 63)

static pnes_no_inline u64 spr0_hit_clk_slow(pnes_state_t *s)
{
	if(pnes_likely((0 == (PPU.ctrl & 0x20)) && (9 != s->mapper_id)))
	{
		const u32 top = (u32)PPU.oam[0].y;
		if(pnes_likely(((MASK_BACKGROUND | MASK_SPRITES) == (PPU.mask & (MASK_BACKGROUND | MASK_SPRITES))) && (top < 239)))
		{
			ppu_addr_t t;
			u32 fx;
			const u32 base_off = (u32)PNES_PPU_TO_MASTER(((u64)PPU.oam[0].x) + (((u64)top) * PPU_W));
			const u64 clk = s->frame_start_clk + base_off;
			get_t_at(s, clk, &t, &fx);

			u32 oam0;
			memcpy(&oam0, &PPU.oam[0], 4);
			const u32 key = ((u32)(PPU.ctrl & 0x38))
				| (((u32)(PPU.mask & 0x1E)) << 5)
				| (((u32)(s->mirroring & 3)) << 10)
				| (((u32)(fx & 7)) << 12)
				| (((u32)t.reg) << 16);

			if(pnes_likely(s->spr0_cache_valid && (s->spr0_cache_gen == s->spr0_chr_gen)
			&& (s->spr0_cache_oam == oam0) && (s->spr0_cache_key == key)))
			{
				const u32 bg = ((u32)PPU.ciram[s->spr0_cache_nt[0]])
					| (((u32)PPU.ciram[s->spr0_cache_nt[1]]) << 8)
					| (((u32)PPU.ciram[s->spr0_cache_nt[2]]) << 16)
					| (((u32)PPU.ciram[s->spr0_cache_nt[3]]) << 24);
				if(pnes_likely(bg == s->spr0_cache_bg))
				{
					return (s->frame_start_clk + s->spr0_cache_off) | (s->spr0_cache_hit ? SPR0_HIT_BIT : 0ULL);
				}
			}

			const u32 x = fx + PPU.oam[0].x;
			const u32 y = t.y + top;
			const u32 col = x >> 3;
			const u32 row = y >> 3;
			const u32 sx = x & 7;
			const u32 sy = y & 7;
			const u16 nt0 = pnes_ciram_index(s->mirroring, nt_addr_from(t, col, row));
			const u16 nt1 = sx ? pnes_ciram_index(s->mirroring, nt_addr_from(t, col + 1, row)) : nt0;
			const u16 nt2 = sy ? pnes_ciram_index(s->mirroring, nt_addr_from(t, col, row + 1)) : nt0;
			const u16 nt3 = (sx && sy) ? pnes_ciram_index(s->mirroring, nt_addr_from(t, col + 1, row + 1)) : (sy ? nt2 : nt1);

			u64 bg_coll = bg_collision_map(s, t, col, row, sx, sy);
			u64 spr_coll = get_spr_coll(s, PPU.oam[0].tile, 0);
			if(PPU.oam[0].x > 247)
			{
				spr_coll &= ~left_x_coll_mask[255 - PPU.oam[0].x];
			}
			if((0x06 != (PPU.mask & 0x06)) && (PPU.oam[0].x < 8))
			{
				spr_coll &= left_x_coll_mask[8 - PPU.oam[0].x];
			}
			const u64 coll = bg_coll & spr_coll;
			u32 hit_off = base_off;
			if(coll)
			{
#if defined(PNES_LNX)
				const u32 bit = (u32)__builtin_clzll(coll);
				hit_off = base_off + (u32)PNES_PPU_TO_MASTER((u64)(bit & 7u) + ((u64)((bit >> 3) + 1u) * PPU_W));
#else
				for(u32 r = 0; r < 8; ++r)
				{
					const u8 bits = (u8)(coll >> (8 * (7 - r)));
					if(bits)
					{
						u32 c = 0;
						while(0 == (bits & (0x80 >> c))) { ++c; }
						hit_off = base_off + (u32)PNES_PPU_TO_MASTER((u64)c + ((u64)(r + 1) * PPU_W));
						break;
					}
				}
#endif
			}
			s->spr0_cache_nt[0] = nt0;
			s->spr0_cache_nt[1] = nt1;
			s->spr0_cache_nt[2] = nt2;
			s->spr0_cache_nt[3] = nt3;
			s->spr0_cache_bg = ((u32)PPU.ciram[nt0])
				| (((u32)PPU.ciram[nt1]) << 8)
				| (((u32)PPU.ciram[nt2]) << 16)
				| (((u32)PPU.ciram[nt3]) << 24);
			s->spr0_cache_oam = oam0;
			s->spr0_cache_key = key;
			s->spr0_cache_gen = s->spr0_chr_gen;
			s->spr0_cache_off = hit_off;
			s->spr0_cache_hit = (0 != coll) ? 1 : 0;
			s->spr0_cache_valid = 1;

			return (s->frame_start_clk + hit_off) | (coll ? SPR0_HIT_BIT : 0ULL);
		}
	}

	u64 clk;
	u64 coll = spr0_collision(s, 0, &clk);

	if((0 == coll) && (PPU.ctrl & 0x20))
	{
		u64 low_clk;
		if(0 != (coll = spr0_collision(s, 1, &low_clk)))
		{
			clk = low_clk;
		}
	}

	if(coll)
	{
#if defined(PNES_LNX)
		const u32 bit = (u32)__builtin_clzll(coll);
		return (clk + PNES_PPU_TO_MASTER((u64)(bit & 7u) + ((u64)((bit >> 3) + 1u) * PPU_W))) | SPR0_HIT_BIT;
#else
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
				return (clk + PNES_PPU_TO_MASTER((u64)col + ((u64)(row + 1) * PPU_W))) | SPR0_HIT_BIT;
			}
		}
#endif
	}
	return clk;
}

// The hit is at the first pixel where sprite 0 and background are both opaque; the sprite is drawn one line below its OAM y.
static pnes_inline u64 spr0_hit_clk(pnes_state_t *s)
{
	if(pnes_likely((0 == (PPU.ctrl & 0x20)) && (9 != s->mapper_id) && (0 == PPU.num_t_updates)
	&& s->spr0_cache_valid && (s->spr0_cache_gen == s->spr0_chr_gen)
	&& ((MASK_BACKGROUND | MASK_SPRITES) == (PPU.mask & (MASK_BACKGROUND | MASK_SPRITES)))
	&& (PPU.oam[0].y < 239)))
	{
		u32 oam0;
		memcpy(&oam0, &PPU.oam[0], 4);
		const u32 key = ((u32)(PPU.ctrl & 0x38))
			| (((u32)(PPU.mask & 0x1E)) << 5)
			| (((u32)(s->mirroring & 3)) << 10)
			| (((u32)(PPU.x & 7)) << 12)
			| (((u32)PPU.t.reg) << 16);

		if(pnes_likely((s->spr0_cache_oam == oam0) && (s->spr0_cache_key == key)))
		{
			const u32 bg = ((u32)PPU.ciram[s->spr0_cache_nt[0]])
				| (((u32)PPU.ciram[s->spr0_cache_nt[1]]) << 8)
				| (((u32)PPU.ciram[s->spr0_cache_nt[2]]) << 16)
				| (((u32)PPU.ciram[s->spr0_cache_nt[3]]) << 24);
			if(pnes_likely(bg == s->spr0_cache_bg))
			{
				return (s->frame_start_clk + s->spr0_cache_off) | (s->spr0_cache_hit ? SPR0_HIT_BIT : 0ULL);
			}
		}
	}
	return spr0_hit_clk_slow(s);
}

// Fast-forward the CPU past a poll loop: the NMI gets as much closer.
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
			if(s->cpuclk < s->frame_start_clk)
			{
				ffwd_cpuclk(s, s->frame_start_clk);
			}
			PPU.status &= ~(STATUS_SPROVF | STATUS_SPRHIT | NMI_BIT); // vblank is over too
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
					PPU.status &= ~(STATUS_SPROVF | STATUS_SPRHIT | NMI_BIT); // vblank is over too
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
		// No hit before sprite 0's first pixel: only a poll loop needs the hit clock that early.
		const u64 first = s->frame_start_clk + (s64)PNES_PPU_TO_MASTER(((u64)PPU.oam[0].x) + (((u64)PPU.oam[0].y) * PPU_W));
		if((s->cpuclk < first) && !((FLAG_IS_WAIT_HIT & PPU.flags) && (s->pc == PPU.wait_hit_pc)))
		{
			PPU.wait_hit_pc = s->pc;
			PPU.flags |= FLAG_IS_WAIT_HIT;
			return;
		}

		const u64 spr0_res = spr0_hit_clk(s);
		const bool hit = (0 != (spr0_res & SPR0_HIT_BIT));
		const u64 eval_spr0 = spr0_res & ~SPR0_HIT_BIT;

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

// Any other register access means the $2002 reads are not a poll loop.
static pnes_inline void end_wait(pnes_state_t *s)
{
	PPU.flags &= ~(FLAG_IS_WAIT_PRE | FLAG_IS_WAIT_HIT);
}

static u8 ppu_read_open(pnes_state_t *s, u16 addr)
{
	end_wait(s);
	(void)addr;
	PNES_STAT(pnes_stats->io_read[addr]++);
	return PPU.last;
}

static u8 ppu_read_2002(pnes_state_t *s)
{
	PNES_STAT(pnes_stats->io_read[0x2002]++);
	if(pnes_unlikely((FLAG_PRE_SKIP | FLAG_SPRITE_HIT_EVAL) != (PPU.flags & (FLAG_PRE_SKIP | FLAG_SPRITE_HIT_EVAL))))
	{
		pnes_sync_clocks(s);
		update_2002(s, clks_in_frame(s));
	}
	u8 ret = (PPU.last & 0x1F) | (PPU.status & 0xE0);

	// As FCEUX: the flag is there 12 dots before the NMI, for an instruction that starts that late.
	if(pnes_unlikely((s->intclk <= (s32)PPU_VBL_LEAD_CLKS) && (PPU.dead_frames <= 1) && (0 == (PPU.flags & FLAG_VBL_READ)) && !PPU.late_nmi))
	{
		ret |= NMI_BIT;
		PPU.flags |= FLAG_VBL_READ;
	}
	PPU.status &= 0x7F;
	PPU.latch = 0;
	PPU.last = ret; // what is read stays on the PPU's bus, like what is written
	return ret;
}

static u8 ppu_read_2004(pnes_state_t *s)
{
	end_wait(s);
	PNES_STAT(pnes_stats->io_read[0x2004]++);
	// FCEUX's old PPU, which FM2 movies are recorded on, gives what is on the PPU's bus and not the sprite memory.
	if(s->fceux_quirks)
	{
		return PPU.last;
	}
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
		PPU.last = ret; // stays on the PPU's bus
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
	const u64 clk = s->jit_active
		? (s->jit_base_cpuclk + ((s64)s->jit_base_intclk - (s64)s->intclk))
		: s->cpuclk;
	const s64 frame_clks = (s64)(clk - s->frame_start_clk);
	if((frame_clks < 0) || (frame_clks >= PPU_START_TO_POST_CLKS))
	{
		return;
	}

	// Full: the last entry is reused, the newest write wins.
	if(PPU.num_t_updates >= pnes_countof(PPU.t_updates))
	{
		--PPU.num_t_updates;
	}

	t_update_t *tu = (PPU.t_updates + PPU.num_t_updates++);

	tu->clk = clk;
	tu->t.reg = PPU.t.reg;
	tu->x = PPU.x;
}

// NMI switched on while the vblank flag is up: the NMI comes now, one instruction later.
static void request_late_nmi(pnes_state_t *s)
{
	pnes_sync_clocks(s);
	// The flag is gone from the pre-render line on, also before a $2002 read has noticed.
	if((PPU.flags & FLAG_RESET_AT_PRE) && (clks_in_frame(s) >= -PPU_SCANLINE_CLKS))
	{
		return;
	}
	if(!PPU.late_nmi)
	{
		PPU.late_nmi = 1;
		s->intclk -= LATE_NMI_BIAS;
		if(s->jit_active)
		{
			s->jit_base_intclk -= LATE_NMI_BIAS;
		}
	}
}

static void ppu_write_2000(pnes_state_t *s, u8 val)
{
	const u8 rise = (u8)(val & ~PPU.ctrl & PPU.status & NMI_BIT);
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2000]++);
	PPU.ctrl = val;
	PPU.t.nt = val & 3;
	if(pnes_unlikely(rise))
	{
		request_late_nmi(s);
	}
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
	// t is updated as a whole. cx: bits 0-4, cy: bits 5-9, y: bits 12-14.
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
	const u16 v = PPU.v.reg;
	const u16 addr = v & 0x3FFF;
	PPU.last = val;
	end_wait(s);
	PNES_STAT(pnes_stats->io_write[0x2007]++);
	write_u8(s, addr, val);
	PPU.v.reg = (u16)((v & 0xC000) | ((addr + ((PPU.ctrl & CTRL_INCR) ? 32 : 1)) & 0x3FFF));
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

	// No controller read this frame: a lag frame (FCEUX's definition).
	if(!s->pad_polled)
	{
		s->lag_frames++;
	}
	s->pad_polled = 0;

	bool live = true;
	if(PPU.dead_frames)
	{
		live = (0 == --PPU.dead_frames);
	}

	if(live)
	{
		if(0 == (PPU.flags & FLAG_VBL_READ))
		{
			PPU.status |= NMI_BIT;
		}

		if((PPU.ctrl & NMI_BIT) && !s->jammed)
		{
			emu_raise_nmi();
		}
	}

	if(s->end_of_frame_callback)
	{
		s->end_of_frame_callback(s, s->end_of_frame_context);
	}

	PPU.flags = FLAG_RESET_AT_PRE;
	PPU.late_nmi = 0;

	// As FCEUX: every other frame is one dot shorter, whether anything is drawn or not.
	s->frame_start_clk += PPU_FRAME_CLKS - (PPU.short_frame ? PNES_PPU_TO_MASTER(1) : 0);
	if(live)
	{
		PPU.short_frame ^= 1;
	}
	s->intclk = (u32)((s->frame_start_clk + PPU_START_TO_NMI_CLKS) - s->cpuclk);
	// With rendering off, v is the game's $2007 address and must stay.
	if(is_rendering(s))
	{
		PPU.v.reg = PPU.t.reg;
	}
	PPU.num_t_updates = 0;
}

// Whoever runs the CPU asks this when intclk runs out, before ending the frame. True: an NMI was taken instead.
bool ppu_late_nmi(void)
{
	pnes_state_t *s = pnes;
	if(pnes_likely(!PPU.late_nmi))
	{
		return false;
	}
	PPU.late_nmi = 0;
	s->intclk += LATE_NMI_BIAS;
	// As FCEUX: the instruction after the write still runs.
	emu_step();
	if(!s->jammed)
	{
		emu_raise_nmi();
	}
	emu_sync_from_status();
	return true;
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

// FCEUX runs two frames without vblank flag or NMI after power-on and reset. Its movies need the same.
#define PPU_DEAD_FRAMES			2

// FCEUX's frames start with line 240. The vblank flag comes a line later and the NMI 12 dots after that,
// which is where a frame ends here: the same NMI, on the same CPU cycle.
#define PPU_FRAME_TO_NMI_CLKS	PNES_PPU_TO_MASTER(PPU_W + 12)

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
	PPU.short_frame = 0;

	s->frame_start_clk = s->cpuclk + (PPU_FRAME_CLKS - PPU_START_TO_NMI_CLKS) + PPU_FRAME_TO_NMI_CLKS;
	s->intclk = (u32)((s->frame_start_clk + PPU_START_TO_NMI_CLKS) - s->cpuclk);
}

void ppu_power(void)
{
	ppu_reset();
}

