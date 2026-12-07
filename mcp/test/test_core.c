#include "tas.h"
#include "test.h"

#include "plat.h"

//
// Tests for the session core. Run from the repo root; needs smb.nes there.
//

u32 g_checks = 0;
u32 g_failed = 0;

#define MOVIE_FRAMES 3000

static char g_tmp[256];

static const char *tmp_path(const char *name)
{
	static char buf[512];
	snprintf(buf, sizeof(buf), "%s/%s", g_tmp, name);
	return buf;
}

// Deterministic SMB input: press start, then run right with pseudo random jumps.
static u8 script_input(u32 f)
{
	static u32 lcg_frame = 0xFFFFFFFF;
	static u32 lcg = 0;
	u8 v = 0;

	if(f < 40)
	{
		return 0;
	}
	if(f < 44)
	{
		return 0x08;
	}
	if(f < 120)
	{
		return 0;
	}

	if(lcg_frame != f)
	{
		lcg = (f * 2654435761u) ^ 0x5bd1e995;
		lcg ^= lcg >> 15;
		lcg_frame = f;
	}

	v = 0x80 | 0x02; // right + B
	if((f / 23) & 1)
	{
		v |= 0x01; // hold A for a while
	}
	if(0 == (lcg & 0x3F))
	{
		v ^= 0xC0; // occasionally left instead of right
	}
	if(0 == ((lcg >> 8) & 0x7F))
	{
		v |= 0x20; // down
	}
	return v;
}

// Write the scripted movie as an FM2 by building it in a branch of an empty session.
static bool write_script_movie(tas_t *t, const char *path, u32 frames)
{
	if(!tas_load(t, ROM, NULL))
	{
		return false;
	}

	int b = tas_branch_new(t, 0);
	if(b < 0)
	{
		return false;
	}

	for(u32 f = 0; f < frames; ++f)
	{
		if(!tas_branch_set(t, b, f, 0, script_input(f)))
		{
			return false;
		}
	}
	// Make sure the movie is exactly `frames` long even if the last inputs are zero.
	tas_branch_set(t, b, frames - 1, 1, 1);
	tas_branch_set(t, b, frames - 1, 1, 0);

	const bool ok = tas_export_fm2(t, b, path);
	tas_free(t);
	return ok;
}

static void restore(tas_t *t, const pnes_snapshot_t *s, u32 lag, u32 frame)
{
	pnes_snapshot_load(s);
	pnes->lag_frames = lag;
	t->frame = frame;
}

//
// The interpreter's timeline is the reference. From each of its frames the JIT runs one
// frame. With exact timing (what the session and the searches use) it must reach the same
// state bit for bit: registers, flags, RAM, PPU and every clock.
//
// Without it the JIT only has to reach the same game-visible state (see tas_canon_soften):
// the engines then take the frame interrupt a few cycles apart, so a frame that ends in the
// middle of game code (level loads, lag frames) can catch a write on one side only. That
// is a transient: both sides agree again a few frames later, each continuing on its own
// engine. A difference that does not heal is a real divergence.
//
#define LOCKSTEP_HEAL_FRAMES 8

