#include "pnes.h"
#include "io.h"

static u8 read_u8(u16 addr)
{
	if(0x4016 == addr)
	{
		if(pnes->pad_strobe)
			return pnes->pad_input_0 & 1;

		u8 v = pnes->pad_shift_0 & 1;
		pnes->pad_shift_0 >>= 1;
		return v;
	}
	else if(0x4017 == addr)
	{
		u8 v = pnes->pad_shift_1 & 1;
		pnes->pad_shift_1 >>= 1;
		return v;
	}

	return 0;
}

static void write_u8(u16 addr, u8 v)
{
	if(0x4014 == addr)
	{
		memcpy(pnes->ppu.oam, pnes->ram + (0x100 * v), 0x100);
	}
	else if(0x4016 == addr)
	{
		if(pnes->pad_strobe && !(v & 1))
		{
			pnes->pad_shift_0 = pnes->pad_input_0;
			pnes->pad_shift_1 = 0;
		}
		pnes->pad_strobe = v & 1;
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
