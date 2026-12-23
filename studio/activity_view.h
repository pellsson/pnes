#ifndef __STUDIO_ACTIVITY_VIEW_H_DEF__
#define __STUDIO_ACTIVITY_VIEW_H_DEF__

#include <raylib.h>
#include <emu_view.h>

#include "activity_data.h"
#include "plat.h"

typedef struct activity_thumb
{
	char path[1024];
	Texture2D tex;
	bool valid;
}
activity_thumb_t;

#define ACTIVITY_MAX_THUMBS 96

typedef struct activity_view
{
	activity_data_t data;

	activity_thumb_t thumbs[ACTIVITY_MAX_THUMBS];
	int num_thumbs;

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
	int fold_ids[ACTIVITY_MAX_PASSES];
	bool fold_shut[ACTIVITY_MAX_PASSES];
	int num_folds;

	// Centered image lightbox popup
	bool img_popup_open;
	char img_popup_path[1024];
	char img_popup_type[48];
	char img_popup_title[256];
	char img_popup_text[1024];
	char img_popup_meta[128];
	Color img_popup_accent;

	// Inline embedded replay player for input_sequence / improvement / glitch findings
	bool replay_open;
	emu_view_t replay_emu;
	char replay_title[160];
	char replay_desc[512];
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

void activity_view_init(activity_view_t *av, const char *dir);
void activity_view_reset(activity_view_t *av);
void activity_view_shutdown(activity_view_t *av);
void activity_view_poll(activity_view_t *av);
// Something of it is being made on a thread: it is not to be shut down under it.
bool activity_view_busy(const activity_view_t *av);
void activity_view_draw(activity_view_t *av, Rectangle rect, const char *rom_path, Font font_reg, Font font_bold, bool allow_input);

#endif
