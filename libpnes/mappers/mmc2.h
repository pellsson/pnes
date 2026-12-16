#ifndef __PNES_MMC2_H_DEF__
#define __PNES_MMC2_H_DEF__

// Each pattern table has two CHR banks and a latch the PPU flips when it fetches tile $FD or $FE.
extern const mapper_ops_t mmc2_ops;

// Fetches are not emulated: the renderer and the sprite 0 hit work the latch out from the tiles.
const u8 *mmc2_pattern_table(const pnes_state_t *s, u32 table, u32 latch);
u32 mmc2_latch(const pnes_state_t *s, u32 table);

#endif
