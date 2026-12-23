#include <raylib.h>
#include <pnes.h>
#include <ppu.h>
#include <graph.h>
#include <recording.h>
#include <savestate.h>

#include "session.h"
#include "emu_view.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef PNES_LNX
#include <sys/time.h>
#include <unistd.h>
#include <pthread.h>

extern __thread pnes_state_t *pnes;

static uint64_t get_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return ((uint64_t)tv.tv_sec * 1000) + ((uint64_t)tv.tv_usec / 1000);
}

#define sleep_ms(ms) usleep((useconds_t)(ms) * 1000)
#define PNESEMU_ALIGN64 __attribute__((aligned(64)))
typedef void *(*pt_ep)(void *);

#define create_thread(addr, arg) \
{ \
	pthread_t bleed; \
	pthread_create(&bleed, 0, ((pt_ep)(void *)(addr)), (void *)arg); \
}

#elif defined(PNES_WIN)

typedef void *(*start_addr)(void *);

__declspec(dllimport) uint16_t GetActiveProcessorGroupCount(void);
__declspec(dllimport) uint32_t GetActiveProcessorCount(uint16_t group);
__declspec(dllimport) u64 GetTickCount64(void);
__declspec(dllimport) void *CreateThread(void *, void *, start_addr, void *, void *, void *);
__declspec(dllimport) void Sleep(uint32_t ms);

#define sleep_ms(ms) Sleep((uint32_t)(ms))
#define PNESEMU_ALIGN64 __declspec(align(64))
#define create_thread(addr, arg) CreateThread(0, 0, addr, (void *)arg, 0, 0)
#define get_ms GetTickCount64

#endif

#define BACK_WIDTH	PNES_NES_WIDTH
#define BACK_HEIGHT	PNES_NES_HEIGHT

#define usage_fatal(...) \
	do { \
		fprintf(stderr, __VA_ARGS__); \
		exit(1); \
	} while(0)

static bool gui = false;
static bool emulate = false;
static bool engine_given = false;
static bool step = false;
static bool ffwd = false;

static float win_scale = 2.0f;
static int win_w = PNES_NES_WIDTH * 2;
static int win_h = PNES_NES_HEIGHT * 2;

static const char **replay_paths = NULL;
static int num_replays = 0;
static bool replay_repeat = false;

static bool diff_mode = false;
static double diff_seconds = 2.0;

static int dump_frames = 0;
static const char *dump_path = NULL;
static int start_frame = -1;

static const char *resume_path = NULL;
static s64 resume_at = -1;

static const char *session_test_dir = NULL;

static int bench_seconds = 0;
static int stats_frames = 0;
static const char *blockmap_path = NULL;
static const char *graphs_dir = NULL;
static int graphs_frames = 0;

static void on_frame(pnes_state_t *inst, void *context)
{
	pnes_render_frame(inst, (u32 *)context);
}

static u8 test_pad(u32 frame)
{
	if((frame % 90) < 6)
	{
		return 0x08;
	}
	u32 r = (frame / 7) * 2654435761u;
	r ^= r >> 13;
	return (u8)(((r & 7) ? 0x80 : 0x40) | ((r & 0x30) ? 0 : 0x01) | ((r & 0x40) ? 0x02 : 0));
}

static bool test_same(const char *what, const pnes_snapshot_t *want, u32 want_lag, u32 want_frame, const session_t *se)
{
	pnes_snapshot_t *have = pnes_snapshot_create();
	pnes_snapshot_save(have);
	const pnes_state_t *w = (const pnes_state_t *)(const void *)want->data;
	const bool exact = (0 == memcmp(have->data, want->data, want->size));
	const bool ram = (0 == memcmp(pnes->ram, w->ram, sizeof(pnes->ram))) && (0 == memcmp(pnes->ex_ram, w->ex_ram, sizeof(pnes->ex_ram)));
	const bool ok = (emulate ? exact : ram) && (pnes->lag_frames == want_lag) && (se->frame == want_frame);
	free(have);
	printf("%s: %s%s\n", ok ? "ok  " : "FAIL", what, (ok && !exact) ? " (memory only)" : "");
	return ok;
}

// The memory, the picture and the CPU: what a game can tell a power cycle from a cold boot by.
static bool test_cold(const char *what, const pnes_snapshot_t *want, u32 want_lag)
{
	const pnes_state_t *w = (const pnes_state_t *)(const void *)want->data;
	const bool mem = (0 == memcmp(pnes->ram, w->ram, sizeof(pnes->ram))) && (0 == memcmp(pnes->ex_ram, w->ex_ram, sizeof(pnes->ex_ram)))
		&& (0 == memcmp(pnes->chr_ram, w->chr_ram, sizeof(pnes->chr_ram))) && (0 == memcmp(&pnes->ppu, &w->ppu, sizeof(pnes->ppu)));
	const bool cpu = (pnes->pc == w->pc) && (pnes->a == w->a) && (pnes->x == w->x) && (pnes->y == w->y) && (pnes->sp == w->sp);
	const bool ok = mem && cpu && (pnes->lag_frames == want_lag);
	printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	return ok;
}