static void test_lockstep(tas_t *t, const u32 frames, bool smb_moves, u32 allowed, bool exact_timing)
{
	printf("=== Lockstep%s: one JIT frame from every interpreter frame, %u frames ===\n", exact_timing ? "" : " (JIT without exact timing)", frames);
	pnes_jit_set_exact_timing(exact_timing);

	pnes_snapshot_t *s = pnes_snapshot_create();
	pnes_snapshot_t *sj = pnes_snapshot_create();
	pnes_snapshot_t *se = pnes_snapshot_create();
	tas_canon_t *a = malloc(sizeof(*a));
	tas_canon_t *b = malloc(sizeof(*b));
	u32 mismatches = 0, transients = 0, exact = 0, moved = 0;

	tas_seek(t, 0, tas_engine_emu);

	for(u32 f = 0; f < frames; ++f)
	{
		const u32 lag = pnes->lag_frames;
		pnes_snapshot_save(s);

		tas_run_frame(t, tas_engine_jit);
		tas_canon(t, a);
		pnes_snapshot_save(sj);
		const u32 lag_j = pnes->lag_frames;

		restore(t, s, lag, f);
		tas_run_frame(t, tas_engine_emu);
		tas_canon(t, b);
		pnes_snapshot_save(se);
		const u32 lag_e = pnes->lag_frames;

		exact += (NULL == tas_canon_diff(a, b));
		moved += (b->ram[0x86] > 0x40); // SMB: player x
		tas_canon_soften(a);
		tas_canon_soften(b);

		if(tas_canon_diff(a, b))
		{
			restore(t, sj, lag_j, f + 1);
			for(u32 i = 0; i < LOCKSTEP_HEAL_FRAMES; ++i)
			{
				tas_run_frame(t, tas_engine_jit);
			}
			tas_canon(t, a);

			restore(t, se, lag_e, f + 1);
			for(u32 i = 0; i < LOCKSTEP_HEAL_FRAMES; ++i)
			{
				tas_run_frame(t, tas_engine_emu);
			}
			tas_canon(t, b);

			tas_canon_soften(a);
			tas_canon_soften(b);

			const char *diff = tas_canon_diff(a, b);
			if(diff)
			{
				if(mismatches < 5)
				{
					printf("  frame %u: the JIT diverges from the interpreter in %s and stays diverged\n", f, diff);
				}
				++mismatches;
			}
			else
			{
				++transients;
			}

			restore(t, se, lag_e, f + 1);
		}
	}

	printf("  (bit-identical on %u of %u frames, %u one-frame timing transients)\n", exact, frames, transients);
	CHECK(mismatches <= allowed, "%u of %u frames diverge between the engines (%u expected)", mismatches, frames, allowed);
	CHECK(!exact_timing || (exact == frames), "only %u of %u JIT frames are bit-identical to the interpreter's", exact, frames);
	pnes_jit_set_exact_timing(true);
	CHECK(transients < (frames / 50), "%u timing transients is suspiciously many", transients);
	CHECK(!smb_moves || (moved > 500), "the player only moved on %u frames (inputs not applied?)", moved);

	free(s);
	free(sj);
	free(se);
	free(a);
	free(b);
}

//
// What a search does: start from an interpreter state and run many frames on the JIT.
//
static void test_jit_windows(tas_t *t, const u64 *soft)
{
	printf("=== JIT windows: 40 JIT frames from every 100th interpreter frame ===\n");

	u32 bad = 0;
	for(u32 start = 0; (start + 40) <= MOVIE_FRAMES; start += 100)
	{
		tas_seek(t, start, tas_engine_emu);
		for(u32 i = 0; i < 40; ++i)
		{
			tas_run_frame(t, tas_engine_jit);
		}
		if(tas_soft_hash(t) != soft[start + 40])
		{
			if(bad++ < 5)
			{
				printf("  window %u..%u ends in a different state\n", start, start + 40);
			}
		}
	}
	CHECK(0 == bad, "%u JIT windows diverged from the interpreter", bad);
}

// Hash of every frame of a branch from one uninterrupted interpreter run.
static u64 *straight_hashes(tas_t *t, int branch, u32 frames, bool soft)
{
	u64 *h = malloc((frames + 1) * sizeof(*h));

	tas_branch_select(t, branch);
	for(u32 f = 0; f <= frames; ++f)
	{
		h[f] = soft ? tas_soft_hash(t) : tas_hash(t);
		if(f < frames)
		{
			tas_run_frame(t, tas_engine_emu);
		}
	}
	return h;
}

