#ifndef __STUDIO_TERM_H_DEF__
#define __STUDIO_TERM_H_DEF__

#include <types.h>

#include <stdbool.h>
#include <stddef.h>

#define TERM_SCROLLBACK_MAX 4000
#define TERM_DEFAULT_FG 0xE2E8F0FFu
#define TERM_DEFAULT_BG 0x13161EFFu

#define TERM_ATTR_BOLD		(1u << 0)
#define TERM_ATTR_DIM		(1u << 1)
#define TERM_ATTR_ITALIC	(1u << 2)
#define TERM_ATTR_UNDERLINE	(1u << 3)
#define TERM_ATTR_INVERSE	(1u << 4)
#define TERM_ATTR_STRIKE	(1u << 5)
#define TERM_ATTR_WIDE_CONT	(1u << 6)

typedef struct term_cell
{
	u32 cp;
	u32 fg; // 0xRRGGBBAA
	u32 bg; // 0xRRGGBBAA
	u16 attr;
}
term_cell_t;

typedef void (*term_reply_fn)(const u8 *data, int len, void *ctx);

typedef struct term_saved
{
	int cx, cy;
	u32 fg, bg;
	u16 attr;
	bool wrap_pending;
}
term_saved_t;

typedef struct term_state
{
	int cols;
	int rows;

	term_cell_t *cells;		// active grid: cols * rows
	term_cell_t *alt_cells;	// saved primary grid while in alt screen
	int alt_cols, alt_rows;
	bool alt_active;

	// Synchronized output (?2026) snapshot held while the app is mid-redraw
	term_cell_t *sync_cells;
	int sync_cols, sync_rows;
	int sync_cx, sync_cy;
	bool sync_cursor_visible;
	bool sync_active;

	// Scrollback ring buffer (primary screen only)
	term_cell_t **sb_lines;
	int *sb_widths;
	int sb_head;
	int sb_count;
	int scroll_offset;		// 0 = bottom (live), >0 = scrolled up N lines

	int cx, cy;
	bool wrap_pending;
	int scroll_top;
	int scroll_bot;

	u32 fg, bg;
	u16 attr;

	term_saved_t saved_main;
	term_saved_t saved_alt;

	bool cursor_visible;
	bool cursor_blink;
	int cursor_shape;		// 0/5/6 bar, 1/2 block, 3/4 underline (DECSCUSR)
	u32 last_cp;			// last printed graphic codepoint (for CSI b REP)
	bool app_cursor_keys;	// DECCKM (?1)
	bool bracketed_paste;	// ?2004
	bool mouse_tracking;	// ?1000 / ?1002 / ?1003
	bool mouse_motion;		// ?1003: where the mouse is, without a button too
	bool mouse_sgr;			// ?1006

	char title[256];

	// Parser state
	int pstate;
	u32 utf8_cp;
	int utf8_rem;
	int csi_params[16];
	bool csi_sub[16];		// true if param followed ':' (subparameter) instead of ';'
	int csi_nparams;
	int csi_cur;
	bool csi_has_cur;
	bool csi_cur_sub;
	char csi_priv;
	char csi_inter;
	char osc_buf[512];
	int osc_len;
	bool osc_esc;

	// Selection (virtual row coordinates: -sb_count..rows-1, col 0..cols-1)
	bool sel_active;
	int sel_r0, sel_c0;
	int sel_r1, sel_c1;

	term_reply_fn reply_fn;
	void *reply_ctx;
}
term_state_t;

bool term_init(term_state_t *t, int cols, int rows, term_reply_fn reply_fn, void *reply_ctx);
void term_free(term_state_t *t);
void term_resize(term_state_t *t, int cols, int rows);
void term_feed(term_state_t *t, const u8 *data, size_t len);
void term_scroll_view(term_state_t *t, int delta_lines);

// Fetch row by virtual index (0..rows-1 = active screen, -1..-sb_count = scrollback).
const term_cell_t *term_get_virt_row(const term_state_t *t, int virt_row, int *out_width);

// Fetch row `vis_row` (0 = top of viewport .. rows-1 = bottom), accounting for scroll_offset and ?2026 sync.
const term_cell_t *term_get_visible_row(const term_state_t *t, int vis_row, int *out_width);

// Cursor position and visibility matching the currently displayed frame (live or ?2026 snapshot).
void term_get_display_cursor(const term_state_t *t, int *out_cx, int *out_cy, bool *out_visible);

// Cancel an active synchronized-output (?2026) frame (safety fallback on timeout).
void term_end_sync(term_state_t *t);

// Extract currently selected text into a newly malloc'd UTF-8 string (caller frees). Returns NULL if no selection.
char *term_copy_selection(const term_state_t *t);

#endif
