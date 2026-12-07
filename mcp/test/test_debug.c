#include "tas.h"
#include "test.h"

#include <decode.h>

//
// Stepping and watchpoints, on the scripted SMB movie.
//

#define GAMEPLAY 400 // a frame in the middle of the scripted run

static u16 nmi_vector(void)
{
	return pnes_read_u16(0xFFFA);
}

// Stepping instruction by instruction must give exactly what running whole frames gives.
static void test_step_equals_run(tas_t *t)
{
	u64 want[6];

	tas_seek(t, GAMEPLAY, tas_engine_emu);
	for(u32 i = 0; i < 6; ++i)
	{
		tas_run_frame(t, tas_engine_emu);
		want[i] = tas_hash(t);
	}

	static const u64 chunk[] = { 1, 7, 1000, ~(u64)0 };
	for(u32 c = 0; c < pnes_countof(chunk); ++c)
	{
		u64 steps = 0;
		u32 bad = 0;

		tas_seek(t, GAMEPLAY, tas_engine_emu);
		for(u32 i = 0; i < 6; ++i)
		{
			pnes_debug_result_t r;
			do
			{
				tas_step(t, chunk[c], false, &r);
				steps += r.steps;
				CHECK(r.frame_ended == !t->mid, "mid flag out of step with the frame boundary");
			}
			while(!r.frame_ended);

			bad += (tas_hash(t) != want[i]) || (t->frame != (GAMEPLAY + i + 1));
		}
		CHECK(0 == bad, "stepping %llu at a time: %u of 6 frames end in a different state", (unsigned long long)chunk[c], bad);
		CHECK((steps > 6000) && (steps < 200000), "6 frames took %llu instructions", (unsigned long long)steps);
	}

	// A seek or a frame run from the middle of a frame must still be exact.
	pnes_debug_result_t r;
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	tas_step(t, 500, false, &r);
	CHECK(t->mid && (GAMEPLAY == t->frame), "500 steps should stay inside the frame");
	tas_run_frame(t, tas_engine_emu);
	CHECK(!t->mid && (tas_hash(t) == want[0]), "finishing a frame from its middle");
	tas_step(t, 500, false, &r);
	tas_run_frame(t, tas_engine_jit); // the JIT cannot resume a frame: the interpreter finishes it
	CHECK(t->pure && (tas_hash(t) == want[1]), "a JIT run from the middle of a frame must finish it on the interpreter");
	tas_step(t, 500, false, &r);
	tas_seek(t, GAMEPLAY + 1, tas_engine_emu);
	CHECK(!t->mid && (tas_hash(t) == want[0]), "seeking from the middle of a frame");
	tas_step(t, 500, false, &r);
	tas_seek(t, GAMEPLAY + 3, tas_engine_emu);
	CHECK(tas_hash(t) == want[2], "seeking forward from the middle of a frame");
}

