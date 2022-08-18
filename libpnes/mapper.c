#include "pnes.h"

static pnes_inline u8 mtest_read_u8(u16 addr)
{
	if(addr >= 0x8000)
	{
		return pnes->rom[addr - 0x8000];
	}
	return pnes->ex_ram[addr - 0x4000];
}

static pnes_inline void mtest_write_u8(u16 addr, u8 v)
{
	if(addr >= 0x8000)
	{
		pnes->rom[addr - 0x8000] = v;
	}
	else
	{
		pnes->ex_ram[addr - 0x4000] = v;
	}
}

static pnes_inline u8 *mtest_get_page(u16 addr, u8 *flags)
{
	*flags = PNES_PAGE_RW;

	if(addr >= 0x8000)
	{
		return pnes->rom + (addr - 0x8000);
	}
	return pnes->ex_ram + (addr - 0x4000);
}

void mapper_write_u8(u16 addr, u8 v)
{
	pnes_trap_assert(0 == pnes->mapper_id, "Need more mapperzzz\n");
	mtest_write_u8(addr, v);
}

u8 mapper_read_u8(u16 addr)
{
	pnes_trap_assert(0 == pnes->mapper_id, "Need more mapperzzz\n");
	return mtest_read_u8(addr);
}

u8 *mapper_jit_access_strategy(u16 addr, u8 *flags)
{
	return mtest_get_page(addr, flags);
}

