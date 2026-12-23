#include "term_render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TERM_PAD_X 10.0f
#define TERM_PAD_Y 8.0f

static int build_codepoints(int *out, int cap)
{
	static const int ranges[][2] = {
		{ 0x0020, 0x00FF }, // ASCII + Latin-1
		{ 0x2010, 0x203F }, // Punctuation, dashes, quotes, bullets, ellipsis
		{ 0x2190, 0x21FF }, // Arrows
		{ 0x2500, 0x25FF }, // Box Drawing, Block Elements, Geometric Shapes
		{ 0x2600, 0x26FF }, // Misc Symbols
		{ 0x2700, 0x27BF }, // Dingbats (checkmarks, crosses, etc.)
	};
	int n = 0;
	for(size_t r = 0; r < (sizeof(ranges) / sizeof(ranges[0])); ++r)
	{
		for(int cp = ranges[r][0]; (cp <= ranges[r][1]) && (n < cap); ++cp)
		{
			out[n++] = cp;
		}
	}
	return n;
}

static Color rgba_to_color(u32 rgba)
{
	return (Color){
		(unsigned char)((rgba >> 24) & 0xFF),
		(unsigned char)((rgba >> 16) & 0xFF),
		(unsigned char)((rgba >> 8) & 0xFF),
		(unsigned char)(rgba & 0xFF)
	};
}

static Color dim_color(Color c)
{
	return (Color){ (unsigned char)(c.r * 2 / 3), (unsigned char)(c.g * 2 / 3), (unsigned char)(c.b * 2 / 3), c.a };
}

void term_renderer_init(term_renderer_t *tr, const char *assets_dir, float font_size)
{
	memset(tr, 0, sizeof(*tr));
	tr->font_size = font_size;
	tr->px_scale = IsWindowState(FLAG_WINDOW_HIGHDPI) ? GetWindowScaleDPI().x : 1.0f;
	if(tr->px_scale < 1.0f)
	{
		tr->px_scale = 1.0f;
	}
	tr->last_cx = -1;
	tr->last_cy = -1;
	// The glyphs are baked at the size they have on the display, and drawn at the size of the layout.
	const int bake_size = (int)((font_size * tr->px_scale) + 0.5f);

	int codepoints[1024];
	const int ncp = build_codepoints(codepoints, 1024);

	char reg_path[1024], bold_path[1024];
	snprintf(reg_path, sizeof(reg_path), "%s/DejaVuSansMono.ttf", assets_dir);
	snprintf(bold_path, sizeof(bold_path), "%s/DejaVuSansMono-Bold.ttf", assets_dir);

	if(plat_file_exists(reg_path))
	{
		tr->font_reg = LoadFontEx(reg_path, bake_size, codepoints, ncp);
		SetTextureFilter(tr->font_reg.texture, TEXTURE_FILTER_BILINEAR);
		if(plat_file_exists(bold_path))
		{
			tr->font_bold = LoadFontEx(bold_path, bake_size, codepoints, ncp);
			SetTextureFilter(tr->font_bold.texture, TEXTURE_FILTER_BILINEAR);
		}
		else
		{
			tr->font_bold = tr->font_reg;
		}
		tr->custom_fonts = true;
	}
	else
	{
		tr->font_reg = GetFontDefault();
		tr->font_bold = tr->font_reg;
		tr->custom_fonts = false;
	}

	const Vector2 m = MeasureTextEx(tr->font_reg, "M", tr->font_size, 0.0f);
	// A cell is a whole number of physical pixels, so that the cells of a row meet without seams.
	tr->cell_w = (m.x >= 4.0f) ? ((float)((int)((m.x * tr->px_scale) + 0.5f)) / tr->px_scale) : (font_size * 0.6f);
	tr->cell_h = (float)((int)((font_size * 1.25f * tr->px_scale) + 0.5f)) / tr->px_scale;
}

void term_renderer_free(term_renderer_t *tr)
{
	if(tr->custom_fonts)
	{
		if(tr->font_bold.texture.id != tr->font_reg.texture.id)
		{
			UnloadFont(tr->font_bold);
		}
		UnloadFont(tr->font_reg);
	}
	memset(tr, 0, sizeof(*tr));
}

