#ifndef __STUDIO_ACTIVITY_VIEW_H_DEF__
#define __STUDIO_ACTIVITY_VIEW_H_DEF__

#include <raylib.h>
#include <emu_view.h>

#include "activity_data.h"
#include "plat.h"

typedef struct activity_thumb
{
	char path[1024];
	u32 hash;
	Texture2D tex;
	bool loaded;	// its texture is there now
	bool bad;		// it could not be loaded
	u64 used;		// the frame it was last drawn in
}
activity_thumb_t;

typedef struct activity_view
{
	activity_data_t data;

	// Every picture there is, by its path. The textures of those that were not drawn for longest are let go of
	// when there are many: they are loaded again when they are scrolled back to.
	activity_thumb_t *thumbs;
	int num_thumbs;
	int cap_thumbs;
	int loaded_thumbs;
	u64 frame_no;

	// A text that is higher than its box is scrolled inside it, with the wheel over it. One box is scrolled at a
	// time: which (a BOX_ and what tells it from the others of its kind), and how far. Then the box the mouse was
	// over when it was last drawn, if its text is higher than it, with how far that can be scrolled, and what
	// is left of this frame's wheel for the panes.
	int box_kind;
	int box_a;
	int box_b;
	float box_scroll;
	int hov_kind;
	int hov_a;
	int hov_b;
	float hov_max;
	float wheel;

	float findings_scroll;
	float findings_max_scroll;
	float progress_scroll;
	float progress_max_scroll;
	int active_pane;	// 0 = findings (left), 1 = activity (right)
	int sb_drag_pane;	// 0 = none, 1 = findings, 2 = activity
	float sb_drag_offset;
	u64 key_repeat_ms;

	// The session's directory is shown once it was asked to be opened: where there is no desktop to open it,
	// its path is what there is.
	bool dir_shown;

	// The passes that were folded or unfolded by hand, by their ids. One that was not is open when it is the
	// newest, and folded when it is not.
	int *fold_ids;
	bool *fold_shut;
	int num_folds;
	int cap_folds;

	// Centered image lightbox popup
	bool img_popup_open;
	char img_popup_path[1024];
	char img_popup_type[48];
	char *img_popup_title;	// NULL before the first
	char *img_popup_text;
	char img_popup_meta[128];
	Color img_popup_accent;

	// Inline embedded replay player for input_sequence / improvement / glitch findings
	bool replay_open;
	emu_view_t replay_emu;
	char *replay_title;
	char *replay_desc;
	u32 replay_start_frame;
	int replay_hit_frame;
	char replay_err[256];

	// The movie a pass made beside the one it was made from, over the tab: at the places they differ, as
	// pnes --diff plays them, or both whole, from the first frame. For their differences both are gone through
	// first. That takes a while, and is done on a thread: what it makes may no longer be what is asked for.
	bool diff_open;
	bool diff_whole;	// asked for: both whole, not where they differ
	char diff_old[1024];
	char diff_new[1024];
	bool diff_made_whole;	// what the thread makes, or made
	char diff_made_old[1024];
	char diff_made_new[1024];
	bool diff_ready;	// there is something to play
	bool diff_ok;		// what the thread says of it: whether it went well, and whether the movies are the same
	bool diff_same;
	plat_task_t *diff_task;
	emu_view_t diff_emu;
	char diff_rom[1024];
	char diff_err[256];
}
activity_view_t;

// Of one that was not initialized before, or was shut down since.
void activity_view_init(activity_view_t *av, const char *dir);
void activity_view_reset(activity_view_t *av);
void activity_view_shutdown(activity_view_t *av);
void activity_view_poll(activity_view_t *av);
// Something of it is being made on a thread: it is not to be shut down under it.
bool activity_view_busy(const activity_view_t *av);
void activity_view_draw(activity_view_t *av, Rectangle rect, const char *rom_path, Font font_reg, Font font_bold, bool allow_input);

#endif
