#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
	PSTATE_GROUND = 0,
	PSTATE_ESC,
	PSTATE_ESC_INTER,
	PSTATE_CSI,
	PSTATE_OSC,
	PSTATE_DCS
};

// Modern dark 16-color ANSI palette (RRGGBBAA)
static const u32 k_ansi16[16] = {
	0x1E222DFFu, // 0 black
	0xF38BA8FFu, // 1 red
	0xA6E3A1FFu, // 2 green
	0xF9E2AFFFu, // 3 yellow
	0x89B4FAFFu, // 4 blue
	0xCBA6F7FFu, // 5 magenta
	0x94E2D5FFu, // 6 cyan
	0xCBD5E1FFu, // 7 white
	0x64748BFFu, // 8 bright black
	0xFDA4AFFFu, // 9 bright red
	0xBBF7D0FFu, // 10 bright green
	0xFEF08AFFu, // 11 bright yellow
	0x93C5FDFFu, // 12 bright blue
	0xE9D5FFFFu, // 13 bright magenta
	0xA5F3FCFFu, // 14 bright cyan
	0xF8FAFCFFu  // 15 bright white
};

static u32 ansi256_color(int idx)
{
	if((idx >= 0) && (idx < 16))
	{
		return k_ansi16[idx];
	}
	if((idx >= 16) && (idx < 232))
	{
		const int v = idx - 16;
		const int r = v / 36;
		const int g = (v / 6) % 6;
		const int b = v % 6;
		const u32 rc = r ? (u32)(55 + (r * 40)) : 0;
		const u32 gc = g ? (u32)(55 + (g * 40)) : 0;
		const u32 bc = b ? (u32)(55 + (b * 40)) : 0;
		return (rc << 24) | (gc << 16) | (bc << 8) | 0xFFu;
	}
	if((idx >= 232) && (idx < 256))
	{
		const u32 g = (u32)(8 + ((idx - 232) * 10));
		return (g << 24) | (g << 16) | (g << 8) | 0xFFu;
	}
	return TERM_DEFAULT_FG;
}

static term_cell_t blank_cell(const term_state_t *t)
{
	const term_cell_t c = { ' ', t->fg, t->bg, 0 };
	return c;
}

static void clear_range(term_state_t *t, term_cell_t *dst, int count)
{
	const term_cell_t b = blank_cell(t);
	for(int i = 0; i < count; ++i)
	{
		dst[i] = b;
	}
}

static void clear_row(term_state_t *t, int r)
{
	if((r >= 0) && (r < t->rows))
	{
		clear_range(t, t->cells + ((size_t)r * (size_t)t->cols), t->cols);
	}
}

static void emit_reply(term_state_t *t, const char *s)
{
	if(t->reply_fn && s && *s)
	{
		t->reply_fn((const u8 *)s, (int)strlen(s), t->reply_ctx);
	}
}

static void sb_push(term_state_t *t, const term_cell_t *row, int width)
{
	if(t->alt_active || !t->sb_lines)
	{
		return;
	}
	const int slot = (t->sb_head + t->sb_count) % TERM_SCROLLBACK_MAX;
	if(t->sb_count == TERM_SCROLLBACK_MAX)
	{
		t->sb_head = (t->sb_head + 1) % TERM_SCROLLBACK_MAX;
	}
	else
	{
		++t->sb_count;
	}
	term_cell_t *copy = realloc(t->sb_lines[slot], sizeof(*copy) * (size_t)width);
	if(!copy)
	{
		return;
	}
	memcpy(copy, row, sizeof(*copy) * (size_t)width);
	t->sb_lines[slot] = copy;
	t->sb_widths[slot] = width;
	if(t->scroll_offset > 0)
	{
		++t->scroll_offset;
		if(t->scroll_offset > t->sb_count)
		{
			t->scroll_offset = t->sb_count;
		}
	}
	if(t->sel_active)
	{
		--t->sel_r0;
		--t->sel_r1;
		const int min_virt = -t->sb_count;
		if(t->sel_r0 < min_virt) t->sel_r0 = min_virt;
		if(t->sel_r1 < min_virt) t->sel_r1 = min_virt;
	}
}

static void begin_sync(term_state_t *t)
{
	if(t->sync_active)
	{
		return;
	}
	const size_t n = (size_t)t->cols * (size_t)t->rows;
	if((t->sync_cols != t->cols) || (t->sync_rows != t->rows) || !t->sync_cells)
	{
		term_cell_t *nb = realloc(t->sync_cells, sizeof(*nb) * n);
		if(!nb)
		{
			return;
		}
		t->sync_cells = nb;
		t->sync_cols = t->cols;
		t->sync_rows = t->rows;
	}
	memcpy(t->sync_cells, t->cells, sizeof(term_cell_t) * n);
	t->sync_cx = t->cx;
	t->sync_cy = t->cy;
	t->sync_cursor_visible = t->cursor_visible;
	t->sync_active = true;
}

void term_end_sync(term_state_t *t)
{
	if(t)
	{
		t->sync_active = false;
	}
}

static void scroll_up(term_state_t *t, int top, int bot, int n, bool push_sb)
{
	if((n <= 0) || (top < 0) || (bot >= t->rows) || (top > bot))
	{
		return;
	}
	const int h = bot - top + 1;
	if(n > h)
	{
		n = h;
	}
	if(push_sb && (0 == top) && !t->alt_active)
	{
		for(int i = 0; i < n; ++i)
		{
			sb_push(t, t->cells + ((size_t)i * (size_t)t->cols), t->cols);
		}
	}
	for(int r = top; r <= (bot - n); ++r)
	{
		memcpy(t->cells + ((size_t)r * (size_t)t->cols),
			t->cells + ((size_t)(r + n) * (size_t)t->cols),
			sizeof(term_cell_t) * (size_t)t->cols);
	}
	for(int r = bot - n + 1; r <= bot; ++r)
	{
		clear_row(t, r);
	}
}

