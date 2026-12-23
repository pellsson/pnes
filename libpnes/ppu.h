#ifndef __PNES_PPU_H_DEF__
#define __PNES_PPU_H_DEF__

void ppu_raise_nmi(void);
void ppu_ffwd_nmi(void);
bool ppu_late_nmi(void);

u8 ppu_read_u8(pnes_state_t *s, u16 addr);
void ppu_write_u8(pnes_state_t *s, u16 addr, u8 v);

extern const io_handler_t ppu_read_regs[8];
extern const io_handler_t ppu_write_regs[8];

void ppu_power(void);
void ppu_reset(void);

#endif // __PNES_PPU_H_DEF__


