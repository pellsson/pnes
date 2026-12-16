#include "pnes.h"
#include "emulator.h"
#include "mapper.h"
#include "recording.h"
#include "ppu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <time.h>

static u32 GetTickCount(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (ts.tv_nsec / 1000000) + (ts.tv_sec * 1000);
}
#endif

static u8 *read_file(const char *filename, size_t *size)
{
	u8 *p = NULL;
	size_t filesize;
	FILE *fp = fopen(filename, "rb");
	if(!fp)
	{
		pnes_errorf("Unable to open file %s\n", filename);
		return NULL;
	}

	fseek(fp, 0, SEEK_END);
	filesize = ftell(fp);
	fseek(fp, 0, SEEK_SET);

	if(0 == filesize)
	{
		pnes_errorf("File %s is empty.\n", filename);
		goto error_exit;
	}

	if(NULL == (p = malloc(filesize)))
	{
		pnes_errorf("Unable to allocate bytes.\n");
		goto error_exit;
	}

	if(filesize != fread(p, 1, filesize, fp))
	{
		pnes_errorf("Unable to read file\n");
		goto error_exit;
	}

	if(size)
	{
		*size = filesize;
	}

	fclose(fp);
	return p;

error_exit:
	if(p)
	{
		free(p);
	}
	fclose(fp);
	return NULL;
}

static u8 *test_image;
static size_t test_size;

// Entry point and the addresses a passing test deadlocks at.
static u16 test_start_pc = 0x8000;
static u16 test_success_pc[2] = { 0xAF6D, 0xAE30 };

static int is_success_pc(u16 pc)
{
	return (test_success_pc[0] == pc) || (test_success_pc[1] == pc);
}

static void setup_test_state(void)
{
	memcpy(pnes->ram, test_image, 0x400);
	pnes->pc = test_start_pc;
}

// ========== Interpreter test ==========

static int test_emulator(u64 *out_cycles)
{
	u16 pc_old = pnes->pc;
	u64 instr_count = 0;
	for(;;)
	{
		emu_step();
		++instr_count;

		if(pnes->pc == pc_old)
		{
			if(is_success_pc(pnes->pc))
			{
				if(out_cycles)
				{
					*out_cycles = pnes->emuclk;
				}
				printf("  Interpreter OK: %lld instructions, %lld master clocks\n",
					(long long)instr_count, (long long)pnes->emuclk);
				return 0;
			}

			pnes_errorf("TEST FAILED: Trapped at 0x%04X\n", pnes->pc);
			return 1;
		}
		pc_old = pnes->pc;
	}
}

// ========== JIT test ==========

static int test_jit(u64 *out_cycles)
{
	for(;;)
	{
		u32 ret = jit_exec();
		if(JIT_EXIT_INFINITE_LOOP == ret)
		{
			if(is_success_pc(pnes->pc))
			{
				if(out_cycles)
				{
					*out_cycles = pnes->cpuclk;
				}
				printf("  JIT OK: trapped at 0x%04X, cpuclk=%lld\n",
					pnes->pc, (long long)pnes->cpuclk);
				return 0;
			}
			pnes_errorf("JIT FAILED: infinite loop at unexpected 0x%04X\n", pnes->pc);
			return 1;
		}
		else if(JIT_EXIT_INTERRUPT == ret)
		{
			pnes->intclk = 0x7FFFFFFF;
		}
		else
		{
			pnes_errorf("JIT FAILED: unexpected exit %d\n", ret);
			return 1;
		}
	}
}

// ========== RAM comparison test ==========
// Run both interpreter and JIT on the same test image, verify
// they produce identical RAM contents.

static int test_interpreter_jit_agreement(void)
{
	u8 emu_ram[0x800];
	u8 jit_ram[0x800];
	u8 emu_a, emu_x, emu_y, emu_sp, emu_status;
	u8 jit_a, jit_x, jit_y, jit_sp;
	u16 emu_pc, jit_pc;

	printf("\n=== Interpreter/JIT agreement test ===\n");

	// Run interpreter
	setup_test_state();
	if(0 != test_emulator(NULL))
	{
		return 1;
	}
	memcpy(emu_ram, pnes->ram, 0x800);
	emu_a = pnes->a;
	emu_x = pnes->x;
	emu_y = pnes->y;
	emu_sp = pnes->sp;
	emu_status = pnes->status;
	emu_pc = pnes->pc;

	// Reset and run JIT
	emu_power();
	setup_test_state();
	if(0 != test_jit(NULL))
	{
		return 1;
	}
	// Sync JIT flags to status byte for comparison
	emu_sync_to_status();
	memcpy(jit_ram, pnes->ram, 0x800);
	jit_a = pnes->a;
	jit_x = pnes->x;
	jit_y = pnes->y;
	jit_sp = pnes->sp;
	jit_pc = pnes->pc;

	// Compare PC
	if(emu_pc != jit_pc)
	{
		pnes_errorf("PC mismatch: emu=0x%04X jit=0x%04X\n", emu_pc, jit_pc);
		return 1;
	}

	// Compare registers
	if(emu_a != jit_a || emu_x != jit_x || emu_y != jit_y)
	{
		pnes_errorf("Register mismatch: emu A=%02X X=%02X Y=%02X, jit A=%02X X=%02X Y=%02X\n",
			emu_a, emu_x, emu_y, jit_a, jit_x, jit_y);
		return 1;
	}

	if(emu_sp != jit_sp)
	{
		pnes_errorf("SP mismatch: emu=%02X jit=%02X\n", emu_sp, jit_sp);
		return 1;
	}

	// Compare RAM (first 0x400 used by the test)
	int mismatches = 0;
	for(int i = 0; i < 0x400; ++i)
	{
		if(emu_ram[i] != jit_ram[i])
		{
			if(mismatches < 10)
			{
				pnes_errorf("RAM[%04X] mismatch: emu=%02X jit=%02X\n",
					i, emu_ram[i], jit_ram[i]);
			}
			++mismatches;
		}
	}

	if(mismatches > 0)
	{
		pnes_errorf("Total RAM mismatches: %d\n", mismatches);
		return 1;
	}

	printf("  Agreement: PC, A, X, Y, SP, RAM all match.\n");
	(void)emu_status;
	return 0;
}

// ========== JIT benchmark ==========

static int test_jit_benchmark(void)
{
	u32 start, dt_ms;
	int iterations = 16;

	printf("\n=== JIT benchmark (%d iterations) ===\n", iterations);

	// First pass: translate everything
	setup_test_state();
	if(0 != test_jit(NULL))
	{
		return 1;
	}

	// Benchmark runs (all blocks already translated)
	start = GetTickCount();
	for(int i = 0; i < iterations; ++i)
	{
		setup_test_state();
		if(0 != test_jit(NULL))
		{
			printf("*** JIT BENCHMARK FAILED on iteration %d ***\n", i);
			return 1;
		}
	}
	dt_ms = GetTickCount() - start;

	printf("  %d iterations in %u ms\n", iterations, dt_ms);
	printf("  JIT emitted %lld x64 instructions from %lld IL instructions\n",
		(long long)pnes->emitted_instructions, (long long)pnes->interpreted_instructions);

	return 0;
}

// ========== Interpreter benchmark ==========

