#ifndef __PNESEMU_SESSION_H_DEF__
#define __PNESEMU_SESSION_H_DEF__

#include <pnes.h>

// Every function works on the console selected in `pnes`.

#define SESSION_SLOTS			10
#define SESSION_SNAP_INTERVAL	60
#define SESSION_CHUNK_BYTES		(10u << 20)
#define SESSION_MAX_CHUNKS		1024

// A frame's command, as the command column of an FM2 has it.
#define SESSION_CMD_RESET		0x01
#define SESSION_CMD_POWER		0x02

typedef struct session_slot
{
	bool used;
	bool stale;
	u32 frame;
	u32 lag;
	u32 replay_frame;
	pnes_snapshot_t *snap;
	u8 *log;
	u8 *log2;
	u8 *cmd;
}
session_slot_t;

typedef struct session
{
	bool live;
	bool emulate;
	bool can_rewind;
	u32 frame;
	u8 *log;	// the controller byte of every frame so far, the second controller's, and the command
	u8 *log2;
	u8 *cmd;
	u32 log_cap;
	u8 pending_cmd;

	// Snapshot i is the state at frame origin + i * SESSION_SNAP_INTERVAL.
	u32 origin;
	pnes_snapshot_t *power_on;
	u32 power_on_lag;
	u8 *chunks[SESSION_MAX_CHUNKS];
	u32 entry_size;
	u32 per_chunk;
	u32 num_snaps;

	session_slot_t slots[SESSION_SLOTS];
	char rom_id[41];
}
session_t;

// Where the save states of the slots and the bookmarks are kept.
extern const char *session_dir;

bool session_init(session_t *s, bool live, bool emulate);
void session_free(session_t *s);
bool session_rom_id(const char *rom_path, char out_hex[41]);

void session_run_frame(session_t *s, u8 pad, u8 pad2);

// Reset or power cycle with the next frame that runs: part of the movie, as an input is. 0 takes it back.
void session_command(session_t *s, u8 cmd);

bool session_rewind(session_t *s, u32 frame);

// For a movie: straight to a later frame, on the JIT, keeping nothing of the way there. The session starts
// again at that frame, and going back ends there.
void session_skip_to(session_t *s, u32 frame);

// A place in a movie to be at again at once: its state, kept in memory. Going there starts the session again
// at that frame, as session_skip_to does.
typedef struct session_mark
{
	u32 frame;
	u32 lag;
	u32 replay_frame;
	pnes_snapshot_t *snap;
}
session_mark_t;

bool session_mark(const session_t *s, session_mark_t *m);
bool session_goto_mark(session_t *s, const session_mark_t *m);

bool session_save_slot(session_t *s, int slot);
bool session_load_slot(session_t *s, int slot);

// The session as a save state file, and a save state file as the session: the console as it was, and the inputs
// that led there as the session's own, so that it can be gone back in and bookmarked from. A file is only
// taken if it is of this ROM. One of another build is reached by playing its inputs.
bool session_save_file(const session_t *s, const char *path, const char *title, const char *note);
bool session_load_file(session_t *s, const char *path);

// A bookmark is a save state with a title and a note, in session_dir: <rom id>-bm-<id>.pnessave. Its id, or -1.
int session_bookmark(session_t *s, const char *text);
int session_bookmark_note(session_t *s, const char *title, const char *note);
void session_bookmark_path(const char *dir, const char *rom_id, int id, char *out, size_t size);
// The id in the name of a bookmark of the ROM, or 0 for any other file name.
int session_bookmark_id(const char *file_name, const char *rom_id);

bool session_resume(session_t *s, const char *movie, s64 frames);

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

static pnes_inline u8 input_lock_take(input_lock_t *l)
{
	const u8 v = l->locked;
	l->locked = 0;
	return v;
}

#endif
