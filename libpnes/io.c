#include "pnes.h"
#include "io.h"

static u8 pad_4016 = 0;
static u8 pad_4017 = 0;

static u8 read_u8(u16 addr)
{
	(void)addr;
	// pnes_logf("IO read (%04X)...\n", addr);
	if(0x4016 == addr)
	{
		u8 v = pad_4016 & 1;
		pad_4016 >>= 1;
		return v;
	}
	else if(0x4017 == addr)
	{
		u8 v = pad_4017 & 1;
		pad_4017 >>= 1;
		return v;	
	}

	return 0;
}

static void write_u8(u16 addr, u8 v)
{
	// pnes_logf("IO write (%04X = %02X)...\n", addr, v);

	(void)addr;
	(void)v;
	if(0x4014 == addr)
	{
		memcpy(pnes->ppu.oam, pnes->ram + (0x100 * v), 0x100);
	}
	else if(0x4016 == addr)
	{
		pad_4016 = rand();
		pad_4017 = rand();
	}
}

bool io_initialize(void)
{
	pnes->page_table[pnes_page_idx(0x4000)].flags = PAGE_FLAG_FIXED | PAGE_FLAG_VOLATILE | PAGE_FLAG_IO_WRITE | PAGE_FLAG_IO_READ;
	pnes->page_table[pnes_page_idx(0x4000)].io_read = read_u8;
	pnes->page_table[pnes_page_idx(0x4000)].io_write = write_u8;
	pnes->page_table[pnes_page_idx(0x4000)].data = 0;

	return true;
}