//
// With all of RAM write-watched, every byte an instruction changes must be reported, with
// the value it got. The memory diff is the oracle.
//
static void test_write_watch_oracle(tas_t *t)
{
	static u8 before[0x800];
	u32 unreported = 0, wrong_value = 0, wrong_pc = 0, stops = 0, changed_bytes = 0, stack_hits = 0;

	pnes_debug_watch_clear();
	const int id = pnes_debug_watch_add(0x0000, 0x07FF, PNES_DEBUG_WRITE);
	CHECK(id >= 0, "watch_add");

	tas_seek(t, GAMEPLAY, tas_engine_emu);
	for(u32 n = 0; n < 60000; ++n)
	{
		pnes_debug_result_t r;
		const u16 pc = pnes->pc;
		memcpy(before, pnes->ram, sizeof(before));

		tas_step(t, 1, false, &r);
		if(t->frame >= (GAMEPLAY + 4))
		{
			break;
		}

		stops += (pnes_debug_stop_watch == r.reason);

		for(u32 a = 0; a < 0x800; ++a)
		{
			if(before[a] == pnes->ram[a])
			{
				continue;
			}
			++changed_bytes;

			bool found = false;
			for(u32 h = 0; (h < r.num_hits) && (h < PNES_DEBUG_MAX_HITS); ++h)
			{
				if((u32)(r.hits[h].addr & 0x7FF) == a)
				{
					found = true;
					wrong_value += (r.hits[h].value != pnes->ram[a]);
					// The interrupt at the frame boundary pushes too; those are reported at the vector.
					wrong_pc += (r.hits[h].pc != pc) && (r.hits[h].pc != nmi_vector());
					stack_hits += ((a >= 0x100) && (a < 0x200));
				}
			}
			unreported += !found;
		}

		for(u32 h = 0; (h < r.num_hits) && (h < PNES_DEBUG_MAX_HITS); ++h)
		{
			CHECK((PNES_DEBUG_WRITE == r.hits[h].kind) && (id == r.hits[h].watch), "hit %u has kind %u watch %d", h, r.hits[h].kind, r.hits[h].watch);
		}
	}

	CHECK(changed_bytes > 500, "only %u RAM bytes changed in 4 frames", changed_bytes);
	CHECK(stops > 500, "only %u watch stops", stops);
	CHECK(stack_hits > 50, "only %u stack writes were reported", stack_hits);
	CHECK(0 == unreported, "%u changed RAM bytes were not reported", unreported);
	CHECK(0 == wrong_value, "%u reported writes carry the wrong value", wrong_value);
	CHECK(0 == wrong_pc, "%u reported writes carry the wrong pc", wrong_pc);

	pnes_debug_watch_clear();
}

static void test_page_table_untouched(tas_t *t)
{
	static page_info_t before[0x10000 / PAGE_SIZE];

	tas_seek(t, GAMEPLAY, tas_engine_emu);
	memcpy(before, pnes->page_table, sizeof(before));

	pnes_debug_watch_clear();
	pnes_debug_watch_add(0x0000, 0xFFFF, PNES_DEBUG_READ | PNES_DEBUG_WRITE);
	pnes_debug_watch_add(0x2000, 0x2007, PNES_DEBUG_WRITE);
	pnes_debug_watch_add(0x8000, 0x80FF, PNES_DEBUG_EXEC);

	pnes_debug_result_t r;
	for(u32 i = 0; i < 2000; ++i)
	{
		tas_step(t, 3, false, &r);
		if(0 != memcmp(before, pnes->page_table, sizeof(before)))
		{
			CHECK(false, "the page table is still hooked after a debug run (step %u)", i);
			break;
		}
	}
	CHECK(true, "page table");
	pnes_debug_watch_clear();
}

// Watches that never match, or are ignored, must not change what the game does.
static void test_watches_are_transparent(tas_t *t)
{
	tas_seek(t, GAMEPLAY + 30, tas_engine_emu);
	const u64 want = tas_hash(t);
	const u64 want_soft = tas_soft_hash(t);

	pnes_debug_watch_clear();
	pnes_debug_watch_add(0x0000, 0xFFFF, PNES_DEBUG_READ | PNES_DEBUG_WRITE | PNES_DEBUG_EXEC);

	// Everything watched, stopping all the time.
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	u64 stops = 0;
	while(t->frame < (GAMEPLAY + 30))
	{
		pnes_debug_result_t r;
		tas_step(t, ~(u64)0, false, &r);
		stops += (pnes_debug_stop_watch == r.reason);
	}
	CHECK(!t->mid && (tas_hash(t) == want), "running with everything watched changed the result");
	CHECK(stops > 100000, "only %llu stops with everything watched", (unsigned long long)stops);

	// Everything watched but ignored: no stops at all.
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	while(t->frame < (GAMEPLAY + 30))
	{
		pnes_debug_result_t r;
		tas_step(t, ~(u64)0, true, &r);
		CHECK(r.frame_ended && (pnes_debug_stop_frame == r.reason) && (0 == r.num_hits), "an ignored watch stopped the run");
	}
	CHECK(tas_hash(t) == want, "running with watches ignored changed the result");

	// With watches still registered the other paths are unaffected, the JIT included.
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	tas_seek(t, GAMEPLAY + 30, tas_engine_emu);
	CHECK(tas_hash(t) == want, "registered watches changed a plain interpreter run");
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	tas_seek(t, GAMEPLAY + 30, tas_engine_jit);
	CHECK(tas_soft_hash(t) == want_soft, "registered watches changed a JIT run");

	pnes_debug_watch_clear();
}

