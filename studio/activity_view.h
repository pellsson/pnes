#ifndef __STUDIO_ACTIVITY_VIEW_H_DEF__
#define __STUDIO_ACTIVITY_VIEW_H_DEF__

#include <raylib.h>
#include <emu_view.h>

#include "activity_data.h"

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

	// Save result confirmation banner
	char saved_msg[1280];
	u64 saved_until;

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
}
activity_view_t;

void activity_view_init(activity_view_t *av, const char *repo_root, const char *save_dir);
void activity_view_reset(activity_view_t *av);
void activity_view_shutdown(activity_view_t *av);
void activity_view_poll(activity_view_t *av);
void activity_view_draw(activity_view_t *av, Rectangle rect, const char *rom_path, const char *chat_log_path, const char *stats_json_path, Font font_reg, Font font_bold, bool allow_input);

#endif