static void test_seek(tas_t *t)
{
	printf("=== Seek ===\n");

	u64 *h = straight_hashes(t, 0, MOVIE_FRAMES + 300, false);
	u32 bad = 0;
	u32 rng = 12345;

	// Interleave JIT seeks: they must never leak into what an interpreter seek returns.
	for(u32 i = 0; i < 400; ++i)
	{
		rng = (rng * 1664525u) + 1013904223u;
		const u32 f = (rng >> 8) % (MOVIE_FRAMES + 300);

		if(rng & 1)
		{
			tas_seek(t, (rng >> 4) % (MOVIE_FRAMES + 300), tas_engine_jit);
		}

		tas_seek(t, f, tas_engine_emu);
		if((t->frame != f) || !t->pure || (tas_hash(t) != h[f]))
		{
			if(bad++ < 5)
			{
				printf("  seek to %u landed wrong\n", f);
			}
		}
	}
	CHECK(0 == bad, "%u of 400 random seeks gave the wrong state", bad);

	// Edges: keyframe exactly, one before, one after, start, end, past the end.
	static const u32 edges[] = { 0, 1, 127, 128, 129, 255, 256, MOVIE_FRAMES - 1, MOVIE_FRAMES, MOVIE_FRAMES + 299 };
	for(u32 i = 0; i < pnes_countof(edges); ++i)
	{
		tas_seek(t, edges[i], tas_engine_emu);
		CHECK(tas_hash(t) == h[edges[i]], "seek to edge frame %u", edges[i]);
	}

	// Seeking backwards by one, repeatedly.
	bad = 0;
	for(u32 f = 700; f > 600; --f)
	{
		tas_seek(t, f, tas_engine_emu);
		bad += (tas_hash(t) != h[f]);
	}
	CHECK(0 == bad, "%u wrong states stepping backwards", bad);

	// Hashes must actually change from frame to frame once the game runs.
	u32 same = 0;
	for(u32 f = 200; f < MOVIE_FRAMES; ++f)
	{
		same += (h[f] == h[f + 1]);
	}
	CHECK(0 == same, "%u consecutive frames have the same hash", same);

	free(h);
}

static void test_branches(tas_t *t)
{
	printf("=== Branches ===\n");

	const u32 edit = 300;
	const u32 far = 500; // before the scripted run first dies: after that the game reconverges
	u64 *base = straight_hashes(t, 0, MOVIE_FRAMES, false);

	int b = tas_branch_new(t, 0);
	CHECK(b > 0, "branch_new");
	CHECK(!tas_branch_set(t, 0, 10, 0, 0xFF), "the movie itself must not be editable");
	CHECK(!tas_branch_delete(t, 0), "the movie itself must not be deletable");

	// An untouched branch is the movie.
	tas_branch_select(t, b);
	tas_seek(t, far, tas_engine_emu);
	CHECK(tas_hash(t) == base[far], "fresh branch differs from the movie");

	// Edit while standing past the edit: the live state must be recomputed.
	const u8 old = tas_branch_get(t, b, edit, 0);
	CHECK(tas_branch_set(t, b, edit, 0, (u8)(old ^ 0x81)), "branch_set");
	CHECK(far == t->frame, "edit moved the cursor to %u", t->frame);
	CHECK(tas_hash(t) != base[far], "edit at %u did not change frame %u", edit, far);
	const u64 edited_far = tas_hash(t);

	// Frame `edit` is the state before the changed input: identical. The next one is not.
	tas_seek(t, edit, tas_engine_emu);
	CHECK(tas_hash(t) == base[edit], "state at the edited frame changed");
	tas_seek(t, edit + 1, tas_engine_emu);
	CHECK(tas_hash(t) != base[edit + 1], "state after the edited frame did not change");

	// The branch must agree with a straight run of itself, on both engines, after seeks.
	u64 *eh = straight_hashes(t, b, MOVIE_FRAMES, false);
	CHECK(eh[far] == edited_far, "straight run of the branch differs from the reseek after the edit");
	u32 bad = 0, rng = 99;
	for(u32 i = 0; i < 200; ++i)
	{
		rng = (rng * 1664525u) + 1013904223u;
		const u32 f = (rng >> 8) % MOVIE_FRAMES;
		tas_seek(t, f, tas_engine_emu);
		bad += (tas_hash(t) != eh[f]);
	}
	CHECK(0 == bad, "%u of 200 seeks in the edited branch gave the wrong state", bad);

	// The movie is untouched.
	tas_branch_select(t, 0);
	tas_seek(t, far, tas_engine_emu);
	CHECK(tas_hash(t) == base[far], "editing a branch changed the movie");
	CHECK(tas_branch_get(t, 0, edit, 0) == old, "editing a branch changed the movie's input");

	// Undo the edit: the branch is the movie again.
	tas_branch_select(t, b);
	tas_branch_set(t, b, edit, 0, old);
	tas_seek(t, far, tas_engine_emu);
	CHECK(tas_hash(t) == base[far], "undoing the edit did not restore the movie");

	// A branch of a branch, extended past the end of the movie.
	tas_branch_set(t, b, edit, 0, (u8)(old ^ 0x81));
	int c = tas_branch_new(t, b);
	CHECK(c > 0, "branch of a branch");
	CHECK(tas_branch_set(t, c, MOVIE_FRAMES + 50, 0, 0x01), "extend a branch");
	tas_branch_select(t, c);
	tas_seek(t, far, tas_engine_emu);
	CHECK(tas_hash(t) == edited_far, "child branch differs from its parent before its own edit");
	CHECK(!tas_branch_delete(t, c), "deleting the selected branch must fail");
	tas_branch_select(t, 0);
	CHECK(tas_branch_delete(t, c), "branch_delete");
	CHECK(!tas_branch_select(t, c), "selecting a deleted branch must fail");

	// Export the edited branch, reload it as a movie: same states.
	const char *path = tmp_path("edited.fm2");
	char path_copy[512];
	snprintf(path_copy, sizeof(path_copy), "%s", path);
	CHECK(tas_export_fm2(t, b, path_copy), "export_fm2");

	tas_free(t);
	CHECK(tas_load(t, ROM, path_copy), "reload the exported movie");
	CHECK(MOVIE_FRAMES == t->br[0].num_frames, "exported movie has %u frames", t->br[0].num_frames);
	bad = 0;
	for(u32 f = 0; f <= MOVIE_FRAMES; f += 37)
	{
		tas_seek(t, f, tas_engine_emu);
		bad += (tas_hash(t) != eh[f]);
	}
	CHECK(0 == bad, "%u states differ after export and reload", bad);

	free(base);
	free(eh);
}

