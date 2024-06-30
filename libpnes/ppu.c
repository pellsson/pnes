#include "pnes.h"
#include "ppu.h"

#define PPU_FRAME_CLKS PNES_PPU_CLKS(341 * 262)

#define PPU_CTRL_INCR	0x04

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

static u8 read_mem(u16 addr)
{
	if(addr < 0x2000)
	{
		
	}
	else if(addr < 0x3F00)
	{
		return ppu->ciram[mirror_addr(addr)];
	}
	else if(addr < 0x4000)
	{

	}

	pnes_fatal("Reading PPU at 0x%04X\n?", addr);
	if(addr >= 0x3F00)
	{
		return ppu->palette[addr & 0x1F] & ((ppu->mask & 1) ? 0xF0 : 0xFF);
	}
	else if(addr >= )
    {
        case 0x0000 ... 0x1FFF:  return Cartridge::chr_access<0>(addr);  // CHR-ROM/RAM.
        case 0x2000 ... 0x3EFF:  return ciRam[nt_mirror(addr)];          // Nametables.
        case 0x3F00 ... 0x3FFF:  // Palettes:
            if ((addr & 0x13) == 0x10) addr &= ~0x10;
            return cgRam[addr & 0x1F] & (mask.gray ? 0x30 : 0xFF);
        default: return 0;
    }
}

u8 ppu_read_u8(u16 addr)
{
	u8 v = ppu->last;
	ppu_t *ppu = &pnes->ppu;

	switch(addr & 0x07)
	{
		case 0:
		case 1: // todo log?
			break;
		case 2:
			v = (v & 0x1F) | (ppu->status & 0xE0);
			ppu->status &= 0x7F;
			ppu->latch = 0;
			break;
		case 3: // todo log?
			break;
		case 4:
			v = ppu->oam[ppu->oam_addr];
			break;
		case 5:
		case 6: // todo log?
			break;
		case 7:
			if(v.addr >= 0x3F00)
			{
				res = ...;
				ppu->readbuf = res;
			}
			else
			{
				res = ppu->readbuf;
				ppu->readbuf = ...;	
			}
			ppu->v.addr += (ppu->ctrl & PPU_CTRL_INCR) ? 32 : 1;
			break;
	}
	return v;
}

void ppu_write_u8(u16 addr, u8 v)
{
	register ppu_t *ppu = &pnes->ppu;

	ppu->last = v;

	switch(addr & 0x07)
	{
		case 0x00:
			ppu->ppuctrl = v;
			ppu->t.nt = v & 3;
			if(ppu.ctrl & ppu.status & 0x80)
			{
				// TODO : Immediately raise NMI
			}
			break;
		case 0x01:
			ppu->mask = v;
			break;
		case 0x02:
			break; //?
		case 0x03:
			ppu->oam_addr = v;
			break;
		case 0x04:
			ppu->oam[ppu->oam_addr++] = v;
			break;
		case 0x05:
			if(!ppu.latch)
			{
				ppu->x = v & 7;
				ppu->t.cx = v >> 3;
			}
			else
			{
				ppu->t.y = v & 7;
				ppu->cy = (v >> 3);
			}
			ppu.latch ^= 1;
			break;
		case 0x06:
			if(!ppu.latch)
			{
				ppu->t.hi = v & 0x3F;
			}
			else
			{
				t.lo = v;
				v.reg = t.reg;
			}
			ppu.latch ^= 1;
			break;
	}
}

void ppu_power(void)
{
	pnes->nmi_at_clk = PPU_FRAME_CLKS;
}

