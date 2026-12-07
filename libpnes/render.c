#include "pnes.h"
#include "mapper.h"
#include "mappers/mmc2.h"

//
// Software renderer: draws the frame that just finished into a 256x240 buffer of
// 0xAABBGGRR pixels (R,G,B,A in memory). Call it from the end-of-frame callback: the
// per-frame scroll timeline it reads is cleared right after that callback returns.
// Reentrant; all state comes from inst.
//
#define rgb_u32(r, g, b) \
    (0xFF000000 | (((b) & 0xFF) << 16) | (((g) & 0xFF) << 8) | ((r) & 0xFF))

static const u32 nes_colors[] = 
{
    rgb_u32(0x7C, 0x7C, 0x7C), rgb_u32(0x00, 0x00, 0xFC), rgb_u32(0x00, 0x00, 0xBC), rgb_u32(0x44, 0x28, 0xBC), rgb_u32(0x94, 0x00, 0x84), rgb_u32(0xA8, 0x00, 0x20), rgb_u32(0xA8, 0x10, 0x00), rgb_u32(0x88, 0x14, 0x00),
    rgb_u32(0x50, 0x30, 0x00), rgb_u32(0x00, 0x78, 0x00), rgb_u32(0x00, 0x68, 0x00), rgb_u32(0x00, 0x58, 0x00), rgb_u32(0x00, 0x40, 0x58), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00),
    rgb_u32(0xBC, 0xBC, 0xBC), rgb_u32(0x00, 0x78, 0xF8), rgb_u32(0x00, 0x58, 0xF8), rgb_u32(0x68, 0x44, 0xFC), rgb_u32(0xD8, 0x00, 0xCC), rgb_u32(0xE4, 0x00, 0x58), rgb_u32(0xF8, 0x38, 0x00), rgb_u32(0xE4, 0x5C, 0x10),
    rgb_u32(0xAC, 0x7C, 0x00), rgb_u32(0x00, 0xB8, 0x00), rgb_u32(0x00, 0xA8, 0x00), rgb_u32(0x00, 0xA8, 0x44), rgb_u32(0x00, 0x88, 0x88), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00),
    rgb_u32(0xF8, 0xF8, 0xF8), rgb_u32(0x3C, 0xBC, 0xFC), rgb_u32(0x68, 0x88, 0xFC), rgb_u32(0x98, 0x78, 0xF8), rgb_u32(0xF8, 0x78, 0xF8), rgb_u32(0xF8, 0x58, 0x98), rgb_u32(0xF8, 0x78, 0x58), rgb_u32(0xFC, 0xA0, 0x44),
    rgb_u32(0xF8, 0xB8, 0x00), rgb_u32(0xB8, 0xF8, 0x18), rgb_u32(0x58, 0xD8, 0x54), rgb_u32(0x58, 0xF8, 0x98), rgb_u32(0x00, 0xE8, 0xD8), rgb_u32(0x78, 0x78, 0x78), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00),
    rgb_u32(0xFC, 0xFC, 0xFC), rgb_u32(0xA4, 0xE4, 0xFC), rgb_u32(0xB8, 0xB8, 0xF8), rgb_u32(0xD8, 0xB8, 0xF8), rgb_u32(0xF8, 0xB8, 0xF8), rgb_u32(0xF8, 0xA4, 0xC0), rgb_u32(0xF0, 0xD0, 0xB0), rgb_u32(0xFC, 0xE0, 0xA8),
    rgb_u32(0xF8, 0xD8, 0x78), rgb_u32(0xD8, 0xF8, 0x78), rgb_u32(0xB8, 0xF8, 0xB8), rgb_u32(0xB8, 0xF8, 0xD8), rgb_u32(0x00, 0xFC, 0xFC), rgb_u32(0xF8, 0xD8, 0xF8), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00)
};

#define MASK_BACKGROUND 0x08
#define MASK_SPRITES    0x10
#define MASK_BG_LEFT8   0x02
#define MASK_SPR_LEFT8  0x04

static pnes_inline u8 chr_read8(const pnes_state_t *inst, u16 addr)
{
    const u32 idx = chr_page_idx(addr);
    return inst->chr_table[idx].data[ chr_page_off(addr) ];
}

