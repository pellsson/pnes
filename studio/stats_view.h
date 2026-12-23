#ifndef __STUDIO_STATS_VIEW_H_DEF__
#define __STUDIO_STATS_VIEW_H_DEF__

#include <raylib.h>
#include <types.h>

#include <stdbool.h>
#include <stddef.h>

typedef struct stats_hist_item
{
	char tool[48];
	double ts;	// when it ended
	u64 delta_frames;
	double delta_seconds;
	u64 total_frames;
	double fps;
}
stats_hist_item_t;

typedef struct stats_view
{
	char stats_path[1024];
	char live_path[1024];
	u64 last_poll_ms;
	u64 stats_mtime;
	u64 live_mtime;
	bool has_data;

	char rom[256];
	int branch;
	u32 frame;
	u64 search_frames;
	u64 session_frames;
	u64 searches;
	u64 sequences;
	double search_seconds;
	double thread_seconds;
	u64 frame_clocks;
	u32 threads;
	u32 tool_calls;
	double tool_seconds;
	double stats_since;
	double updated_at;
	double opened_at; // when the view was pointed at its files: what was written before says nothing of what runs now
	char active_tool[64];
	double active_since;
	char last_tool[64];

	// The frames that were emulated when the tab was last looked at: its badge says how many came since.
	u64 seen_frames;

	// Live in-progress delta from pnes-tas
	bool live_active;
	char live_kind[64];
	u64 live_extra_frames;
	u64 live_extra_seqs;
	double live_extra_seconds;
	double live_extra_thread_seconds;
	u32 live_threads;

	// Every call of a tool there was, oldest first.
	stats_hist_item_t *history;
	int num_history;
	int cap_history;

	// The list of them, newest first: how many rows it is scrolled down by, and its bar while that is dragged.
	int log_scroll;
	bool log_drag;
	float log_drag_offset;
	u64 key_repeat_ms;
}
stats_view_t;

// Of one that was not initialized before, or was freed since.
void stats_view_init(stats_view_t *sv, const char *save_dir);
void stats_view_free(stats_view_t *sv);
void stats_view_reset_files(stats_view_t *sv);
void stats_view_poll(stats_view_t *sv);
void stats_view_draw(stats_view_t *sv, Rectangle rect, Font font_reg, Font font_bold, bool allow_input);

// Short badge text for top tab bar (e.g. "1.2M f" or "RUN")
// What is there now has been seen.
void stats_view_seen(stats_view_t *sv);
// The frames emulated since it was last seen: nothing when there were none.
void stats_view_badge(const stats_view_t *sv, char *out, size_t out_size, bool *is_running);

#endif
