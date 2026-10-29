#ifndef __PNES_PPU_H_DEF__
#define __PNES_PPU_H_DEF__

void ppu_raise_nmi(void);
void ppu_ffwd_nmi(void);

u8 ppu_read_u8(pnes_state_t *s, u16 addr);
void ppu_write_u8(pnes_state_t *s, u16 addr, u8 v);

// Per register handlers ($2000 + n), for callers that know the register up front (the JIT).
extern const io_handler_t ppu_read_regs[8];
extern const io_handler_t ppu_write_regs[8];

void ppu_power(void);
void ppu_reset(void); // soft reset: re-arms the power-on frame timing (see ppu.c)

#endif // __PNES_PPU_H_DEF__


