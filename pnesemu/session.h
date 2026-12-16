#ifndef __PNESEMU_SESSION_H_DEF__
#define __PNESEMU_SESSION_H_DEF__

#include <pnes.h>

//
// What the window keeps about a console besides the console itself: where it is on its
// timeline, rewind snapshots, save state slots and, for the keyboard console, every input since
// power-on. With the inputs logged, a save state, a rewind point and a bookmark are all "this
// input history, at frame N": a movie from power-on, which is what the TAS tools work on.
//
// No raylib in here: the window drives it, and so does the headless self test.
//
// Every function works on the console selected in `pnes`.
//

#define SESSION_SLOTS			10
#define SESSION_SNAP_INTERVAL	60			// frames between rewind snapshots
#define SESSION_CHUNK_BYTES		(10u << 20)	// rewind snapshots are allocated this much at a time
#define SESSION_MAX_CHUNKS		1024

typedef struct session_slot
{
	bool used;
	bool stale;				// the snapshot is of another build: the state is rebuilt from the log
	u32 frame;
	u32 lag;
	u32 replay_frame;
	pnes_snapshot_t *snap;
	u8 *log;				// live: the inputs of frames 0 .. frame-1
}
session_slot_t;

typedef struct session
{
	bool live;				// the keyboard plays and is logged. false: a movie plays
	bool emulate;			// interpreter (true) or JIT
	bool can_rewind;
	u32 frame;				// frames run since power-on
	u8 *log;				// live: the input of every frame so far (frame of them)
	u32 log_cap;

	// Rewind: snapshot i is the state at frame origin + i * SESSION_SNAP_INTERVAL. The origin
	// is power-on until a save state from elsewhere is loaded, then it is that state.
	u32 origin;
	pnes_snapshot_t *power_on;
	u32 power_on_lag;
	u8 *chunks[SESSION_MAX_CHUNKS];
	u32 entry_size;
	u32 per_chunk;
	u32 num_snaps;

	session_slot_t slots[SESSION_SLOTS];
	char rom_id[41];		// SHA1 of the ROM file, hex: what its files under save/ are named by
}
session_t;

// Where the save states and bookmarks go: "save" unless set otherwise.
extern const char *session_dir;

// At power-on, with the ROM loaded. A live session picks up the save state files of the ROM.
bool session_init(session_t *s, bool live, bool emulate);

// Run one frame. Live: with this input, which is logged. Otherwise the movie provides it.
void session_run_frame(session_t *s, u8 pad);

// Go back to an earlier frame (as far as the snapshots reach): the nearest snapshot before it,
// then forward again. A live session forgets the inputs from that frame on.
bool session_rewind(session_t *s, u32 frame);

// Slots are 1 .. SESSION_SLOTS. A live session also writes save/<rom>-<slot>.pnessave.
bool session_save_slot(session_t *s, int slot);
bool session_load_slot(session_t *s, int slot);

// Live: write the movie up to here as save/<rom>-bm-<id>.fm2 and add it to
// save/<rom>-bookmarks.jsonl (which names the movie by its file name). Returns the bookmark's id, or -1.
int session_bookmark(session_t *s, const char *text);

// Live, at power-on: take the first `frames` frames of a movie (all of it if negative) as the
// inputs so far and run them.
bool session_resume(session_t *s, const char *movie, s64 frames);

//
// The input for the next frame while paused. Buttons pressed add up until the frame is run;
// clearing ignores the buttons still held until they are let go, or they would be back at once.
//
typedef struct input_lock
{
	u8 locked;
	u8 ignored;
}
input_lock_t;

static pnes_inline void input_lock_poll(input_lock_t *l, u8 held)
{
	l->ignored &= held;
	l->locked |= (u8)(held & ~l->ignored);
}

static pnes_inline void input_lock_clear(input_lock_t *l, u8 held)
{
	l->locked = 0;
	l->ignored = held;
}

// The input for the frame about to run. What is still held is locked again by the next poll.
static pnes_inline u8 input_lock_take(input_lock_t *l)
{
	const u8 v = l->locked;
	l->locked = 0;
	return v;
}

#endif // __PNESEMU_SESSION_H_DEF__