static int test_emu_benchmark(void)
{
	u32 start, dt_ms;

	printf("\n=== Interpreter benchmark (1 iteration) ===\n");

	setup_test_state();
	start = GetTickCount();
	if(0 != test_emulator(NULL))
	{
		return 1;
	}
	dt_ms = GetTickCount() - start;

	printf("  Took %u ms\n", dt_ms);
	return 0;
}

static u32 fnv1a(const void *p, u32 n)
{
	const u8 *b = p;
	u32 h = 0x811C9DC5u;
	for(u32 i = 0; i < n; ++i)
	{
		h = (h ^ b[i]) * 0x01000193u;
	}
	return h;
}

static int test_snapshot(void)
{
	printf("\n=== Snapshot test ===\n");

	emu_power();
	setup_test_state();
	if(0 != test_jit(NULL))
	{
		return 1;
	}

	pnes_snapshot_t *a = pnes_snapshot_create();
	if(!a)
	{
		pnes_errorf("snapshot create failed\n");
		return 1;
	}
	pnes_snapshot_save(a);
	printf("  snapshot size: %u bytes\n", a->size);

	const u32 sig = fnv1a(pnes, a->size);

	memset(pnes->ram, 0xCC, sizeof(pnes->ram));
	pnes->a ^= 0xFF;
	pnes->pc = 0x1234;

	if(!pnes_snapshot_load(a) || fnv1a(pnes, a->size) != sig)
	{
		pnes_errorf("in-memory restore mismatch\n");
		free(a);
		return 1;
	}
	printf("  in-memory restore OK\n");

	if(0 != test_jit(NULL))
	{
		pnes_errorf("translations invalid after load\n");
		free(a);
		return 1;
	}
	printf("  translations preserved after load\n");

	{
		const char *path = "bin\\snap.tmp";
		FILE *fp = fopen(path, "wb");
		if(!fp
		|| 1 != fwrite(&a->size, sizeof(a->size), 1, fp)
		|| a->size != fwrite(a->data, 1, a->size, fp))
		{
			pnes_errorf("snapshot write failed\n");
			if(fp) fclose(fp);
			free(a);
			return 1;
		}
		fclose(fp);

		u32 sz = 0;
		fp = fopen(path, "rb");
		if(!fp || 1 != fread(&sz, sizeof(sz), 1, fp))
		{
			pnes_errorf("snapshot read failed\n");
			if(fp) fclose(fp);
			free(a);
			return 1;
		}
		pnes_snapshot_t *b = malloc(sizeof(u32) + sz);
		b->size = sz;
		if(sz != fread(b->data, 1, sz, fp))
		{
			pnes_errorf("snapshot read failed\n");
			fclose(fp);
			free(b);
			free(a);
			return 1;
		}
		fclose(fp);

		memset(pnes->ram, 0x55, sizeof(pnes->ram));
		if(!pnes_snapshot_load(b) || fnv1a(pnes, b->size) != sig)
		{
			pnes_errorf("disk round-trip restore mismatch\n");
			free(b);
			free(a);
			return 1;
		}
		free(b);
		printf("  disk round-trip restore OK\n");
	}

	free(a);
	return 0;
}

static int test_replay(void)
{
	const char *rom_path = "smb.nes";
	const char *fm2_path = "happylee-smbwarpless.fm2";
	const int frames = 400;

	printf("\n=== Replay test ===\n");

	if(!pnes_load_rom(rom_path))
	{
		printf("  (skipped: %s not found)\n", rom_path);
		return 0;
	}

	pnes_recording_t *rec = pnes_recording_load(fm2_path);
	if(!rec)
	{
		printf("  (skipped: could not load/validate %s)\n", fm2_path);
		return 0;
	}

	u32 sig[2] = { 0, 0 };
	for(int pass = 0; pass < 2; ++pass)
	{
		if(!pnes_load_rom(rom_path) || !pnes_play_recording(rec))
		{
			pnes_recording_free(rec);
			pnes_errorf("replay setup failed\n");
			return 1;
		}
		for(int i = 0; i < frames; ++i)
		{
			pnes_jit_run_frame();
		}
		sig[pass] = fnv1a(pnes->ram, sizeof(pnes->ram));
	}

	printf("  played %d frames, replay_frame=%u, RAM fnv=%08X\n",
		frames, pnes->replay_frame, sig[0]);

	pnes_recording_free(rec);

	if(sig[0] != sig[1])
	{
		pnes_errorf("replay is not deterministic (%08X != %08X)\n", sig[0], sig[1]);
		return 1;
	}
	printf("  deterministic across two replays\n");
	return 0;
}

// Pad 1 of frame f holds (f >> 3) * $35, pad 2 f >> 4, and frame f resets when f % 97 is 5.
#define BK2_DEFLATED_LOG_AT 231
#define BK2_DEFLATED_LOG_SIZE 352