// Pattern data: through the CHR mapping, or from the two 4K tables given (MMC2, see below).
static pnes_inline u8 pattern_read8(const pnes_state_t *inst, const u8 *const *tables, u16 addr)
{
    return tables ? tables[addr >> 12][addr & 0x0FFF] : chr_read8(inst, addr);
}

static pnes_inline u16 ciram_index_for_nt_addr(const pnes_state_t *inst, u16 nt_addr)
{
    return pnes_ciram_index(inst->mirroring, nt_addr);
}

static pnes_inline u8 nt_read8(const pnes_state_t *inst, u16 nt_addr)
{
    return inst->ppu.ciram[ ciram_index_for_nt_addr(inst, nt_addr) ];
}

/* Resolve scroll state for a given master clock using the pre-write timeline.
   Walks forward consuming updates that have already happened (clk >= update.clk),
   then uses the next future update’s pre-write values, or falls back to live PPU.t/x. */
static pnes_inline void resolve_scroll(const pnes_state_t *inst, u64 clk,
                                       u32 *io_next_u, ppu_addr_t *out_t, u32 *out_x)
{
    const u32 n = inst->ppu.num_t_updates;
    while (*io_next_u < n && clk >= inst->ppu.t_updates[*io_next_u].clk)
        ++(*io_next_u);

    if (*io_next_u < n) {
        const t_update_t *u = &inst->ppu.t_updates[*io_next_u];
        out_t->reg = u->t.reg;
        *out_x     = u->x;
    } else {
        out_t->reg = inst->ppu.t.reg;
        *out_x     = inst->ppu.x;
    }
}

