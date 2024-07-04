#include "pnes.h"
#include "io.h"

static u8 read_u8(u16 addr)
{
	pnes_logf("IO read (%04X)...\n", addr);
	return 0;
}

static void write_u8(u16 addr, u8 v)
{
	pnes_logf("IO write (%04X = %02X)\n", addr, v);
}

bool io_initialize(void)
{
	pnes->page_table[pnes_page_idx(0x4000)].flags = PAGE_FLAG_FIXED | PAGE_FLAG_VOLATILE | PAGE_FLAG_IO_WRITE | PAGE_FLAG_IO_READ;
	pnes->page_table[pnes_page_idx(0x4000)].io_read = read_u8;
	pnes->page_table[pnes_page_idx(0x4000)].io_write = write_u8;
	pnes->page_table[pnes_page_idx(0x4000)].data = 0;

	return true;
}