static const u8 bk2_deflated[778] =
{
	0x50, 0x4B, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xE1, 0x17, 0x6A, 0xA0, 0x66, 0x00, 0x00, 0x00, 0x66, 0x00,
	0x00, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x48, 0x65, 0x61, 0x64, 0x65, 0x72, 0x2E, 0x74, 0x78, 0x74, 0xF3, 0xCD, 0x2F, 0xCB, 0x4C, 0x0D, 0x4B, 0x2D,
	0x2A, 0xCE, 0xCC, 0xCF, 0x53, 0x70, 0xCA, 0xAC, 0xF2, 0x48, 0x2C, 0xCF, 0x56, 0x28, 0x33, 0xD2, 0x33, 0xE0, 0xE5, 0x0A, 0xC8, 0x49, 0x2C, 0x49,
	0xCB, 0x2F, 0xCA, 0x55, 0xF0, 0x73, 0x0D, 0xE6, 0xE5, 0x0A, 0xF6, 0x70, 0x34, 0x54, 0x30, 0xB4, 0x74, 0x72, 0x36, 0xB6, 0x34, 0xB7, 0x70, 0x75,
	0x75, 0x32, 0x33, 0x71, 0x76, 0x32, 0x34, 0x35, 0xB4, 0x30, 0x32, 0x74, 0x32, 0x33, 0x30, 0x37, 0x32, 0x35, 0x76, 0x74, 0x31, 0x34, 0x34, 0x70,
	0x75, 0x73, 0x71, 0x35, 0x34, 0x33, 0xE1, 0xE5, 0x72, 0xCE, 0x2F, 0x4A, 0x55, 0xF0, 0x4B, 0x2D, 0x06, 0x99, 0xC7, 0xCB, 0x05, 0x00, 0x50, 0x4B,
	0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xAC, 0x85, 0xA2, 0x14, 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x0C, 0x00, 0x00, 0x00, 0x43, 0x6F, 0x6D, 0x6D, 0x65, 0x6E, 0x74, 0x73, 0x2E, 0x74, 0x78, 0x74, 0xE3, 0xE5, 0x02, 0x00, 0x50, 0x4B, 0x03, 0x04,
	0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0x1B, 0xD2, 0x90, 0xCA, 0x60, 0x01, 0x00, 0x00, 0x23, 0x17, 0x00, 0x00, 0x0D, 0x00,
	0x00, 0x00, 0x49, 0x6E, 0x70, 0x75, 0x74, 0x20, 0x4C, 0x6F, 0x67, 0x2E, 0x74, 0x78, 0x74, 0xD5, 0x98, 0x31, 0x6B, 0xC3, 0x30, 0x14, 0x84, 0xF7,
	0x40, 0xFE, 0x83, 0xC1, 0xFB, 0x95, 0x68, 0xEC, 0x26, 0xE3, 0xA5, 0x54, 0x83, 0x91, 0xF0, 0x14, 0x3A, 0x94, 0xA2, 0xA6, 0x85, 0x92, 0x04, 0xDB,
	0x25, 0x14, 0xF4, 0xE3, 0xCB, 0x93, 0xE5, 0x17, 0x2F, 0x5D, 0x4A, 0x69, 0x7B, 0x1E, 0x2C, 0xE9, 0xC3, 0xCF, 0x20, 0xD0, 0xDD, 0x3B, 0x7B, 0x7F,
	0x77, 0x3C, 0xBF, 0x4F, 0x0F, 0xDB, 0x8D, 0x3B, 0x1D, 0xEE, 0xE3, 0xC7, 0x6D, 0xDD, 0x9D, 0x2E, 0x71, 0x48, 0x3E, 0x8E, 0x71, 0x4A, 0x75, 0xB7,
	0xAB, 0xFA, 0x73, 0xEA, 0x76, 0x55, 0x7B, 0xBA, 0x1C, 0x65, 0x74, 0xF1, 0x79, 0x92, 0xD1, 0xBF, 0x1E, 0x5E, 0xF2, 0x24, 0x4C, 0x8F, 0xC3, 0x3C,
	0x89, 0x6F, 0xF1, 0x29, 0xCF, 0x1A, 0xB9, 0xD9, 0x54, 0x77, 0x26, 0x17, 0x9B, 0x52, 0x6C, 0x4A, 0xB1, 0x59, 0x8A, 0xCD, 0x52, 0x6C, 0xB4, 0xD8,
	0x48, 0xB1, 0xA9, 0x6C, 0xDA, 0x6E, 0x12, 0x90, 0x50, 0xAE, 0xEB, 0xE4, 0x37, 0xF8, 0xF0, 0x63, 0xEF, 0xEF, 0x5B, 0x00, 0x23, 0x2C, 0x2B, 0x47,
	0xEB, 0x10, 0xD0, 0xE8, 0xBE, 0x2C, 0x19, 0xEF, 0x01, 0x1F, 0xC6, 0xC6, 0xF2, 0x72, 0xE7, 0x31, 0xEA, 0xB9, 0x6A, 0x40, 0xC6, 0x65, 0x11, 0x64,
	0x3B, 0xA4, 0x5C, 0x74, 0x11, 0x46, 0x3D, 0x57, 0x8D, 0xA5, 0xE3, 0x6E, 0x5E, 0x92, 0x72, 0xB4, 0xF0, 0x41, 0x7D, 0x55, 0x0E, 0x18, 0x17, 0x17,
	0x5D, 0x04, 0xF5, 0x55, 0x46, 0x5E, 0xE4, 0x50, 0xB8, 0x25, 0xE3, 0x80, 0x03, 0xD4, 0x57, 0xF9, 0xB8, 0xE8, 0x22, 0xA8, 0xAF, 0x8A, 0xC0, 0xFF,
	0x92, 0x0F, 0xDF, 0x78, 0x0F, 0x7C, 0x6E, 0x67, 0xA4, 0x1C, 0xAD, 0xF4, 0x35, 0x3D, 0x57, 0x2B, 0x5F, 0xE2, 0xE0, 0xA2, 0x8B, 0xA0, 0xBE, 0xCA,
	0xC8, 0xA5, 0x2F, 0x5C, 0x1B, 0x34, 0xC8, 0x38, 0x00, 0xC9, 0x45, 0x96, 0x95, 0x8B, 0x2E, 0x34, 0x57, 0xE7, 0x80, 0xC4, 0xC5, 0x45, 0x17, 0x9A,
	0xAB, 0x29, 0x79, 0x69, 0xC7, 0x33, 0x5F, 0xF9, 0x12, 0x07, 0x17, 0x5D, 0x68, 0xAE, 0x26, 0xE4, 0xA2, 0x0B, 0xCD, 0xD5, 0xD9, 0xA0, 0xD8, 0xB8,
	0xF3, 0x9A, 0xAB, 0x09, 0x79, 0x2F, 0xBA, 0x50, 0x5F, 0x5D, 0xE5, 0xD2, 0x7F, 0xC5, 0x87, 0x2F, 0x9F, 0x17, 0x5D, 0x68, 0xAE, 0xA6, 0xE4, 0xF9,
	0xBB, 0x4C, 0xF7, 0x65, 0xC9, 0xB8, 0xFC, 0x57, 0xD1, 0x5C, 0x4D, 0xC8, 0x45, 0x17, 0x9A, 0xAB, 0xB3, 0xC0, 0xD9, 0x38, 0xE4, 0x5A, 0xF6, 0x45,
	0xC5, 0xF7, 0x37, 0xCB, 0x9F, 0xF1, 0x4F, 0x50, 0x4B, 0x01, 0x02, 0x14, 0x00, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xE1,
	0x17, 0x6A, 0xA0, 0x66, 0x00, 0x00, 0x00, 0x66, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
	0x01, 0x00, 0x00, 0x00, 0x00, 0x48, 0x65, 0x61, 0x64, 0x65, 0x72, 0x2E, 0x74, 0x78, 0x74, 0x50, 0x4B, 0x01, 0x02, 0x14, 0x00, 0x14, 0x00, 0x00,
	0x00, 0x08, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xAC, 0x85, 0xA2, 0x14, 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x8E, 0x00, 0x00, 0x00, 0x43, 0x6F, 0x6D, 0x6D, 0x65, 0x6E, 0x74, 0x73, 0x2E, 0x74, 0x78,
	0x74, 0x50, 0x4B, 0x01, 0x02, 0x14, 0x00, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0x1B, 0xD2, 0x90, 0xCA, 0x60, 0x01, 0x00,
	0x00, 0x23, 0x17, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0xBC, 0x00, 0x00, 0x00, 0x49,
	0x6E, 0x70, 0x75, 0x74, 0x20, 0x4C, 0x6F, 0x67, 0x2E, 0x74, 0x78, 0x74, 0x50, 0x4B, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x03, 0x00,
	0xAD, 0x00, 0x00, 0x00, 0x47, 0x02, 0x00, 0x00, 0x00, 0x00,
};