static void scroll_down(term_state_t *t, int top, int bot, int n)
{
	if((n <= 0) || (top < 0) || (bot >= t->rows) || (top > bot))
	{
		return;
	}
	const int h = bot - top + 1;
	if(n > h)
	{
		n = h;
	}
	for(int r = bot; r >= (top + n); --r)
	{
		memcpy(t->cells + ((size_t)r * (size_t)t->cols),
			t->cells + ((size_t)(r - n) * (size_t)t->cols),
			sizeof(term_cell_t) * (size_t)t->cols);
	}
	for(int r = top; r < (top + n); ++r)
	{
		clear_row(t, r);
	}
}

static void linefeed(term_state_t *t)
{
	t->wrap_pending = false;
	if(t->cy == t->scroll_bot)
	{
		scroll_up(t, t->scroll_top, t->scroll_bot, 1, true);
	}
	else if((t->cy + 1) < t->rows)
	{
		++t->cy;
	}
}

static void reverse_index(term_state_t *t)
{
	t->wrap_pending = false;
	if(t->cy == t->scroll_top)
	{
		scroll_down(t, t->scroll_top, t->scroll_bot, 1);
	}
	else if(t->cy > 0)
	{
		--t->cy;
	}
}

static void save_cursor(term_state_t *t)
{
	term_saved_t *s = t->alt_active ? &t->saved_alt : &t->saved_main;
	s->cx = t->cx;
	s->cy = t->cy;
	s->fg = t->fg;
	s->bg = t->bg;
	s->attr = t->attr;
	s->wrap_pending = t->wrap_pending;
}

static void restore_cursor(term_state_t *t)
{
	const term_saved_t *s = t->alt_active ? &t->saved_alt : &t->saved_main;
	t->cx = (s->cx < t->cols) ? s->cx : (t->cols - 1);
	t->cy = (s->cy < t->rows) ? s->cy : (t->rows - 1);
	if(t->cx < 0) t->cx = 0;
	if(t->cy < 0) t->cy = 0;
	t->fg = s->fg;
	t->bg = s->bg;
	t->attr = s->attr;
	t->wrap_pending = s->wrap_pending;
}

static void enter_alt_screen(term_state_t *t, bool save_cur)
{
	if(t->alt_active)
	{
		return;
	}
	if(save_cur)
	{
		save_cursor(t);
	}
	free(t->alt_cells);
	t->alt_cells = t->cells;
	t->alt_cols = t->cols;
	t->alt_rows = t->rows;
	t->cells = calloc((size_t)t->cols * (size_t)t->rows, sizeof(term_cell_t));
	if(!t->cells)
	{
		t->cells = t->alt_cells;
		t->alt_cells = NULL;
		return;
	}
	t->alt_active = true;
	t->sync_active = false;
	t->scroll_offset = 0;
	t->sel_active = false;
	t->scroll_top = 0;
	t->scroll_bot = t->rows - 1;
	t->cx = 0;
	t->cy = 0;
	t->wrap_pending = false;
	clear_range(t, t->cells, t->cols * t->rows);
}

static void leave_alt_screen(term_state_t *t, bool restore_cur)
{
	if(!t->alt_active)
	{
		return;
	}
	free(t->cells);
	t->cells = t->alt_cells;
	t->alt_cells = NULL;
	t->alt_active = false;
	t->sync_active = false;
	t->scroll_offset = 0;
	t->sel_active = false;
	if((t->alt_cols != t->cols) || (t->alt_rows != t->rows))
	{
		// Resize restored primary buffer to current viewport dimensions
		term_cell_t *old = t->cells;
		const int oc = t->alt_cols, orows = t->alt_rows;
		t->cells = calloc((size_t)t->cols * (size_t)t->rows, sizeof(term_cell_t));
		if(t->cells)
		{
			clear_range(t, t->cells, t->cols * t->rows);
			const int copy_r = (orows < t->rows) ? orows : t->rows;
			const int copy_c = (oc < t->cols) ? oc : t->cols;
			for(int r = 0; r < copy_r; ++r)
			{
				memcpy(t->cells + ((size_t)r * (size_t)t->cols), old + ((size_t)r * (size_t)oc), sizeof(term_cell_t) * (size_t)copy_c);
			}
			free(old);
		}
		else
		{
			t->cells = old;
		}
	}
	t->scroll_top = 0;
	t->scroll_bot = t->rows - 1;
	if(restore_cur)
	{
		restore_cursor(t);
	}
}

static bool is_zero_width_cp(u32 cp)
{
	return ((cp >= 0x0300) && (cp <= 0x036F))
		|| ((cp >= 0x1AB0) && (cp <= 0x1AFF))
		|| ((cp >= 0x1DC0) && (cp <= 0x1DFF))
		|| ((cp >= 0x200B) && (cp <= 0x200F))
		|| ((cp >= 0x202A) && (cp <= 0x202E))
		|| (0x2060 == cp)
		|| ((cp >= 0x20D0) && (cp <= 0x20FF))
		|| ((cp >= 0xFE00) && (cp <= 0xFE0F))
		|| ((cp >= 0xFE20) && (cp <= 0xFE2F))
		|| (0xFEFF == cp)
		|| ((cp >= 0xE0100) && (cp <= 0xE01EF));
}