// A save state file as it was before commands were kept: version 1, the inputs last, and nothing about the ROM.
static bool test_old_slot(const char *dir, const session_t *se, int slot, u32 frames)
{
	char path[600];
	snprintf(path, sizeof(path), "%s/%s-%d.pnessave", dir, se->rom_id, slot);

	pnes_savestate_t *st = pnes_savestate_read(path);
	FILE *fp = (st && (frames == st->frame)) ? fopen(path, "wb") : NULL;
	bool ok = (NULL != fp);
	if(ok)
	{
		const u32 head[4] = { 1, st->frame, st->lag, st->snap_size };
		ok = (1 == fwrite("PNESSAVE", 8, 1, fp)) && (1 == fwrite(head, sizeof(head), 1, fp))
			&& (1 == fwrite(st->snap, st->snap_size, 1, fp)) && (1 == fwrite(st->log, st->frame, 1, fp));
		ok = (0 == fclose(fp)) && ok;
	}
	pnes_savestate_free(st);
	return ok;
}

// A copy of a file with some of its bytes replaced, or cut short (bytes NULL: to `at` bytes).
static bool test_damage(const char *src, const char *dst, long at, const void *bytes, size_t len)
{
	FILE *fp = fopen(src, "rb");
	if(!fp)
	{
		return false;
	}
	fseek(fp, 0, SEEK_END);
	long size = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	u8 *data = (size > 0) ? malloc((size_t)size) : NULL;
	bool ok = data && (1 == fread(data, (size_t)size, 1, fp));
	fclose(fp);

	if(ok && bytes)
	{
		at = (at < 0) ? (size + at) : at;
		ok = (at >= 0) && (((size_t)at + len) <= (size_t)size);
		if(ok)
		{
			memcpy(data + at, bytes, len);
		}
	}
	else if(ok)
	{
		ok = (at < size);
		size = at;
	}
	ok = ok && (NULL != (fp = fopen(dst, "wb"))) && (1 == fwrite(data, (size_t)size, 1, fp));
	ok = (!fp || (0 == fclose(fp))) && ok;
	free(data);
	return ok;
}

