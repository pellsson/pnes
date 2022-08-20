#include "pnes.h"

u8 ppu_read_u8(u16 reg)
{
	pnes_errorf("ppu_read_reg(%d) (last pc: %04X)\n", reg, pnes->pc);
	return 0;
}

void ppu_write_u8(u16 reg, u8 v)
{
	pnes_errorf("ppu_write_reg(%d, %02X)\n", reg, v);
}

void ppu_dma_oam(u8 v)
{
	pnes_errorf("ppu_dma_oam(%02X)\n", v);
}