static bool is_wide_cp(u32 cp)
{
	return ((cp >= 0x1100) && (cp <= 0x115F))
		|| ((cp >= 0x2E80) && (cp <= 0xA4CF))
		|| ((cp >= 0xAC00) && (cp <= 0xD7A3))
		|| ((cp >= 0xF900) && (cp <= 0xFAFF))
		|| ((cp >= 0xFE10) && (cp <= 0xFE6F))
		|| ((cp >= 0xFF00) && (cp <= 0xFF60))
		|| ((cp >= 0x1F300) && (cp <= 0x1FAFF));
}

static void clear_wide_overlap(term_state_t *t, term_cell_t *row, int col)
{
	if((col < 0) || (col >= t->cols))
	{
		return;
	}
	if((0 != (row[col].attr & TERM_ATTR_WIDE_CONT)) && (col > 0))
	{
		row[col - 1] = blank_cell(t);
	}
	if(((col + 1) < t->cols) && (0 != (row[col + 1].attr & TERM_ATTR_WIDE_CONT)))
	{
		row[col + 1] = blank_cell(t);
	}
}

static void put_codepoint(term_state_t *t, u32 cp)
{
	if((cp < 0x20) || is_zero_width_cp(cp))
	{
		return;
	}
	t->last_cp = cp;
	const bool wide = is_wide_cp(cp);
	if(t->wrap_pending)
	{
		t->cx = 0;
		linefeed(t);
	}
	else if(wide && (t->cx >= (t->cols - 1)))
	{
		term_cell_t *prev_row = t->cells + ((size_t)t->cy * (size_t)t->cols);
		clear_wide_overlap(t, prev_row, t->cx);
		prev_row[t->cx] = blank_cell(t);
		t->cx = 0;
		linefeed(t);
	}
	term_cell_t *row = t->cells + ((size_t)t->cy * (size_t)t->cols);
	clear_wide_overlap(t, row, t->cx);
	row[t->cx].cp = cp;
	row[t->cx].fg = t->fg;
	row[t->cx].bg = t->bg;
	row[t->cx].attr = t->attr;

	if(wide && ((t->cx + 1) < t->cols))
	{
		clear_wide_overlap(t, row, t->cx + 1);
		row[t->cx + 1].cp = ' ';
		row[t->cx + 1].fg = t->fg;
		row[t->cx + 1].bg = t->bg;
		row[t->cx + 1].attr = (u16)(t->attr | TERM_ATTR_WIDE_CONT);
		if((t->cx + 2) >= t->cols)
		{
			t->cx = t->cols - 1;
			t->wrap_pending = true;
		}
		else
		{
			t->cx += 2;
		}
	}
	else if((t->cx + 1) >= t->cols)
	{
		t->wrap_pending = true;
	}
	else
	{
		++t->cx;
	}
}

static void handle_sgr(term_state_t *t)
{
	if(0 == t->csi_nparams)
	{
		t->fg = TERM_DEFAULT_FG;
		t->bg = TERM_DEFAULT_BG;
		t->attr = 0;
		return;
	}
	for(int i = 0; i < t->csi_nparams; ++i)
	{
		if(t->csi_sub[i])
		{
			continue;
		}
		const int p = t->csi_params[i];
		int sub_end = i + 1;
		while((sub_end < t->csi_nparams) && t->csi_sub[sub_end])
		{
			++sub_end;
		}
		const int nsub = sub_end - (i + 1);

		if(0 == p)
		{
			t->fg = TERM_DEFAULT_FG;
			t->bg = TERM_DEFAULT_BG;
			t->attr = 0;
		}
		else if(1 == p)  t->attr |= TERM_ATTR_BOLD;
		else if(2 == p)  t->attr |= TERM_ATTR_DIM;
		else if(3 == p)  t->attr |= TERM_ATTR_ITALIC;
		else if(4 == p)
		{
			if((nsub > 0) && (0 == t->csi_params[i + 1]))
			{
				t->attr &= (u16)(~TERM_ATTR_UNDERLINE & 0xFFFFu);
			}
			else
			{
				t->attr |= TERM_ATTR_UNDERLINE;
			}
		}
		else if(7 == p)  t->attr |= TERM_ATTR_INVERSE;
		else if(9 == p)  t->attr |= TERM_ATTR_STRIKE;
		else if(22 == p) t->attr &= (u16)(~(TERM_ATTR_BOLD | TERM_ATTR_DIM) & 0xFFFFu);
		else if(23 == p) t->attr &= (u16)(~TERM_ATTR_ITALIC & 0xFFFFu);
		else if(24 == p) t->attr &= (u16)(~TERM_ATTR_UNDERLINE & 0xFFFFu);
		else if(27 == p) t->attr &= (u16)(~TERM_ATTR_INVERSE & 0xFFFFu);
		else if(29 == p) t->attr &= (u16)(~TERM_ATTR_STRIKE & 0xFFFFu);
		else if((p >= 30) && (p <= 37)) t->fg = k_ansi16[p - 30];
		else if(39 == p) t->fg = TERM_DEFAULT_FG;
		else if((p >= 40) && (p <= 47)) t->bg = k_ansi16[p - 40];
		else if(49 == p) t->bg = TERM_DEFAULT_BG;
		else if((p >= 90) && (p <= 97)) t->fg = k_ansi16[(p - 90) + 8];
		else if((p >= 100) && (p <= 107)) t->bg = k_ansi16[(p - 100) + 8];
		else if((38 == p) || (48 == p))
		{
			const bool is_fg = (38 == p);
			if(nsub > 0)
			{
				// Colon subparameter form: 38:5:idx, 38:2:r:g:b, or ITU T.416 38:2:cs:r:g:b
				const int mode = t->csi_params[i + 1];
				if((5 == mode) && (nsub >= 2))
				{
					const u32 col = ansi256_color(t->csi_params[i + 2]);
					if(is_fg) t->fg = col;
					else t->bg = col;
				}
				else if((2 == mode) && (nsub >= 4))
				{
					const int off = (nsub >= 5) ? 3 : 2;
					const u32 r = (u32)(t->csi_params[i + off] & 0xFF);
					const u32 g = (u32)(t->csi_params[i + off + 1] & 0xFF);
					const u32 b = (u32)(t->csi_params[i + off + 2] & 0xFF);
					const u32 col = (r << 24) | (g << 16) | (b << 8) | 0xFFu;
					if(is_fg) t->fg = col;
					else t->bg = col;
				}
			}
			else if(((i + 2) < t->csi_nparams) && (5 == t->csi_params[i + 1]))
			{
				const u32 col = ansi256_color(t->csi_params[i + 2]);
				if(is_fg) t->fg = col;
				else t->bg = col;
				i += 2;
				continue;
			}
			else if(((i + 4) < t->csi_nparams) && (2 == t->csi_params[i + 1]))
			{
				const u32 r = (u32)(t->csi_params[i + 2] & 0xFF);
				const u32 g = (u32)(t->csi_params[i + 3] & 0xFF);
				const u32 b = (u32)(t->csi_params[i + 4] & 0xFF);
				const u32 col = (r << 24) | (g << 16) | (b << 8) | 0xFFu;
				if(is_fg) t->fg = col;
				else t->bg = col;
				i += 4;
				continue;
			}
		}

		if(nsub > 0)
		{
			i = sub_end - 1;
		}
	}
}

