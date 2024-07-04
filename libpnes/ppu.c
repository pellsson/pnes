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

static u8 read_u8(u16 addr)
{
	if(addr < 0x2000)
	{
		pnes_fatal("write me");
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
	}
}

void ppu_update()
{
	pnes_trap_assert(pnes->ppuclk < pnes->cpuclk, "PPU cant be ahead of CPU");
	update(pnes->cpuclk - pnes->ppuclk);
}

void ppu_power(void)
{
	pnes->nmi_at = PPU_FRAME_CLKS;
}