void pnes_render_frame(const pnes_state_t *inst, u32 *out)
{
    const u16 bg_base  = (inst->ppu.ctrl & 0x10) ? 0x1000 : 0x0000;
    const u16 spr_base8 = (inst->ppu.ctrl & 0x08) ? 0x1000 : 0x0000;
    const int sprite_8x16 = (inst->ppu.ctrl & 0x20) != 0;

    const u8 show_bg     = (inst->ppu.mask & MASK_BACKGROUND) ? 1 : 0;
    const u8 show_spr    = (inst->ppu.mask & MASK_SPRITES)    ? 1 : 0;
    const u8 bg_left_on  = (inst->ppu.mask & MASK_BG_LEFT8)   ? 1 : 0;
    const u8 spr_left_on = (inst->ppu.mask & MASK_SPR_LEFT8)  ? 1 : 0;

    const u64 frame_clk0 = inst->frame_start_clk;
    const u32 bg_color = nes_colors[inst->ppu.palette[0]];

    u8 bg_opaque[256 * 240];

    /* ===== Precompute per-scanline scroll state =====
       At most 16 scroll updates per frame. We resolve once per scanline
       (at the start-of-scanline clock) instead of per pixel. */
    typedef struct {
        ppu_addr_t t;
        u32 fine_x;
    } scanline_scroll_t;

    scanline_scroll_t sl_scroll[240];
    {
        u32 next_u = 0;
        for (u32 sy = 0; sy < 240; ++sy) {
            const u64 clk = frame_clk0 + (u64)PNES_PPU_TO_MASTER((u64)sy * (u64)PPU_W);
            resolve_scroll(inst, clk, &next_u, &sl_scroll[sy].t, &sl_scroll[sy].fine_x);
        }
    }

    /* ===== MMC2 (mapper 9) =====
       Its CHR changes while the picture is drawn: fetching tile $FD or $FE sets a latch, and
       the latch picks which of two 4K banks the pattern table shows from the next fetch on
       (for the table at $0000 only when the tile's first row is fetched). The latches are
       followed here in the PPU's order: the 34 background tiles of a scanline, two of them
       past the right edge of the picture, then the sprites of the next scanline. The first
       scanline is gone over once before it is drawn, for the pre-render line.
       latch_after has the latches after each scanline, for the sprites of the next. */
    const bool mmc2 = (9 == inst->mapper_id);
    const u8 *tables[2] = { NULL, NULL };
    u8 latch[2] = { 0, 0 };
    u8 latch_first[2] = { 0, 0 };
    u8 latch_after[240][2];
    if (mmc2) {
        for (u32 t = 0; t < 2; ++t) {
            latch[t] = (u8)mmc2_latch(inst, t);
            tables[t] = mmc2_pattern_table(inst, t, latch[t]);
        }
    }

    /* ===== Background pass: tile-based ===== */
    for (u32 pass = mmc2 ? 0 : 1; pass < 2; ++pass)
    for (u32 sy = 0; sy < (pass ? 240u : 1u); ++sy) {
        if (0 == sy) {
            latch_first[0] = latch[0];
            latch_first[1] = latch[1];
        }
        u32 *row_back = out + sy * PNES_NES_WIDTH;
        u8 *row_opaque = bg_opaque + sy * 256;

        if (!show_bg) {
            /* No background — fill with universal BG color, mark all transparent */
            for (u32 sx = 0; sx < 256; ++sx) {
                row_back[sx] = bg_color;
                row_opaque[sx] = 0;
            }
            latch_after[sy][0] = latch[0];
            latch_after[sy][1] = latch[1];
            continue;
        }

        const ppu_addr_t base_t = sl_scroll[sy].t;
        const u32 fine_x = sl_scroll[sy].fine_x;

        /* Compute Y scroll state for this scanline by advancing sy lines from base_t.
           PPU inc_y rules: fine Y increments first, then coarse Y with NT toggle at 29. */
        u8 fy = (u8)base_t.y;
        u8 cy = (u8)base_t.cy;
        u8 nt_y = (u8)((base_t.nt >> 1) & 1);

        for (u32 lines = sy; lines > 0; ) {
            /* Advance in bulk when possible: remaining fine Y steps to next coarse row */
            u32 fy_left = 7 - fy;
            if (lines <= fy_left) {
                fy += (u8)lines;
                break;
            }
            /* Cross into next coarse row */
            lines -= (fy_left + 1);
            fy = 0;
            if (cy == 29)      { cy = 0; nt_y ^= 1; }
            else if (cy == 31) { cy = 0; }
            else               { ++cy; }
        }

        const u32 nt_ty = (u32)(cy % 30);
        const u16 pat_fine_y = (u16)fy;

        /* X scroll state: start from base_t, advance by fine_x offset per tile */
        u8 cx = (u8)base_t.cx;
        u8 nt_x = (u8)(base_t.nt & 1);
        const u8 fx0 = (u8)fine_x;

        /* If fine_x != 0, the first tile is partial (8-fx0 pixels visible),
           then 31 full tiles, then potentially a partial last tile.
           Total pixels: (8-fx0) + 31*8 + fx0 = 256. So 33 tile fetches cover 256 px. */

        u32 sx = 0;

        for (u32 tile_col = 0; (sx < 256) || (mmc2 && (tile_col < 34)); ++tile_col) {
            /* Current nametable address */
            const u8  nt_sel  = (u8)((nt_y << 1) | nt_x);
            const u16 nt_base = (u16)(0x2000 + (u16)nt_sel * 0x400);

            /* Tile and attribute fetch */
            const u16 nt_addr = (u16)(nt_base + cx + nt_ty * 32);
            const u8  tile_id = nt_read8(inst, nt_addr);

            const u16 at_addr = (u16)(nt_base + 0x3C0 + (cx >> 2) + (nt_ty >> 2) * 8);
            const u8  at_byte = nt_read8(inst, at_addr);
            const u32 at_shift = (((cx & 2) >> 1) | (((nt_ty & 2) >> 1) << 1)) << 1;
            const u8  at_pal  = (u8)((at_byte >> at_shift) & 0x03);
            const u32 pal_base = (u32)(at_pal << 2);

            /* Pattern row fetch */
            const u16 pat_row = (u16)(bg_base + tile_id * 16 + pat_fine_y);
            const u8  lo = pattern_read8(inst, mmc2 ? tables : NULL, pat_row);
            const u8  hi = pattern_read8(inst, mmc2 ? tables : NULL, (u16)(pat_row + 8));

            if (mmc2 && (tile_id >= 0xFD) && (tile_id <= 0xFE) && (bg_base || (0 == pat_fine_y))) {
                const u32 t = bg_base >> 12;
                latch[t] = (u8)(tile_id - 0xFD);
                tables[t] = mmc2_pattern_table(inst, t, latch[t]);
            }

            /* Determine which pixel columns of this tile to emit */
            u32 px_start = (tile_col == 0) ? fx0 : 0;
            u32 px_end = 8;

            for (u32 px = px_start; px < px_end && sx < 256; ++px, ++sx) {
                const u8 bit = (u8)(((lo >> (7 - px)) & 1) | (((hi >> (7 - px)) & 1) << 1));
                const u8 visible = (bg_left_on || sx >= 8) ? 1 : 0;

                if (visible && bit) {
                    row_back[sx] = nes_colors[inst->ppu.palette[pal_base | bit]];
                    row_opaque[sx] = 1;
                } else {
                    row_back[sx] = bg_color;
                    row_opaque[sx] = 0;
                }
            }

            /* Advance coarse X, toggling horizontal nametable at wrap */
            if (++cx >= 32) {
                cx = 0;
                nt_x ^= 1;
            }
        }

        if (mmc2) {
            /* The sprites of the next scanline, in OAM order (more than the PPU's eight). */
            for (u32 i = 0; i < 64; ++i) {
                const u8 tile = inst->ppu.oam[i].tile;
                const u32 row = sy - inst->ppu.oam[i].y;
                if (sprite_8x16 || (tile < 0xFD) || (tile > 0xFE) || (row > 7))
                    continue;
                const u32 t = spr_base8 >> 12;
                const u32 row_in_tile = (inst->ppu.oam[i].attr & 0x80) ? (7 - row) : row;
                if (t || (0 == row_in_tile))
                    latch[t] = (u8)(tile - 0xFD);
            }
            tables[0] = mmc2_pattern_table(inst, 0, latch[0]);
            tables[1] = mmc2_pattern_table(inst, 1, latch[1]);
        }

        latch_after[sy][0] = latch[0];
        latch_after[sy][1] = latch[1];
    }

    /* ===== Sprite pass (OAM order, lowest index on top) ===== */
    if (show_spr) {
        /* Draw 63..0 so lower index (0) ends up on top */
        for (int i = 63; i >= 0; --i) {
            const u8 y_oam = inst->ppu.oam[i].y;
            if (y_oam >= 0xF0) continue;

            const int top = (int)y_oam + 1;
            const int x0  = (int)inst->ppu.oam[i].x;
            const u8 tile = inst->ppu.oam[i].tile;
            const u8 attr = inst->ppu.oam[i].attr;

            const int flip_x = (attr & 0x40) != 0;
            const int flip_y = (attr & 0x80) != 0;
            const int behind = (attr & 0x20) != 0;
            const int pal    =  attr & 0x03;

            const int height = sprite_8x16 ? 16 : 8;

            for (int py = 0; py < height; ++py) {
                const int dy = top + py;
                if ((unsigned)dy >= 240) continue;

                const int row_in_sprite = flip_y ? (height - 1 - py) : py;

                u16 base, tile_index;
                u8  row_in_tile;

                if (!sprite_8x16) {
                    base        = spr_base8;
                    tile_index  = tile;
                    row_in_tile = (u8)row_in_sprite;
                } else {
                    base        = (tile & 1) ? 0x1000 : 0x0000;
                    const u8 even = (u8)(tile & 0xFE);
                    const u8 which = (row_in_sprite >= 8);
                    tile_index  = (u16)(even + which);
                    row_in_tile = (u8)(row_in_sprite & 7);
                }

                const u16 pat_row = (u16)(base + tile_index * 16 + row_in_tile);
                if (mmc2) {
                    /* Fetched at the end of the scanline above. */
                    const u8 *at = (dy > 0) ? latch_after[dy - 1] : latch_first;
                    tables[0] = mmc2_pattern_table(inst, 0, at[0]);
                    tables[1] = mmc2_pattern_table(inst, 1, at[1]);
                }
                const u8 lo = pattern_read8(inst, mmc2 ? tables : NULL, pat_row);
                const u8 hi = pattern_read8(inst, mmc2 ? tables : NULL, (u16)(pat_row + 8));

                u32 *spr_row_back = out + dy * PNES_NES_WIDTH;

                for (int px = 0; px < 8; ++px) {
                    const int dx = x0 + px;
                    if ((unsigned)dx >= 256) continue;
                    if (!spr_left_on && dx < 8) continue;

                    const int shift = flip_x ? px : (7 - px);
                    const u8 bit = (u8)(((lo >> shift) & 1) | (((hi >> shift) & 1) << 1));
                    if (!bit) continue;

                    if (behind && bg_opaque[dx + dy * 256]) continue;

                    const u8 color_index = inst->ppu.palette[0x10 + (pal << 2) + bit];
                    spr_row_back[dx] = nes_colors[color_index];
                }
            }
        }
    }
}