static void test_exec_breakpoint(tas_t *t)
{
	const u16 nmi = nmi_vector();
	pnes_debug_result_t r;

	pnes_debug_watch_clear();
	const int id = pnes_debug_watch_add(nmi, nmi, PNES_DEBUG_EXEC);

	// At a frame boundary pc is already the handler; running must move on, not stick.
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	CHECK(pnes->pc == nmi, "expected to stand on the NMI handler at a frame boundary (pc %04X)", pnes->pc);

	for(u32 i = 0; i < 5; ++i)
	{
		tas_step(t, ~(u64)0, false, &r);
		CHECK(pnes_debug_stop_watch == r.reason, "run %u did not stop on the breakpoint (reason %d)", i, r.reason);
		CHECK(pnes->pc == nmi, "run %u stopped at %04X", i, pnes->pc);
		CHECK(r.frame_ended && (t->frame == (GAMEPLAY + i + 1)) && !t->mid, "run %u: frame %u", i, t->frame);
		CHECK((r.num_hits >= 1) && (PNES_DEBUG_EXEC == r.hits[r.num_hits - 1].kind)
			&& (nmi == r.hits[r.num_hits - 1].addr) && (id == r.hits[r.num_hits - 1].watch), "run %u: wrong hit", i);
		CHECK(r.steps > 1000, "run %u took %llu steps", i, (unsigned long long)r.steps);
	}

	// A breakpoint in the middle of the frame: the instruction after the handler's first.
	decode_t d;
	decode_at(&d, nmi);
	const u16 second = (u16)(nmi + d.size);
	pnes_debug_watch_clear();
	pnes_debug_watch_add(second, second, PNES_DEBUG_EXEC);
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	tas_step(t, ~(u64)0, false, &r);
	CHECK((pnes_debug_stop_watch == r.reason) && (pnes->pc == second) && (1 == r.steps) && t->mid && !r.frame_ended,
		"breakpoint on the second instruction: pc %04X steps %llu", pnes->pc, (unsigned long long)r.steps);

	pnes_debug_watch_clear();
}

static void test_who_wrote_and_read(tas_t *t)
{
	pnes_debug_result_t r;

	// Who writes the player's x position ($86)?
	pnes_debug_watch_clear();
	pnes_debug_watch_add(0x0086, 0x0086, PNES_DEBUG_WRITE);
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	tas_step(t, ~(u64)0, false, &r);
	CHECK(pnes_debug_stop_watch == r.reason, "nothing wrote $86 in a gameplay frame");
	if(pnes_debug_stop_watch == r.reason)
	{
		CHECK((1 == r.num_hits) && (0x86 == r.hits[0].addr) && (PNES_DEBUG_WRITE == r.hits[0].kind), "wrong hit for $86");
		CHECK(r.hits[0].pc >= 0x8000, "writer pc %04X is not in ROM", r.hits[0].pc);
		CHECK(r.hits[0].value == pnes->ram[0x86], "reported value %02X, memory has %02X", r.hits[0].value, pnes->ram[0x86]);
		CHECK(t->mid && (GAMEPLAY == t->frame), "the stop should be inside the frame");

		// The instruction at that pc really is a store.
		decode_t d;
		const char *text = decode_at_get_disasm(&d, r.hits[0].pc);
		CHECK(('S' == text[0]) || ('I' == text[0]) || ('D' == text[0]) || ('A' == text[0]) || ('L' == text[0]) || ('R' == text[0]),
			"writer at %04X is '%s'", r.hits[0].pc, text);
	}

	// A mirror of the same byte is a different address and must not match.
	pnes_debug_watch_clear();
	pnes_debug_watch_add(0x0886, 0x0886, PNES_DEBUG_WRITE);
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	tas_step(t, ~(u64)0, false, &r);
	CHECK(pnes_debug_stop_frame == r.reason, "a watch on the mirror $0886 matched a write to $0086");

	// The controller port: SMB strobes and reads it every frame. Button A comes first.
	pnes_debug_watch_clear();
	pnes_debug_watch_add(0x4016, 0x4016, PNES_DEBUG_READ);
	for(u32 pass = 0; pass < 2; ++pass)
	{
		int b = tas_branch_new(t, 0);
		tas_branch_select(t, b);
		tas_branch_set(t, b, GAMEPLAY, 0, pass ? 0x01 : 0x00);
		tas_seek(t, GAMEPLAY, tas_engine_emu);
		tas_step(t, ~(u64)0, false, &r);
		CHECK((pnes_debug_stop_watch == r.reason) && (0x4016 == r.hits[0].addr) && (PNES_DEBUG_READ == r.hits[0].kind),
			"no read of $4016 in a gameplay frame");
		CHECK((u32)(r.hits[0].value & 1) == pass, "first controller read returned %u with A %s", r.hits[0].value & 1, pass ? "held" : "released");
		tas_branch_select(t, 0);
		tas_branch_delete(t, b);
	}

	// PPU register writes are visible too (an IO page): SMB writes $2000 in its NMI handler.
	pnes_debug_watch_clear();
	pnes_debug_watch_add(0x2000, 0x2000, PNES_DEBUG_WRITE);
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	const u64 want = tas_hash(t);
	tas_step(t, ~(u64)0, false, &r);
	CHECK((pnes_debug_stop_watch == r.reason) && (0x2000 == r.hits[0].addr), "no write to $2000 in a frame");
	CHECK(r.hits[0].value == pnes->ppu.ctrl, "the PPU did not get the watched write (%02X vs %02X)", r.hits[0].value, pnes->ppu.ctrl);
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	CHECK(tas_hash(t) == want, "seek after a watch stop");

	pnes_debug_watch_clear();
}

