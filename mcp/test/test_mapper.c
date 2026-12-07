#include "tas.h"
#include "search.h"
#include "test.h"

#include "plat.h"

//
// Bank switching mappers, on ROMs assembled here (no commercial ROM needed).
//
// The program: every NMI it reads the controller; with Start held it switches the $8000 bank
// to (A * 2 + B); then it calls the routine at $8000, which is different in each of the four
// banks, and writes the result into CHR RAM. So which bank is mapped is hidden state that
// decides what later frames do: exactly what a snapshot has to restore. A model of the program
// in C is the oracle for both engines.
//

#define FRAMES 700

typedef struct model
{
	u8 r20, r21, r22, r23;
	u8 count;
	u8 bank;
	u8 chr[256];
}
model_t;

static void model_nmi(model_t *m, u8 input)
{
	++m->count;
	if(input & 0x08) // Start
	{
		m->bank = (u8)(((input & 1) << 1) | ((input >> 1) & 1));
	}
	switch(m->bank)
	{
		case 0:	m->r20 = (u8)(m->r20 + 0x11); break;
		case 1:	m->r20 = (u8)((m->r20 << 1) ^ 0x5A); ++m->r21; break;
		case 2:	m->r20 = (u8)(m->r20 - 7); --m->r22; break;
		default:	m->r20 = (u8)((m->r20 >> 1) | 0x80); m->r23 = (u8)(m->r23 + 2); break;
	}
	m->chr[m->count] = m->r20;
}

static bool model_matches(const model_t *m)
{
	return (pnes->ram[0x20] == m->r20) && (pnes->ram[0x21] == m->r21) && (pnes->ram[0x22] == m->r22)
		&& (pnes->ram[0x23] == m->r23) && (pnes->ram[0x30] == m->count) && (0 == memcmp(pnes->chr_ram, m->chr, 256));
}

static u8 *g_p;
#define EMIT(...) do { const u8 b_[] = { __VA_ARGS__ }; memcpy(g_p, b_, sizeof(b_)); g_p += sizeof(b_); } while(0)

static bool write_rom(const char *path, u32 mapper)
{
	static u8 image[16 + (4 * 0x4000)];
	u8 *prg = image + 16;

	memset(image, 0xEA, sizeof(image)); // NOP
	memcpy(image, "NES\x1A", 4);
	image[4] = 4; // 16K PRG banks
	image[5] = 0; // CHR RAM
	image[6] = (u8)((mapper & 0x0F) << 4);
	image[7] = (u8)(mapper & 0xF0);
	memset(image + 8, 0, 8);

	// The routine at the start of each bank.
	g_p = prg + (0 * 0x4000); EMIT(0xA5, 0x20, 0x18, 0x69, 0x11, 0x85, 0x20, 0x60);				// LDA $20 / CLC / ADC #$11 / STA $20 / RTS
	g_p = prg + (1 * 0x4000); EMIT(0xA5, 0x20, 0x0A, 0x49, 0x5A, 0x85, 0x20, 0xE6, 0x21, 0x60);	// LDA $20 / ASL A / EOR #$5A / STA $20 / INC $21 / RTS
	g_p = prg + (2 * 0x4000); EMIT(0xA5, 0x20, 0x38, 0xE9, 0x07, 0x85, 0x20, 0xC6, 0x22, 0x60);	// LDA $20 / SEC / SBC #$07 / STA $20 / DEC $22 / RTS
	g_p = prg + (3 * 0x4000); EMIT(0xA5, 0x20, 0x4A, 0x09, 0x80, 0x85, 0x20, 0xE6, 0x23, 0xE6, 0x23, 0x60);	// LDA $20 / LSR A / ORA #$80 / STA $20 / INC $23 x2 / RTS

	// Reset, at $C100 in the last bank.
	g_p = prg + (3 * 0x4000) + 0x100;
	EMIT(0x78, 0xA2, 0xFF, 0x9A);							// SEI / LDX #$FF / TXS
	if(1 == mapper)
	{
		EMIT(0xA9, 0x80, 0x8D, 0x00, 0x80);					// LDA #$80 / STA $8000 (reset the shift register)
	}
	EMIT(0xA9, 0x80, 0x8D, 0x00, 0x20);						// LDA #$80 / STA $2000 (NMI on)
	const u16 spin = (u16)(0xC000 + (g_p - (prg + (3 * 0x4000))));
	EMIT(0x4C, (u8)spin, (u8)(spin >> 8));					// JMP spin

	// NMI, at $C200.
	g_p = prg + (3 * 0x4000) + 0x200;
	EMIT(0xE6, 0x30);										// INC $30
	EMIT(0xA9, 0x01, 0x8D, 0x16, 0x40, 0xA9, 0x00, 0x8D, 0x16, 0x40);	// strobe
	EMIT(0xA2, 0x08);										// LDX #8
	EMIT(0xAD, 0x16, 0x40, 0x4A, 0x26, 0x10, 0xCA, 0xD0, 0xF7);		// LDA $4016 / LSR A / ROL $10 / DEX / BNE
	EMIT(0xA5, 0x10, 0x29, 0x10, 0xF0, 0x00);				// LDA $10 / AND #$10 / BEQ skip
	u8 *branch = g_p;
	EMIT(0xA5, 0x10, 0x4A, 0x4A, 0x4A, 0x4A, 0x4A, 0x4A);	// LDA $10 / LSR x6
	if(2 == mapper)
	{
		EMIT(0x8D, 0xF0, 0xFF);								// STA $FFF0
	}
	else if(9 == mapper)
	{
		EMIT(0x0A, 0x8D, 0x00, 0xA0);						// ASL A / STA $A000 (8K banks: the 16K bank's first half)
	}
	else
	{
		for(u32 i = 0; i < 5; ++i)
		{
			EMIT(0x8D, 0x00, 0xE0);							// STA $E000
			if(i < 4)
			{
				EMIT(0x4A);									// LSR A
			}
		}
	}
	branch[-1] = (u8)(g_p - branch);
	EMIT(0x20, 0x00, 0x80);									// JSR $8000
	EMIT(0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA5, 0x30, 0x8D, 0x06, 0x20);	// $2006 = $00, count
	EMIT(0xA5, 0x20, 0x8D, 0x07, 0x20);						// $2007 = $20
	EMIT(0x40);												// RTI

	// Vectors: NMI, reset, IRQ.
	g_p = prg + (4 * 0x4000) - 6;
	EMIT(0x00, 0xC2, 0x00, 0xC1, 0x00, 0xC1);

	FILE *f = fopen(path, "wb");
	if(!f)
	{
		return false;
	}
	const bool ok = (1 == fwrite(image, sizeof(image), 1, f));
	fclose(f);
	return ok;
}