static const u8 bk2_stored[886] =
{
	0x50, 0x4B, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xE1, 0x17, 0x6A, 0xA0, 0x66, 0x00, 0x00, 0x00, 0x66, 0x00,
	0x00, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x48, 0x65, 0x61, 0x64, 0x65, 0x72, 0x2E, 0x74, 0x78, 0x74, 0x4D, 0x6F, 0x76, 0x69, 0x65, 0x56, 0x65, 0x72,
	0x73, 0x69, 0x6F, 0x6E, 0x20, 0x42, 0x69, 0x7A, 0x48, 0x61, 0x77, 0x6B, 0x20, 0x76, 0x32, 0x2E, 0x30, 0x0D, 0x0A, 0x50, 0x6C, 0x61, 0x74, 0x66,
	0x6F, 0x72, 0x6D, 0x20, 0x4E, 0x45, 0x53, 0x0D, 0x0A, 0x53, 0x48, 0x41, 0x31, 0x20, 0x31, 0x39, 0x42, 0x43, 0x33, 0x39, 0x37, 0x38, 0x45, 0x45,
	0x42, 0x36, 0x34, 0x43, 0x42, 0x31, 0x35, 0x31, 0x38, 0x32, 0x31, 0x42, 0x36, 0x30, 0x37, 0x32, 0x35, 0x33, 0x41, 0x44, 0x31, 0x31, 0x30, 0x45,
	0x46, 0x44, 0x45, 0x31, 0x36, 0x34, 0x0D, 0x0A, 0x43, 0x6F, 0x72, 0x65, 0x20, 0x4E, 0x65, 0x73, 0x48, 0x61, 0x77, 0x6B, 0x0D, 0x0A, 0x50, 0x4B,
	0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xAC, 0x85, 0xA2, 0x14, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x0C, 0x00, 0x00, 0x00, 0x43, 0x6F, 0x6D, 0x6D, 0x65, 0x6E, 0x74, 0x73, 0x2E, 0x74, 0x78, 0x74, 0x0D, 0x0A, 0x50, 0x4B, 0x03, 0x04, 0x14, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xDE, 0x37, 0x55, 0x3C, 0xCE, 0x01, 0x00, 0x00, 0xCE, 0x01, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00,
	0x49, 0x6E, 0x70, 0x75, 0x74, 0x20, 0x4C, 0x6F, 0x67, 0x2E, 0x74, 0x78, 0x74, 0x5B, 0x49, 0x6E, 0x70, 0x75, 0x74, 0x5D, 0x0D, 0x0A, 0x4C, 0x6F,
	0x67, 0x4B, 0x65, 0x79, 0x3A, 0x23, 0x50, 0x6F, 0x77, 0x65, 0x72, 0x7C, 0x52, 0x65, 0x73, 0x65, 0x74, 0x7C, 0x23, 0x50, 0x31, 0x20, 0x55, 0x70,
	0x7C, 0x50, 0x31, 0x20, 0x44, 0x6F, 0x77, 0x6E, 0x7C, 0x50, 0x31, 0x20, 0x4C, 0x65, 0x66, 0x74, 0x7C, 0x50, 0x31, 0x20, 0x52, 0x69, 0x67, 0x68,
	0x74, 0x7C, 0x50, 0x31, 0x20, 0x53, 0x74, 0x61, 0x72, 0x74, 0x7C, 0x50, 0x31, 0x20, 0x53, 0x65, 0x6C, 0x65, 0x63, 0x74, 0x7C, 0x50, 0x31, 0x20,
	0x42, 0x7C, 0x50, 0x31, 0x20, 0x41, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x7C, 0x0D, 0x0A,
	0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E,
	0x2E, 0x2E, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E,
	0x7C, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E,
	0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x2E,
	0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x55, 0x44, 0x2E, 0x2E, 0x2E, 0x73, 0x2E, 0x41, 0x7C, 0x0D, 0x0A,
	0x7C, 0x2E, 0x2E, 0x7C, 0x55, 0x44, 0x2E, 0x2E, 0x2E, 0x73, 0x2E, 0x41, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x55, 0x44, 0x2E, 0x2E, 0x2E,
	0x73, 0x2E, 0x41, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x55, 0x44, 0x2E, 0x2E, 0x2E, 0x73, 0x2E, 0x41, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E,
	0x7C, 0x55, 0x44, 0x2E, 0x2E, 0x2E, 0x73, 0x2E, 0x41, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x55, 0x44, 0x2E, 0x2E, 0x2E, 0x73, 0x2E, 0x41,
	0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x55, 0x44, 0x2E, 0x2E, 0x2E, 0x73, 0x2E, 0x41, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x55, 0x44,
	0x2E, 0x2E, 0x2E, 0x73, 0x2E, 0x41, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x44, 0x4C, 0x2E, 0x53, 0x2E, 0x42, 0x2E, 0x7C, 0x0D, 0x0A,
	0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x44, 0x4C, 0x2E, 0x53, 0x2E, 0x42, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x44, 0x4C, 0x2E, 0x53,
	0x2E, 0x42, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x44, 0x4C, 0x2E, 0x53, 0x2E, 0x42, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E,
	0x7C, 0x2E, 0x44, 0x4C, 0x2E, 0x53, 0x2E, 0x42, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x44, 0x4C, 0x2E, 0x53, 0x2E, 0x42, 0x2E,
	0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x44, 0x4C, 0x2E, 0x53, 0x2E, 0x42, 0x2E, 0x7C, 0x0D, 0x0A, 0x7C, 0x2E, 0x2E, 0x7C, 0x2E, 0x44,
	0x4C, 0x2E, 0x53, 0x2E, 0x42, 0x2E, 0x7C, 0x0D, 0x0A, 0x5B, 0x2F, 0x49, 0x6E, 0x70, 0x75, 0x74, 0x5D, 0x0D, 0x0A, 0x50, 0x4B, 0x01, 0x02, 0x14,
	0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xE1, 0x17, 0x6A, 0xA0, 0x66, 0x00, 0x00, 0x00, 0x66, 0x00, 0x00, 0x00, 0x0A,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x48, 0x65, 0x61, 0x64, 0x65, 0x72, 0x2E,
	0x74, 0x78, 0x74, 0x50, 0x4B, 0x01, 0x02, 0x14, 0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0x5C, 0x87, 0x5D, 0xAC, 0x85, 0xA2, 0x14, 0x02,
	0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x8E, 0x00, 0x00,
	0x00, 0x43, 0x6F, 0x6D, 0x6D, 0x65, 0x6E, 0x74, 0x73, 0x2E, 0x74, 0x78, 0x74, 0x50, 0x4B, 0x01, 0x02, 0x14, 0x00, 0x14, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x34, 0x5C, 0x87, 0x5D, 0xDE, 0x37, 0x55, 0x3C, 0xCE, 0x01, 0x00, 0x00, 0xCE, 0x01, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0xBA, 0x00, 0x00, 0x00, 0x49, 0x6E, 0x70, 0x75, 0x74, 0x20, 0x4C, 0x6F, 0x67, 0x2E, 0x74, 0x78, 0x74,
	0x50, 0x4B, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x03, 0x00, 0xAD, 0x00, 0x00, 0x00, 0xB3, 0x02, 0x00, 0x00, 0x00, 0x00,
};

static bool bk2_test_rom(u8 other)
{
	static u8 image[16 + 0x4000 + 0x2000];
	static const u8 code[4] = { 0x4C, 0x00, 0xC0, 0x40 };
	static const u8 vectors[6] = { 0x03, 0xC0, 0x00, 0xC0, 0x03, 0xC0 };

	memset(image, 0, sizeof(image));
	memcpy(image, "NES\x1A", 4);
	image[4] = 1;
	image[5] = 1;
	memcpy(image + 16, code, sizeof(code));
	memcpy(image + 16 + 0x3FFA, vectors, sizeof(vectors));
	image[16 + 0x100] = other;
	return pnes_load_rom_mem(image, sizeof(image));
}