static int csi_arg(const term_state_t *t, int idx, int def)
{
	if((idx >= t->csi_nparams) || (0 == t->csi_params[idx]))
	{
		return def;
	}
	return t->csi_params[idx];
}

static void handle_csi(term_state_t *t, char cmd)
{
	if('?' == t->csi_priv)
	{
		if(('$' == t->csi_inter) && ('p' == cmd))
		{
			// DECRQM: report private mode status (1=set, 2=reset, 0=unrecognized)
			const int m = (t->csi_nparams > 0) ? t->csi_params[0] : 0;
			int status = 0;
			if(1 == m) status = t->app_cursor_keys ? 1 : 2;
			else if(25 == m) status = t->cursor_visible ? 1 : 2;
			else if(1049 == m) status = t->alt_active ? 1 : 2;
			else if(2004 == m) status = t->bracketed_paste ? 1 : 2;
			else if(2026 == m) status = t->sync_active ? 1 : 2;
			char rep[32];
			snprintf(rep, sizeof(rep), "\x1b[?%d;%d$y", m, status);
			emit_reply(t, rep);
			return;
		}
		if(0 != t->csi_inter)
		{
			return;
		}
		const bool set = ('h' == cmd);
		if(('h' != cmd) && ('l' != cmd))
		{
			return;
		}
		for(int i = 0; i < t->csi_nparams; ++i)
		{
			const int m = t->csi_params[i];
			if(1 == m) t->app_cursor_keys = set;
			else if(25 == m) t->cursor_visible = set;
			else if(2004 == m) t->bracketed_paste = set;
			else if(2026 == m)
			{
				if(set) begin_sync(t);
				else t->sync_active = false;
			}
			else if((1000 == m) || (1002 == m)) t->mouse_tracking = set;
			else if(1003 == m)
			{
				t->mouse_tracking = set;
				t->mouse_motion = set;
			}
			else if(1006 == m) t->mouse_sgr = set;
			else if(1049 == m)
			{
				if(set) enter_alt_screen(t, true);
				else leave_alt_screen(t, true);
			}
			else if((47 == m) || (1047 == m))
			{
				if(set) enter_alt_screen(t, false);
				else leave_alt_screen(t, false);
			}
		}
		return;
	}

	if('>' == t->csi_priv)
	{
		if((0 == t->csi_inter) && ('c' == cmd))
		{
			emit_reply(t, "\x1b[>0;10;1c");
		}
		return;
	}

	if(0 != t->csi_priv)
	{
		return;
	}

	if(' ' == t->csi_inter)
	{
		if('q' == cmd)
		{
			// DECSCUSR: cursor style (0 default bar, 1/2 block, 3/4 underline, 5/6 bar; odd=blink, even=steady)
			const int p = (t->csi_nparams > 0) ? t->csi_params[0] : 0;
			if((p >= 0) && (p <= 6))
			{
				t->cursor_shape = p;
				t->cursor_blink = (0 == p) || (1 == (p & 1));
			}
		}
		return;
	}

	if(0 != t->csi_inter)
	{
		return;
	}

	switch(cmd)
	{
		case 'A': // CUU
		{
			const int n = csi_arg(t, 0, 1);
			const int min_y = (t->cy >= t->scroll_top) ? t->scroll_top : 0;
			t->cy -= n;
			if(t->cy < min_y) t->cy = min_y;
			t->wrap_pending = false;
			break;
		}
		case 'B': // CUD
		case 'e':
		{
			const int n = csi_arg(t, 0, 1);
			const int max_y = (t->cy <= t->scroll_bot) ? t->scroll_bot : (t->rows - 1);
			t->cy += n;
			if(t->cy > max_y) t->cy = max_y;
			t->wrap_pending = false;
			break;
		}
		case 'C': // CUF
		case 'a':
		{
			const int n = csi_arg(t, 0, 1);
			t->cx += n;
			if(t->cx >= t->cols) t->cx = t->cols - 1;
			t->wrap_pending = false;
			break;
		}
		case 'D': // CUB
		{
			const int n = csi_arg(t, 0, 1);
			t->cx -= n;
			if(t->cx < 0) t->cx = 0;
			t->wrap_pending = false;
			break;
		}
		case 'I': // CHT (Cursor Horizontal Forward Tabulation)
		{
			const int n = csi_arg(t, 0, 1);
			for(int i = 0; i < n; ++i)
			{
				const int next = (t->cx + 8) & ~7;
				t->cx = (next < t->cols) ? next : (t->cols - 1);
			}
			t->wrap_pending = false;
			break;
		}
		case 'Z': // CBT (Cursor Backward Tabulation)
		{
			const int n = csi_arg(t, 0, 1);
			for(int i = 0; (i < n) && (t->cx > 0); ++i)
			{
				t->cx = (t->cx - 1) & ~7;
			}
			t->wrap_pending = false;
			break;
		}
		case 'b': // REP (Repeat preceding graphic character)
		{
			if(t->last_cp >= 0x20)
			{
				int n = csi_arg(t, 0, 1);
				if(n > (t->cols * t->rows)) n = t->cols * t->rows;
				for(int i = 0; i < n; ++i)
				{
					put_codepoint(t, t->last_cp);
				}
			}
			break;
		}
		case 'E': // CNL
		{
			const int n = csi_arg(t, 0, 1);
			t->cy += n;
			if(t->cy >= t->rows) t->cy = t->rows - 1;
			t->cx = 0;
			t->wrap_pending = false;
			break;
		}
		case 'F': // CPL
		{
			const int n = csi_arg(t, 0, 1);
			t->cy -= n;
			if(t->cy < 0) t->cy = 0;
			t->cx = 0;
			t->wrap_pending = false;
			break;
		}
		case 'G': // CHA
		case '`':
		{
			int c = csi_arg(t, 0, 1) - 1;
			if(c < 0) c = 0;
			if(c >= t->cols) c = t->cols - 1;
			t->cx = c;
			t->wrap_pending = false;
			break;
		}
		case 'd': // VPA
		{
			int r = csi_arg(t, 0, 1) - 1;
			if(r < 0) r = 0;
			if(r >= t->rows) r = t->rows - 1;
			t->cy = r;
			t->wrap_pending = false;
			break;
		}
		case 'H': // CUP
		case 'f':
		{
			int r = csi_arg(t, 0, 1) - 1;
			int c = csi_arg(t, 1, 1) - 1;
			if(r < 0) r = 0;
			if(r >= t->rows) r = t->rows - 1;
			if(c < 0) c = 0;
			if(c >= t->cols) c = t->cols - 1;
			t->cy = r;
			t->cx = c;
			t->wrap_pending = false;
			break;
		}
		case 'J': // ED
		{
			const int mode = (t->csi_nparams > 0) ? t->csi_params[0] : 0;
			if(0 == mode)
			{
				clear_range(t, t->cells + ((size_t)t->cy * (size_t)t->cols) + t->cx, t->cols - t->cx);
				for(int r = t->cy + 1; r < t->rows; ++r)
				{
					clear_row(t, r);
				}
			}
			else if(1 == mode)
			{
				for(int r = 0; r < t->cy; ++r)
				{
					clear_row(t, r);
				}
				clear_range(t, t->cells + ((size_t)t->cy * (size_t)t->cols), t->cx + 1);
			}
			else if((2 == mode) || (3 == mode))
			{
				clear_range(t, t->cells, t->cols * t->rows);
			}
			break;
		}
		case 'K': // EL
		{
			const int mode = (t->csi_nparams > 0) ? t->csi_params[0] : 0;
			term_cell_t *row = t->cells + ((size_t)t->cy * (size_t)t->cols);
			if(0 == mode) clear_range(t, row + t->cx, t->cols - t->cx);
			else if(1 == mode) clear_range(t, row, t->cx + 1);
			else if(2 == mode) clear_range(t, row, t->cols);
			break;
		}
		case 'X': // ECH
		{
			int n = csi_arg(t, 0, 1);
			if((t->cx + n) > t->cols) n = t->cols - t->cx;
			clear_range(t, t->cells + ((size_t)t->cy * (size_t)t->cols) + t->cx, n);
			break;
		}
		case 'L': // IL
		{
			if((t->cy >= t->scroll_top) && (t->cy <= t->scroll_bot))
			{
				scroll_down(t, t->cy, t->scroll_bot, csi_arg(t, 0, 1));
				t->cx = 0;
				t->wrap_pending = false;
			}
			break;
		}
		case 'M': // DL
		{
			if((t->cy >= t->scroll_top) && (t->cy <= t->scroll_bot))
			{
				scroll_up(t, t->cy, t->scroll_bot, csi_arg(t, 0, 1), false);
				t->cx = 0;
				t->wrap_pending = false;
			}
			break;
		}
		case 'P': // DCH
		{
			int n = csi_arg(t, 0, 1);
			if((t->cx + n) > t->cols) n = t->cols - t->cx;
			term_cell_t *row = t->cells + ((size_t)t->cy * (size_t)t->cols);
			const int rem = t->cols - t->cx - n;
			if(rem > 0)
			{
				memmove(row + t->cx, row + t->cx + n, sizeof(term_cell_t) * (size_t)rem);
			}
			clear_range(t, row + t->cols - n, n);
			break;
		}
		case '@': // ICH
		{
			int n = csi_arg(t, 0, 1);
			if((t->cx + n) > t->cols) n = t->cols - t->cx;
			term_cell_t *row = t->cells + ((size_t)t->cy * (size_t)t->cols);
			const int rem = t->cols - t->cx - n;
			if(rem > 0)
			{
				memmove(row + t->cx + n, row + t->cx, sizeof(term_cell_t) * (size_t)rem);
			}
			clear_range(t, row + t->cx, n);
			break;
		}
		case 'S': // SU
		{
			scroll_up(t, t->scroll_top, t->scroll_bot, csi_arg(t, 0, 1), true);
			break;
		}
		case 'T': // SD
		{
			scroll_down(t, t->scroll_top, t->scroll_bot, csi_arg(t, 0, 1));
			break;
		}
		case 'r': // DECSTBM
		{
			int top = csi_arg(t, 0, 1) - 1;
			int bot = csi_arg(t, 1, t->rows) - 1;
			if(top < 0) top = 0;
			if(bot >= t->rows) bot = t->rows - 1;
			if(top < bot)
			{
				t->scroll_top = top;
				t->scroll_bot = bot;
			}
			else
			{
				t->scroll_top = 0;
				t->scroll_bot = t->rows - 1;
			}
			t->cx = 0;
			t->cy = 0;
			t->wrap_pending = false;
			break;
		}
		case 'm':
		{
			handle_sgr(t);
			break;
		}
		case 's':
		{
			save_cursor(t);
			break;
		}
		case 'u':
		{
			restore_cursor(t);
			break;
		}
		case 'n': // DSR
		{
			const int mode = (t->csi_nparams > 0) ? t->csi_params[0] : 0;
			if(5 == mode)
			{
				emit_reply(t, "\x1b[0n");
			}
			else if(6 == mode)
			{
				char rep[32];
				snprintf(rep, sizeof(rep), "\x1b[%d;%dR", t->cy + 1, t->cx + 1);
				emit_reply(t, rep);
			}
			break;
		}
		case 'c': // DA1
		{
			if(0 == t->csi_inter)
			{
				emit_reply(t, "\x1b[?62;22c");
			}
			break;
		}
		default:
			break;
	}
}

