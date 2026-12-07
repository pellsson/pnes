#include "pnes.h"
#include "mapper.h"
#include "emulator.h"
#include "io.h"
#include "decode.h"
#include "ppu.h"
#include "md5.h"
#include "sha1.h"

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

	// Kept so jit_clear_all can recreate the exec heap on ROM load (caller owns it).
	pnes->exec_alloc_config = (void *)exec_alloc;

#ifdef PNES_STATS
	if(!pnes_stats_init())
	{
		goto cleanup;
	}
#endif

	pnes->mapper_id = 0;
	pnes->num_prg_banks = 2; // 32K until a ROM is loaded (the tests load one by hand)

	pnes->jit_find_branch = (void *)jit_find_branch;
	pnes->jit_exit = (void *)jit_exit;
	pnes->jit_exit_int_reason = (void *)jit_exit_int_reason;

	for(u32 i = 0; i < pnes_countof(pnes->jit_entry); ++i)
	{
		pnes->jit_entry[i] = (void *)jit_not_translated;
	}
	pnes->jit_entry_bank = 0xFF; // no bank variants mapped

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

void pnes_set_start_of_frame_callback(pnes_on_frame cb, void *context)
{
	pnes->start_of_frame_callback = cb;
	pnes->start_of_frame_context = context;
}

void pnes_set_end_of_frame_callback(pnes_on_frame cb, void *context)
{
	pnes->end_of_frame_callback = cb;
	pnes->end_of_frame_context = context;
}