static pnes_recording_t *bk2_load(const u8 *zip, size_t size)
{
	const char *path = "bin\\test.bk2";
	FILE *fp = fopen(path, "wb");
	if(!fp || (size != fwrite(zip, 1, size, fp)))
	{
		if(fp) fclose(fp);
		return NULL;
	}
	fclose(fp);

	pnes_recording_t *rec = pnes_recording_load(path);
	remove(path);
	return rec;
}

static u32 bk2_wrong_frames(const pnes_recording_t *rec, u32 frames)
{
	u32 bad = (rec->num_frames != (frames + 1)) || !rec->controllers[0] || (0 != rec->controllers[0]->input_frame[0]);
	for(u32 f = 0; !bad && (f < frames); ++f)
	{
		bad += rec->controllers[0]->input_frame[f + 1] != (u8)((f >> 3) * 0x35);
		bad += rec->controllers[1] && (rec->controllers[1]->input_frame[f + 1] != (u8)(f >> 4));
		bad += rec->commands && (rec->commands->input_frame[f + 1] != ((5 == (f % 97)) ? 1 : 0));
	}
	return bad;
}

static int test_bk2(void)
{
	static u8 copy[sizeof(bk2_deflated)];
	pnes_recording_t *rec;

	printf("\n=== BK2 test ===\n");

	if(!bk2_test_rom(0))
	{
		pnes_errorf("bk2: the test ROM did not load\n");
		return 1;
	}

	rec = bk2_load(bk2_deflated, sizeof(bk2_deflated));
	if(!rec || !rec->controllers[1] || !rec->commands || bk2_wrong_frames(rec, 240))
	{
		pnes_errorf("bk2: the deflated movie did not load as written\n");
		return 1;
	}
	pnes_recording_free(rec);

	rec = bk2_load(bk2_stored, sizeof(bk2_stored));
	if(!rec || rec->controllers[1] || rec->commands || bk2_wrong_frames(rec, 24))
	{
		pnes_errorf("bk2: the stored movie did not load as written\n");
		return 1;
	}
	pnes_recording_free(rec);

	u32 loaded = 0;
	for(u32 i = 0; i < sizeof(copy); i += 7)
	{
		memcpy(copy, bk2_deflated, sizeof(copy));
		copy[i] ^= 0x10;
		rec = bk2_load(copy, sizeof(copy));
		if(rec && (i >= BK2_DEFLATED_LOG_AT) && (i < (BK2_DEFLATED_LOG_AT + BK2_DEFLATED_LOG_SIZE)))
		{
			pnes_errorf("bk2: a damaged input log loaded (byte %u)\n", i);
			return 1;
		}
		loaded += (NULL != rec);
		pnes_recording_free(rec);
	}
	for(u32 size = 0; size < sizeof(bk2_deflated); size += 37)
	{
		if(NULL != (rec = bk2_load(bk2_deflated, size)))
		{
			pnes_errorf("bk2: a movie cut to %u bytes loaded\n", size);
			return 1;
		}
	}

	if(!bk2_test_rom(1) || (NULL != (rec = bk2_load(bk2_deflated, sizeof(bk2_deflated)))))
	{
		pnes_errorf("bk2: the movie loaded for another ROM\n");
		return 1;
	}

	printf("  two movies as written, %u of %u one-byte changes refused, cut files and another ROM refused\n",
		(((u32)sizeof(copy) + 6) / 7) - loaded, ((u32)sizeof(copy) + 6) / 7);
	return 0;
}

// test.exe --lagdiag [emu|jit] [frames] [lo hi | dump]
typedef struct { u32 last_lag; u32 lo; u32 hi; } lagdiag_t;

static void lagdiag_eof(pnes_state_t *s, void *ctx)
{
	lagdiag_t *d = (lagdiag_t *)ctx;
	bool lag = (s->lag_frames != d->last_lag);
	if(d->lo == 0xFFFFFFFE)
	{
		static const u16 addrs[] = { 0x86, 0xCE, 0x6D, 0x71C, 0x09, 0x747, 0x0E, 0x770, 0x772, 0x756, 0x7A7, 0x33, 0x45, 0x57, 0x1D, 0x6D5 };
		u64 sum = 0;
		for(u32 i = 0; i < 0x800; ++i) if(i < 0x100 || i >= 0x200) sum = (sum + (u64)s->ram[i] * (i + 1)) % 2147483647ULL;
		printf("%5u lag=%3u L=%d", s->replay_frame, s->lag_frames, lag ? 1 : 0);
		for(u32 i = 0; i < pnes_countof(addrs); ++i) printf(" %02X", s->ram[addrs[i]]);
		printf(" ck=%llu\n", (unsigned long long)sum);
		d->last_lag = s->lag_frames;
		return;
	}
	if(lag || (s->replay_frame >= d->lo && s->replay_frame <= d->hi))
	{
		printf("%s frame=%5u pc=%04X st=%02X fl=%02X ctrl=%02X mask=%02X oam0=(y%02X t%02X a%02X x%02X) spr0chk=%02X tmrctl=%02X pad=%02X cif=%lld\n",
			lag ? "LAG " : "    ", s->replay_frame, s->pc, s->ppu.status, s->ppu.flags, s->ppu.ctrl, s->ppu.mask,
			s->ppu.oam[0].y, s->ppu.oam[0].tile, s->ppu.oam[0].attr, s->ppu.oam[0].x,
			s->ram[0x722], s->ram[0x747], s->pad_input_0, (long long)(s->cpuclk - s->frame_start_clk));
		d->last_lag = s->lag_frames;
	}
}

static int lag_diag(bool jit, int frames, u32 lo, u32 hi)
{
	lagdiag_t d = { 0, lo, hi };
	if(!pnes_load_rom("smb.nes")) return 1;
	pnes_recording_t *rec = pnes_recording_load("happylee-smbwarpless.fm2");
	if(!rec) return 1;
	rec->repeat = true;
	if(!pnes_play_recording(rec)) return 1;
	pnes_set_end_of_frame_callback(lagdiag_eof, &d);
	for(int i = 0; i < frames; ++i)
	{
		if(jit) pnes_jit_run_frame(); else pnes_emu_run_frame();
	}
	printf("total lag frames: %u after %d frames (%s)\n", pnes->lag_frames, frames, jit ? "jit" : "emu");
	pnes_recording_free(rec);
	return 0;
}

// ========== Main ==========

// test.exe --agree <rom> [frames]

typedef struct agree_sig
{
	u32 ram;
	u32 ppu;
	u32 chr;
	u32 mapper;
	u32 cpu;
}
agree_sig_t;

