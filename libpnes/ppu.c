#include "pnes.h"
#include "ppu.h"
#include "emulator.h"

#define PPU					pnes->ppu
#define PPU_FRAME_CLKS		PNES_PPU_TO_MASTER(341 * 262)
//
// Regs
//
#define CTRL_INCR		0x04
#define NMI_BIT			0x80

static u16 mirror_addr(u16 addr)
{
	if(mirroring_vertical == pnes->mirroring)
	{
		return addr & 0x7FF;
	}
	else if(mirroring_horizontal == pnes->mirroring)
	{
		return ((addr >> 1) & 0x400) + (addr & 0x3FF);
	}

	pnes_fatal("Dont understand mirroring\n");
}

static u16 mirrored_addr(u16 addr)
{
	switch(pnes->mirroring)
	{
		case mirroring_horizontal: 	return ((addr >> 1) & 0x400) + (addr & 0x3FF);
		case mirroring_vertical:	return (addr & 0x7FF);
	}
	//
	// ???
	//
	pnes_fatal("Mmm this need to be looked at. Probably easy\n");
	return addr - 0x2000;
}

static u8 read_u8(u16 addr)
{
	if(addr < 0x2000)
	{
		u32 index = addr/CHR_PAGE_SIZE;
		if(pnes->chr_table[index].flags & PAGE_FLAG_IO_READ)
		{
			pnes_fatal("Fix me io chr?");
		}
		return pnes->chr_table[index].data[addr & (CHR_PAGE_SIZE-1)];
	}
	else if(addr < 0x3F00)
	{
		return PPU.ciram[mirror_addr(addr)];
	}
	else if(addr < 0x4000)
	{
		return PPU.palette[addr & 0x1F] & ((PPU.mask & 1) ? 0xF0 : 0xFF);
	}

	pnes_fatal("Reading PPU at 0x%04X\n?", addr);
}

static void write_u8(u16 addr, u8 val)
{
	if(addr < 0x2000)
	{
		pnes_fatal("Writing to CHR (from PPU...?)\n");
	}
	else if(addr < 0x3F00)
	{
		PPU.ciram[mirror_addr(addr)] = val;
	}
	else if(addr < 0x4000)
	{
		PPU.palette[addr & 0x1F] = val;
	}
	else
	{
		pnes_fatal("Writing where now (from PPU)?\n");
	}
}

u8 ppu_read_u8(u16 addr)
{
	u8 ret = PPU.last;
	ppu_update();

	switch(addr & 0x07)
	{
		case 0:
		case 1: // todo log?
			break;
		case 2:
			ret = (ret & 0x1F) | (PPU.status & 0xE0);
			PPU.status &= 0x7F;
			PPU.status ^= 0x40; // HACK
			PPU.latch = 0;
			break;
		case 3: // todo log?
			break;
		case 4:
			ret = PPU.oam[PPU.oam_addr];
			break;
		case 5:
		case 6: // todo log?
			break;
		case 7:
			if(PPU.v.addr >= 0x3F00)
			{
				ret = read_u8(addr);
				PPU.readbuf = ret;
			}
			else
			{
				ret = PPU.readbuf;
				PPU.readbuf = read_u8(addr);
			}
			PPU.v.addr += (PPU.ctrl & CTRL_INCR) ? 32 : 1;
			break;
    }
   return ret;
}

void ppu_write_u8(u16 addr, u8 val)
{
	PPU.last = val;

	ppu_update();

	switch(addr & 0x07)
	{
		case 0x00:
			PPU.ctrl = val;
			PPU.t.nt = val & 3;
			if(PPU.ctrl & PPU.status & NMI_BIT)
			{
				// TODO : Immediately raise NMI
			}
			break;
		case 0x01:
			PPU.mask = val;
			break;
		case 0x02:
			break; //?
		case 0x03:
			PPU.oam_addr = val;
			break;
		case 0x04:
			PPU.oam[PPU.oam_addr++] = val;
			break;
		case 0x05:
			if(!PPU.latch)
			{
				PPU.x = val & 7;
				PPU.t.cx = val >> 3;
			}
			else
			{
				PPU.t.y = val & 7;
				PPU.t.cy = (val >> 3);
			}
			PPU.latch ^= 1;
			break;
		case 0x06:
			if(!PPU.latch)
			{
				PPU.t.hi = val & 0x3F;
			}
			else
			{
				PPU.t.lo = val;
				PPU.v.reg = PPU.t.reg;
			}
			PPU.latch ^= 1;
			break;
		case 0x07:
			write_u8(PPU.v.addr, val);
			PPU.v.addr += (PPU.ctrl & CTRL_INCR) ? 32 : 1;
			break;
	}
}

static void update(uint64_t clocks)
{
	pnes->ppuclk += clocks;

	/*
	if(0 == (PPU.flags & PPU_FLAG_SPR0_EVALUATED))
	{
		PPU.flags |= PPU_FLAG_SPR0_EVALUATED	
	}
	*/

	if(pnes->ppuclk >= pnes->nmi_at)
	{
		uint64_t clks_in_frame = (pnes->ppuclk - pnes->nmi_at);
		if(clks_in_frame > PPU_FRAME_CLKS)
		{
			pnes_fatal("PPU too far behind...?");
		}
		pnes->nmi_at += PPU_FRAME_CLKS - clks_in_frame;
		PPU.status |= NMI_BIT;
		if(PPU.ctrl & NMI_BIT)
		{
			emu_raise_nmi();
		}

		if(pnes->on_frame_callback)
		{
			pnes->on_frame_callback(pnes, pnes->on_frame_context);
		}
	}
}

void ppu_update()
{
	pnes_trap_assert(pnes->ppuclk <= pnes->cpuclk, "PPU cant be ahead of CPU (%lld vs %lld)", pnes->ppuclk, pnes->cpuclk);
	update(pnes->cpuclk - pnes->ppuclk);
}

void ppu_power(void)
{
	pnes->nmi_at = PPU_FRAME_CLKS;
}

