#include "pnes.h"
#include "mapper.h"
#include "emulator.h"
#include "io.h"
#include "decode.h"
#include "ppu.h"

pnes_tls pnes_state_t *pnes = NULL;

extern void jit_find_branch(void);
extern void jit_not_translated(void);
extern void jit_exit_requested(void);
extern void jit_exit(void);
extern void jit_exit_int_reason(void);

u8 pnes_read_u8(u16 addr)
{
	const page_info_t * const pg = pnes->page_table + (addr >> PAGE_SHIFT);

	if(pnes_unlikely(PAGE_FLAG_IO_READ & pg->flags))
	{
		return pg->io_read(pnes, addr);
	}
	return pg->data[addr & PAGE_OFFSET_MASK];
}

u16 pnes_read_u16(u16 addr)
{
	return ((u16)pnes_read_u8(addr)) | (((u16)pnes_read_u8(addr + 1)) << 8);
}

void pnes_write_u8(u16 addr, u8 v)
{
	const page_info_t * const pg = pnes->page_table + (addr >> PAGE_SHIFT);

	if(pnes_unlikely(PAGE_FLAG_IO_WRITE & pg->flags))
	{
		pg->io_write(pnes, addr, v);
		return;
	}

	pg->data[addr & PAGE_OFFSET_MASK] = v;
}

bool pnes_initialize(const pheap_alloc_config_t *mem_alloc, const pheap_alloc_config_t *exec_alloc)
{
	if(pnes)
	{
		pnes_fatal("Cant initialize pnes twice.");
	}

	// todo xxx store this vvv
	pheap_t alloc = mem_alloc
		? pheap_create_custom(0, mem_alloc)
		: pheap_create(0);

	if(!alloc)
	{
		return false;
	}

	if(NULL == (pnes = pheap_zalloc(alloc, sizeof(*pnes))))
	{
		goto cleanup;
	}

	pnes->exec = exec_alloc
		? pheap_create_custom(PHEAP_FLAG_EXEC, exec_alloc)
		: pheap_create(PHEAP_FLAG_EXEC);

	if(!pnes->exec)
	{
		goto cleanup;
	}

#ifdef PNES_STATS
	if(!pnes_stats_init())
	{
		goto cleanup;
	}
#endif

	pnes->mapper_id = 0;
	pnes->num_prg_banks = 1;

	pnes->jit_find_branch = (void *)jit_find_branch;
	pnes->jit_exit = (void *)jit_exit;
	pnes->jit_exit_int_reason = (void *)jit_exit_int_reason;

	for(u32 i = 0; i < pnes_countof(pnes->jit_entry); ++i)
	{
		pnes->jit_entry[i] = (void *)jit_not_translated;
	}

	//
	// $0000-$1FFF: 2K of RAM, mapped 4 times (pages are 2K).
	//
	for(u32 addr = 0x0000; addr < 0x2000; addr += PAGE_SIZE)
	{
		pnes->page_table[pnes_page_idx(addr)].flags = (u64)(PAGE_FLAG_FIXED | PAGE_FLAG_VOLATILE);
		pnes->page_table[pnes_page_idx(addr)].io_read = 0;
		pnes->page_table[pnes_page_idx(addr)].io_write = 0;
		pnes->page_table[pnes_page_idx(addr)].data = pnes->ram;
	}

	for(u32 addr = 0x2000; addr < 0x4000; addr += PAGE_SIZE)
	{
		pnes->page_table[pnes_page_idx(addr)].flags = (u64)(PAGE_FLAG_FIXED | PAGE_FLAG_VOLATILE | PAGE_FLAG_IO_WRITE | PAGE_FLAG_IO_READ);
		pnes->page_table[pnes_page_idx(addr)].io_read = ppu_read_u8;
		pnes->page_table[pnes_page_idx(addr)].io_write = ppu_write_u8;
		pnes->page_table[pnes_page_idx(addr)].data = 0;
	}

	for(u32 addr = 0x6000; addr < 0x8000; addr += PAGE_SIZE)
	{
		pnes->page_table[pnes_page_idx(addr)].flags = (u64)(PAGE_FLAG_FIXED | PAGE_FLAG_VOLATILE);
		pnes->page_table[pnes_page_idx(addr)].io_read = 0;
		pnes->page_table[pnes_page_idx(addr)].io_write = 0;
		pnes->page_table[pnes_page_idx(addr)].data = pnes->ex_ram + (addr - 0x6000);
	}

	if(!io_initialize())
	{
		pnes_errorf("Unable to initialize IO-subsystem...\n");
		goto cleanup;
	}

	return true;

cleanup:
	if(alloc)
	{
		if(pnes->exec)
		{
			pheap_destroy(pnes->exec);
		}
		pheap_destroy(alloc);
	}
	return false;
}