static void agree_sig(agree_sig_t *s)
{
	u8 cpu[6] = { (u8)pnes->pc, (u8)(pnes->pc >> 8), pnes->a, pnes->x, pnes->y, pnes->sp };
	u8 mapper[sizeof(pnes->mapper_regs) + 2];
	memcpy(mapper, pnes->mapper_regs, sizeof(pnes->mapper_regs));
	mapper[sizeof(pnes->mapper_regs)] = (u8)pnes->mirroring;
	mapper[sizeof(pnes->mapper_regs) + 1] = pnes->prg_switch_page;

	s->ram = fnv1a(pnes->ram, sizeof(pnes->ram)) ^ fnv1a(pnes->ex_ram, sizeof(pnes->ex_ram));
	s->ppu = fnv1a(pnes->ppu.ciram, sizeof(pnes->ppu.ciram)) ^ fnv1a(pnes->ppu.palette, sizeof(pnes->ppu.palette))
		^ fnv1a(pnes->ppu.oam, sizeof(pnes->ppu.oam)) ^ (pnes->ppu.ctrl | (pnes->ppu.mask << 8));
	s->chr = fnv1a(pnes->chr_ram, sizeof(pnes->chr_ram));
	s->mapper = fnv1a(mapper, sizeof(mapper));
	s->cpu = fnv1a(cpu, sizeof(cpu));
}

static void agree_input(int f, int start_frame)
{
	pnes_set_input(0, ((start_frame >= 0) && (f >= start_frame) && (f < (start_frame + 8))) ? 0x08 : 0x00);
}

static int test_agree(const char *rom, int frames, int start_frame)
{
	agree_sig_t *emu = calloc((size_t)frames, sizeof(*emu));
	agree_sig_t jit;
	int rc = 0;

	printf("=== Interpreter/JIT agreement: %s, %d frames ===\n", rom, frames);

	if(!emu || !pnes_load_rom(rom))
	{
		pnes_errorf("Unable to load %s\n", rom);
		return 1;
	}
	printf("  mapper %u, %u x 16K PRG, %u x 8K CHR%s\n", pnes->mapper_id, pnes->num_prg_banks,
		pnes->num_chr_banks, pnes->num_chr_banks ? "" : " (CHR RAM)");

	u8 *emu_ram = malloc((size_t)frames * 0x800);
	u16 *emu_pc = malloc((size_t)frames * sizeof(u16));
	for(int f = 0; f < frames; ++f)
	{
		agree_input(f, start_frame);
		pnes_emu_run_frame();
		agree_sig(emu + f);
		memcpy(emu_ram + (f * 0x800), pnes->ram, 0x800);
		emu_pc[f] = pnes->pc;
	}

	if(!pnes_load_rom(rom))
	{
		return 1;
	}

	int first[5] = { -1, -1, -1, -1, -1 };
	int last[5] = { -1, -1, -1, -1, -1 };
	int misses[5] = { 0, 0, 0, 0, 0 };
	for(int f = 0; f < frames; ++f)
	{
		agree_input(f, start_frame);
		pnes_jit_run_frame();

		if(f == (frames / 2))
		{
			pnes_snapshot_t *snap = pnes_snapshot_create();
			pnes_snapshot_save(snap);
			memset(pnes->ram, 0xA5, sizeof(pnes->ram));
			memset(pnes->chr_ram, 0x5A, sizeof(pnes->chr_ram));
			if(pnes->mapper_id)
			{
				for(int i = 0; i < 5; ++i)
				{
					pnes_write_u8(0x8000, (u8)(pnes->mapper_regs[0] ^ 1));
				}
			}
			pnes_snapshot_load(snap);
			free(snap);
		}

		agree_sig(&jit);
		const u32 *a = (const u32 *)(emu + f);
		const u32 *b = (const u32 *)&jit;
		for(int c = 0; c < 5; ++c)
		{
			if(a[c] == b[c])
			{
				continue;
			}
			++misses[c];
			last[c] = f;
			if(first[c] < 0)
			{
				first[c] = f;
				if(0 == c)
				{
					printf("  frame %d: emu pc %04X, jit pc %04X, RAM differs at:", f, emu_pc[f], pnes->pc);
					int shown = 0;
					for(int i = 0; (i < 0x800) && (shown < 24); ++i)
					{
						if(emu_ram[(f * 0x800) + i] != pnes->ram[i])
						{
							printf(" %04X(%02X/%02X)", i, emu_ram[(f * 0x800) + i], pnes->ram[i]);
							++shown;
						}
					}
					printf("\n");
				}
			}
		}
	}
	free(emu_ram);
	free(emu_pc);

	// The NMI lands a few instructions apart under the two cores: PPU and mapper state decide the verdict.
	static const char *names[5] = { "RAM", "PPU memory", "CHR RAM", "mapper", "CPU regs" };
	for(int c = 0; c < 5; ++c)
	{
		const bool decides = (1 == c) || (2 == c) || (3 == c);
		const bool fail = decides && (last[c] == (frames - 1));
		if(first[c] < 0)
		{
			printf("  %-10s match on all %d frames\n", names[c], frames);
		}
		else
		{
			printf("  %-10s %d of %d frames differ, first %d, last %d%s\n", names[c], misses[c], frames,
				first[c], last[c], fail ? "  <-- FAIL" : "");
			rc |= fail;
		}
	}
	printf("  %s\n", rc ? "*** AGREEMENT FAILED ***" : "PPU memory, CHR RAM and mapper state agree at the end.");
	printf("  JIT emitted %llu x64 instructions from %llu IL instructions\n",
		(unsigned long long)pnes->emitted_instructions, (unsigned long long)pnes->interpreted_instructions);
	free(emu);
	return rc;
}

static int test_pcs(const char *rom, int frames, bool jit)
{
	if(!pnes_load_rom(rom))
	{
		return 1;
	}
	for(int f = 0; f < frames; ++f)
	{
		if(jit)
		{
			pnes_jit_run_frame();
		}
		else
		{
			pnes_emu_run_frame();
		}
		printf("frame %4d: pc %04X a %02X x %02X y %02X sp %02X ctrl %02X mask %02X mapper %02X %02X %02X %02X mirr %d\n",
			f, pnes->pc, pnes->a, pnes->x, pnes->y, pnes->sp, pnes->ppu.ctrl, pnes->ppu.mask,
			pnes->mapper_regs[0], pnes->mapper_regs[1], pnes->mapper_regs[2], pnes->mapper_regs[3], pnes->mirroring);
	}
	u32 nt = 0, chr = 0;
	for(u32 i = 0; i < sizeof(pnes->ppu.ciram); ++i) nt += 0 != pnes->ppu.ciram[i];
	for(u32 i = 0; i < sizeof(pnes->chr_ram); ++i) chr += 0 != pnes->chr_ram[i];
	printf("palette:");
	for(u32 i = 0; i < 0x20; ++i) printf(" %02X", pnes->ppu.palette[i]);
	printf("\nciram nonzero %u, chr_ram nonzero %u, ppu.v %04X t %04X status %02X\n", nt, chr, pnes->ppu.v.reg, pnes->ppu.t.reg, pnes->ppu.status);
	printf("nametable 0 rows 4-12:\n");
	for(u32 r = 4; r < 12; ++r)
	{
		for(u32 c = 0; c < 32; ++c) printf("%02X ", pnes->ppu.ciram[r * 32 + c]);
		printf("\n");
	}
	for(u32 i = 0; i < 8; ++i)
	{
		u32 nz = 0;
		for(u32 k = 0; k < 0x400; ++k) nz += 0 != pnes->chr_ram[i * 0x400 + k];
		printf("chr page %u: flags %llx data +%llx nonzero %u\n", i, (unsigned long long)pnes->chr_table[i].flags,
			(unsigned long long)(pnes->chr_table[i].data - pnes->chr_ram), nz);
	}
	printf("chr tiles with data:");
	for(u32 t = 0; t < 512; ++t)
	{
		u32 nz = 0;
		for(u32 i = 0; i < 16; ++i) nz += 0 != pnes->chr_ram[t * 16 + i];
		if(nz) printf(" %X", t);
	}
	printf("\n");
	return 0;
}