// What a save state file says is checked before any of it is used. `again` is a session to load into.
static bool test_state_files(const session_t *se, session_t *again, int id, int id2, const pnes_snapshot_t *ref, u32 ref_lag, u32 mark)
{
	char bm[600], bad[600], long_title[600];
	pnes_savestate_t info;
	bool ok = true;

	session_bookmark_path(session_dir, se->rom_id, id, bm, sizeof(bm));
	snprintf(bad, sizeof(bad), "%s/%s-damaged.pnessave", session_dir, se->rom_id);
	snprintf(long_title, sizeof(long_title), "%s/%s-long.pnessave", session_dir, se->rom_id);

	const bool says = pnes_savestate_info(bm, &info) && (3 == info.version) && (mark == info.frame) && info.has_rom
		&& (0 == memcmp(info.rom_sha1, pnes->rom_sha1, sizeof(info.rom_sha1))) && (0 != info.saved_at)
		&& (0 == strcmp(info.title, "self test \"with quotes\"")) && (0 == info.note[0]) && !info.snap && !info.log && !info.log2 && !info.cmd;
	printf("%s: a bookmark says its frame, its ROM and its title\n", says ? "ok  " : "FAIL");
	ok = ok && says;

	ok = session_load_file(again, bm) && test_same("a bookmark loaded as a save state", ref, ref_lag, mark, again) && ok;

	// Its inputs came along: the session goes back from there, and bookmarks on.
	session_run_frame(again, 0x80, 0);
	const int id3 = session_bookmark_note(again, "made after loading one", "with a note for the AI");
	char bm3[600];
	session_bookmark_path(session_dir, se->rom_id, id3, bm3, sizeof(bm3));
	pnes_recording_t *rec = (id3 > 0) ? pnes_recording_load(bm3) : NULL;
	const bool on_ok = (id3 == (id2 + 1)) && pnes_savestate_info(bm3, &info) && ((mark + 1) == info.frame)
		&& (0 == strcmp(info.title, "made after loading one")) && (0 == strcmp(info.note, "with a note for the AI"))
		&& rec && ((mark + 1) == rec->num_frames) && (0 == memcmp(rec->controllers[0]->input_frame, se->log, mark))
		&& (0x80 == rec->controllers[0]->input_frame[mark]);
	printf("%s: a bookmark made after loading one has the inputs of both\n", on_ok ? "ok  " : "FAIL");
	ok = ok && on_ok;
	if(rec)
	{
		pnes_recording_free(rec);
	}
	ok = session_rewind(again, mark) && test_same("back to where the loaded bookmark was", ref, ref_lag, mark, again) && ok;

	// A title longer than is kept: read as far as it fits, and the file is still what it was.
	{
		FILE *in = fopen(bm, "rb");
		FILE *out = fopen(long_title, "wb");
		u8 head[60];
		static u8 rest[1 << 20];
		const u32 title_len = 300, old_len = (u32)strlen("self test \"with quotes\"");
		bool made = in && out && (1 == fread(head, sizeof(head), 1, in)) && (0 == fseek(in, (long)old_len, SEEK_CUR));
		memcpy(head + 52, &title_len, 4);
		made = made && (1 == fwrite(head, sizeof(head), 1, out));
		for(u32 i = 0; made && (i < title_len); ++i)
		{
			made = (EOF != fputc((i == 5) ? 0x07 : 'x', out));
		}
		for(size_t n; made && (0 != (n = fread(rest, 1, sizeof(rest), in))); )
		{
			made = (n == fwrite(rest, 1, n, out));
		}
		if(in) fclose(in);
		if(out) fclose(out);

		const bool long_ok = made && pnes_savestate_info(long_title, &info) && ((PNES_SAVESTATE_TITLE_SIZE - 1) == strlen(info.title))
			&& ('x' == info.title[0]) && ('?' == info.title[5]) && (mark == info.frame);
		printf("%s: a title longer than is kept is cut, and what does not print is not kept\n", long_ok ? "ok  " : "FAIL");
		ok = ok && long_ok;
		ok = session_load_file(again, long_title) && test_same("and the state after it is still read", ref, ref_lag, mark, again) && ok;
	}

	// Not what it says: nothing of such a file is taken, and the session stays where it is.
	static const struct { const char *what; long at; u32 value; size_t len; bool cut; } damage[] = {
		{ "cut off in the snapshot", 2000, 0, 0, true },
		{ "cut off in the header", 30, 0, 0, true },
		{ "without its last byte", -1, 0, 0, true },
		{ "another magic", 0, 0x53454E51, 4, false },
		{ "a version from the future", 8, 5, 4, false },
		{ "a second controller it does not have", 8, 4, 4, false },
		{ "more frames than there are", 12, 0xFFFFFFFF, 4, false },
		{ "a few frames more than it holds", 12, 464, 4, false },
		{ "no snapshot", 20, 0, 4, false },
		{ "a snapshot of gigabytes", 20, 0x7FFFFFFF, 4, false },
		{ "a title of gigabytes", 52, 0xFFFFFFFF, 4, false },
		{ "a title longer than any is", 52, 4097, 4, false },
		{ "a note longer than the file", 56, 4000, 4, false },
		{ "a command no movie has", -1, 0x80, 1, false },
	};
	for(u32 i = 0; i < (sizeof(damage) / sizeof(damage[0])); ++i)
	{
		long at = damage[i].at;
		if(damage[i].cut && (at < 0))
		{
			FILE *fp = fopen(bm, "rb");
			fseek(fp, 0, SEEK_END);
			at = ftell(fp) - 1;
			fclose(fp);
		}
		pnes_savestate_t *st = NULL;
		const bool refused = test_damage(bm, bad, at, damage[i].cut ? NULL : &damage[i].value, damage[i].len)
			&& (NULL == (st = pnes_savestate_read(bad))) && !session_load_file(again, bad);
		pnes_savestate_free(st);
		printf("%s: refused: %s\n", refused ? "ok  " : "FAIL", damage[i].what);
		ok = ok && refused;
	}

	// Of another ROM: a file it could be read from, and not one to load here.
	{
		const u8 other = (u8)(pnes->rom_sha1[0] ^ 0xFF);
		pnes_savestate_t *st = NULL;
		const bool other_ok = test_damage(bm, bad, 32, &other, 1) && (NULL != (st = pnes_savestate_read(bad))) && !session_load_file(again, bad)
			&& (NULL == pnes_recording_load(bad));
		pnes_savestate_free(st);
		printf("%s: refused: a save state of another ROM\n", other_ok ? "ok  " : "FAIL");
		ok = ok && other_ok;
	}
	ok = test_same("the session is where it was after all of them", ref, ref_lag, mark, again) && ok;

	remove(bad);
	remove(long_title);
	remove(bm3);
	return ok;
}

// The second controller is in the movie as the first is: gone back over, kept in a save state, and what a save
// state is rebuilt from. `se` is at `mark`, with a first controller only.
static bool test_second_pad(session_t *se, u32 mark)
{
	const u32 end = mark + 90;
	char path[600];
	pnes_savestate_t info;
	pnes_snapshot_t *ref = pnes_snapshot_create();
	bool ok = (NULL != ref);

	for(u32 f = mark; ok && (f < end); ++f)
	{
		session_run_frame(se, test_pad(f), (u8)((test_pad(f + 7) ^ 0x81) | 0x04));
	}
	pnes_snapshot_save(ref);
	const u32 ref_lag = pnes->lag_frames;

	ok = session_rewind(se, mark + 20) && ok;
	for(u32 f = mark + 20; f < end; ++f)
	{
		session_run_frame(se, se->log[f], se->log2[f]);
	}
	ok = test_same("a second controller, gone back over and played again", ref, ref_lag, end, se) && ok;

	const int id = session_bookmark(se, "two controllers");
	session_bookmark_path(session_dir, se->rom_id, id, path, sizeof(path));
	pnes_recording_t *rec = (id > 0) ? pnes_recording_load(path) : NULL;
	const bool kept = rec && pnes_savestate_info(path, &info) && (PNES_SAVESTATE_VERSION == info.version) && (end == rec->num_frames) && rec->controllers[1]
		&& (0 == memcmp(rec->controllers[0]->input_frame, se->log, end)) && (0 == memcmp(rec->controllers[1]->input_frame, se->log2, end))
		&& (0 == rec->controllers[1]->input_frame[mark - 1]) && (0 != rec->controllers[1]->input_frame[mark]);
	printf("%s: a save state with a second controller says so, and is the movie of both\n", kept ? "ok  " : "FAIL");
	ok = ok && kept;
	if(rec)
	{
		pnes_recording_free(rec);
	}

	// Rebuilt from its inputs: only with those of the second controller is it the same.
	ok = session_save_slot(se, 5) && ok;
	session_run_frame(se, 0, 0);
	se->slots[4].stale = true;
	ok = session_load_slot(se, 5) && test_same("a save state with a second controller rebuilt from its inputs", ref, ref_lag, end, se) && ok;

	ok = session_rewind(se, mark) && ok;
	remove(path);
	snprintf(path, sizeof(path), "%s/%s-5.pnessave", session_dir, se->rom_id);
	remove(path);
	free(ref);
	return ok;
}