static void handle_osc(term_state_t *t)
{
	t->osc_buf[t->osc_len] = 0;
	const char *semi = strchr(t->osc_buf, ';');
	if(!semi)
	{
		return;
	}
	const int code = atoi(t->osc_buf);
	const char *arg = semi + 1;
	if((0 == code) || (2 == code))
	{
		snprintf(t->title, sizeof(t->title), "%s", arg);
	}
	else if((10 == code) && (0 == strcmp(arg, "?")))
	{
		emit_reply(t, "\x1b]10;rgb:e2e2/e8e8/f0f0\x1b\\");
	}
	else if((11 == code) && (0 == strcmp(arg, "?")))
	{
		emit_reply(t, "\x1b]11;rgb:1313/1616/1e1e\x1b\\");
	}
}

bool term_init(term_state_t *t, int cols, int rows, term_reply_fn reply_fn, void *reply_ctx)
{
	memset(t, 0, sizeof(*t));
	if(cols < 10) cols = 80;
	if(rows < 4) rows = 24;
	t->cols = cols;
	t->rows = rows;
	t->fg = TERM_DEFAULT_FG;
	t->bg = TERM_DEFAULT_BG;
	t->cursor_visible = true;
	t->cursor_blink = true;
	t->cursor_shape = 0;
	t->scroll_top = 0;
	t->scroll_bot = rows - 1;
	t->reply_fn = reply_fn;
	t->reply_ctx = reply_ctx;

	t->cells = calloc((size_t)cols * (size_t)rows, sizeof(term_cell_t));
	t->sb_lines = calloc(TERM_SCROLLBACK_MAX, sizeof(term_cell_t *));
	t->sb_widths = calloc(TERM_SCROLLBACK_MAX, sizeof(int));
	if(!t->cells || !t->sb_lines || !t->sb_widths)
	{
		term_free(t);
		return false;
	}
	clear_range(t, t->cells, cols * rows);
	return true;
}