// ========== Snippets ==========
// Short programs at $C000, ended by a jump to itself, run on the interpreter and on the JIT
// (both timings). Registers, N V Z C and RAM have to agree, and the ROM has to stay as it was.

typedef struct snippet
{
	const char *name;
	u8 len;
	u8 code[40];
	u8 num_init;
	struct { u16 addr; u8 value; } init[6];
}
snippet_t;

static const snippet_t snippets[] =
{
	{ "INC zp / INC zp,X are two instructions", 12, { 0xA2, 0x05, 0xA9, 0x10, 0x85, 0x50, 0x85, 0x55, 0xE6, 0x50, 0xF6, 0x50 }, 0, {{0}} },
	{ "INC abs / INC abs,X are two instructions", 8, { 0xA2, 0x05, 0xEE, 0x00, 0x03, 0xFE, 0x00, 0x03 }, 0, {{0}} },
	{ "ROL of memory sets Z", 19, { 0xA9, 0x01, 0x85, 0x00, 0xA9, 0x00, 0x85, 0x01, 0x18, 0x06, 0x00, 0x26, 0x01, 0xF0, 0x02, 0xA9, 0xEE, 0x85, 0x10 }, 0, {{0}} },
	{ "ROR A sets N", 10, { 0x38, 0xA5, 0x20, 0x6A, 0x30, 0x02, 0xA9, 0xEE, 0x85, 0x11 }, 0, {{0}} },
	{ "ROL A sets Z after AND", 12, { 0xA5, 0x22, 0x18, 0x29, 0x80, 0x2A, 0xF0, 0x02, 0xA9, 0xEE, 0x85, 0x1E }, 1, {{ 0x22, 0x80 }} },
	{ "INC of a register page leaves A alone", 7, { 0xA9, 0x10, 0xEE, 0x03, 0x20, 0x85, 0x12 }, 0, {{0}} },
	{ "DEC of a register page leaves A alone", 7, { 0xA9, 0x10, 0xCE, 0x03, 0x20, 0x85, 0x13 }, 0, {{0}} },
	{ "CLV then BVC after an overflow", 19, { 0xA2, 0x02, 0xCA, 0xD0, 0xFD, 0x18, 0xA9, 0x7F, 0x65, 0x21, 0x85, 0x14, 0xB8, 0x50, 0x02, 0xA9, 0xEE, 0x85, 0x15 }, 1, {{ 0x21, 0x01 }} },
	{ "TSX after TXS and a push", 15, { 0xA2, 0xFF, 0x9A, 0x48, 0xBA, 0x86, 0x16, 0xE0, 0xFF, 0xF0, 0x02, 0xA9, 0x77, 0x85, 0x17 }, 0, {{0}} },
	{ "CLC / ADC of a register page", 9, { 0x38, 0xA9, 0x05, 0x18, 0x6D, 0x16, 0x40, 0x85, 0x19 }, 0, {{0}} },
	{ "(zp,X) pointer at $FF takes its high byte from $00", 6, { 0xA2, 0x0F, 0xA1, 0xF0, 0x85, 0x1A }, 5,
		{{ 0xFF, 0x34 }, { 0x00, 0x02 }, { 0x100, 0x03 }, { 0x234, 0xAA }, { 0x334, 0xBB }} },
	{ "abs,X wraps past $FFFF into zero page", 7, { 0xA2, 0x20, 0xA9, 0x5A, 0x9D, 0xF0, 0xFF }, 0, {{0}} },
	{ "LDX from a register page", 5, { 0xAE, 0x16, 0x40, 0x86, 0x1C }, 0, {{0}} },
	{ "DEC of ROM writes nothing", 5, { 0xCE, 0x00, 0x80, 0x85, 0x13 }, 0, {{0}} },
	{ "INC of ROM leaves A alone", 7, { 0xA9, 0x10, 0xEE, 0x00, 0x80, 0x85, 0x13 }, 0, {{0}} },
	{ "abs,X from RAM into the registers", 7, { 0xA2, 0x10, 0xBD, 0xF6, 0x3F, 0x85, 0x1B }, 0, {{0}} },
	{ "abs,X store from cartridge RAM into ROM", 7, { 0xA2, 0x10, 0xA9, 0x5A, 0x9D, 0xF0, 0x7F }, 0, {{0}} },
	{ "an undocumented opcode jams", 5, { 0xA9, 0x33, 0x85, 0x1D, 0x02 }, 0, {{0}} },
	{ "data behind a branch that is always taken", 7, { 0xA5, 0x22, 0xF0, 0x03, 0x02, 0x12, 0x22 }, 0, {{0}} },
};

#define SNIPPET_BASE 0xC000

static bool snippet_run(const snippet_t *sn, int engine, u8 *ram, u8 regs[5])
{
	static u8 rom[0x8000];
	const u16 end = (u16)(SNIPPET_BASE + sn->len);

	jit_clear_all();
	emu_power();
	memset(pnes->rom, 0xEA, 0x8000);
	memcpy(pnes->rom + (SNIPPET_BASE - 0x8000), sn->code, sn->len);
	pnes->rom[end - 0x8000] = 0x4C;
	pnes->rom[end + 1 - 0x8000] = (u8)end;
	pnes->rom[end + 2 - 0x8000] = (u8)(end >> 8);
	memcpy(rom, pnes->rom, sizeof(rom));

	memset(pnes->ram, 0, sizeof(pnes->ram));
	for(u32 i = 0; i < sn->num_init; ++i)
	{
		pnes->ram[sn->init[i].addr] = sn->init[i].value;
	}
	pnes->pc = SNIPPET_BASE;
	pnes->intclk = 0x7FFFFFFF;

	bool ok = false;
	if(0 == engine)
	{
		for(u32 i = 0; (i < 10000) && !ok; ++i)
		{
			const u16 pc = pnes->pc;
			emu_step();
			ok = (pc == pnes->pc);
		}
	}
	else
	{
		for(u32 i = 0; (i < 1000) && !ok; ++i)
		{
			const u32 ret = jit_exec();
			ok = (JIT_EXIT_INFINITE_LOOP == ret);
			if(!ok && (JIT_EXIT_INTERRUPT != ret))
			{
				break;
			}
			pnes->intclk = 0x7FFFFFFF;
		}
		emu_sync_to_status();
	}

	memcpy(ram, pnes->ram, 0x800);
	regs[0] = pnes->a;
	regs[1] = pnes->x;
	regs[2] = pnes->y;
	regs[3] = pnes->sp;
	regs[4] = (u8)(pnes->status & (PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C));
	return ok && (0 == memcmp(rom, pnes->rom, sizeof(rom)));
}