static void test_stack_watch(tas_t *t)
{
	pnes_debug_result_t r;
	u32 jsr = 0, rts = 0, bad = 0, nmi_pushes = 0;

	pnes_debug_watch_clear();
	pnes_debug_watch_add(0x0100, 0x01FF, PNES_DEBUG_READ | PNES_DEBUG_WRITE);

	tas_seek(t, GAMEPLAY, tas_engine_emu);
	while(t->frame < (GAMEPLAY + 2))
	{
		const u16 pc = pnes->pc;
		const u8 sp = pnes->sp;
		const u8 opcode = pnes_read_u8(pc);

		tas_step(t, 1, false, &r);

		if(0x20 == opcode) // JSR pushes the return address, high byte first
		{
			++jsr;
			bad += !((r.num_hits >= 2)
				&& (r.hits[0].addr == (0x100 | sp)) && (r.hits[0].value == (u8)((pc + 2) >> 8))
				&& (r.hits[1].addr == (0x100 | (u8)(sp - 1))) && (r.hits[1].value == (u8)(pc + 2))
				&& (PNES_DEBUG_WRITE == r.hits[0].kind));
		}
		else if(0x60 == opcode) // RTS pops it
		{
			++rts;
			bad += !((r.num_hits >= 2)
				&& (r.hits[0].addr == (0x100 | (u8)(sp + 1))) && (r.hits[1].addr == (0x100 | (u8)(sp + 2)))
				&& (PNES_DEBUG_READ == r.hits[0].kind));
		}

		if(r.frame_ended)
		{
			for(u32 h = 0; (h < r.num_hits) && (h < PNES_DEBUG_MAX_HITS); ++h)
			{
				nmi_pushes += (r.hits[h].pc == nmi_vector()) && (PNES_DEBUG_WRITE == r.hits[h].kind);
			}
		}
	}

	CHECK((jsr > 50) && (rts > 50), "only %u JSR and %u RTS in two frames", jsr, rts);
	CHECK(0 == bad, "%u JSR/RTS did not report their stack accesses", bad);
	CHECK(6 == nmi_pushes, "the two frame interrupts reported %u pushes, expected 6", nmi_pushes);

	pnes_debug_watch_clear();
}

