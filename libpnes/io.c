#include "pnes.h"
#include "io.h"

static u8 io_read_4016(pnes_state_t *s)
{
	PNES_STAT(pnes_stats->io_read[0x4016]++);
	s->pad_polled = 1;
	if(s->pad_strobe)
	{
		return (s->pad_input_0 & 1) | PNES_PAD_OPEN_BUS;
	}

	u8 v = s->pad_shift_0 & 1;
	s->pad_shift_0 >>= 1;
	return v | PNES_PAD_OPEN_BUS;
}

static u8 io_read_4017(pnes_state_t *s)
{
	PNES_STAT(pnes_stats->io_read[0x4017]++);
	s->pad_polled = 1;
	if(s->pad_strobe)
	{
		return (s->pad_input_1 & 1) | PNES_PAD_OPEN_BUS;
	}

	u8 v = s->pad_shift_1 & 1;
	s->pad_shift_1 >>= 1;
	return v | PNES_PAD_OPEN_BUS;
}

static void io_write_4014(pnes_state_t *s, u8 v)
{
	PNES_STAT(pnes_stats->io_write[0x4014]++);
	const u16 base = (u16)(v << 8);
	const page_info_t *pg = s->page_table + pnes_page_idx(base);
	if(base < 0x2000)
	{
		memcpy(s->ppu.oam, s->ram + (base & 0x700), 0x100);
	}
	else if(pg->data && !(pg->flags & PAGE_FLAG_IO_READ))
	{
		memcpy(s->ppu.oam, pg->data + pnes_page_off(base), 0x100);
	}
	else
	{
		memset(s->ppu.oam, 0, 0x100);
	}

	// As FCEUX: a cycle to read and a cycle to write each of the 256 bytes.
	const u64 cost = PNES_CPU_TO_MASTER(PNES_OAM_DMA_STALL);
	s->cpuclk += cost;
	s->emuclk += cost;
	s->intclk -= (s32)cost;
}

static void io_write_4016(pnes_state_t *s, u8 v)
{
	PNES_STAT(pnes_stats->io_write[0x4016]++);
	if(s->pad_strobe && !(v & 1))
	{
		s->pad_shift_0 = s->pad_input_0;
		s->pad_shift_1 = s->pad_input_1;
	}
	s->pad_strobe = v & 1;
}

static u8 read_u8(pnes_state_t *s, u16 addr)
{
	switch(addr)
	{
		case 0x4016:	return io_read_4016(s);
		case 0x4017:	return io_read_4017(s);
		default:		break;
	}
	PNES_STAT(pnes_stats->io_read[addr]++);
	return 0;
}

static void write_u8(pnes_state_t *s, u16 addr, u8 v)
{
	switch(addr)
	{
		case 0x4014:	io_write_4014(s, v); break;
		case 0x4016:	io_write_4016(s, v); break;
		default:		PNES_STAT(pnes_stats->io_write[addr]++); break;
	}
}

#define FIXED(fn)	{ (io_fn_t)(fn), io_arg_fixed }
#define OPEN(fn)	{ (io_fn_t)(fn), io_arg_open }

io_handler_t io_direct_read(const page_info_t *pg, u16 addr)
{
	if(read_u8 == pg->io_read)
	{
		switch(addr)
		{
			case 0x4016:	return (io_handler_t)FIXED(io_read_4016);
			case 0x4017:	return (io_handler_t)FIXED(io_read_4017);
		}
	}
	return (io_handler_t)OPEN(pg->io_read);
}

io_handler_t io_direct_write(const page_info_t *pg, u16 addr)
{
	if(write_u8 == pg->io_write)
	{
		switch(addr)
		{
			case 0x4014:	return (io_handler_t)FIXED(io_write_4014);
			case 0x4016:	return (io_handler_t)FIXED(io_write_4016);
		}
	}
	return (io_handler_t)OPEN(pg->io_write);
}

bool io_is_standard_read(const page_info_t *pg)
{
	return read_u8 == pg->io_read;
}

bool io_is_standard_write(const page_info_t *pg)
{
	return write_u8 == pg->io_write;
}

#undef FIXED
#undef OPEN

bool io_initialize(void)
{
	for(u32 addr = 0x4000; addr < 0x6000; addr += PAGE_SIZE)
	{
		pnes->page_table[pnes_page_idx(addr)].flags = PAGE_FLAG_FIXED | PAGE_FLAG_VOLATILE | PAGE_FLAG_IO_WRITE | PAGE_FLAG_IO_READ;
		pnes->page_table[pnes_page_idx(addr)].io_read = read_u8;
		pnes->page_table[pnes_page_idx(addr)].io_write = write_u8;
		pnes->page_table[pnes_page_idx(addr)].data = 0;
	}

	return true;
}