static int run_session_test(const char *rom, const char *dir)
{
	static session_t se, again;
	const u32 mark = 463, end = 600;
	const u32 reset_end = mark + 60, idle = 120;
	bool ok = true;

	session_dir = dir;
	pnes = NULL;
	if(!pnes_initialize(NULL, NULL) || !pnes_load_rom(rom))
	{
		printf("Unable to initialize / load rom: %s\n", rom);
		return 1;
	}
	if(!emulate)
	{
		pnes_jit_set_exact_timing(true);
	}
	if(!session_init(&se, true, emulate))
	{
		printf("Unable to start a session\n");
		return 1;
	}

	input_lock_t lock = { 0 };
	input_lock_poll(&lock, 0x80);
	input_lock_poll(&lock, 0x01);
	bool lock_ok = (0x81 == lock.locked);
	input_lock_clear(&lock, 0x01);
	input_lock_poll(&lock, 0x01);
	lock_ok = lock_ok && (0 == lock.locked);
	input_lock_poll(&lock, 0x00);
	input_lock_poll(&lock, 0x41);
	lock_ok = lock_ok && (0x41 == lock.locked) && (0x41 == input_lock_take(&lock)) && (0 == lock.locked);
	input_lock_poll(&lock, 0x40);
	lock_ok = lock_ok && (0x40 == lock.locked);
	printf("%s: input lock\n", lock_ok ? "ok  " : "FAIL");
	ok = ok && lock_ok;

	pnes_snapshot_t *ref = pnes_snapshot_create();
	u32 ref_lag = 0;
	for(u32 f = 0; f < end; ++f)
	{
		if(mark == f)
		{
			pnes_snapshot_save(ref);
			ref_lag = pnes->lag_frames;
		}
		session_run_frame(&se, test_pad(f), 0);
	}

	ok = session_rewind(&se, mark) && test_same("rewind 137 frames", ref, ref_lag, mark, &se) && ok;
	ok = session_rewind(&se, mark - 1) && ok;
	session_run_frame(&se, test_pad(mark - 1), 0);
	ok = test_same("back one frame and forward again", ref, ref_lag, mark, &se) && ok;
	ok = !session_rewind(&se, mark) && ok;

	ok = session_save_slot(&se, 1) && ok;
	for(u32 f = mark; f < (mark + 100); ++f)
	{
		session_run_frame(&se, (u8)(test_pad(f) ^ 0xC1), 0);
	}
	ok = session_load_slot(&se, 1) && test_same("save state", ref, ref_lag, mark, &se) && ok;
	ok = session_rewind(&se, 200) && session_load_slot(&se, 1) && test_same("save state from further back", ref, ref_lag, mark, &se) && ok;
	ok = !session_load_slot(&se, 2) && ok;

	// A bookmark is a save state, and a save state is the movie that leads to it.
	const int id = session_bookmark(&se, "self test \"with quotes\"");
	char movie[600];
	session_bookmark_path(dir, se.rom_id, id, movie, sizeof(movie));
	pnes_recording_t *rec = (id > 0) ? pnes_recording_load(movie) : NULL;
	const bool movie_ok = rec && (mark == rec->num_frames) && rec->controllers[0] && (0 == memcmp(rec->controllers[0]->input_frame, se.log, mark));
	printf("%s: bookmark %d is the movie so far\n", movie_ok ? "ok  " : "FAIL", id);
	ok = ok && movie_ok;
	if(rec)
	{
		pnes_recording_free(rec);
	}

	printf("bookmark %d frame %u ram ", id, se.frame);
	for(u32 i = 0; i < 0x800; ++i)
	{
		printf("%02x", pnes->ram[i]);
	}
	printf("\n");

	//
	// Reset and power: commands of the movie, as an input is.
	//
	pnes_snapshot_t *plain = pnes_snapshot_create();
	pnes_snapshot_t *ref_reset = pnes_snapshot_create();
	pnes_snapshot_t *ref_power = pnes_snapshot_create();

	for(u32 f = mark; f < reset_end; ++f)
	{
		session_run_frame(&se, test_pad(f), 0);
	}
	pnes_snapshot_save(plain);

	ok = session_rewind(&se, mark) && ok;
	session_command(&se, SESSION_CMD_POWER);
	session_command(&se, SESSION_CMD_RESET);
	for(u32 f = mark; f < reset_end; ++f)
	{
		session_run_frame(&se, test_pad(f), 0);
	}
	pnes_snapshot_save(ref_reset);
	const u32 ref_reset_lag = pnes->lag_frames;
	const pnes_state_t *pl = (const pnes_state_t *)(const void *)plain->data;
	const bool reset_ok = (SESSION_CMD_RESET == se.cmd[mark]) && (0 == se.cmd[mark + 1]) && (0 == se.pending_cmd)
		&& (0 != memcmp(pnes->ram, pl->ram, sizeof(pnes->ram)));
	printf("%s: a reset is in the movie, and the game is elsewhere for it\n", reset_ok ? "ok  " : "FAIL");
	ok = ok && reset_ok;

	// From the snapshot of the frame of the reset: it is run again on the way.
	ok = session_rewind(&se, mark + 7) && ok;
	for(u32 f = mark + 7; f < reset_end; ++f)
	{
		session_run_frame(&se, test_pad(f), 0);
	}
	ok = test_same("rewind to after a reset, from before it", ref_reset, ref_reset_lag, reset_end, &se) && ok;

	ok = session_save_slot(&se, 3) && ok;
	for(u32 f = 0; f < 50; ++f)
	{
		session_run_frame(&se, 0x80, 0);
	}
	session_command(&se, SESSION_CMD_RESET);
	ok = session_load_slot(&se, 3) && (0 == se.pending_cmd) && test_same("save state after a reset", ref_reset, ref_reset_lag, reset_end, &se) && ok;

	session_command(&se, SESSION_CMD_POWER);
	for(u32 f = 0; f < idle; ++f)
	{
		session_run_frame(&se, 0, 0);
	}
	pnes_snapshot_save(ref_power);
	const u32 ref_power_lag = pnes->lag_frames;
	ok = (SESSION_CMD_POWER == se.cmd[reset_end]) && ok;

	const int id2 = session_bookmark(&se, "after a reset and a power cycle");
	ok = (id2 > id) && ok;
	printf("reset bookmark %d frame %u ram ", id2, se.frame);
	for(u32 i = 0; i < 0x800; ++i)
	{
		printf("%02x", pnes->ram[i]);
	}
	printf("\n");

	// The cold boot the session began at, and the same frames after it. The session is not told.
	ok = pnes_snapshot_load(se.power_on) && ok;
	pnes->lag_frames = se.power_on_lag;
	for(u32 f = 0; f < idle; ++f)
	{
		pnes_set_input(0, 0);
		if(emulate)
		{
			pnes_emu_run_frame();
		}
		else
		{
			pnes_jit_run_frame();
		}
	}
	ok = test_cold("a power cycle is a cold boot", ref_power, ref_power_lag) && ok;
	free(plain);

	const bool old_ok = test_old_slot(dir, &se, 1, mark);
	printf("%s: save state file made version 1\n", old_ok ? "ok  " : "FAIL");
	ok = ok && old_ok;

	pnes_power_on();
	pnes->lag_frames = 0;
	if(!session_init(&again, true, emulate))
	{
		printf("Unable to start a second session\n");
		return 1;
	}
	ok = session_load_slot(&again, 1) && test_same("save state file", ref, ref_lag, mark, &again) && ok;
	ok = !session_rewind(&again, mark - 10) && ok;
	session_run_frame(&again, 0, 0);
	ok = session_rewind(&again, mark) && test_same("rewind to a loaded save state", ref, ref_lag, mark, &again) && ok;

	again.slots[0].stale = true;
	memset(again.slots[0].snap->data, 0xEE, again.slots[0].snap->size);
	ok = session_load_slot(&again, 1) && test_same("save state rebuilt from its inputs", ref, ref_lag, mark, &again) && ok;

	ok = session_load_slot(&again, 3) && test_same("save state file with a reset", ref_reset, ref_reset_lag, reset_end, &again) && ok;
	again.slots[2].stale = true;
	memset(again.slots[2].snap->data, 0xEE, again.slots[2].snap->size);
	ok = session_load_slot(&again, 3) && test_same("save state with a reset rebuilt from its inputs", ref_reset, ref_reset_lag, reset_end, &again) && ok;

	// Played on from: the movie of the second bookmark, with its reset and its power cycle.
	session_free(&again);
	pnes_power_on();
	pnes->lag_frames = 0;
	session_bookmark_path(dir, se.rom_id, id2, movie, sizeof(movie));
	ok = session_init(&again, true, emulate) && session_resume(&again, movie, -1)
		&& test_same("a movie with a reset and a power cycle, played on from", ref_power, ref_power_lag, reset_end + idle, &again) && ok;

	ok = test_state_files(&se, &again, id, id2, ref, ref_lag, mark) && ok;
	ok = test_second_pad(&again, mark) && ok;

	free(ref);
	free(ref_reset);
	free(ref_power);
	session_free(&se);
	session_free(&again);

	printf(ok ? "=== SESSION TEST PASSED ===\n" : "=== SESSION TEST FAILED ===\n");
	return ok ? 0 : 1;
}