void pnes_set_input(u8 controller_id, u8 value)
{
	switch(controller_id)
	{
		case 0: pnes->pad_input_0 = value; break;
		case 1: pnes->pad_input_1 = value; break;
		default: break;
	}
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

	// New ROM: drop the old ROM's translations (snapshots keep them, ROM loads don't).
	jit_clear_all();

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
	// ROM identity hash (matches FCEUX): MD5 over trainer + PRG + CHR, i.e. the file after
	// the 16-byte iNES header. Used to validate FM2 movies against the loaded ROM.
	//
	{
		MD5_CTX md5;
		const u8 *hashed = (const u8 *)(h + 1);
		unsigned long n = (unsigned long)((h->trainer_data ? 0x200 : 0)
			+ (h->prg_banks * INES_ROM_BLOCK_SIZE) + (h->chr_banks * INES_CHR_BLOCK_SIZE));
		MD5_Init(&md5);
		MD5_Update(&md5, hashed, n);
		MD5_Final(pnes->rom_md5, &md5);
	}

	//
	// BizHawk movies name their ROM by the SHA-1 of the whole file, header included, so the same
	// game dumped with another header has another one. Kept here: the file as it is, the file
	// with a plain iNES header (flags 6 and the mapper bits of flags 7, the rest zero), and the
	// file without its header.
	//
	{
		const u8 *bytes = data;
		u8 plain[sizeof(*h)] = { 0 };
		memcpy(plain, bytes, 7);
		plain[7] = bytes[7] & 0xF0;
		sha1(NULL, 0, bytes, size, pnes->rom_sha1);
		sha1(plain, sizeof(plain), bytes + sizeof(*h), size - sizeof(*h), pnes->rom_sha1 + 20);
		sha1(NULL, 0, bytes + sizeof(*h), size - sizeof(*h), pnes->rom_sha1 + 40);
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

	// Translations are kept per 16K bank, with one domain reserved for bank independent code.
	if(actual_banks >= 0x7F)
	{
		pnes_errorf("Too many PRG banks for the JIT (%u, max 126).\n", actual_banks);
		return false;
	}
	pnes->num_prg_banks = (u8)actual_banks;
	pnes->num_chr_banks = h->chr_banks; // 0: 8K CHR RAM

	if(!mapper_initialize(mapper, sub_mapper))
	{
		return false;
	}

	mapper_set_mirroring(h->mirroring ? mirroring_vertical : mirroring_horizontal);

	//
	// Loading a ROM cancels any in-progress replay (its recording is tied to the old ROM).
	// pnes_play_recording reinstalls the callback afterwards if the caller wants it.
	//
	pnes->start_of_frame_callback = NULL;
	pnes->start_of_frame_context = NULL;
	pnes->replay_frame = 0;

	pnes_power_on();

	return true;
}

//
// Power cycle: volatile memory cleared (a clean, reproducible start, needed for deterministic
// replay), CPU and PPU restarted. Translations are kept; they only depend on the ROM.
//
void pnes_power_on(void)
{
	memset(pnes->ram, 0, sizeof(pnes->ram));
	memset(pnes->ex_ram, 0, sizeof(pnes->ex_ram));
	memset(pnes->chr_ram, 0, sizeof(pnes->chr_ram));
	memset(&pnes->ppu, 0, sizeof(pnes->ppu));

	mapper_power(); // before the reset vector is read
	emu_power();
	ppu_power();
}

// Soft reset (the console's reset button): CPU and PPU restart, memory is kept.
void pnes_reset(void)
{
	emu_reset();
	ppu_reset();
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

// Size of the saved prefix: everything before the save_state_offset marker.
#define PNES_SAVE_SIZE pnes_offsetof(pnes_state_t, save_state_offset)

pnes_snapshot_t *pnes_snapshot_create(void)
{
	pnes_snapshot_t *s = malloc(sizeof(u32) + PNES_SAVE_SIZE);
	if(s)
	{
		s->size = PNES_SAVE_SIZE;
	}
	return s;
}

void pnes_snapshot_save(pnes_snapshot_t *out)
{
	out->size = PNES_SAVE_SIZE;
	memcpy(out->data, pnes, PNES_SAVE_SIZE); // the saved prefix starts at offset 0.
}

bool pnes_snapshot_load(const pnes_snapshot_t *in)
{
	if(in->size != PNES_SAVE_SIZE)
	{
		pnes_errorf("Snapshot size mismatch (%u != %u); incompatible build.\n",
			in->size, (u32)PNES_SAVE_SIZE);
		return false;
	}
	// Overwrites only the saved prefix; the suffix (pointers/JIT/ROM) stays valid.
	memcpy(pnes, in->data, PNES_SAVE_SIZE);
	mapper_restore(); // page tables from the restored mapper registers
	return true;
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

static void dispatch_start_of_frame(void)
{
	if(pnes->start_of_frame_callback)
	{
		pnes->start_of_frame_callback(pnes, pnes->start_of_frame_context);
	}
}

bool pnes_emu_run_frame(void)
{
	if(!pnes->is_powered)
	{
		pnes_errorf("Cant emulate frame if it is not powered.\n");
		return false;
	}

	dispatch_start_of_frame();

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

//
// Exact timing: the JIT stopped in front of a segment that may not fit in what is left of
// the frame (or in a loop that only waits). The interpreter runs the last instructions, so
// the frame ends on the instruction an interpreter frame ends on.
//
static void jit_exact_frame_end(bool idle_loop)
{
	if(idle_loop && (pnes->intclk > 0))
	{
		// One turn of the loop, then all the others at once.
		const u16 pc = pnes->pc;
		const s32 before = pnes->intclk;
		emu_step();
		const s32 turn = before - pnes->intclk;

		if((pc == pnes->pc) && (turn > 0) && (pnes->intclk > 0))
		{
			const s64 clocks = (((s64)pnes->intclk + turn - 1) / turn) * turn;
			pnes->cpuclk += clocks;
			pnes->emuclk += clocks;
			pnes->intclk -= (s32)clocks;
		}
	}
	while(pnes->intclk > 0)
	{
		emu_step();
	}
	emu_sync_from_status();
}

bool pnes_jit_run_frame(void)
{
	if(!pnes->is_powered)
	{
		pnes_errorf("Cant emulate frame if it is not powered.\n");
		return false;
	}

	dispatch_start_of_frame();

	for(;;)
	{
		u32 rc = jit_exec();

		if((JIT_EXIT_INFINITE_LOOP == rc) && !pnes->jit_exact_timing)
		{
			// printf("FFWD...\n");
			emu_sync_to_status(); // the NMI pushes it
			ppu_ffwd_nmi();
			break;
		}
		else if((JIT_EXIT_INTERRUPT == rc) || (JIT_EXIT_INFINITE_LOOP == rc))
		{
			// printf("INT at 0x%04X (%lld)...\n", pnes->pc, pnes->cpuclk);
			emu_sync_to_status(); // the NMI pushes it
			if(pnes->jit_exact_timing)
			{
				jit_exact_frame_end(JIT_EXIT_INFINITE_LOOP == rc);
			}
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

void pnes_jit_set_exact_timing(bool on)
{
	if((0 != pnes->jit_exact_timing) != on)
	{
		pnes->jit_exact_timing = on ? 1 : 0;
		jit_clear_all();
	}
}