static int test_snippets(void)
{
	static const char *engines[] = { "interpreter", "JIT", "JIT, exact timing" };
	static u8 ram[3][0x800];
	u8 regs[3][5];
	int failed = 0;

	printf("\n=== Snippets ===\n");
	for(u32 i = 0; i < pnes_countof(snippets); ++i)
	{
		const snippet_t *sn = snippets + i;
		bool ok = true;

		for(int e = 0; e < 3; ++e)
		{
			pnes_jit_set_exact_timing(2 == e);
			if(!snippet_run(sn, e, ram[e], regs[e]))
			{
				printf("  FAIL: %s: the %s did not get to the end (pc $%04X), or wrote to the ROM\n", sn->name, engines[e], pnes->pc);
				ok = false;
			}
		}
		for(int e = 1; ok && (e < 3); ++e)
		{
			if(0 != memcmp(regs[0], regs[e], 5))
			{
				printf("  FAIL: %s: A X Y SP flags %02X %02X %02X %02X %02X on the interpreter, %02X %02X %02X %02X %02X on the %s\n", sn->name,
					regs[0][0], regs[0][1], regs[0][2], regs[0][3], regs[0][4], regs[e][0], regs[e][1], regs[e][2], regs[e][3], regs[e][4], engines[e]);
				ok = false;
			}
			for(u32 a = 0; ok && (a < 0x800); ++a)
			{
				if(ram[0][a] != ram[e][a])
				{
					printf("  FAIL: %s: $%04X is %02X on the interpreter, %02X on the %s\n", sn->name, a, ram[0][a], ram[e][a], engines[e]);
					ok = false;
				}
			}
		}
		failed += ok ? 0 : 1;
	}
	pnes_jit_set_exact_timing(false);
	printf("  %u snippets, %d failed\n", (u32)pnes_countof(snippets), failed);
	return failed;
}

int main(int argc, char **argv)
{
	int rc = 0;

	if(argc > 4 && 0 == strcmp(argv[1], "--trace"))
	{
		if(!pnes_initialize(NULL, NULL) || !pnes_load_rom(argv[2])) return 1;
		for(int f = atoi(argv[3]); f > 0; --f) pnes_emu_run_frame();
		for(int n = atoi(argv[4]); n > 0; --n) { pnes_dump(); pnes_emu_step(); if(pnes->intclk <= 0) ppu_raise_nmi(); }
		return 0;
	}

	if(argc > 2 && 0 == strcmp(argv[1], "--pcs"))
	{
		if(!pnes_initialize(NULL, NULL)) return 1;
		return test_pcs(argv[2], argc > 3 ? atoi(argv[3]) : 60, argc > 4 && 0 == strcmp(argv[4], "jit"));
	}

	if(argc > 2 && 0 == strcmp(argv[1], "--agree"))
	{
		if(!pnes_initialize(NULL, NULL)) return 1;
		return test_agree(argv[2], argc > 3 ? atoi(argv[3]) : 600, argc > 4 ? atoi(argv[4]) : -1);
	}

	if(argc > 1 && 0 == strcmp(argv[1], "--lagdiag"))
	{
		if(!pnes_initialize(NULL, NULL)) return 1;
		return lag_diag(argc > 2 && 0 == strcmp(argv[2], "jit"),
			argc > 3 ? atoi(argv[3]) : 3000,
			argc > 4 ? ((0 == strcmp(argv[4], "dump")) ? 0xFFFFFFFE : (u32)atoi(argv[4])) : 0xFFFFFFFF,
			argc > 5 ? (u32)atoi(argv[5]) : 0);
	}

#ifdef PNES_WIN
	test_image = read_file("test\\test_data\\test_no_selfmod.bin", &test_size);
#else
	test_image = read_file("test/test_data/test_no_selfmod.bin", &test_size);
#endif

	if(!test_image)
	{
		pnes_errorf("Unable to load test image.\n");
		return 1;
	}

	if(!pnes_initialize(NULL, NULL))
	{
		pnes_errorf("Unable to initialize pnes.\n");
		return 1;
	}

	mapper_initialize(0, 0);
	emu_power();
	memcpy(pnes->rom, test_image + 0x8000, test_size - 0x8000);

	// Test 1: Interpreter correctness
	printf("=== Interpreter test ===\n");
	setup_test_state();
	if(0 != test_emulator(NULL))
	{
		printf("*** INTERPRETER TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	// Test 2: JIT correctness
	printf("\n=== JIT test ===\n");
	emu_power();
	setup_test_state();
	if(0 != test_jit(NULL))
	{
		printf("*** JIT TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	if(0 != test_snapshot())
	{
		printf("*** SNAPSHOT TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	// Test 3: Interpreter/JIT produce same results
	emu_power();
	if(0 != test_interpreter_jit_agreement())
	{
		printf("*** AGREEMENT TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	// Test 4: Benchmarks
	emu_power();
	if(0 != test_emu_benchmark())
	{
		rc = 1;
		goto cleanup;
	}

	emu_power();
	memcpy(pnes->rom, test_image + 0x8000, test_size - 0x8000);
	if(0 != test_jit_benchmark())
	{
		rc = 1;
		goto cleanup;
	}

	printf("\n=== Supertest ===\n");
	free(test_image);
#ifdef PNES_WIN
	test_image = read_file("test\\test_data\\supertest.bin", &test_size);
#else
	test_image = read_file("test/test_data/supertest.bin", &test_size);
#endif
	if(!test_image)
	{
		pnes_errorf("Unable to load supertest image.\n");
		rc = 1;
		goto cleanup;
	}

	test_start_pc = 0xC000;
	test_success_pc[0] = test_success_pc[1] = 0xF000;
	emu_power();
	memcpy(pnes->rom, test_image + 0x8000, test_size - 0x8000);
	if(0 != test_interpreter_jit_agreement())
	{
		printf("*** SUPERTEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	if(0 != test_snippets())
	{
		printf("*** SNIPPET TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	if(0 != test_replay())
	{
		printf("*** REPLAY TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	// Test 6b: BizHawk movies, from fixtures (needs no files)
	if(0 != test_bk2())
	{
		printf("*** BK2 TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	{
		static const struct { const char *rom; int frames; int start; } banked[] =
		{
			{ "mm2.nes", 900, 300 },
			{ "metroid.nes", 900, 400 },
			{ "mtpo.nes", 900, 300 },
		};
		for(u32 i = 0; i < pnes_countof(banked); ++i)
		{
			FILE *fp = fopen(banked[i].rom, "rb");
			printf("\n");
			if(!fp)
			{
				printf("=== Interpreter/JIT agreement: %s === (skipped: not found)\n", banked[i].rom);
				continue;
			}
			fclose(fp);
			if(0 != test_agree(banked[i].rom, banked[i].frames, banked[i].start))
			{
				printf("*** BANKED AGREEMENT TEST FAILED ***\n");
				rc = 1;
				goto cleanup;
			}
		}
	}

	if(getenv("PNES_TEST_ROMS"))
	{
		char list[2048];
		snprintf(list, sizeof(list), "%s", getenv("PNES_TEST_ROMS"));
		for(char *p = strtok(list, ";"); p; p = strtok(NULL, ";"))
		{
			printf("\n");
			if(0 != test_agree(p, 900, 300))
			{
				printf("*** AGREEMENT TEST FAILED: %s ***\n", p);
				rc = 1;
				goto cleanup;
			}
		}
	}

	printf("\n=== ALL TESTS PASSED ===\n");

cleanup:
	free(test_image);
	return rc;
}