static u32 g_rng;

static u32 rnd(void)
{
	g_rng ^= g_rng << 13;
	g_rng ^= g_rng >> 17;
	g_rng ^= g_rng << 5;
	return g_rng;
}

static void test_one(const char *path, u32 mapper, const char *name)
{
	static tas_t t;
	static model_t models[FRAMES + 1];
	static u64 hashes[FRAMES + 1];
	static u8 inputs[FRAMES];
	model_t m;
	u32 bad = 0, nmis = 0, switches = 0;
	// Bank numbers are the mapper's own: 8K ones on MMC2, where the 16K bank n starts at 8K bank 2n.
	const u8 unit = (9 == mapper) ? 2 : 1;
	const u16 reg = (1 == mapper) ? 0xE000 : (9 == mapper) ? 0xA000 : 0xFFF0;

	printf("=== Mapper %u (%s) ===\n", mapper, name);

	CHECK(write_rom(path, mapper), "write the test ROM");
	CHECK(tas_load(&t, path, NULL), "load the mapper %u ROM", mapper);
	if(!t.loaded || (pnes->mapper_id != mapper))
	{
		CHECK(false, "the ROM did not load as mapper %u", mapper);
		return;
	}

	const int b = tas_branch_new(&t, 0);
	g_rng = 0xBADC0DE + mapper;
	for(u32 f = 0; f < FRAMES; ++f)
	{
		inputs[f] = (u8)((rnd() & 3) | ((0 == (rnd() % 4)) ? 0x08 : 0));
		tas_branch_set(&t, b, f, 0, inputs[f]);
	}
	tas_branch_select(&t, b);

	// Interpreter, straight through, against the model.
	memset(&m, 0, sizeof(m));
	for(u32 f = 0; f < FRAMES; ++f)
	{
		models[f] = m;
		hashes[f] = tas_hash(&t);
		tas_run_frame(&t, tas_engine_emu);
		if(pnes->ram[0x30] != m.count)
		{
			switches += (0 != (inputs[f] & 0x08));
			model_nmi(&m, inputs[f]);
			++nmis;
		}
		bad += !model_matches(&m);
	}
	models[FRAMES] = m;
	hashes[FRAMES] = tas_hash(&t);
	CHECK(nmis > (FRAMES - 10), "only %u interrupts in %u frames", nmis, FRAMES);
	CHECK(switches > 100, "only %u bank switches", switches);
	CHECK((m.r21 > 0) && (m.r22 > 0) && (m.r23 > 0), "not every bank ran (%u %u %u)", m.r21, m.r22, m.r23);
	CHECK(0 == bad, "interpreter: %u of %u frames differ from the model", bad, FRAMES);

	// JIT, straight through.
	t.pure = false;
	tas_seek(&t, 0, tas_engine_emu);
	bad = 0;
	for(u32 f = 0; f < FRAMES; ++f)
	{
		tas_run_frame(&t, tas_engine_jit);
		m = models[f + 1];
		bad += !model_matches(&m);
	}
	CHECK(0 == bad, "JIT: %u of %u frames differ from the model", bad, FRAMES);

	// One JIT frame from every interpreter frame (each from a freshly restored mapping).
	bad = 0;
	for(u32 f = 0; f < FRAMES; f += 3)
	{
		tas_seek(&t, f, tas_engine_emu);
		tas_run_frame(&t, tas_engine_jit);
		m = models[f + 1];
		bad += !model_matches(&m);
	}
	CHECK(0 == bad, "JIT from interpreter states: %u frames differ from the model", bad);

	// Seeking restores the mapping: every state is bit for bit what the straight run had.
	bad = 0;
	for(u32 i = 0; i < 80; ++i)
	{
		const u32 f = rnd() % (FRAMES + 1);
		tas_seek(&t, f, tas_engine_emu);
		m = models[f];
		bad += (tas_hash(&t) != hashes[f]) || !model_matches(&m);
	}
	CHECK(0 == bad, "%u of 80 seeks land in a different state", bad);

	// A snapshot taken under one bank and loaded under another.
	u32 fa = 0, fb = 0;
	for(u32 f = 300; f < FRAMES; ++f)
	{
		if(models[f].bank != models[300].bank)
		{
			fa = 300;
			fb = f;
			break;
		}
	}
	CHECK(fb > 0, "no two frames with different banks");
	if(fb)
	{
		pnes_snapshot_t *snap = pnes_snapshot_create();
		tas_seek(&t, fa, tas_engine_emu);
		pnes_snapshot_save(snap);
		const u8 *mapped = pnes->page_table[pnes_page_idx(0x8000)].data;
		tas_seek(&t, fb, tas_engine_emu);
		CHECK(pnes->page_table[pnes_page_idx(0x8000)].data != mapped, "frames %u and %u map the same bank", fa, fb);
		pnes_snapshot_load(snap);
		CHECK(pnes->page_table[pnes_page_idx(0x8000)].data == mapped, "loading a snapshot did not restore the bank");
		free(snap);
		t.pure = false;
	}

	// Watches on the ROM survive bank switches, see the register writes, and change nothing.
	static page_info_t before[0x10000 / PAGE_SIZE];
	pnes_debug_watch_clear();
	const int id = pnes_debug_watch_add(0x8000, 0xFFFF, PNES_DEBUG_WRITE);
	pnes_debug_watch_add(0x8000, 0xBFFF, PNES_DEBUG_READ);
	tas_seek(&t, 200, tas_engine_emu);
	u32 writes = 0, want_writes = 0, reads = 0, wrong = 0;
	for(u32 f = 200; f < 400; ++f)
	{
		want_writes += (inputs[f] & 0x08) ? ((1 == mapper) ? 5 : 1) : 0;
	}
	while(t.frame < 400)
	{
		pnes_debug_result_t r;
		tas_step(&t, ~(u64)0, false, &r);
		for(u32 h = 0; (h < r.num_hits) && (h < PNES_DEBUG_MAX_HITS); ++h)
		{
			writes += (PNES_DEBUG_WRITE == r.hits[h].kind);
			reads += (PNES_DEBUG_READ == r.hits[h].kind);
			wrong += (PNES_DEBUG_WRITE == r.hits[h].kind) && ((r.hits[h].watch != id) || (r.hits[h].addr != reg));
		}
	}
	CHECK(writes == want_writes, "%u mapper register writes seen, expected %u", writes, want_writes);
	CHECK((0 == wrong) && (0 == reads), "%u wrong write hits, %u data reads of the bank (there are none)", wrong, reads);
	CHECK(tas_hash(&t) == hashes[400], "running with the ROM watched changed the result");
	memcpy(before, pnes->page_table, sizeof(before));
	tas_seek(&t, 400, tas_engine_emu);
	CHECK(0 == memcmp(before, pnes->page_table, sizeof(before)), "the page table is not the real mapping after a watched run");
	pnes_debug_watch_clear();

	//
	// The same CPU address is different code in every bank: breakpoints and coverage tell
	// the banks apart. First a breakpoint on $8000 in any bank, to learn what ran.
	//
	{
		static u8 map[PNES_DEBUG_COVERAGE_SIZE], want[PNES_DEBUG_COVERAGE_SIZE];
		pnes_debug_result_t r;
		u32 ran[4] = { 0 }, total = 0, wrong_bank = 0;

		CHECK(pnes_debug_watch_add_bank(0x8000, 0x8000, PNES_DEBUG_EXEC, MAX_BANKS) < 0, "a watch on a bank that cannot exist");
		CHECK(pnes_debug_watch_add_bank(0x8000, 0x8000, PNES_DEBUG_EXEC, -2) < 0, "a watch on bank -2");

		int w = pnes_debug_watch_add(0x8000, 0x8000, PNES_DEBUG_EXEC);
		CHECK(PNES_DEBUG_ANY_BANK == pnes_debug_watch_bank(w), "a plain watch has no bank");
		tas_seek(&t, 200, tas_engine_emu);
		while(t.frame < 400)
		{
			tas_step(&t, ~(u64)0, false, &r);
			if((pnes_debug_stop_watch == r.reason) && (PNES_DEBUG_EXEC == r.hits[0].kind))
			{
				const u8 bank = pnes_debug_bank(0x8000);
				wrong_bank += (bank != r.hits[0].pc_bank) || (bank != r.hits[0].bank) || (bank > (3 * unit)) || (bank % unit);
				++ran[(bank / unit) & 3];
				++total;
			}
		}
		CHECK((total >= 198) && (total <= 200), "$8000 ran %u times in 200 frames", total);
		CHECK(0 == wrong_bank, "%u breakpoint hits name the wrong bank", wrong_bank);
		CHECK((ran[0] > 0) + (ran[1] > 0) + (ran[2] > 0) + (ran[3] > 0) >= 3, "the routine only ran in few banks (%u %u %u %u)", ran[0], ran[1], ran[2], ran[3]);
		pnes_debug_watch_clear();

		// Then one bank at a time: only that bank's runs stop, and they are all found.
		for(int bank = 0; bank < 4; ++bank)
		{
			u32 hits = 0, other = 0;
			w = pnes_debug_watch_add_bank(0x8000, 0x8000, PNES_DEBUG_EXEC, bank * unit);
			CHECK((bank * unit) == pnes_debug_watch_bank(w), "the watch does not remember its bank");
			tas_seek(&t, 200, tas_engine_emu);
			while(t.frame < 400)
			{
				tas_step(&t, ~(u64)0, false, &r);
				if(pnes_debug_stop_watch == r.reason)
				{
					++hits;
					other += (r.hits[0].pc_bank != (bank * unit)) || (pnes_debug_bank(0x8000) != (bank * unit)) || (0x8000 != pnes->pc);
				}
			}
			CHECK(hits == ran[bank], "breakpoint on bank %d: %u stops, the routine ran there %u times", bank, hits, ran[bank]);
			CHECK(0 == other, "breakpoint on bank %d stopped %u times in another bank", bank, other);
			pnes_debug_watch_clear();
		}

		// A bank on a RAM watch means nothing: RAM is not banked. The hit names the bank of
		// the code that wrote: the routines at $8000.
		{
			u32 plain = 0, banked = 0, from_other = 0;
			for(u32 pass = 0; pass < 2; ++pass)
			{
				w = pass ? pnes_debug_watch_add_bank(0x20, 0x20, PNES_DEBUG_WRITE, 2) : pnes_debug_watch_add(0x20, 0x20, PNES_DEBUG_WRITE);
				tas_seek(&t, 200, tas_engine_emu);
				while(t.frame < 400)
				{
					tas_step(&t, ~(u64)0, false, &r);
					for(u32 h = 0; (h < r.num_hits) && (h < PNES_DEBUG_MAX_HITS); ++h)
					{
						*(pass ? &banked : &plain) += 1;
						from_other += (PNES_DEBUG_NO_BANK != r.hits[h].bank) || (r.hits[h].pc_bank > (3 * unit)) || (r.hits[h].pc < 0x8000) || (r.hits[h].pc >= 0xC000);
					}
				}
				pnes_debug_watch_clear();
			}
			CHECK((plain == total) && (banked == total), "writes to $20: %u seen, %u with a bank on the watch, %u expected", plain, banked, total);
			CHECK(0 == from_other, "%u writes to $20 are reported from the wrong place", from_other);
		}

		// Coverage: by bank, the same as single stepping says.
		tas_seek(&t, 200, tas_engine_emu);
		memset(want, 0, sizeof(want));
		while(t.frame < 400)
		{
			want[pnes_debug_coverage_index(pnes->pc, pnes_debug_bank(pnes->pc))] = (u8)((pnes->pc >= 0xC000) ? 2 : 1);
			tas_step(&t, 1, true, &r);
		}
		memset(map, 0, sizeof(map));
		tas_seek(&t, 200, tas_engine_emu);
		pnes_debug_set_coverage(map);
		while(t.frame < 400)
		{
			tas_step(&t, ~(u64)0, true, &r);
		}
		pnes_debug_set_coverage(NULL);
		CHECK(0 == memcmp(map, want, sizeof(map)), "coverage differs from single stepping");
		for(u8 n = 0; n < 4; ++n)
		{
			const u8 bank = (u8)(n * unit);
			const u8 v = map[pnes_debug_coverage_index(0x8000, bank)];
			CHECK((0 != v) == (0 != ran[n]), "coverage of $8000 in bank %u is %u, it ran %u times", bank, v, ran[n]);
			CHECK(!v || (0x8000 == pnes_debug_coverage_addr(pnes_debug_coverage_index(0x8000, bank), v)), "coverage entry of bank %u gives another address", bank);
			CHECK(pnes_debug_coverage_bank(pnes_debug_coverage_index(0x8000, bank)) == bank, "coverage index of bank %u", bank);
		}
		// Each bank's routine is a different length: the bytes after the shortest one only ran where there is code.
		CHECK((0 != map[pnes_debug_coverage_index(0x8009, (u8)(3 * unit))]) == (0 != ran[3]), "the last bank's second INC");
		CHECK(0 == map[pnes_debug_coverage_index(0x8009, 0)], "bank 0 has no code at $8009");
		// The interrupt handler is in the last 16K, at $C200: slot 2.
		CHECK(2 == map[pnes_debug_coverage_index(0xC200, (u8)(3 * unit))], "the handler at $C200 (bank %u) is not covered", 3 * unit);
		CHECK(0xC200 == pnes_debug_coverage_addr(pnes_debug_coverage_index(0xC200, (u8)(3 * unit)), 2), "the handler's entry gives another address");
		CHECK(0 == map[pnes_debug_coverage_index(0xC200, 0)], "bank 0 was never mapped at $C000");
	}

	// Brute force across bank switches: the hit count is what the model says, on any thread count.
	static search_spec_t spec;
	static const u8 alphabet[] = { 0, 1, 2, 3, 8, 9, 10, 11 };
	static search_hit_t hits[SEARCH_MAX_RESULTS];
	pnes_snapshot_t *start = pnes_snapshot_create();
	char err[128];

	tas_seek(&t, 300, tas_engine_emu);
	pnes_snapshot_save(start);

	model_t target = models[300];
	model_nmi(&target, 9);
	model_nmi(&target, 0);
	model_nmi(&target, 10);
	model_nmi(&target, 3);

	u32 want = 0;
	for(u32 s = 0; s < 4096; ++s)
	{
		m = models[300];
		for(u32 f = 0; f < 4; ++f)
		{
			model_nmi(&m, alphabet[(s >> (9 - (3 * f))) & 7]);
		}
		want += (m.r20 == target.r20) && (m.r21 == target.r21);
	}

	memset(&spec, 0, sizeof(spec));
	spec.num_segments = 1;
	spec.seg[0].frames = 4;
	spec.seg[0].num_inputs = 8;
	memcpy(spec.seg[0].inputs, alphabet, 8);
	snprintf(err, sizeof(err), "ram[$20] == %u && ram[$21] == %u", target.r20, target.r21);
	CHECK(expr_parse(&spec.cond, err, NULL, 0), "parse the search condition");
	spec.start = start;
	spec.start_lag = pnes->lag_frames;
	spec.start_frame = 300;

	CHECK(search_pool_start(path, 0), "start search threads on the mapper ROM");
	static const u32 threads[] = { 1, 3, 0 };
	for(u32 i = 0; i < pnes_countof(threads); ++i)
	{
		search_status_t st;
		if(!search_start(&spec, threads[i], err, sizeof(err)))
		{
			CHECK(false, "search_start: %s", err);
			break;
		}
		search_wait();
		search_status(&st);
		const u32 n = search_results(hits, SEARCH_MAX_RESULTS);
		CHECK((st.done == 4096) && (st.hits == want) && (want >= 1), "%u threads: %llu hits, the model says %u",
			threads[i], (unsigned long long)st.hits, want);

		// And the best of them really ends there on the interpreter.
		if(n)
		{
			const int vb = tas_branch_new(&t, b);
			for(u32 f = 0; f < 4; ++f)
			{
				tas_branch_set(&t, vb, 300 + f, 0, hits[0].inputs[f]);
			}
			tas_branch_select(&t, vb);
			tas_seek(&t, 304, tas_engine_emu);
			CHECK((pnes->ram[0x20] == target.r20) && (pnes->ram[0x21] == target.r21), "the first hit does not hold on the interpreter");
			tas_branch_select(&t, b);
			tas_branch_delete(&t, vb);
		}
	}
	search_pool_stop();
	free(start);

	tas_free(&t);
}