//
// The real thing: HappyLee's warpless SMB movie. It only stays in sync if lag frames land
// on the same frames as in FCEUX, which takes exact CPU cycle counts and sprite 0 timing.
//

static void test_real_movie(tas_t *t)
{
	printf("=== Real movie: %s ===\n", REAL_MOVIE);

	if(0 != access(REAL_MOVIE, R_OK))
	{
		printf("  (skipped: %s not found)\n", REAL_MOVIE);
		return;
	}

	tas_free(t);
	CHECK(tas_load(t, ROM, REAL_MOVIE), "load %s", REAL_MOVIE);
	if(!t->loaded)
	{
		return;
	}

	const u32 n = t->br[0].num_frames;
	CHECK(67413 == n, "movie has %u frames", n);

	// World 8-4 beaten: world 8, level 4, victory mode.
	tas_seek(t, n, tas_engine_emu);
	CHECK((7 == pnes->ram[0x75F]) && (3 == pnes->ram[0x75C]) && (2 == pnes->ram[0x770]),
		"movie ends in world %u-%u mode %u instead of beating 8-4 (desync)",
		pnes->ram[0x75F] + 1, pnes->ram[0x75C] + 1, pnes->ram[0x770]);
	// Same number of lag frames as FCEUX 2.6.6 playing this movie.
	CHECK(54 == pnes->lag_frames, "%u lag frames, FCEUX has 54", pnes->lag_frames);

	// World 1-1 starts on the frame FCEUX starts it.
	tas_seek(t, 1943, tas_engine_emu);
	CHECK(0 == pnes->ram[0x760], "1-2 already entered at frame 1943");
	tas_seek(t, 1944, tas_engine_emu);
	CHECK(1 == pnes->ram[0x760], "1-2 not entered at frame 1944");

	//
	// Frame 47132 (Bowser in 6-4) overruns the frame, as it does in FCEUX, and the game
	// skips a tick. That takes the extra cycle of taken branches and page-crossing reads:
	// without exact timing the JIT finishes in time and does not lag.
	//
	test_lockstep(t, n, false, 0, true);

	// The whole movie on the JIT alone, against the whole movie on the interpreter alone.
	{
		tas_canon_t *a = malloc(sizeof(*a));
		tas_canon_t *b = malloc(sizeof(*b));

		t->pure = false;
		tas_seek(t, 0, tas_engine_emu);
		for(u32 f = 0; f < n; ++f)
		{
			tas_run_frame(t, tas_engine_jit);
		}
		tas_canon(t, a);
		const u32 lag_j = pnes->lag_frames;

		tas_seek(t, 0, tas_engine_emu);
		for(u32 f = 0; f < n; ++f)
		{
			tas_run_frame(t, tas_engine_emu);
		}
		tas_canon(t, b);

		const char *diff = tas_canon_diff(a, b);
		CHECK(NULL == diff, "after %u frames the JIT's state differs from the interpreter's in %s", n, diff ? diff : "");
		CHECK(lag_j == pnes->lag_frames, "JIT counted %u lag frames, the interpreter %u", lag_j, pnes->lag_frames);
		CHECK(pnes->lag_frames > 0, "the movie has lag frames");
		free(a);
		free(b);
	}

	// Without exact timing that one frame is the only one that does not heal.
	test_lockstep(t, n, false, 1, false);

}

