#include "pnes.h"

u8 apu_read_u8(u16 addr)
{
	pnes_errorf("apu_read_u8(%04X)\n", addr);
	return 0;
}

void apu_write_u8(u16 addr, u8 v)
{
	pnes_errorf("apu_write_u8(%04X, %02X)\n", addr, v);
}