void term_free(term_state_t *t)
{
	if(!t)
	{
		return;
	}
	free(t->cells);
	free(t->alt_cells);
	free(t->sync_cells);
	if(t->sb_lines)
	{
		for(int i = 0; i < TERM_SCROLLBACK_MAX; ++i)
		{
			free(t->sb_lines[i]);
		}
		free(t->sb_lines);
	}
	free(t->sb_widths);
	memset(t, 0, sizeof(*t));
}

void term_resize(term_state_t *t, int cols, int rows)
{
	if((cols < 10) || (rows < 4) || ((cols == t->cols) && (rows == t->rows)))
	{
		return;
	}
	term_cell_t *nc = calloc((size_t)cols * (size_t)rows, sizeof(term_cell_t));
	if(!nc)
	{
		return;
	}
	const term_cell_t b = blank_cell(t);
	for(int i = 0; i < (cols * rows); ++i)
	{
		nc[i] = b;
	}
	const int copy_r = (t->rows < rows) ? t->rows : rows;
	const int copy_c = (t->cols < cols) ? t->cols : cols;
	for(int r = 0; r < copy_r; ++r)
	{
		memcpy(nc + ((size_t)r * (size_t)cols), t->cells + ((size_t)r * (size_t)t->cols), sizeof(term_cell_t) * (size_t)copy_c);
	}
	free(t->cells);
	t->cells = nc;
	t->cols = cols;
	t->rows = rows;
	t->scroll_top = 0;
	t->scroll_bot = rows - 1;
	t->sync_active = false;
	if(t->cx >= cols) t->cx = cols - 1;
	if(t->cy >= rows) t->cy = rows - 1;
	t->wrap_pending = false;
	t->sel_active = false;
}