void pnes_set_on_frame_callback(pnes_on_frame cb, void *context)
{
	pnes->on_frame_callback = cb;
	pnes->on_frame_context = context;
}

void pnes_set_pad(int pad, u8 buttons)
{
	if(0 == pad)
		pnes->pad_input_0 = buttons;
}

void pnes_dump(void)
{
	u32 i = 0;
	decode_t d;
	const char *disasm = decode_at_get_disasm(&d, pnes->pc);
	printf("[CPU] %04X: ", pnes->pc);

	for(i = 0; i < 3; ++i)
	{
		if(i < d.size)
		{
			printf("%02X ", pnes_read_u8((u16)(pnes->pc + i)));
		}
		else
		{
			printf("   ");
		}
	}

	printf("%s", disasm);

	if(strlen(disasm) < 12)
	{
		for(i = 0; i < 12 - strlen(disasm); ++i)
		{
			putchar(' ');
		}
	}
	printf(" ; A: %02X, X: %02X, Y: %02X, SP: %04X, P: %02X (CLOCKS %lld)\n",
		pnes->a, pnes->x, pnes->y, 0x100 | pnes->sp, pnes->status,
		(long long)pnes->cpuclk);
}

#pragma pack(push, 1)
typedef struct ines_header
{
	u32 magic;
	u8 prg_banks; // 0x4000
	u8 chr_banks; // 0x2000
	struct
	{
		u8 mirroring : 1;
		u8 has_prg_ram : 1;
		u8 trainer_data : 1;
		u8 ignore_mirror : 1;
		u8 low_mapper : 4;
	};
	struct
	{
		u8 vs_unisystem : 1;
		u8 playchoice_10 : 1;
		u8 version : 2;
		u8 hi_mapper : 4;
	};
	union
	{
		struct
		{
			u8 prg_ram_size;
			struct
			{
				u8 tv_system : 1;
				u8 reserved : 7;
			};
			u8 unofficial; // meh, doesnt seem to be used ever...
			u8 padding[5];
		} ines1;

		struct
		{
			struct
			{
				u8 mapper_ex : 4;
				u8 sub_mapper : 4;
			};

			u8 todo[7];
		} ines2;
	};
}
ines_header_t;
#pragma pack(pop)

#define INES_MAGIC 0x1A53454E // Endian specific, but then again, so is x64... ;)
#define INES_ROM_BLOCK_SIZE 0x4000
#define INES_CHR_BLOCK_SIZE 0x2000