#define MAX_WORKERS 1024

typedef struct worker_slot
{
	volatile u64 frames;
	u8 pad[56];
}
worker_slot_t;

static PNESEMU_ALIGN64 worker_slot_t worker_slots[MAX_WORKERS];
static const char *worker_rom;

static u64 sum_worker_frames(int nworkers)
{
	u64 total = 0;
	for(int i = 0; i < nworkers; ++i)
	{
		total += worker_slots[i].frames;
	}
	return total;
}

static void run_stats(const char *rom)
{
#ifdef PNES_STATS
	const int warmup = 60;

	if(!pnes_initialize(NULL, NULL) || !pnes_load_rom(rom))
	{
		printf("Unable to initialize / load rom: %s\n", rom);
		exit(1);
	}

	for(int i = 0; i < (warmup + stats_frames); ++i)
	{
		if(warmup == i)
		{
			pnes_stats_reset();
		}
		pnes_set_input(0, ((start_frame >= 0) && (i >= start_frame) && (i < (start_frame + 8))) ? 0x08 : 0x00);

		if(emulate)
		{
			pnes_emu_run_frame();
		}
		else
		{
			pnes_jit_run_frame();
		}
	}

	printf("%s, %s\n", rom, emulate ? "interpreter" : "JIT");
	pnes_stats_dump(stdout);
#else
	(void)rom;
	printf("Built without stats, rebuild with: make-windows.bat stats=yes\n");
#endif
	exit(0);
}