static void feed_byte(term_state_t *t, u8 ch)
{
	// OSC / DCS consume everything until BEL or ST (ESC \)
	if(PSTATE_OSC == t->pstate)
	{
		if(t->osc_esc)
		{
			t->osc_esc = false;
			if('\\' == ch)
			{
				handle_osc(t);
				t->pstate = PSTATE_GROUND;
				return;
			}
			t->pstate = PSTATE_ESC;
		}
		else
		{
			if(0x07 == ch)
			{
				handle_osc(t);
				t->pstate = PSTATE_GROUND;
			}
			else if(0x1B == ch)
			{
				t->osc_esc = true;
			}
			else if(t->osc_len < ((int)sizeof(t->osc_buf) - 1))
			{
				t->osc_buf[t->osc_len++] = (char)ch;
			}
			return;
		}
	}
	if(PSTATE_DCS == t->pstate)
	{
		if(t->osc_esc)
		{
			t->osc_esc = false;
			if('\\' == ch)
			{
				t->pstate = PSTATE_GROUND;
				return;
			}
			t->pstate = PSTATE_ESC;
		}
		else
		{
			if(0x1B == ch) t->osc_esc = true;
			else if(0x07 == ch) t->pstate = PSTATE_GROUND;
			return;
		}
	}

	// C0 control characters execute in ground/ESC/CSI (except ESC/CAN/SUB)
	if(0x1B == ch)
	{
		t->utf8_rem = 0;
		t->pstate = PSTATE_ESC;
		return;
	}
	if((0x18 == ch) || (0x1A == ch))
	{
		t->utf8_rem = 0;
		t->pstate = PSTATE_GROUND;
		return;
	}

	if(PSTATE_ESC == t->pstate)
	{
		if('[' == ch)
		{
			t->pstate = PSTATE_CSI;
			t->csi_nparams = 0;
			t->csi_cur = 0;
			t->csi_has_cur = false;
			t->csi_cur_sub = false;
			t->csi_priv = 0;
			t->csi_inter = 0;
		}
		else if(']' == ch)
		{
			t->pstate = PSTATE_OSC;
			t->osc_len = 0;
			t->osc_esc = false;
		}
		else if(('P' == ch) || ('_' == ch) || ('^' == ch))
		{
			t->pstate = PSTATE_DCS;
			t->osc_esc = false;
		}
		else if(('(' == ch) || (')' == ch) || ('*' == ch) || ('+' == ch) || ('#' == ch))
		{
			t->pstate = PSTATE_ESC_INTER;
		}
		else
		{
			if('7' == ch) save_cursor(t);
			else if('8' == ch) restore_cursor(t);
			else if('M' == ch) reverse_index(t);
			else if('D' == ch) linefeed(t);
			else if('E' == ch) { t->cx = 0; linefeed(t); }
			else if('c' == ch)
			{
				t->fg = TERM_DEFAULT_FG;
				t->bg = TERM_DEFAULT_BG;
				t->attr = 0;
				t->cx = 0;
				t->cy = 0;
				t->cursor_visible = true;
				t->cursor_blink = true;
				t->cursor_shape = 0;
				t->sync_active = false;
				t->wrap_pending = false;
				t->scroll_top = 0;
				t->scroll_bot = t->rows - 1;
				clear_range(t, t->cells, t->cols * t->rows);
			}
			t->pstate = PSTATE_GROUND;
		}
		return;
	}

	if(PSTATE_ESC_INTER == t->pstate)
	{
		t->pstate = PSTATE_GROUND;
		return;
	}

	if(PSTATE_CSI == t->pstate)
	{
		if((ch >= '0') && (ch <= '9'))
		{
			t->csi_cur = (t->csi_cur * 10) + (ch - '0');
			t->csi_has_cur = true;
		}
		else if((';' == ch) || (':' == ch))
		{
			if(t->csi_nparams < 16)
			{
				t->csi_params[t->csi_nparams] = t->csi_has_cur ? t->csi_cur : 0;
				t->csi_sub[t->csi_nparams] = t->csi_cur_sub;
				++t->csi_nparams;
			}
			t->csi_cur = 0;
			t->csi_has_cur = false;
			t->csi_cur_sub = (':' == ch);
		}
		else if(('?' == ch) || ('>' == ch) || ('<' == ch) || ('=' == ch))
		{
			t->csi_priv = (char)ch;
		}
		else if((ch >= 0x20) && (ch <= 0x2F))
		{
			t->csi_inter = (char)ch;
		}
		else if((ch >= 0x40) && (ch <= 0x7E))
		{
			if(t->csi_has_cur || (t->csi_nparams > 0))
			{
				if(t->csi_nparams < 16)
				{
					t->csi_params[t->csi_nparams] = t->csi_has_cur ? t->csi_cur : 0;
					t->csi_sub[t->csi_nparams] = t->csi_cur_sub;
					++t->csi_nparams;
				}
			}
			handle_csi(t, (char)ch);
			t->pstate = PSTATE_GROUND;
		}
		else if(ch < 0x20)
		{
			// Embedded C0 control inside CSI
			if('\r' == ch) { t->cx = 0; t->wrap_pending = false; }
			else if('\n' == ch) linefeed(t);
			else if('\b' == ch) { if(t->cx > 0) --t->cx; t->wrap_pending = false; }
		}
		return;
	}

	// Ground state
	if(ch < 0x20)
	{
		t->utf8_rem = 0;
		switch(ch)
		{
			case '\r':
				t->cx = 0;
				t->wrap_pending = false;
				break;
			case '\n':
			case '\v':
			case '\f':
				linefeed(t);
				break;
			case '\b':
				if(t->cx > 0) --t->cx;
				t->wrap_pending = false;
				break;
			case '\t':
			{
				const int next = (t->cx + 8) & ~7;
				t->cx = (next < t->cols) ? next : (t->cols - 1);
				t->wrap_pending = false;
				break;
			}
			default:
				break;
		}
		return;
	}

	if(0x7F == ch)
	{
		return;
	}

	// UTF-8 decoding
	if(0 == (ch & 0x80))
	{
		t->utf8_rem = 0;
		put_codepoint(t, (u32)ch);
	}
	else if((ch & 0xC0) == 0x80)
	{
		if(t->utf8_rem > 0)
		{
			t->utf8_cp = (t->utf8_cp << 6) | (u32)(ch & 0x3F);
			if(0 == --t->utf8_rem)
			{
				put_codepoint(t, t->utf8_cp);
			}
		}
	}
	else if((ch & 0xE0) == 0xC0)
	{
		t->utf8_cp = (u32)(ch & 0x1F);
		t->utf8_rem = 1;
	}
	else if((ch & 0xF0) == 0xE0)
	{
		t->utf8_cp = (u32)(ch & 0x0F);
		t->utf8_rem = 2;
	}
	else if((ch & 0xF8) == 0xF0)
	{
		t->utf8_cp = (u32)(ch & 0x07);
		t->utf8_rem = 3;
	}
}

