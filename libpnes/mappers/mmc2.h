#ifndef __PNES_MMC2_H_DEF__
#define __PNES_MMC2_H_DEF__

//
// Mapper 9 (MMC2, PxROM): 8K switchable at $8000, the last three 8K banks fixed from $A000.
// Each 4K pattern table has two CHR banks and a latch that picks one of them: the PPU sets
// the latch when it fetches tile $FD or $FE, so the bank changes while the picture is drawn.
//
extern const mapper_ops_t mmc2_ops;

//
// The PPU's fetches are not emulated one by one, so nothing flips the latch in the registers:
// it stays what power-on made it ($FE), and that is the bank a $2007 read sees. Where the
// bank matters, the latch is worked out from the tiles and sprites the PPU went through: by
// the renderer, tile by tile, and for the sprite 0 hit (ppu.c). For those: the 4K a pattern
// table (0 at $0000, 1 at $1000) shows while its latch is `latch` (0 after tile $FD, 1 after
// $FE), and the latch the registers hold.
//
const u8 *mmc2_pattern_table(const pnes_state_t *s, u32 table, u32 latch);
u32 mmc2_latch(const pnes_state_t *s, u32 table);

#endif // __PNES_MMC2_H_DEF__