static void *bench_worker(void *arg)
{
	const char *rom = worker_rom;
	worker_slot_t *slot = worker_slots + (uintptr_t)arg;

	if(!pnes_initialize(NULL, NULL))
	{
		printf("Worker: unable to initialize libpnes\n");
		return NULL;
	}

	if(!pnes_load_rom(rom))
	{
		printf("Worker: unable to load rom: %s\n", rom);
		return NULL;
	}

	if(num_replays)
	{
		pnes_recording_t *rec = pnes_recording_load(replay_paths[0]);
		if(rec)
		{
			rec->repeat = replay_repeat;
			pnes_play_recording(rec);
		}
	}

	for(;;)
	{
		if(emulate)
		{
			pnes_emu_run_frame();
		}
		else
		{
			pnes_jit_run_frame();
		}

		slot->frames = slot->frames + 1;
	}
}

static int get_num_cpus(void)
{
#ifdef PNES_LNX
	return (int)sysconf(_SC_NPROCESSORS_ONLN);
#else
	uint32_t total = 0;
	uint16_t group_count = GetActiveProcessorGroupCount();
	for(uint16_t group = 0; group < group_count; group++)
	{
		total += GetActiveProcessorCount(group);
	}
	return (int)total;
#endif
}

static int spawn_workers(const char *rom)
{
	int ncpus = get_num_cpus();
	if(ncpus > MAX_WORKERS)
	{
		ncpus = MAX_WORKERS;
	}

	worker_rom = rom;
	for(int i = 0; i < ncpus; ++i)
	{
		create_thread(bench_worker, (void *)(uintptr_t)i);
	}
	return ncpus;
}

static void run_bench(const char *rom)
{
	int ncpus = get_num_cpus();

	printf("Bench: %d seconds, %d core%s, %s\n",
		bench_seconds, ncpus, (ncpus > 1) ? "s" : "",
		emulate ? "interpreter" : "JIT");
	fflush(stdout);

	ncpus = spawn_workers(rom);

	sleep_ms(100);

	const u64 start_frames = sum_worker_frames(ncpus);
	const uint64_t start = get_ms();

	sleep_ms((u64)bench_seconds * 1000);

	const uint64_t elapsed = get_ms() - start;
	const u64 frames = sum_worker_frames(ncpus) - start_frames;
	const double avg_fps = (double)frames / ((double)elapsed / 1000.0);

	printf("-----------------------------\n");
	printf("Total frames : %lld\n", (long long)frames);
	printf("Elapsed      : %lld ms\n", (long long)elapsed);
	printf("Avg FPS      : %.0f\n", avg_fps);
	printf("Per core     : %.0f\n", avg_fps / ncpus);
	printf("-----------------------------\n");
	fflush(stdout);

	_exit(0);
}

static int run_gui(const char *rom)
{
	static emu_view_t view;	// too big for the stack, with the texts it has
	char err[256] = { 0 };
	bool same_movies = false;

	if(0 == num_replays)
	{
		if(!emu_view_init_live(&view, rom, emulate, resume_path, resume_at, err, sizeof(err)))
		{
			printf("%s\n", err);
			return 1;
		}
	}
	else
	{
		if(!emu_view_init_replays(&view, rom, replay_paths, num_replays, emulate, replay_repeat, diff_mode, diff_seconds, &same_movies, err, sizeof(err)))
		{
			printf("%s\n", err);
			return 1;
		}
		if(same_movies)
		{
			return 0;
		}
	}
	view.ffwd = ffwd;

	const int total_w = view.grid_cols * win_w;
	const int total_h = view.grid_rows * (win_h + EMU_VIEW_HUD_H);

	InitWindow(total_w, total_h, "PNESEMU");
	SetExitKey(KEY_NULL);
	emu_view_init_textures(&view);

	for(;;)
	{
		if(WindowShouldClose())
		{
			printf("Window was closed... exiting.\n");
			break;
		}
		emu_view_update(&view, true, true);
		BeginDrawing();
		ClearBackground(BLACK);
		emu_view_draw(&view, (Rectangle){ 0.0f, 0.0f, (float)total_w, (float)total_h }, true);
		EndDrawing();
	}

	emu_view_shutdown(&view);
	CloseWindow();
	return 0;
}

typedef struct headless_console
{
	pnes_state_t *inst;
	pnes_recording_t *rec;
	u32 *back;
}
headless_console_t;

