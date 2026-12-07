#include "pnes.h"
#include "mapper.h"
#include "mappers/uxrom.h"
#include "mappers/mmc1.h"
#include "mappers/mmc2.h"

static pnes_tls const mapper_ops_t *ops = NULL;

//
// Mapper 0 (NROM): 32K (16K mirrored) fixed PRG, 8K CHR. Nothing to write to.
//
static void nrom_write_fixed(pnes_state_t *s, u8 v)
{
	(void)s;
	(void)v;
	pnes_fatal("WRITING TO ROM, value %02X", v);
}

static void nrom_write(pnes_state_t *s, u16 addr, u8 v)
{
	(void)s;
	(void)addr;
	(void)v;
	pnes_fatal("WRITING TO ROM, %04X = %02X", addr, v);
}

static void nrom_apply(void)
{
	mapper_map_prg16(0, 0, true);
	mapper_map_prg16(1, pnes->num_prg_banks - 1, true);
	mapper_map_chr(0, 8, 0);
}

static io_handler_t nrom_direct_write(u16 addr)
{
	(void)addr;
	return (io_handler_t){ (io_fn_t)nrom_write_fixed, io_arg_fixed };
}

static const mapper_ops_t nrom_ops = { NULL, nrom_apply, nrom_write, nrom_direct_write };

// size bytes of PRG at addr come from data. bank is what those pages are known by (addr_to_bank_id).
static void map_prg(u32 addr, u32 size, u8 *data, u32 bank, bool fixed)
{
	page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
	const u64 flags = (u64)PAGE_FLAG_IO_WRITE | (fixed ? (u64)PAGE_FLAG_FIXED : 0);

	if((pg->data == data) && (pg->flags == flags))
	{
		return;
	}

	// What is fixed decides what the JIT bakes: a change makes every translation suspect.
	if(pg->data && ((pg->flags ^ flags) & PAGE_FLAG_FIXED))
	{
		pnes_logf("PRG at $%04X: fixedness changed, dropping translations\n", addr);
		jit_clear_all();
	}

	for(u32 i = 0; i < (size / PAGE_SIZE); ++i, ++pg)
	{
		pg->flags = flags;
		pg->io_read = 0;
		pg->io_write = ops->write;
		pg->data = data + (i * PAGE_SIZE);
		pnes->addr_to_bank_id[pnes_page_idx(addr) + i] = (u8)bank;
	}

	// The lowest switchable slot names the bank domain of translations (jit_cur_bank).
	pnes->prg_switch_page = 0;
	for(u32 a = ROM_BASE; a < 0x10000; a += 0x2000)
	{
		if(!(pnes->page_table[pnes_page_idx(a)].flags & PAGE_FLAG_FIXED))
		{
			pnes->prg_switch_page = (u8)pnes_page_idx(a);
			break;
		}
	}
}

void mapper_map_prg16(u32 slot, u32 bank16, bool fixed)
{
	bank16 %= pnes->num_prg_banks;
	map_prg(ROM_BASE + (slot * 0x4000), 0x4000, pnes->rom + (bank16 * 0x4000), bank16, fixed);
}

void mapper_map_prg8(u32 slot, u32 bank8, bool fixed)
{
	bank8 %= pnes->num_prg_banks * 2;
	map_prg(ROM_BASE + (slot * 0x2000), 0x2000, pnes->rom + (bank8 * 0x2000), bank8, fixed);
}

void mapper_map_chr(u32 first_1k, u32 count, u32 bank_1k)
{
	for(u32 i = 0; i < count; ++i)
	{
		page_info_t *pg = pnes->chr_table + first_1k + i;
		u32 bank = bank_1k + i;

		pg->io_read = 0;
		pg->io_write = 0;
		if(pnes->num_chr_banks)
		{
			bank %= pnes->num_chr_banks * (0x2000 / CHR_PAGE_SIZE);
			pg->flags = PAGE_FLAG_FIXED;
			pg->data = pnes->chr + (bank * CHR_PAGE_SIZE);
		}
		else
		{
			bank &= (0x2000 / CHR_PAGE_SIZE) - 1;
			pg->flags = (u64)PAGE_FLAG_FIXED | (u64)PAGE_FLAG_VOLATILE;
			pg->data = pnes->chr_ram + (bank * CHR_PAGE_SIZE);
		}
	}
}

bool mapper_initialize(u16 mapper_id, u8 sub_mapper)
{
	if(0 != sub_mapper)
	{
		pnes_errorf("No sub-mappers implemented\n");
		return false;
	}

	switch(mapper_id)
	{
		case 0:		ops = &nrom_ops; break;
		case 1:		ops = &mmc1_ops; break;
		case 2:		ops = &uxrom_ops; break;
		case 9:		ops = &mmc2_ops; break;
		default:
			pnes_errorf("Mapper %d not supported.\n", mapper_id);
			return false;
	}
	pnes->mapper_id = (u8)mapper_id;

	// Nothing mapped yet, so the first apply is not a reconfiguration.
	for(u32 addr = ROM_BASE; addr < 0x10000; addr += PAGE_SIZE)
	{
		memset(pnes->page_table + pnes_page_idx(addr), 0, sizeof(page_info_t));
	}
	mapper_power();
	return true;
}

void mapper_apply(void)
{
	ops->apply();
	jit_sync_entries();
}

void mapper_power(void)
{
	memset(pnes->mapper_regs, 0, sizeof(pnes->mapper_regs));
	if(ops->power)
	{
		ops->power();
	}
	mapper_apply();
}

void mapper_restore(void)
{
	mapper_apply();
}

void mapper_set_mirroring(mirroring_t mirr)
{
	pnes->mirroring = mirr;
}

io_handler_t mapper_direct_write(const page_info_t *pg, u16 addr)
{
	if(ops->direct_write)
	{
		return ops->direct_write(addr);
	}
	return (io_handler_t){ (io_fn_t)pg->io_write, io_arg_open };
}
