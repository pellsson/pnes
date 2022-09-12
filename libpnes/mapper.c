#include "pnes.h"

static void write_u8(u16 addr, u8 v)
{
	pnes_fatal("WRITING TO ROM, %04X = %02X", addr, v);
}

bool mapper_initialize(void)
{
	for(u32 addr = 0x8000; addr <  0x10000; addr += PAGE_SIZE)
	{
		pnes->page_table[pnes_page_idx(addr)].flags = PAGE_FLAG_FIXED | PAGE_FLAG_IO_WRITE;
		pnes->page_table[pnes_page_idx(addr)].io_read = 0;
		pnes->page_table[pnes_page_idx(addr)].io_write = write_u8;
		pnes->page_table[pnes_page_idx(addr)].data = pnes->rom + (addr - 0x8000);
	}

	return true;	
}