static int run_headless(const char *rom)
{
	const int num_consoles = (num_replays > 0) ? num_replays : 1;
	headless_console_t *consoles = calloc((size_t)num_consoles, sizeof(*consoles));
	if(!consoles)
	{
		pnes_fatal("Out of memory\n");
	}

	int grid_cols = (num_consoles <= 3) ? num_consoles : 2;
	while((grid_cols * grid_cols) < num_consoles)
	{
		++grid_cols;
	}
	const int grid_rows = (num_consoles + grid_cols - 1) / grid_cols;

	for(int i = 0; i < num_consoles; ++i)
	{
		headless_console_t *c = consoles + i;
		pnes = NULL;
		if(!pnes_initialize(NULL, NULL))
		{
			printf("Unable to initialize libpnes...\n");
			return 1;
		}
		c->inst = pnes;

		if(blockmap_path)
		{
#ifdef PNES_STATS
			if(!pnes_stats_block_map(blockmap_path))
			{
				printf("Unable to open block map: %s\n", blockmap_path);
				return 1;
			}
#else
			printf("Built without stats, rebuild with: make-windows.bat stats=yes\n");
			return 1;
#endif
		}

		if(!pnes_load_rom(rom))
		{
			printf("Unable to load rom: %s\n", rom);
			return 1;
		}

		if(i < num_replays)
		{
			const char *path = replay_paths[i];
			if(NULL == (c->rec = pnes_recording_load(path)))
			{
				printf("Unable to load replay: %s\n", path);
				return 1;
			}
			pnes_jit_set_exact_timing(true);
			pnes_play_recording(c->rec);
		}
	}

	if(replay_repeat)
	{
		if(!num_replays)
		{
			pnes_fatal("--repeat is only valid together with --replay\n");
		}
		u32 longest = 0;
		for(int i = 0; i < num_consoles; ++i)
		{
			if(consoles[i].rec->num_frames > longest)
			{
				longest = consoles[i].rec->num_frames;
			}
		}
		for(int i = 0; i < num_consoles; ++i)
		{
			consoles[i].rec->num_frames = longest;
			consoles[i].rec->repeat = true;
		}
	}

	if(graphs_dir)
	{
#ifdef PNES_STATS
		const graph_limits_t limits = { 4096, 8, 65536 };
		for(int f = 0; f < graphs_frames; ++f)
		{
			pnes_jit_run_frame();
		}
		return pnes_graph_dump(graphs_dir, &limits, 40) ? 0 : 1;
#else
		printf("Built without stats, rebuild with: make-windows.bat stats=yes\n");
		return 1;
#endif
	}

	if(dump_path)
	{
		for(int i = 0; i < num_consoles; ++i)
		{
			if(NULL == (consoles[i].back = calloc(BACK_WIDTH * BACK_HEIGHT, sizeof(*consoles[i].back))))
			{
				pnes_fatal("Out of memory for the picture of console %d\n", i);
			}
			pnes = consoles[i].inst;
			pnes_set_end_of_frame_callback(on_frame, consoles[i].back);
		}
		for(int f = 0; f < dump_frames; ++f)
		{
			for(int i = 0; i < num_consoles; ++i)
			{
				pnes = consoles[i].inst;
				pnes_set_input(0, ((start_frame >= 0) && (f >= start_frame) && (f < (start_frame + 8))) ? 0x08 : 0x00);
				if(emulate)
				{
					pnes_emu_run_frame();
				}
				else
				{
					pnes_jit_run_frame();
				}
			}
		}

		FILE *fp = fopen(dump_path, "wb");
		if(!fp)
		{
			pnes_fatal("Unable to write %s\n", dump_path);
		}

		fprintf(fp, "P6\n%d %d\n255\n", grid_cols * BACK_WIDTH, grid_rows * BACK_HEIGHT);
		for(int y = 0; y < (grid_rows * BACK_HEIGHT); ++y)
		{
			for(int x = 0; x < (grid_cols * BACK_WIDTH); ++x)
			{
				const int ci = ((y / BACK_HEIGHT) * grid_cols) + (x / BACK_WIDTH);
				const u32 px = (ci < num_consoles) ? consoles[ci].back[((y % BACK_HEIGHT) * BACK_WIDTH) + (x % BACK_WIDTH)] : 0;
				fwrite(&px, 1, 3, fp);
			}
		}
		fclose(fp);
		printf("Wrote frame %d to %s\n", dump_frames, dump_path);
		return 0;
	}

	u64 frames = 0;
	uint64_t next_fps = get_ms() + 1000;
	for(;;)
	{
		if(step)
		{
			getchar();
		}

		for(int i = 0; i < num_consoles; ++i)
		{
			pnes = consoles[i].inst;
			if(emulate)
			{
				pnes_emu_run_frame();
			}
			else
			{
				pnes_jit_run_frame();
			}
		}

		++frames;
		if(get_ms() >= next_fps)
		{
			printf("FPS: %lld\n", (long long)frames);
			next_fps = get_ms() + 1000;
			frames = 0;
		}
	}
}