void term_renderer_grid_size(const term_renderer_t *tr, Rectangle rect, int *out_cols, int *out_rows)
{
	const float avail_w = rect.width - (TERM_PAD_X * 2.0f) - 14.0f; // leave 14px for scrollbar
	const float avail_h = rect.height - (TERM_PAD_Y * 2.0f);
	int cols = (int)(avail_w / tr->cell_w);
	int rows = (int)(avail_h / tr->cell_h);
	if(cols < 20) cols = 20;
	if(rows < 6) rows = 6;
	*out_cols = cols;
	*out_rows = rows;
}

static void send_bytes(term_write_fn write_fn, void *write_ctx, const u8 *buf, int len)
{
	if(write_fn && buf && (len > 0))
	{
		write_fn(buf, len, write_ctx);
	}
}

static void send_str(term_write_fn write_fn, void *write_ctx, const char *s)
{
	if(write_fn && s && *s)
	{
		write_fn((const u8 *)s, (int)strlen(s), write_ctx);
	}
}

static int encode_cp_utf8(int cp, u8 out[4])
{
	if(cp < 0x80)
	{
		out[0] = (u8)cp;
		return 1;
	}
	if(cp < 0x800)
	{
		out[0] = (u8)(0xC0 | (cp >> 6));
		out[1] = (u8)(0x80 | (cp & 0x3F));
		return 2;
	}
	if(cp < 0x10000)
	{
		out[0] = (u8)(0xE0 | (cp >> 12));
		out[1] = (u8)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (u8)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (u8)(0xF0 | (cp >> 18));
	out[1] = (u8)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (u8)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (u8)(0x80 | (cp & 0x3F));
	return 4;
}

static bool key_trig(term_renderer_t *tr, int key, u64 now)
{
	if(IsKeyPressed(key))
	{
		tr->repeat_key = key;
		tr->repeat_next = now + 350;
		return true;
	}
	if((tr->repeat_key == key) && IsKeyDown(key) && (now >= tr->repeat_next))
	{
		tr->repeat_next = now + 30;
		return true;
	}
	return false;
}

static void send_special_key(term_write_fn write_fn, void *write_ctx, const term_state_t *t, int key, bool shift, bool ctrl, bool alt)
{
	const int mod = 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
	char seq[32];

	switch(key)
	{
		case KEY_ENTER:
		case KEY_KP_ENTER:
			if(shift) send_str(write_fn, write_ctx, "\x1b[13;2u");
			else send_str(write_fn, write_ctx, "\r");
			return;
		case KEY_BACKSPACE:
			send_str(write_fn, write_ctx, alt ? "\x1b\x7f" : "\x7f");
			return;
		case KEY_TAB:
			send_str(write_fn, write_ctx, shift ? "\x1b[Z" : "\t");
			return;
		case KEY_ESCAPE:
			send_str(write_fn, write_ctx, "\x1b");
			return;
		case KEY_UP:
		case KEY_DOWN:
		case KEY_RIGHT:
		case KEY_LEFT:
		{
			const char code = (KEY_UP == key) ? 'A' : ((KEY_DOWN == key) ? 'B' : ((KEY_RIGHT == key) ? 'C' : 'D'));
			if(mod > 1)
			{
				snprintf(seq, sizeof(seq), "\x1b[1;%d%c", mod, code);
			}
			else
			{
				snprintf(seq, sizeof(seq), t->app_cursor_keys ? "\x1bO%c" : "\x1b[%c", code);
			}
			send_str(write_fn, write_ctx, seq);
			return;
		}
		case KEY_HOME:
			if(mod > 1) snprintf(seq, sizeof(seq), "\x1b[1;%dH", mod);
			else snprintf(seq, sizeof(seq), t->app_cursor_keys ? "\x1bOH" : "\x1b[H");
			send_str(write_fn, write_ctx, seq);
			return;
		case KEY_END:
			if(mod > 1) snprintf(seq, sizeof(seq), "\x1b[1;%dF", mod);
			else snprintf(seq, sizeof(seq), t->app_cursor_keys ? "\x1bOF" : "\x1b[F");
			send_str(write_fn, write_ctx, seq);
			return;
		case KEY_DELETE:
			if(mod > 1) snprintf(seq, sizeof(seq), "\x1b[3;%d~", mod);
			else snprintf(seq, sizeof(seq), "\x1b[3~");
			send_str(write_fn, write_ctx, seq);
			return;
		case KEY_INSERT:
			send_str(write_fn, write_ctx, "\x1b[2~");
			return;
		case KEY_PAGE_UP:
			send_str(write_fn, write_ctx, "\x1b[5~");
			return;
		case KEY_PAGE_DOWN:
			send_str(write_fn, write_ctx, "\x1b[6~");
			return;
		default:
			break;
	}
}

void term_renderer_input(term_renderer_t *tr, term_state_t *t, term_write_fn write_fn, void *write_ctx, Rectangle rect, bool focused)
{
	const Vector2 mp = GetMousePosition();
	const bool hover = CheckCollisionPointRec(mp, rect);
	const bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
	const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
	const bool alt = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
	const u64 now = plat_get_ms();

	// Draggable scrollbar strip on the right 14px (primary screen with scrollback)
	const Rectangle sb_strip = { rect.x + rect.width - 14.0f, rect.y + 4.0f, 14.0f, rect.height - 8.0f };
	if(!t->alt_active && (t->sb_count > 0))
	{
		if(CheckCollisionPointRec(mp, sb_strip) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			tr->sb_dragging = true;
		}
		if(tr->sb_dragging)
		{
			if(IsMouseButtonDown(MOUSE_BUTTON_LEFT))
			{
				float frac = (mp.y - sb_strip.y) / sb_strip.height;
				if(frac < 0.0f) frac = 0.0f;
				if(frac > 1.0f) frac = 1.0f;
				t->scroll_offset = (int)(((1.0f - frac) * (float)t->sb_count) + 0.5f);
				if(t->scroll_offset < 0) t->scroll_offset = 0;
				if(t->scroll_offset > t->sb_count) t->scroll_offset = t->sb_count;
			}
			else
			{
				tr->sb_dragging = false;
			}
		}
	}
	else
	{
		tr->sb_dragging = false;
	}

	// Click on "SCROLLBACK" bottom-right jump-to-live pill
	if(!t->alt_active && (t->scroll_offset > 0))
	{
		const Rectangle pill = { rect.x + rect.width - 210.0f, rect.y + rect.height - 34.0f, 190.0f, 24.0f };
		if(CheckCollisionPointRec(mp, pill) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			t->scroll_offset = 0;
			return;
		}
	}

	if(hover && !tr->sb_dragging)
	{
		const float wheel = GetMouseWheelMove();
		if(0.0f != wheel)
		{
			const bool up = (wheel > 0.0f);
			if(!t->alt_active && (!t->mouse_tracking || shift))
			{
				term_scroll_view(t, up ? 4 : -4);
			}
			else if(t->mouse_tracking && write_fn)
			{
				int mc = (int)((mp.x - rect.x - TERM_PAD_X) / tr->cell_w) + 1;
				int mr = (int)((mp.y - rect.y - TERM_PAD_Y) / tr->cell_h) + 1;
				if(mc < 1) mc = 1;
				if(mr < 1) mr = 1;
				if(t->mouse_sgr)
				{
					char seq[32];
					snprintf(seq, sizeof(seq), "\x1b[<%d;%d;%dM", up ? 64 : 65, mc, mr);
					send_str(write_fn, write_ctx, seq);
				}
				else
				{
					u8 seq[6] = { 0x1B, '[', 'M', (u8)(32 + (up ? 64 : 65)), (u8)(32 + (mc < 223 ? mc : 223)), (u8)(32 + (mr < 223 ? mr : 223)) };
					send_bytes(write_fn, write_ctx, seq, 6);
				}
			}
			else if(t->alt_active && write_fn)
			{
				send_str(write_fn, write_ctx, up ? "\x1b[5~" : "\x1b[6~");
			}
		}
	}

	// A program that asked for the mouse is told of the left button and of where it is dragged: the selection is
	// its own then, of text it can scroll, which the terminal cannot for it. A drag held past the top or the bottom
	// turns its wheel, as a selection does that is to go further than what is in sight.
	const bool fwd_can = t->mouse_tracking && t->mouse_sgr && (NULL != write_fn);
	bool fwd = false;
	if(tr->fwd_down && (!fwd_can || !IsMouseButtonDown(MOUSE_BUTTON_LEFT)))
	{
		if(fwd_can)
		{
			char seq[32];
			snprintf(seq, sizeof(seq), "\x1b[<0;%d;%dm", tr->fwd_col, tr->fwd_row);
			send_str(write_fn, write_ctx, seq);
		}
		tr->fwd_down = false;
		fwd = true; // the release is not the end of a selection of the terminal's own
	}
	if(fwd_can && !tr->sb_dragging && !tr->dragging && (tr->fwd_down || (hover && !shift)))
	{
		const int mods = (alt ? 8 : 0) | (ctrl ? 16 : 0);
		int col = (int)((mp.x - rect.x - TERM_PAD_X) / tr->cell_w) + 1;
		int row = (int)((mp.y - rect.y - TERM_PAD_Y) / tr->cell_h) + 1;
		char seq[32];
		col = (col < 1) ? 1 : ((col > t->cols) ? t->cols : col);
		row = (row < 1) ? 1 : ((row > t->rows) ? t->rows : row);
		fwd = true;

		if(!tr->fwd_down && hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			tr->fwd_down = true;
			tr->fwd_col = col;
			tr->fwd_row = row;
			tr->drag_scroll_next = now + 250;
			t->sel_active = false;
			snprintf(seq, sizeof(seq), "\x1b[<%d;%d;%dM", mods, col, row);
			send_str(write_fn, write_ctx, seq);
		}
		else if(tr->fwd_down)
		{
			const float top_edge = rect.y + TERM_PAD_Y + (tr->cell_h * 0.6f);
			const float bot_edge = rect.y + rect.height - TERM_PAD_Y - (tr->cell_h * 0.6f);
			const bool past_top = mp.y < top_edge;
			const bool past_bot = mp.y > bot_edge;
			bool moved = (col != tr->fwd_col) || (row != tr->fwd_row);
			if((past_top || past_bot) && (now >= tr->drag_scroll_next))
			{
				const float dist = past_top ? (top_edge - mp.y) : (mp.y - bot_edge);
				snprintf(seq, sizeof(seq), "\x1b[<%d;%d;%dM", (past_top ? 64 : 65) | mods, col, row);
				send_str(write_fn, write_ctx, seq);
				tr->drag_scroll_next = now + ((dist > 80.0f) ? 40 : 90);
				moved = true; // what is under the mouse is other text now
			}
			if(moved)
			{
				tr->fwd_col = col;
				tr->fwd_row = row;
				snprintf(seq, sizeof(seq), "\x1b[<%d;%d;%dM", 32 | mods, col, row);
				send_str(write_fn, write_ctx, seq);
			}
		}
		else if(t->mouse_motion && hover && ((col != tr->fwd_col) || (row != tr->fwd_row)))
		{
			tr->fwd_col = col;
			tr->fwd_row = row;
			snprintf(seq, sizeof(seq), "\x1b[<%d;%d;%dM", 35 | mods, col, row);
			send_str(write_fn, write_ctx, seq);
		}
	}

	// Mouse click/drag selection with edge auto-scroll into scrollback (auto-copies on release!)
	if(!tr->sb_dragging && !fwd)
	{
		const int mc = (int)((mp.x - rect.x - TERM_PAD_X) / tr->cell_w);
		const int mr = (int)((mp.y - rect.y - TERM_PAD_Y) / tr->cell_h);
		const int cc = (mc < 0) ? 0 : ((mc >= t->cols) ? (t->cols - 1) : mc);
		const int cr = (mr < 0) ? 0 : ((mr >= t->rows) ? (t->rows - 1) : mr);
		const int offset = t->alt_active ? 0 : t->scroll_offset;

		if(hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			tr->dragging = true;
			tr->drag_scroll_next = now;
			t->sel_active = false;
			t->sel_r0 = t->sel_r1 = cr - offset;
			t->sel_c0 = t->sel_c1 = cc;
		}
		else if(tr->dragging && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
		{
			if(!t->alt_active)
			{
				const float top_edge = rect.y + TERM_PAD_Y + (tr->cell_h * 0.6f);
				const float bot_edge = rect.y + rect.height - TERM_PAD_Y - (tr->cell_h * 0.6f);
				if((mp.y < top_edge) && (now >= tr->drag_scroll_next))
				{
					const float dist = top_edge - mp.y;
					const int step = (dist > 64.0f) ? 3 : ((dist > 24.0f) ? 2 : 1);
					term_scroll_view(t, step);
					tr->drag_scroll_next = now + ((dist > 80.0f) ? 25 : 45);
				}
				else if((mp.y > bot_edge) && (now >= tr->drag_scroll_next))
				{
					const float dist = mp.y - bot_edge;
					const int step = (dist > 64.0f) ? 3 : ((dist > 24.0f) ? 2 : 1);
					term_scroll_view(t, -step);
					tr->drag_scroll_next = now + ((dist > 80.0f) ? 25 : 45);
				}
			}
			const int cur_off = t->alt_active ? 0 : t->scroll_offset;
			const int cr_eff = (mp.y < (rect.y + TERM_PAD_Y)) ? 0 : ((mp.y > (rect.y + rect.height - TERM_PAD_Y)) ? (t->rows - 1) : cr);
			const int cc_eff = (mp.y < rect.y) ? 0 : ((mp.y > (rect.y + rect.height)) ? (t->cols - 1) : cc);
			t->sel_r1 = cr_eff - cur_off;
			t->sel_c1 = cc_eff;
			if((t->sel_r0 != t->sel_r1) || (t->sel_c0 != t->sel_c1))
			{
				t->sel_active = true;
			}
		}
		else if(tr->dragging && IsMouseButtonReleased(MOUSE_BUTTON_LEFT))
		{
			tr->dragging = false;
			if(t->sel_active)
			{
				char *sel = term_copy_selection(t);
				if(sel && *sel)
				{
					SetClipboardText(sel);
					tr->copied_until = now + 1500;
				}
				free(sel);
			}
		}
	}

	if(!focused)
	{
		return;
	}

	// Copy: Ctrl+Shift+C
	if(ctrl && shift && IsKeyPressed(KEY_C))
	{
		char *sel = term_copy_selection(t);
		if(sel && *sel)
		{
			SetClipboardText(sel);
			tr->copied_until = now + 1500;
		}
		free(sel);
		return;
	}

	// Paste: Ctrl+Shift+V
	if(ctrl && shift && IsKeyPressed(KEY_V))
	{
		const char *clip = GetClipboardText();
		if(clip && *clip && write_fn)
		{
			t->scroll_offset = 0;
			tr->cursor_active_ms = now;
			if(t->bracketed_paste) send_str(write_fn, write_ctx, "\x1b[200~");
			send_str(write_fn, write_ctx, clip);
			if(t->bracketed_paste) send_str(write_fn, write_ctx, "\x1b[201~");
		}
		return;
	}

	// PageUp / PageDown (and Shift+End) for local scrollback on primary screen
	if(!t->alt_active && !ctrl && !alt)
	{
		const int page_lines = ((t->rows * 3) / 4 > 4) ? ((t->rows * 3) / 4) : 4;
		if(key_trig(tr, KEY_PAGE_UP, now))
		{
			term_scroll_view(t, page_lines);
			return;
		}
		if(key_trig(tr, KEY_PAGE_DOWN, now))
		{
			term_scroll_view(t, -page_lines);
			return;
		}
		if(shift && IsKeyPressed(KEY_END))
		{
			t->scroll_offset = 0;
			return;
		}
	}

	if(!write_fn)
	{
		while(GetCharPressed())
		{
		}
		return;
	}

	// Ctrl+A..Z -> 0x01..0x1A
	if(ctrl && !alt)
	{
		for(int k = KEY_A; k <= KEY_Z; ++k)
		{
			if(IsKeyPressed(k))
			{
				const u8 b = (u8)((k - KEY_A) + 1);
				t->scroll_offset = 0;
				tr->cursor_active_ms = now;
				send_bytes(write_fn, write_ctx, &b, 1);
				while(GetCharPressed())
				{
				}
				return;
			}
		}
		if(IsKeyPressed(KEY_LEFT_BRACKET))
		{
			const u8 b = 0x1B;
			send_bytes(write_fn, write_ctx, &b, 1);
			return;
		}
		if(IsKeyPressed(KEY_BACKSLASH))
		{
			const u8 b = 0x1C;
			send_bytes(write_fn, write_ctx, &b, 1);
			return;
		}
	}

	// Special keys with repeat
	static const int specials[] = {
		KEY_ENTER, KEY_KP_ENTER, KEY_BACKSPACE, KEY_TAB, KEY_ESCAPE,
		KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
		KEY_HOME, KEY_END, KEY_DELETE, KEY_INSERT, KEY_PAGE_UP, KEY_PAGE_DOWN
	};
	for(size_t i = 0; i < (sizeof(specials) / sizeof(specials[0])); ++i)
	{
		if(key_trig(tr, specials[i], now))
		{
			t->scroll_offset = 0;
			t->sel_active = false;
			tr->cursor_active_ms = now;
			send_special_key(write_fn, write_ctx, t, specials[i], shift, ctrl, alt);
		}
	}

	// Printable Unicode characters
	for(int ch = GetCharPressed(); ch; ch = GetCharPressed())
	{
		if(ctrl)
		{
			continue;
		}
		u8 u8b[5];
		int n = 0;
		if(alt)
		{
			u8b[n++] = 0x1B;
		}
		n += encode_cp_utf8(ch, u8b + n);
		t->scroll_offset = 0;
		t->sel_active = false;
		tr->cursor_active_ms = now;
		send_bytes(write_fn, write_ctx, u8b, n);
	}
}

static bool cell_selected(const term_state_t *t, int vis_r, int c)
{
	if(!t->sel_active)
	{
		return false;
	}
	const int r = vis_r - (t->alt_active ? 0 : t->scroll_offset);
	int r0 = t->sel_r0, c0 = t->sel_c0, r1 = t->sel_r1, c1 = t->sel_c1;
	if((r0 > r1) || ((r0 == r1) && (c0 > c1)))
	{
		const int tr = r0, tc = c0;
		r0 = r1; c0 = c1;
		r1 = tr; c1 = tc;
	}
	if((r < r0) || (r > r1)) return false;
	if((r == r0) && (c < c0)) return false;
	if((r == r1) && (c > c1)) return false;
	return true;
}

static void draw_braille(u32 cp, float x, float y, float cw, float ch, Color col)
{
	// Unicode Braille Patterns U+2800..U+28FF: 8-bit mask for 2x4 dots
	// Bit 0..2: left col rows 0..2; bit 3..5: right col rows 0..2; bit 6: left row 3; bit 7: right row 3
	static const int dot_col[8] = { 0, 0, 0, 1, 1, 1, 0, 1 };
	static const int dot_row[8] = { 0, 1, 2, 0, 1, 2, 3, 3 };
	const u32 mask = cp - 0x2800u;
	const float r = (cw * 0.14f > 1.2f) ? (cw * 0.14f) : 1.2f;
	for(int b = 0; b < 8; ++b)
	{
		if(0 == (mask & (1u << b)))
		{
			continue;
		}
		const float dx = x + (dot_col[b] ? (cw * 0.68f) : (cw * 0.32f));
		const float dy = y + (ch * (0.18f + ((float)dot_row[b] * 0.21f)));
		DrawCircleV((Vector2){ dx, dy }, r, col);
	}
}

void term_renderer_draw(term_renderer_t *tr, const term_state_t *t, Rectangle rect, bool focused, bool alive, int exit_code)
{
	const Color def_bg = rgba_to_color(TERM_DEFAULT_BG);
	DrawRectangleRec(rect, def_bg);

	BeginScissorMode((int)rect.x, (int)rect.y, (int)rect.width, (int)rect.height);

	const float ox = (float)((int)(((rect.x + TERM_PAD_X) * tr->px_scale) + 0.5f)) / tr->px_scale;
	const float oy = (float)((int)(((rect.y + TERM_PAD_Y) * tr->px_scale) + 0.5f)) / tr->px_scale;

	for(int r = 0; r < t->rows; ++r)
	{
		int w = 0;
		const term_cell_t *row = term_get_visible_row(t, r, &w);
		if(!row)
		{
			continue;
		}
		const float py = oy + ((float)r * tr->cell_h);
		const int cols = (w < t->cols) ? w : t->cols;

		for(int c = 0; c < cols; ++c)
		{
			const term_cell_t *cell = row + c;
			if(cell->attr & TERM_ATTR_WIDE_CONT)
			{
				continue;
			}
			const float px = ox + ((float)c * tr->cell_w);

			u32 fg_u = cell->fg;
			u32 bg_u = cell->bg;
			if(cell->attr & TERM_ATTR_INVERSE)
			{
				const u32 tmp = fg_u;
				fg_u = bg_u;
				bg_u = tmp;
			}

			const bool sel = cell_selected(t, r, c);
			Color fg = rgba_to_color(fg_u);
			Color bg = rgba_to_color(bg_u);
			if(cell->attr & TERM_ATTR_DIM)
			{
				fg = dim_color(fg);
			}
			if(sel)
			{
				bg = (Color){ 68, 108, 179, 255 };
				fg = WHITE;
			}

			if(sel || (bg_u != TERM_DEFAULT_BG))
			{
				DrawRectangleRec((Rectangle){ px, py, tr->cell_w, tr->cell_h }, bg);
			}

			const u32 cp = cell->cp;
			if((cp > ' ') && (cp != 0xA0))
			{
				if((cp >= 0x2800u) && (cp <= 0x28FFu))
				{
					draw_braille(cp, px, py, tr->cell_w, tr->cell_h, fg);
				}
				else
				{
					const Font f = (cell->attr & TERM_ATTR_BOLD) ? tr->font_bold : tr->font_reg;
					DrawTextCodepoint(f, (int)cp, (Vector2){ px, py + ((tr->cell_h - tr->font_size) * 0.5f) }, tr->font_size, fg);
				}
			}

			if(cell->attr & TERM_ATTR_UNDERLINE)
			{
				DrawLine((int)px, (int)(py + tr->cell_h - 2.0f), (int)(px + tr->cell_w), (int)(py + tr->cell_h - 2.0f), fg);
			}
			if(cell->attr & TERM_ATTR_STRIKE)
			{
				DrawLine((int)px, (int)(py + (tr->cell_h * 0.5f)), (int)(px + tr->cell_w), (int)(py + (tr->cell_h * 0.5f)), fg);
			}
		}
	}

	// Cursor (only when live at bottom and visible)
	int cur_cx = 0, cur_cy = 0;
	bool cur_vis = false;
	term_get_display_cursor(t, &cur_cx, &cur_cy, &cur_vis);
	const u64 now = plat_get_ms();
	if((cur_cx != tr->last_cx) || (cur_cy != tr->last_cy))
	{
		tr->last_cx = cur_cx;
		tr->last_cy = cur_cy;
		tr->cursor_active_ms = now;
	}
	if(alive && cur_vis && (0 == t->scroll_offset) && (cur_cx >= 0) && (cur_cx < t->cols) && (cur_cy >= 0) && (cur_cy < t->rows))
	{
		const float cx = ox + ((float)cur_cx * tr->cell_w);
		const float cy = oy + ((float)cur_cy * tr->cell_h);
		const u64 idle_ms = (now >= tr->cursor_active_ms) ? (now - tr->cursor_active_ms) : 0;
		const bool blink_on = (!t->cursor_blink) || (idle_ms < 530) || (0 == (((idle_ms - 530) / 530) & 1));
		if(focused && blink_on)
		{
			if((1 == t->cursor_shape) || (2 == t->cursor_shape))
			{
				DrawRectangle((int)cx, (int)cy, (int)(tr->cell_w + 0.5f), (int)(tr->cell_h + 0.5f), (Color){ 137, 180, 250, 140 });
			}
			else if((3 == t->cursor_shape) || (4 == t->cursor_shape))
			{
				DrawRectangle((int)cx, (int)(cy + tr->cell_h - 2.0f), (int)(tr->cell_w + 0.5f), 2, (Color){ 137, 180, 250, 255 });
			}
			else
			{
				DrawRectangle((int)cx, (int)cy, 2, (int)tr->cell_h, (Color){ 137, 180, 250, 255 });
			}
		}
		else if(!focused)
		{
			DrawRectangleLines((int)cx, (int)cy, (int)tr->cell_w, (int)tr->cell_h, (Color){ 100, 116, 139, 180 });
		}
	}

	// Scrollbar track + draggable thumb on primary screen
	if(!t->alt_active && (t->sb_count > 0))
	{
		const float sb_x = rect.x + rect.width - 11.0f;
		const float sb_h = rect.height - 12.0f;
		DrawLine((int)(sb_x - 3.0f), (int)rect.y, (int)(sb_x - 3.0f), (int)(rect.y + rect.height), (Color){ 40, 48, 66, 255 });
		const float total = (float)(t->sb_count + t->rows);
		float thumb_h = sb_h * ((float)t->rows / total);
		if(thumb_h < 24.0f) thumb_h = 24.0f;
		const float frac = 1.0f - ((float)t->scroll_offset / (float)t->sb_count);
		const float thumb_y = rect.y + 6.0f + ((sb_h - thumb_h) * frac);
		DrawRectangle((int)sb_x, (int)thumb_y, 7, (int)thumb_h, tr->sb_dragging ? (Color){ 125, 211, 252, 255 } : (Color){ 100, 116, 139, 190 });
	}

	// Scrollback indicator pill
	if(!t->alt_active && (t->scroll_offset > 0))
	{
		char sbuf[64];
		snprintf(sbuf, sizeof(sbuf), "SCROLL +%d (click/End)", t->scroll_offset);
		const Rectangle pill = { rect.x + rect.width - 210.0f, rect.y + rect.height - 34.0f, 190.0f, 24.0f };
		DrawRectangleRec(pill, (Color){ 35, 48, 74, 240 });
		DrawRectangleLines((int)pill.x, (int)pill.y, (int)pill.width, (int)pill.height, (Color){ 125, 211, 252, 255 });
		DrawTextEx(tr->font_bold, sbuf, (Vector2){ pill.x + 8.0f, pill.y + 5.0f }, 12.5f, 0.0f, (Color){ 125, 211, 252, 255 });
	}

	// Auto-copy confirmation toast
	if(plat_get_ms() < tr->copied_until)
	{
		const Rectangle toast = { rect.x + rect.width - 178.0f, rect.y + 8.0f, 160.0f, 24.0f };
		DrawRectangleRec(toast, (Color){ 18, 62, 46, 245 });
		DrawRectangleLines((int)toast.x, (int)toast.y, (int)toast.width, (int)toast.height, (Color){ 166, 227, 161, 255 });
		DrawTextEx(tr->font_bold, "Copied to clipboard", (Vector2){ toast.x + 10.0f, toast.y + 5.0f }, 12.5f, 0.0f, (Color){ 166, 227, 161, 255 });
	}

	// Exit banner when child process terminates
	if(!alive)
	{
		char msg[128];
		snprintf(msg, sizeof(msg), "Agent process exited (code %d). The session is kept.", exit_code);
		const float bh = 34.0f;
		DrawRectangle((int)rect.x, (int)(rect.y + rect.height - bh), (int)rect.width, (int)bh, (Color){ 30, 41, 59, 240 });
		DrawTextEx(tr->font_bold, msg, (Vector2){ rect.x + 14.0f, rect.y + rect.height - bh + 8.0f }, 15.0f, 0.0f, (Color){ 249, 226, 175, 255 });
	}

	EndScissorMode();
}
