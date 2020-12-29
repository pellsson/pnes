#include "pnes.h"

u8 cart_read_u8(u16 addr)
{
	pnes_errorf("cart_read_u8(%04X)\n", addr);
	return 0;
}

void cart_write_u8(u16 addr, u8 v)
{
	pnes_errorf("cart_write_u8(%04X, %02X)\n", addr, v);
}