//
// Exact timing where SMB does not go: a main loop (NROM) that starts a sprite DMA every turn,
// polls $2002, reads across pages and branches both ways, at a period that drifts against the
// frame. So the frame nearly always ends inside the 513 cycle DMA stall: the interpreter takes
// the interrupt right after the STA $4014, and the JIT has to stop on that very instruction.
// The handler logs how far the loop got, so being one instruction off shows in RAM.
//
static bool write_timing_rom(const char *path, bool poll)
{
	static u8 image[16 + (2 * 0x4000)];
	u8 *prg = image + 16;

	memset(image, 0xEA, sizeof(image));
	memcpy(image, "NES\x1A", 4);
	image[4] = 2;
	image[5] = 0;
	memset(image + 6, 0, 10);

	for(u32 i = 0; i < 0x100; ++i)
	{
		prg[0x40F0 + i] = (u8)(i * 7 + 3); // table at $C0F0: crosses into $C1xx from index $10
	}

	g_p = prg + 0x4200; // reset, $C200
	EMIT(0x78, 0xA2, 0xFF, 0x9A);							// SEI / LDX #$FF / TXS
	EMIT(0xA9, 0x80, 0x8D, 0x00, 0x20);						// LDA #$80 / STA $2000
	EMIT(0xA9, 0xF8, 0x85, 0x50, 0xA9, 0xC0, 0x85, 0x51);	// ($50) = $C0F8
	EMIT(0xA2, 0x09, 0xBD, 0x00, 0xC6, 0x9D, 0x00, 0x06, 0xCA, 0x10, 0xF7);	// copy 10 bytes $C600 -> $0600
	const u16 loop = (u16)(0x8000 + (g_p - prg));
	EMIT(0xE6, 0x40);										// INC $40
	EMIT(0xA9, 0x02, 0x8D, 0x14, 0x40);						// LDA #2 / STA $4014
	EMIT(0xE6, 0x41);										// INC $41
	if(poll)
	{
		EMIT(0xAD, 0x02, 0x20, 0x85, 0x42);					// LDA $2002 / STA $42 (seen as a poll loop: the clock is moved)
	}
	else
	{
		EMIT(0xAD, 0x16, 0x40, 0x85, 0x42);					// LDA $4016 / STA $42
	}
	EMIT(0xA4, 0x40, 0xB9, 0xF0, 0xC0);						// LDY $40 / LDA $C0F0,Y
	EMIT(0x18, 0x65, 0x43, 0x85, 0x43);						// CLC / ADC $43 / STA $43
	EMIT(0xA5, 0x40, 0x29, 0x03, 0xF0, 0x02, 0xE6, 0x44);	// LDA $40 / AND #3 / BEQ +2 / INC $44
	EMIT(0xA6, 0x40, 0xBD, 0x80, 0xC0, 0x45, 0x45, 0x85, 0x45);	// LDX $40 / LDA $C080,X / EOR $45 / STA $45
	// A loop whose index starts as a constant and crosses the page half way: the constant
	// only holds for the first turn.
	EMIT(0xA0, 0x00);										// LDY #0
	EMIT(0xB1, 0x50, 0x45, 0x46, 0x85, 0x46);				// LDA ($50),Y / EOR $46 / STA $46
	EMIT(0xB9, 0xF8, 0xC0, 0x45, 0x47, 0x85, 0x47);			// LDA $C0F8,Y / EOR $47 / STA $47
	EMIT(0xC8, 0xC0, 0x10, 0xD0, 0xEE);						// INY / CPY #$10 / BNE
	// Code in RAM that the program rewrites: the frame can end inside it too.
	EMIT(0x20, 0x00, 0x06, 0xEE, 0x04, 0x06);				// JSR $0600 / INC $0604
	EMIT(0x4C, (u8)loop, (u8)(loop >> 8));					// JMP loop

	g_p = prg + 0x4600; // copied to $0600
	EMIT(0xE6, 0x48, 0x18, 0xA9, 0x00, 0x65, 0x49, 0x85, 0x49, 0x60);	// INC $48 / CLC / LDA #imm / ADC $49 / STA $49 / RTS

	g_p = prg + 0x4400; // NMI, $C400
	EMIT(0x48, 0x8A, 0x48);									// PHA / TXA / PHA
	EMIT(0xA6, 0x30, 0xA5, 0x40, 0x9D, 0x00, 0x03);			// LDX $30 / LDA $40 / STA $0300,X
	EMIT(0xA5, 0x41, 0x9D, 0x00, 0x04);						// LDA $41 / STA $0400,X
	EMIT(0xE6, 0x30);										// INC $30
	EMIT(0x68, 0xAA, 0x68, 0x40);							// PLA / TAX / PLA / RTI

	g_p = prg + (2 * 0x4000) - 6;
	EMIT(0x00, 0xC4, 0x00, 0xC2, 0x00, 0xC2);

	FILE *f = fopen(path, "wb");
	if(!f)
	{
		return false;
	}
	const bool ok = (1 == fwrite(image, sizeof(image), 1, f));
	fclose(f);
	return ok;
}

