#include "pnes.h"

static void write_u8(pnes_state_t *s, u16 addr, u8 v)
{
	(void)s;
	pnes_fatal("WRITING TO ROM, %04X = %02X", addr, v);
}

bool mapper_initialize(u16 mapper_id, u8 sub_mapper)
{
	if(0 != sub_mapper)
	{
		pnes_errorf("No sub-mappers implemented\n");
		return false;
	}

	if(0 == mapper_id)
	{
		for(u32 addr = ROM_BASE; addr < 0x10000; addr += PAGE_SIZE)
		{
			pnes->page_table[pnes_page_idx(addr)].flags = PAGE_FLAG_FIXED | PAGE_FLAG_IO_WRITE;
			pnes->page_table[pnes_page_idx(addr)].io_read = 0;
			pnes->page_table[pnes_page_idx(addr)].io_write = write_u8;
			pnes->page_table[pnes_page_idx(addr)].data = pnes->rom + (addr - 0x8000);
		}

		for(u32 addr = 0x0000; addr < 0x2000; addr += CHR_PAGE_SIZE)
		{
			pnes->chr_table[chr_page_idx(addr)].flags = PAGE_FLAG_FIXED;
			pnes->chr_table[chr_page_idx(addr)].io_read = 0;
			pnes->chr_table[chr_page_idx(addr)].io_write = 0;
			pnes->chr_table[chr_page_idx(addr)].data = pnes->chr + addr;
		}
	}
	else
	{
		pnes_errorf("Mapper %d not supported.\n", mapper_id);
		return false;
	}

	return true;	
}

void mapper_set_mirroring(mirroring_t mirr)
{
	pnes->mirroring = mirr;
}