bool pnes_load_rom_mem(const void *data, size_t size)
{
	const ines_header_t * const h = data;
	const u8 *rom = (const u8 *)(h + 1);
	u32 actual_banks;
	u16 mapper;
	u8 sub_mapper = 0;

	pnes->is_powered = 0;

	if(size < sizeof(*h))
	{
		pnes_errorf("ROM image is too small to make sense...\n");
		return false;
	}

	if(INES_MAGIC != h->magic)
	{
		pnes_errorf("Unsupported file format.\n");
		return false;
	}

	if(h->trainer_data)
	{
		pnes_logf("Oh, never saw a ROM with trainer data. This probably wont work properly.");
		rom += 0x200;
		// TODO XXX : 512-byte trainer at $7000-$71FF (stored before PRG data)
	}

	mapper = (h->hi_mapper << 4) | h->low_mapper;

	if(2 == h->version)
	{
		mapper |= (((u16)h->ines2.mapper_ex) << 8);
		sub_mapper = h->ines2.sub_mapper;
	}
	else
	{
		if(!h->has_prg_ram)
		{
			pnes_logf("TODO - Disable PRG ram...\n");
		}
		else
		{
			// todo check how much it uses, if > 0x2000 fail.
		}
	}

	actual_banks = h->prg_banks + (h->prg_banks & 1);

	if((actual_banks * INES_ROM_BLOCK_SIZE) > sizeof(pnes->rom))
	{
		pnes_errorf("Too many PRG banks. Failing...\n");
		pnes_errorf("Rebuild with more PRG banks.\n");
		return false;
	}

	if((h->chr_banks * INES_CHR_BLOCK_SIZE) > (CHR_PAGE_SIZE * CHR_MAX_BANKS))
	{
		pnes_errorf("Too many CHR banks. Failing...\n");
		pnes_errorf("Rebuild with more CHR banks.\n");
		return false;
	}

	if(size < (sizeof(*h) + (h->prg_banks * INES_ROM_BLOCK_SIZE) + (h->chr_banks * INES_CHR_BLOCK_SIZE)))
	{
		pnes_errorf("Disk image is smaller than the header suggests. Fix the header\n");
		return false;
	}
	//
	// TODO : Remove pnes->rom? Why do we need it?
	//
	memcpy(pnes->rom, rom, (INES_ROM_BLOCK_SIZE * h->prg_banks));

	if(h->prg_banks & 0x01)
	{
		//
		// If there is an uneven amount of ROM-banks, just repeat the last one again. Probably makes sense.
		//
		memcpy(pnes->rom + (INES_ROM_BLOCK_SIZE * h->prg_banks),
			rom + (INES_ROM_BLOCK_SIZE * (h->prg_banks - 1)),
			INES_ROM_BLOCK_SIZE);
	}

	memcpy(pnes->chr, rom + (INES_ROM_BLOCK_SIZE * h->prg_banks), INES_CHR_BLOCK_SIZE * h->chr_banks);

	if(!mapper_initialize(mapper, sub_mapper))
	{
		return false;
	}

	mapper_set_mirroring(h->mirroring ? mirroring_vertical : mirroring_horizontal);

	emu_power();
	ppu_power();

	return true;
}

bool pnes_load_rom(const char *filename)
{
	bool rc = false;
	u8 *data = NULL;
	FILE *fp = fopen(filename, "rb");

	size_t size;

	pnes->is_powered = 0;

	if(NULL == fp)
	{
		return false;
	}

	fseek(fp, 0, SEEK_END);
	size = (size_t)ftell(fp);
	fseek(fp, 0, SEEK_SET);

	if(NULL == (data = malloc(size)))
	{
		pnes_errorf("Unable to allocate data for ROM image (while parsing it...)\n");
		goto cleanup;
	}

	if(size != fread(data, 1, size, fp))
	{
		pnes_errorf("Unable to read ROM content\n");
		goto cleanup;
	}
		
	rc = pnes_load_rom_mem(data, size);
cleanup:
	if(fp)
	{
		fclose(fp);
	}

	if(data)
	{
		free(data);
	}

	return rc;
}

bool pnes_emu_step(void)
{
	if(!pnes->is_powered)
	{
		pnes_errorf("Cant step if it is not powered.\n");
		return false;
	}
	emu_step();
	return true;
}

bool pnes_emu_run_frame(void)
{
	if(!pnes->is_powered)
	{
		pnes_errorf("Cant emulate frame if it is not powered.\n");
		return false;	
	}

	for(;;)
	{
		emu_step();
		if(pnes->intclk <= 0)
		{
			ppu_raise_nmi();
			break;
		}
	}

	PNES_STAT(pnes_stats->frames++);
	return true;
}

bool pnes_jit_run_frame(void)
{
	if(!pnes->is_powered)
	{
		pnes_errorf("Cant emulate frame if it is not powered.\n");
		return false;	
	}

	for(;;)
	{
		u32 rc = jit_exec();

		if(JIT_EXIT_INFINITE_LOOP == rc)
		{
			// printf("FFWD...\n");
			ppu_ffwd_nmi();
			break;
		}
		else if(JIT_EXIT_INTERRUPT == rc)
		{
			// printf("INT at 0x%04X (%lld)...\n", pnes->pc, pnes->cpuclk);
			ppu_raise_nmi();
			break;
		}
		else
		{
			pnes_fatal("Fix exit: 0x%08X\n", rc);
		}
	}
	PNES_STAT(pnes_stats->frames++);
	return true;
}