#define TIMING_FRAMES 600

static void test_timing(const char *path, bool poll)
{
	static tas_t t;
	tas_canon_t *a = malloc(sizeof(*a));
	tas_canon_t *b = malloc(sizeof(*b));
	u32 bad = 0, mid = 0, turns_differ = 0;
	const char *first = NULL;

	printf("=== Exact timing: frames that end in a DMA stall%s ===\n", poll ? ", with a $2002 poll" : "");
	CHECK(write_timing_rom(path, poll), "write the timing ROM");
	CHECK(tas_load(&t, path, NULL), "load the timing ROM");
	if(!t.loaded)
	{
		return;
	}
	const int br = tas_branch_new(&t, 0);
	for(u32 f = 0; f < TIMING_FRAMES; ++f)
	{
		tas_branch_set(&t, br, f, 0, 0);
	}
	tas_branch_select(&t, br);

	// One JIT frame from every interpreter frame: bit for bit.
	for(u32 f = 0; f < TIMING_FRAMES; ++f)
	{
		t.pure = false;
		tas_seek(&t, f, tas_engine_emu);
		tas_run_frame(&t, tas_engine_jit);
		tas_canon(&t, a);
		t.pure = false;
		tas_seek(&t, f, tas_engine_emu);
		tas_run_frame(&t, tas_engine_emu);
		tas_canon(&t, b);
		const char *diff = tas_canon_diff(a, b);
		if(diff)
		{
			first = first ? first : diff;
			++bad;
		}
	}
	CHECK(0 == bad, "%u of %u JIT frames differ from the interpreter's (first in %s)", bad, TIMING_FRAMES, first ? first : "");

	// The interrupt did land between the two counters, and on different turns of the loop.
	for(u32 i = 1; i < 256; ++i)
	{
		mid += (pnes->ram[0x300 + i] != pnes->ram[0x400 + i]);
		turns_differ += ((u8)(pnes->ram[0x300 + i] - pnes->ram[0x300 + i - 1]) != (u8)(pnes->ram[0x301] - pnes->ram[0x300]));
	}
	CHECK(poll || (mid > 60), "the interrupt only landed inside the DMA on %u of 255 frames", mid);
	CHECK(poll || (mid < 255), "the interrupt never landed outside the DMA");
	printf("  (interrupt inside the DMA on %u of 255 frames, %u frames with another number of turns)\n", mid, turns_differ);
	CHECK(poll || (turns_differ > 5), "every frame holds the same number of turns: the loop does not drift");

	// The whole run on the JIT alone.
	t.pure = false;
	tas_seek(&t, 0, tas_engine_emu);
	for(u32 f = 0; f < TIMING_FRAMES; ++f)
	{
		tas_run_frame(&t, tas_engine_jit);
	}
	tas_canon(&t, a);
	t.pure = false;
	tas_seek(&t, 0, tas_engine_emu);
	for(u32 f = 0; f < TIMING_FRAMES; ++f)
	{
		tas_run_frame(&t, tas_engine_emu);
	}
	tas_canon(&t, b);
	const char *diff = tas_canon_diff(a, b);
	CHECK(NULL == diff, "%u frames on the JIT alone end in another state than on the interpreter (%s)", TIMING_FRAMES, diff ? diff : "");

	free(a);
	free(b);
	tas_free(&t);
}

