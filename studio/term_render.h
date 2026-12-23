#ifndef __STUDIO_TERM_RENDER_H_DEF__
#define __STUDIO_TERM_RENDER_H_DEF__

#include <raylib.h>

#include "term.h"
#include "plat.h"

typedef void (*term_write_fn)(const u8 *data, int len, void *ctx);

typedef struct term_renderer
{
	Font font_reg;
	Font font_bold;
	bool custom_fonts;
	float font_size;
	// Physical pixels per unit of the layout: above 1 on a scaled display (FLAG_WINDOW_HIGHDPI).
	float px_scale;
	float cell_w;
	float cell_h;

	bool dragging;
	bool sb_dragging;
	// The mouse as it was told to a program that asked for it: whether its button is down there, and the cell it
	// was last said to be in.
	bool fwd_down;
	int fwd_col;
	int fwd_row;
	u64 drag_scroll_next;
	u64 copied_until;
	int repeat_key;
	u64 repeat_next;
	int last_cx;
	int last_cy;
	u64 cursor_active_ms;
}
term_renderer_t;

void term_renderer_init(term_renderer_t *tr, const char *assets_dir, float font_size);
void term_renderer_free(term_renderer_t *tr);

// Compute terminal columns and rows that fit inside `rect`.
void term_renderer_grid_size(const term_renderer_t *tr, Rectangle rect, int *out_cols, int *out_rows);

// Handle keyboard, paste, mouse selection (auto-copy on release) and scroll events, forwarding input via `write_fn`.
// A program that asked for the mouse (?1000 with ?1006) gets its clicks and drags, and selects by itself: held past
// the top or the bottom of it, a drag scrolls it. With Shift the selection is the terminal's own, as it is for a
// program that did not ask.
void term_renderer_input(term_renderer_t *tr, term_state_t *t, term_write_fn write_fn, void *write_ctx, Rectangle rect, bool focused);

// Draw the terminal inside `rect`.
void term_renderer_draw(term_renderer_t *tr, const term_state_t *t, Rectangle rect, bool focused, bool alive, int exit_code);

#endif