int main(int argc, const char *argv[])
{
	if(argc < 2)
	{
		printf("Usage: %s <rom> [options]\n", argv[0]);
		return 1;
	}

	if(NULL == (replay_paths = calloc((size_t)argc, sizeof(*replay_paths))))
	{
		pnes_fatal("Out of memory\n");
	}

	for(int i = 2; i < argc; ++i)
	{
		if((0 == strcmp(argv[i], "--emu")) || (0 == strcmp(argv[i], "--jit")))
		{
			const bool want_emu = ('e' == argv[i][2]);
			if(engine_given && (want_emu != emulate))
			{
				usage_fatal("--emu and --jit: one or the other\n");
			}
			engine_given = true;
			emulate = want_emu;
		}
		else if(0 == strcmp(argv[i], "--step"))
		{
			step = true;
		}
		else if(0 == strcmp(argv[i], "--gui"))
		{
			gui = true;
		}
		else if(0 == strcmp(argv[i], "--ffwd"))
		{
			ffwd = true;
		}
		else if(0 == strcmp(argv[i], "--diff"))
		{
			diff_mode = true;
		}
		else if(0 == strcmp(argv[i], "--diffn"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--diffn requires a number of seconds\n");
			}
			diff_seconds = atof(argv[++i]);
			if(diff_seconds < 0.0)
			{
				usage_fatal("--diffn requires a number of seconds, 0 or more\n");
			}
			diff_mode = true;
		}
		else if(0 == strcmp(argv[i], "--bench"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--bench requires a number of seconds\n");
			}
			bench_seconds = atoi(argv[++i]);
			if(bench_seconds <= 0)
			{
				usage_fatal("--bench requires a positive number of seconds\n");
			}
		}
		else if(0 == strcmp(argv[i], "--stats"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--stats requires a number of frames\n");
			}
			stats_frames = atoi(argv[++i]);
			if(stats_frames <= 0)
			{
				usage_fatal("--stats requires a positive number of frames\n");
			}
		}
		else if(0 == strcmp(argv[i], "--replay"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--replay requires a movie file (FM2 or BK2)\n");
			}
			replay_paths[num_replays++] = argv[++i];
		}
		else if(0 == strcmp(argv[i], "--repeat"))
		{
			replay_repeat = true;
		}
		else if(0 == strcmp(argv[i], "--scale"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--scale requires a factor\n");
			}
			win_scale = (float)atof(argv[++i]);
			if(win_scale <= 0.0f)
			{
				usage_fatal("--scale requires a positive factor\n");
			}
			win_w = (int)((float)PNES_NES_WIDTH * win_scale);
			win_h = (int)((float)PNES_NES_HEIGHT * win_scale);
		}
		else if(0 == strcmp(argv[i], "--blockmap"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--blockmap requires a file name\n");
			}
			blockmap_path = argv[++i];
		}
		else if(0 == strcmp(argv[i], "--graphs"))
		{
			if((i + 2) >= argc)
			{
				usage_fatal("--graphs requires a number of frames and an output directory\n");
			}
			graphs_frames = atoi(argv[++i]);
			graphs_dir = argv[++i];
			if(graphs_frames <= 0)
			{
				usage_fatal("--graphs requires a positive number of frames\n");
			}
		}
		else if(0 == strcmp(argv[i], "--dump-frame"))
		{
			if((i + 2) >= argc)
			{
				usage_fatal("--dump-frame requires a frame count and a file\n");
			}
			dump_frames = atoi(argv[++i]);
			dump_path = argv[++i];
		}
		else if(0 == strcmp(argv[i], "--resume"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--resume requires a movie file (FM2 or BK2)\n");
			}
			resume_path = argv[++i];
		}
		else if(0 == strcmp(argv[i], "--at"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--at requires a frame number\n");
			}
			resume_at = atoi(argv[++i]);
		}
		else if(0 == strcmp(argv[i], "--session-test"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--session-test requires a directory for its files\n");
			}
			session_test_dir = argv[++i];
		}
		else if(0 == strcmp(argv[i], "--start"))
		{
			if((i + 1) >= argc)
			{
				usage_fatal("--start requires a frame number\n");
			}
			start_frame = atoi(argv[++i]);
		}
		else
		{
			usage_fatal("No idea what '%s' does...?\n", argv[i]);
		}
	}

	const char *rom = argv[1];

	if(!engine_given)
	{
		emulate = !((bench_seconds > 0) || (stats_frames > 0) || blockmap_path || graphs_dir);
	}

	if((num_replays > 1) && ((stats_frames > 0) || (bench_seconds > 0) || blockmap_path || graphs_dir))
	{
		usage_fatal("Several --replay run side by side: not with --stats, --bench, --blockmap or --graphs\n");
	}

	if(diff_mode)
	{
		if((2 != num_replays) || replay_repeat || dump_path || session_test_dir || step)
		{
			usage_fatal("--diff plays the differences of exactly two --replay in the window: not with --repeat, --dump-frame, --step or --session-test\n");
		}
		gui = true;
	}

	if(resume_path && (!gui || num_replays))
	{
		usage_fatal("--resume is for the keyboard console: with --gui, without --replay\n");
	}

	if(session_test_dir)
	{
		return run_session_test(rom, session_test_dir);
	}

	if(stats_frames > 0)
	{
		run_stats(rom);
	}

	if(bench_seconds > 0)
	{
		run_bench(rom);
	}

	if(gui && !graphs_dir && !dump_path)
	{
		return run_gui(rom);
	}

	return run_headless(rom);
}
