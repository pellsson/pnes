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
	float progress_scroll;

	// Save result confirmation banner
	char saved_msg[1280];
	u64 saved_until;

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
void activity_view_draw(activity_view_t *av, Rectangle rect, const char *rom_path, const char *chat_log_path, const char *stats_json_path, Font font_reg, Font font_bold);

#endif