bool test_mapper_write_rom(const char *path, u32 mapper);
void test_real_roms(const char *list);

int main(int argc, char **argv)
{
	// tas-test --write-rom <mapper> <path>: write the bank switching test ROM and leave.
	if((4 == argc) && (0 == strcmp(argv[1], "--write-rom")))
	{
		if(!test_mapper_write_rom(argv[3], (u32)atoi(argv[2])))
		{
			printf("cannot write a mapper %s ROM to %s\n", argv[2], argv[3]);
			return 1;
		}
		return 0;
	}

	static tas_t t;
	char movie[512];

	setvbuf(stdout, NULL, _IONBF, 0);

	if(0 != access(ROM, R_OK))
	{
		printf("SKIPPED: %s not found (run from the repo root).\n", ROM);
		return 0;
	}

#ifdef PNES_WIN
	snprintf(g_tmp, sizeof(g_tmp), "%s/pnes-tas-test-XXXXXX", getenv("TEMP") ? getenv("TEMP") : ".");
#else
	snprintf(g_tmp, sizeof(g_tmp), "/tmp/pnes-tas-test-XXXXXX");
#endif
	if(!mkdtemp(g_tmp))
	{
		printf("Unable to create a temp directory.\n");
		return 1;
	}

	if(!pnes_initialize(NULL, NULL))
	{
		printf("pnes_initialize failed.\n");
		return 1;
	}

	const char *only = getenv("TAS_TEST"); // e.g. TAS_TEST=search for a quick run
	test_expr();

	snprintf(movie, sizeof(movie), "%s", tmp_path("script.fm2"));
	CHECK(write_script_movie(&t, movie, MOVIE_FRAMES), "write the scripted movie");
	CHECK(tas_load(&t, ROM, movie), "load the scripted movie");
	CHECK(MOVIE_FRAMES == t.br[0].num_frames, "movie has %u frames", t.br[0].num_frames);
	CHECK(0 == t.frame, "load must end on frame 0");

	if(only && (0 == g_failed))
	{
		if(strstr(only, "debug")) test_debug(&t);
		if(strstr(only, "search")) test_search(&t);
	}
	else if(0 == g_failed)
	{
		test_lockstep(&t, MOVIE_FRAMES, true, 0, true);
		test_lockstep(&t, MOVIE_FRAMES, true, 0, false);
		u64 *soft = straight_hashes(&t, 0, MOVIE_FRAMES, true);
		test_jit_windows(&t, soft);
		free(soft);
		test_seek(&t);
		test_debug(&t);
		test_search(&t);
		test_branches(&t);
		test_real_movie(&t);
	}

	tas_free(&t);
	if(!only || strstr(only, "mapper"))
	{
		test_mapper(g_tmp);
	}
	if(getenv("TAS_ROMS"))
	{
		test_real_roms(getenv("TAS_ROMS"));
	}
	remove(tmp_path("script.fm2"));
	remove(tmp_path("edited.fm2"));
	rmdir(g_tmp);

	printf("\n%u checks, %u failed\n", g_checks, g_failed);
	printf(g_failed ? "=== FAILED ===\n" : "=== ALL TESTS PASSED ===\n");
	return g_failed ? 1 : 0;
}