//
// Any other ROM (TAS_ROMS=path;path ./bin/tas-test): commercial games are not in the tree, but
// whatever is at hand gets the same treatment. Scripted input (Start now and then, then
// directions and buttons held for a while), and the JIT held to the interpreter bit for bit.
//
#define REAL_FRAMES 2400

static void test_real_rom(const char *path)
{
	static tas_t t;
	static u64 hashes[REAL_FRAMES + 1];
	static u8 banks[REAL_FRAMES + 1];
	tas_canon_t *a = malloc(sizeof(*a));
	tas_canon_t *b = malloc(sizeof(*b));
	u32 bad = 0, switches = 0, first_bad = 0;
	const char *first = NULL;

	printf("=== %s ===\n", path);
	CHECK(tas_load(&t, path, NULL), "load %s", path);
	if(!t.loaded)
	{
		free(a);
		free(b);
		return;
	}
	printf("  mapper %u, %u x 16K PRG, %u x 8K CHR\n", pnes->mapper_id, pnes->num_prg_banks, pnes->num_chr_banks);

	const int br = tas_branch_new(&t, 0);
	g_rng = 0xC0FFEE;
	u8 held = 0;
	for(u32 f = 0; f < REAL_FRAMES; ++f)
	{
		if(0 == (f % 16))
		{
			held = (u8)(rnd() & 0xC3);				// right, left, B, A
			held = ((held & 0xC0) == 0xC0) ? (held & 0x7F) : held;
		}
		const u8 start = (f < 900) ? ((60 == (f % 90)) ? 0x08 : 0) : ((0 == (rnd() % 600)) ? 0x08 : 0);
		tas_branch_set(&t, br, f, 0, (f < 900) ? start : (u8)(held | start));
	}
	tas_branch_select(&t, br);

	// The interpreter's run.
	for(u32 f = 0; f < REAL_FRAMES; ++f)
	{
		hashes[f] = tas_hash(&t);
		banks[f] = pnes_debug_bank(0x8000);
		switches += (f > 0) && (banks[f] != banks[f - 1]);
		tas_run_frame(&t, tas_engine_emu);
	}
	hashes[REAL_FRAMES] = tas_hash(&t);
	tas_canon(&t, b);
	printf("  the bank at $8000 changed across %u frame boundaries\n", switches);
	CHECK(!pnes->mapper_id || (switches > 0), "a banked game that never switches its bank in %u frames", REAL_FRAMES);

	// The JIT alone, straight through.
	t.pure = false;
	tas_seek(&t, 0, tas_engine_emu);
	for(u32 f = 0; f < REAL_FRAMES; ++f)
	{
		tas_run_frame(&t, tas_engine_jit);
	}
	tas_canon(&t, a);
	const char *diff = tas_canon_diff(a, b);
	CHECK(NULL == diff, "%u frames on the JIT alone end in another state than on the interpreter (%s)", REAL_FRAMES, diff ? diff : "");

	// One JIT frame from every interpreter frame.
	for(u32 f = 0; f < REAL_FRAMES; ++f)
	{
		t.pure = false;
		tas_seek(&t, f, tas_engine_emu);
		bad += (tas_hash(&t) != hashes[f]);
		tas_run_frame(&t, tas_engine_jit);
		tas_canon(&t, a);
		t.pure = false;
		tas_seek(&t, f, tas_engine_emu);
		tas_run_frame(&t, tas_engine_emu);
		tas_canon(&t, b);
		diff = tas_canon_diff(a, b);
		if(diff || (tas_hash(&t) != hashes[f + 1]))
		{
			first_bad = first ? first_bad : f;
			first = first ? first : (diff ? diff : "hash");
			++bad;
		}
	}
	CHECK(0 == bad, "%u of %u frames: a JIT frame differs from the interpreter's, or a seek lands elsewhere (first: frame %u, %s)",
		bad, REAL_FRAMES, first_bad, first ? first : "");

	// Seeks, backwards and forwards, land on the straight run.
	bad = 0;
	for(u32 i = 0; i < 60; ++i)
	{
		const u32 f = rnd() % (REAL_FRAMES + 1);
		tas_seek(&t, f, (i & 1) ? tas_engine_jit : tas_engine_emu);
		bad += (tas_hash(&t) != hashes[f]) || ((f < REAL_FRAMES) && (pnes_debug_bank(0x8000) != banks[f]));
	}
	CHECK(0 == bad, "%u of 60 seeks land in a different state", bad);

	free(a);
	free(b);
	tas_free(&t);
}

void test_real_roms(const char *list)
{
	char buf[2048];
	snprintf(buf, sizeof(buf), "%s", list);
	for(char *p = strtok(buf, ";"); p; p = strtok(NULL, ";"))
	{
		test_real_rom(p);
	}
}

// For the server test: the same ROM as a file.
bool test_mapper_write_rom(const char *path, u32 mapper)
{
	return ((1 == mapper) || (2 == mapper) || (9 == mapper)) && write_rom(path, mapper);
}

void test_mapper(const char *tmp_dir)
{
	char path[600];

	snprintf(path, sizeof(path), "%s/uxrom.nes", tmp_dir);
	test_one(path, 2, "UxROM");
	remove(path);

	snprintf(path, sizeof(path), "%s/timing.nes", tmp_dir);
	test_timing(path, false);
	remove(path);
	test_timing(path, true);
	remove(path);

	snprintf(path, sizeof(path), "%s/mmc1.nes", tmp_dir);
	test_one(path, 1, "MMC1");
	remove(path);

	snprintf(path, sizeof(path), "%s/mmc2.nes", tmp_dir);
	test_one(path, 9, "MMC2");
	remove(path);
}
