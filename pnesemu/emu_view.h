#ifndef __PNESEMU_EMU_VIEW_H_DEF__
#define __PNESEMU_EMU_VIEW_H_DEF__

#include <raylib.h>
#include <pnes.h>
#include <recording.h>

#include "emu_input.h"
#include "session.h"
#include "text_edit.h"

#define EMU_VIEW_HUD_H 150

typedef struct emu_console
{
	pnes_state_t *inst;
	pnes_recording_t *rec;
	const char *name;
	u32 *back;
	Texture2D texture;
	session_t session;
}
emu_console_t;

typedef struct emu_diff_hunk
{
	u32 from[2];
	u32 to[2];
}
emu_diff_hunk_t;

typedef enum emu_diff_state
{
	EMU_DIFF_WAIT,
	EMU_DIFF_PLAY,
	EMU_DIFF_OVER
}
emu_diff_state_t;

typedef struct emu_diff_view
{
	u32 start[2];
	u32 end[2];
	session_mark_t mark[2];
}
emu_diff_view_t;

typedef struct emu_view
{
	emu_console_t *consoles;
	int num_consoles;
	int grid_cols;
	int grid_rows;

	bool live;
	bool emulate;
	bool ffwd;
	bool paused;
	bool textures_ready;

	bool held[EMU_ACTION_COUNT]; // what of the bindings was down when they were last looked at
	input_lock_t lock;
	input_lock_t lock2; // the second controller's
	int slot; // the save state of the slots that was last used: the one "save state" and "load state" are of
	double time_acc;
	double last_time_at;
	u64 next_fps;
	u64 nes_fps;
	char fps_text[128];

	u64 step_next;
	u64 rewind_next;

	char message[96];
	u64 message_until;

	bool naming;
	bool name_wait;
	bool name_input; // the fields of the bookmark take the mouse: what was last said of the keyboard
	int name_field; // 0 = title, 1 = message for AI
	text_edit_t name;
	text_edit_t note;
	int last_bookmark_id;

	bool diff_mode;
	double diff_seconds;
	emu_diff_hunk_t *diffs;
	int num_diffs;
	emu_diff_view_t *diff_views;
	const emu_diff_view_t *diff_now;
	u32 diff_t;
	emu_diff_state_t diff_state;
	int diff_at;

	Font font_reg;
	Font font_bold;
	bool owns_fonts;

	bool has_replay_mark;
	session_mark_t replay_mark;
	u32 replay_start_frame;
}
emu_view_t;

// Initialize a live interactive session (one console, keyboard play, rewind, save states, bookmarks).
bool emu_view_init_live(emu_view_t *v, const char *rom, bool emulate, const char *resume_path, s64 resume_at, char *err, size_t err_size);

// Initialize one or more replay consoles (with optional --repeat or --diff).
// Returns false on error; sets *same_movies = true when diff_mode finds identical movies (not an error).
bool emu_view_init_replays(emu_view_t *v, const char *rom, const char *const *replays, int num_replays, bool emulate, bool repeat, bool diff_mode, double diff_seconds, bool *same_movies, char *err, size_t err_size);

// Share already-loaded monospace fonts (e.g. from pnes-studio) before emu_view_init_textures().
void emu_view_set_fonts(emu_view_t *v, Font reg, Font bold);

// Must be called after InitWindow() so GPU textures (and default DejaVu fonts if unset) can be created.
void emu_view_init_textures(emu_view_t *v);

// Fast-forward a single replay console to `start_frame` and bookmark it in memory for instant restart.
bool emu_view_seek_replay(emu_view_t *v, u32 start_frame);
bool emu_view_restart_replay(emu_view_t *v);

// Pause, as space does: nothing runs until space or a frame step.
void emu_view_pause(emu_view_t *v);

// The key or the controller button that went down since the last call, as a binding that has the one or the
// other: for a binding that is being chosen. With NULL nothing is told, and what is down by now is not chosen.
bool emu_view_capture_binding(emu_binding_t *out);

// The live console as a save state file, and a save state file as the live console: where it was, with the
// inputs that led there (session_save_file, session_load_file). Loading says how it went in the message.
bool emu_view_save_state(emu_view_t *v, const char *path);
bool emu_view_load_state(emu_view_t *v, const char *path);

// Step input + emulation for one host frame. Set own_sleep=true for standalone pnesemu loop.
void emu_view_update(emu_view_t *v, bool accept_input, bool own_sleep);

// Draw the console(s), HUD, diff overlay and bookmark modal inside `viewport`.
void emu_view_draw(emu_view_t *v, Rectangle viewport, bool show_hud);

// Unload GPU textures (if ready), free sessions, buffers, recordings and libpnes instances.
void emu_view_shutdown(emu_view_t *v);

#endif