void term_feed(term_state_t *t, const u8 *data, size_t len)
{
	for(size_t i = 0; i < len; ++i)
	{
		feed_byte(t, data[i]);
	}
}

void term_scroll_view(term_state_t *t, int delta_lines)
{
	if(t->alt_active)
	{
		t->scroll_offset = 0;
		return;
	}
	t->scroll_offset += delta_lines;
	if(t->scroll_offset < 0) t->scroll_offset = 0;
	if(t->scroll_offset > t->sb_count) t->scroll_offset = t->sb_count;
}

const term_cell_t *term_get_virt_row(const term_state_t *t, int virt_row, int *out_width)
{
	if(virt_row >= 0)
	{
		if(virt_row >= t->rows)
		{
			*out_width = 0;
			return NULL;
		}
		*out_width = t->cols;
		return t->cells + ((size_t)virt_row * (size_t)t->cols);
	}
	if(t->alt_active)
	{
		*out_width = 0;
		return NULL;
	}
	// From scrollback: virt_row == -1 is the most recent scrollback line
	const int from_end = -virt_row;
	if(from_end > t->sb_count)
	{
		*out_width = 0;
		return NULL;
	}
	const int idx = (t->sb_head + t->sb_count - from_end) % TERM_SCROLLBACK_MAX;
	*out_width = t->sb_widths[idx];
	return t->sb_lines[idx];
}

const term_cell_t *term_get_visible_row(const term_state_t *t, int vis_row, int *out_width)
{
	if((vis_row < 0) || (vis_row >= t->rows))
	{
		*out_width = 0;
		return NULL;
	}
	const int offset = t->alt_active ? 0 : t->scroll_offset;
	if((0 == offset) && t->sync_active && t->sync_cells && (t->sync_cols == t->cols) && (t->sync_rows == t->rows))
	{
		*out_width = t->sync_cols;
		return t->sync_cells + ((size_t)vis_row * (size_t)t->sync_cols);
	}
	return term_get_virt_row(t, vis_row - offset, out_width);
}

void term_get_display_cursor(const term_state_t *t, int *out_cx, int *out_cy, bool *out_visible)
{
	if(t->sync_active && t->sync_cells && (t->sync_cols == t->cols) && (t->sync_rows == t->rows))
	{
		*out_cx = t->sync_cx;
		*out_cy = t->sync_cy;
		*out_visible = t->sync_cursor_visible;
		return;
	}
	*out_cx = t->cx;
	*out_cy = t->cy;
	*out_visible = t->cursor_visible;
}

static int encode_utf8(u32 cp, char out[4])
{
	if(cp < 0x80)
	{
		out[0] = (char)cp;
		return 1;
	}
	if(cp < 0x800)
	{
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if(cp < 0x10000)
	{
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

char *term_copy_selection(const term_state_t *t)
{
	if(!t->sel_active)
	{
		return NULL;
	}
	int r0 = t->sel_r0, c0 = t->sel_c0, r1 = t->sel_r1, c1 = t->sel_c1;
	if((r0 > r1) || ((r0 == r1) && (c0 > c1)))
	{
		const int tr = r0, tc = c0;
		r0 = r1; c0 = c1;
		r1 = tr; c1 = tc;
	}
	size_t cap = 4096;
	size_t len = 0;
	char *out = malloc(cap);
	if(!out)
	{
		return NULL;
	}

	for(int r = r0; r <= r1; ++r)
	{
		int w = 0;
		const term_cell_t *row = term_get_virt_row(t, r, &w);
		if(!row)
		{
			continue;
		}
		const int start_c = (r == r0) ? c0 : 0;
		int end_c = (r == r1) ? c1 : (w - 1);
		if(end_c >= w) end_c = w - 1;
		while((end_c >= start_c) && (' ' == row[end_c].cp) && (0 == (row[end_c].attr & TERM_ATTR_WIDE_CONT)))
		{
			--end_c;
		}
		for(int c = start_c; c <= end_c; ++c)
		{
			if(row[c].attr & TERM_ATTR_WIDE_CONT)
			{
				continue;
			}
			char u8b[4];
			const int n = encode_utf8(row[c].cp ? row[c].cp : ' ', u8b);
			if((len + (size_t)n + 2) > cap)
			{
				cap *= 2;
				char *nb = realloc(out, cap);
				if(!nb)
				{
					free(out);
					return NULL;
				}
				out = nb;
			}
			memcpy(out + len, u8b, (size_t)n);
			len += (size_t)n;
		}
		if(r < r1)
		{
			out[len++] = '\n';
		}
	}
	out[len] = 0;
	return out;
}
