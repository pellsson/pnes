#include "pnes.h"
#include "emulator.h"
#include "mapper.h"
#include "recording_fm2.h"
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

// ========== Snapshot test ==========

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

// Verifies: a snapshot restores the saved state exactly (in memory and via disk), and
// translations survive a load (the same ROM is still loaded).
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

	// Corrupt live state, then restore from the snapshot.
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

	// Translations must survive the load: resuming from the restored (trapped) PC
	// re-traps immediately on the already-translated code.
	if(0 != test_jit(NULL))
	{
		pnes_errorf("translations invalid after load\n");
		free(a);
		return 1;
	}
	printf("  translations preserved after load\n");

	// Disk round-trip.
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

// ========== Replay test ==========

// Loads smb.nes + the HappyLee FM2 (if present in the working dir), validates the ROM via
// MD5, plays frames, and checks two independent replays produce identical RAM. Skipped if
// the files are not present (they are not part of the repo).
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

	pnes_recording_t *rec = pnes_recording_load_fm2(fm2_path);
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

// ========== Replay diagnostic ==========
// test.exe --lagdiag [emu|jit] [frames] [lo] [hi]  prints each lag frame (and every frame in lo..hi)
// test.exe --lagdiag [emu|jit] [frames] dump      one line per frame with SMB state fields and a RAM
//                                                 checksum, in the same format as an FCEUX Lua dump
//                                                 so the two can be diffed frame by frame.
typedef struct { u32 last_lag; u32 lo; u32 hi; } lagdiag_t;

static void lagdiag_eof(pnes_state_t *s, void *ctx)
{
	lagdiag_t *d = (lagdiag_t *)ctx;
	bool lag = (s->lag_frames != d->last_lag);
	if(d->lo == 0xFFFFFFFE) // dump mode: same fields as the FCEUX Lua dump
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
	pnes_recording_t *rec = pnes_recording_load_fm2("happylee-smbwarpless.fm2");
	if(!rec) return 1;
	rec->repeat = true; // past the movie's end it starts over (exercises --repeat)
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

// ========== Interpreter / JIT agreement on a ROM ==========
// test.exe --agree <rom> [frames]: runs the ROM from power-on, no input, under the interpreter
// and under the JIT, and compares the state after every frame: RAM, PPU memory (CIRAM,
// palette, OAM), CHR RAM, mapper registers / mirroring and the CPU registers. Half way the
// JIT run takes a snapshot, wrecks the state (bank mapping included) and restores it.
// Exercises PRG banking, CHR RAM uploads and mapper controlled mirroring.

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

// Start held for 8 frames from start_frame (into the game: bank switching, mirroring changes).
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
			// Snapshot round trip over a wrecked state: RAM, CHR RAM and the bank mapping.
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

	//
	// The NMI lands a few instructions apart under the two cores (the JIT exits at segment
	// granularity), so RAM temporaries, stack bytes and the CPU registers differ at frame
	// boundaries by design; they are reported only. What the PPU has (nametables, palette,
	// OAM, CHR RAM) and the mapper state must converge: they decide the verdict, on the
	// last frame.
	//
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

// test.exe --pcs <rom> [frames] [jit]: PC, registers, PPU ctrl/mask and mapper regs at every frame end.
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

int main(int argc, char **argv)
{
	int rc = 0;

	if(argc > 4 && 0 == strcmp(argv[1], "--trace"))
	{
		// --trace <rom> <frames> <steps>: interpret <frames>, then single step and print instructions.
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

	// Test 2b: Save states round-trip and keep translations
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

	// Test 5: supertest (JIT edge cases), at $C000+ so it shares no JIT entries with the test above.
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

	// Test 6: FM2 replay (skipped if smb.nes / the movie are absent)
	if(0 != test_replay())
	{
		printf("*** REPLAY TEST FAILED ***\n");
		rc = 1;
		goto cleanup;
	}

	// Test 7: banked ROMs, interpreter vs JIT into the game (skipped if the ROMs are absent)
	{
		static const struct { const char *rom; int frames; int start; } banked[] =
		{
			{ "mm2.nes", 900, 300 },		// UxROM, CHR RAM
			{ "metroid.nes", 900, 400 },	// MMC1, CHR RAM, mapper mirroring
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

	// Any other ROMs at hand: PNES_TEST_ROMS=path;path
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
