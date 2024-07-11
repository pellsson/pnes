#ifndef __PNES_PPU_H_DEF__
#define __PNES_PPU_H_DEF__

void ppu_raise_nmi(void);
void ppu_ffwd_nmi(void);

u8 ppu_read_u8(u16 addr);
void ppu_write_u8(u16 addr, u8 v);

void ppu_power(void);

#endif // __PNES_PPU_H_DEF__