static void test_watch_api(void)
{
	u16 first, last;
	u8 kinds;

	pnes_debug_watch_clear();
	CHECK(pnes_debug_watch_add(0x10, 0x0F, PNES_DEBUG_READ) < 0, "a reversed range must be refused");
	CHECK(pnes_debug_watch_add(0x10, 0x10, 0) < 0, "a watch with no kind must be refused");
	CHECK(pnes_debug_watch_add(0x10, 0x10, 0x80) < 0, "a watch with an unknown kind must be refused");
	CHECK(!pnes_debug_watch_remove(0) && !pnes_debug_watch_remove(-1) && !pnes_debug_watch_remove(1000), "removing a watch that is not there");

	for(int i = 0; i < PNES_DEBUG_MAX_WATCHES; ++i)
	{
		CHECK(i == pnes_debug_watch_add((u16)i, (u16)(i + 1), PNES_DEBUG_WRITE), "watch %d", i);
	}
	CHECK(pnes_debug_watch_add(1, 1, PNES_DEBUG_READ) < 0, "one watch too many must be refused");
	CHECK(pnes_debug_watch_get(5, &first, &last, &kinds) && (5 == first) && (6 == last) && (PNES_DEBUG_WRITE == kinds), "watch_get");
	CHECK(pnes_debug_watch_remove(5) && !pnes_debug_watch_get(5, &first, &last, &kinds), "watch_remove");
	CHECK(5 == pnes_debug_watch_add(7, 7, PNES_DEBUG_EXEC), "a freed slot is reused");
	pnes_debug_watch_clear();
	CHECK(!pnes_debug_watch_get(0, &first, &last, &kinds), "watch_clear");
}

// The coverage map holds exactly the addresses of the instructions that ran.
static void test_coverage(tas_t *t)
{
	static u8 map[PNES_DEBUG_COVERAGE_SIZE], want[PNES_DEBUG_COVERAGE_SIZE];
	pnes_debug_result_t r;
	u32 wrong = 0, marked = 0;

	tas_seek(t, GAMEPLAY, tas_engine_emu);
	while(t->frame < (GAMEPLAY + 3))
	{
		want[pnes_debug_coverage_index(pnes->pc, pnes_debug_bank(pnes->pc))] = (u8)((pnes->pc >= 0xC000) ? 2 : 1);
		tas_step(t, 1, true, &r);
	}

	tas_seek(t, GAMEPLAY, tas_engine_emu);
	const u64 before = tas_hash(t);
	pnes_debug_set_coverage(map);
	while(t->frame < (GAMEPLAY + 3))
	{
		tas_step(t, ~(u64)0, true, &r);
	}
	pnes_debug_set_coverage(NULL);

	for(u32 a = 0; a < PNES_DEBUG_COVERAGE_SIZE; ++a)
	{
		wrong += (map[a] != want[a]);
		marked += (0 != map[a]);
		// The entry gives its CPU address back.
		wrong += map[a] && (pnes_debug_coverage_index(pnes_debug_coverage_addr(a, map[a]), pnes_debug_coverage_bank(a)) != a);
	}
	CHECK(0 == wrong, "%u addresses differ between the coverage map and single stepping", wrong);
	CHECK((marked > 500) && (marked < 20000), "%u instructions covered in 3 frames", marked);

	// Off again: nothing is written, and the run is the same.
	memset(map, 0, sizeof(map));
	tas_seek(t, GAMEPLAY, tas_engine_emu);
	CHECK(tas_hash(t) == before, "coverage changed the state");
	tas_step(t, ~(u64)0, true, &r);
	for(u32 a = 0; a < PNES_DEBUG_COVERAGE_SIZE; ++a)
	{
		if(map[a])
		{
			CHECK(false, "coverage written after it was turned off");
			break;
		}
	}
}

void test_debug(tas_t *t)
{
	printf("=== Stepping and watchpoints ===\n");

	tas_branch_select(t, 0);
	test_watch_api();
	test_step_equals_run(t);
	test_write_watch_oracle(t);
	test_page_table_untouched(t);
	test_watches_are_transparent(t);
	test_exec_breakpoint(t);
	test_who_wrote_and_read(t);
	test_stack_watch(t);
	test_coverage(t);
}
