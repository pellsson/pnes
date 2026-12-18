#include "ui.h"

#include <text_field.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool has_ext_ci(const char *name, const char *ext)
{
	const size_t nl = strlen(name), el = strlen(ext);
	if(nl < el)
	{
		return false;
	}
	const char *a = name + nl - el;
	for(size_t i = 0; i < el; ++i)
	{
		if(tolower((unsigned char)a[i]) != tolower((unsigned char)ext[i]))
		{
			return false;
		}
	}
	return true;
}

static bool matches_exts(const char *name, const char *exts)
{
	const char *p = exts;
	while(*p)
	{
		const char *comma = strchr(p, ',');
		char tok[32];
		const size_t len = comma ? (size_t)(comma - p) : strlen(p);
		if((len > 0) && (len < sizeof(tok)))
		{
			memcpy(tok, p, len);
			tok[len] = 0;
			if(has_ext_ci(name, tok))
			{
				return true;
			}
		}
		if(!comma) break;
		p = comma + 1;
	}
	return false;
}

static bool contains_ci(const char *hay, const char *needle)
{
	if(!needle || !*needle)
	{
		return true;
	}
	const size_t nlen = strlen(needle);
	for(const char *p = hay; *p; ++p)
	{
		size_t i = 0;
		while((i < nlen) && p[i] && (tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])))
		{
			++i;
		}
		if(i == nlen)
		{
			return true;
		}
	}
	return false;
}

static void fmt_size(u64 sz, char *out, size_t cap)
{
	if(sz >= (1024ULL * 1024ULL))
	{
		snprintf(out, cap, "%5.1f MB", (double)sz / (1024.0 * 1024.0));
	}
	else if(sz >= 1024ULL)
	{
		snprintf(out, cap, "%5.1f KB", (double)sz / 1024.0);
	}
	else
	{
		snprintf(out, cap, "%5llu B ", (unsigned long long)sz);
	}
}

void tui_spinner(Vector2 at, float radius, Color col)
{
	const float turn = (float)(plat_get_ms() % 900) * (360.0f / 900.0f);
	DrawRing(at, radius - 3.5f, radius, 0.0f, 360.0f, 48, Fade(col, 0.18f));
	DrawRing(at, radius - 3.5f, radius, turn, turn + 96.0f, 24, col);
}

bool tui_key_repeat(int key, u64 *next_ms)
{
	const u64 now = plat_get_ms();
	if(IsKeyPressed(key))
	{
		*next_ms = now + 280;
		return true;
	}
	if(IsKeyDown(key) && (now >= *next_ms))
	{
		*next_ms = now + 35;
		return true;
	}
	return false;
}

bool tui_mouse_moved(void)
{
	const Vector2 d = GetMouseDelta();
	return (0.0f != d.x) || (0.0f != d.y);
}

void tui_hline(float x, float y, float w, Color col)
{
	DrawLine((int)x, (int)y, (int)(x + w), (int)y, col);
}

void tui_box(Rectangle r, const char *title, const char *right_title, Color border, Color title_col, Color fill, Font bold)
{
	const int x = (int)r.x, y = (int)r.y, w = (int)r.width, h = (int)r.height;
	if(fill.a > 0)
	{
		DrawRectangle(x, y, w, h, fill);
	}
	// Crisp 1px terminal box outline
	DrawRectangleLines(x, y, w, h, border);

	if(title && *title)
	{
		char buf[160];
		snprintf(buf, sizeof(buf), " %s ", title);
		const Vector2 sz = MeasureTextEx(bold, buf, 14.0f, 0.0f);
		const int tx = x + 12;
		const int ty = y - 7;
		DrawRectangle(tx, ty, (int)sz.x + 2, 15, (fill.a > 0) ? fill : TUI_BG);
		DrawTextEx(bold, buf, (Vector2){ (float)tx, (float)ty }, 14.0f, 0.0f, title_col);
	}

	if(right_title && *right_title)
	{
		char buf[160];
		snprintf(buf, sizeof(buf), " %s ", right_title);
		const Vector2 sz = MeasureTextEx(bold, buf, 13.0f, 0.0f);
		const int tx = x + w - (int)sz.x - 14;
		const int ty = y - 7;
		if(tx > (x + 24))
		{
			DrawRectangle(tx, ty, (int)sz.x + 2, 15, (fill.a > 0) ? fill : TUI_BG);
			DrawTextEx(bold, buf, (Vector2){ (float)tx, (float)ty }, 13.0f, 0.0f, TUI_MUTED);
		}
	}
}

void tui_badge(float x, float y, const char *text, Color bg, Color fg, Font bold)
{
	const Vector2 sz = MeasureTextEx(bold, text, 13.0f, 0.0f);
	DrawRectangle((int)x, (int)y, (int)sz.x + 12, 20, bg);
	DrawTextEx(bold, text, (Vector2){ x + 6.0f, y + 3.0f }, 13.0f, 0.0f, fg);
}

// The face of a button: lighter than what it is on, with a lit edge above and a shadow below, so that it is seen
// to be one. Pushed in while the mouse holds it down.
static void button_face(Rectangle r, Color accent, bool lit, bool enabled, bool held)
{
	const int x = (int)r.x, y = (int)r.y, w = (int)r.width, h = (int)r.height;
	if(!enabled)
	{
		DrawRectangle(x, y, w, h, TUI_PANEL);
		DrawRectangleLines(x, y, w, h, (Color){ 36, 44, 60, 255 });
		return;
	}
	const Color face = lit ? (Color){ (unsigned char)(18 + (accent.r / 5)), (unsigned char)(22 + (accent.g / 5)), (unsigned char)(30 + (accent.b / 5)), 255 } : TUI_BUTTON;
	if(held)
	{
		DrawRectangle(x, y, w, h, (Color){ (unsigned char)((face.r * 3) / 4), (unsigned char)((face.g * 3) / 4), (unsigned char)((face.b * 3) / 4), 255 });
		DrawRectangle(x + 1, y + 1, w - 2, 2, (Color){ 0, 0, 0, 110 });
	}
	else
	{
		DrawRectangle(x, y, w, h, face);
		DrawRectangle(x + 1, y + 1, w - 2, 1, (Color){ 255, 255, 255, 36 });
		DrawRectangle(x + 1, y + h - 3, w - 2, 2, (Color){ 0, 0, 0, 96 });
	}
	DrawRectangleLines(x, y, w, h, lit ? accent : TUI_BUTTON_EDGE);
}

bool tui_action(Rectangle r, const char *key, const char *label, Font reg, Font bold, Color accent, bool focused, bool enabled)
{
	const bool hov = enabled && CheckCollisionPointRec(GetMousePosition(), r);
	const bool lit = enabled && (hov || focused);
	const bool held = hov && IsMouseButtonDown(MOUSE_BUTTON_LEFT);
	const Color fg = !enabled ? TUI_MUTED : (lit ? TUI_BRIGHT : TUI_TEXT);
	char kbuf[24] = "";

	button_face(r, accent, lit, enabled, held);

	// Its key and what it does, in the middle of it.
	if(key && *key)
	{
		snprintf(kbuf, sizeof(kbuf), "[%s]", key);
	}
	const float key_w = kbuf[0] ? (MeasureTextEx(bold, kbuf, 14.0f, 0.0f).x + 8.0f) : 0.0f;
	const float label_w = MeasureTextEx(bold, label, 14.0f, 0.0f).x;
	const float room = r.width - key_w - label_w;
	float cx = r.x + ((room > 12.0f) ? (room * 0.5f) : 6.0f);
	const float cy = r.y + ((r.height - 15.0f) * 0.5f) + (held ? 1.0f : 0.0f);
	if(kbuf[0])
	{
		DrawTextEx(bold, kbuf, (Vector2){ cx, cy }, 14.0f, 0.0f, enabled ? accent : TUI_MUTED);
		cx += key_w;
	}
	DrawTextEx(lit ? bold : reg, label, (Vector2){ cx, cy }, 14.0f, 0.0f, fg);
	return hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

bool tui_toggle(Rectangle r, const char *label, bool on, Font reg, Font bold, Color accent, bool enabled)
{
	const bool hov = enabled && CheckCollisionPointRec(GetMousePosition(), r);
	const bool held = hov && IsMouseButtonDown(MOUSE_BUTTON_LEFT);
	const float push = held ? 1.0f : 0.0f;
	const float sw = 46.0f, sh = 18.0f;
	const Rectangle track = { r.x + r.width - sw - 10.0f, r.y + ((r.height - sh) * 0.5f) + push, sw, sh };
	const Rectangle knob = { on ? (track.x + sw - sh + 2.0f) : (track.x + 2.0f), track.y + 2.0f, sh - 4.0f, sh - 4.0f };
	const Color dim = { (unsigned char)(accent.r / 3), (unsigned char)(accent.g / 3), (unsigned char)(accent.b / 3), 255 };

	button_face(r, accent, hov, enabled, held);
	DrawTextEx(hov ? bold : reg, label, (Vector2){ r.x + 10.0f, r.y + ((r.height - 15.0f) * 0.5f) + push }, 14.0f, 0.0f, !enabled ? TUI_MUTED : (hov ? TUI_BRIGHT : TUI_TEXT));

	// The switch: over to the right and lit when on, with the word for it where the knob is not.
	DrawRectangleRec(track, on ? dim : TUI_BG);
	DrawRectangleLines((int)track.x, (int)track.y, (int)track.width, (int)track.height, on ? accent : TUI_BORDER);
	DrawRectangleRec(knob, on ? accent : TUI_MUTED);
	DrawTextEx(bold, on ? "ON" : "OFF", (Vector2){ on ? (track.x + 6.0f) : (track.x + sh + 2.0f), track.y + 3.0f }, 11.5f, 0.0f, on ? TUI_BRIGHT : TUI_MUTED);
	return hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

void tui_footer(const tui_hint_t *hints, int count, Font reg, Font bold)
{
	const float w = (float)GetScreenWidth();
	const float y = (float)GetScreenHeight() - TUI_FOOTER_H;
	DrawRectangle(0, (int)y, (int)w, (int)TUI_FOOTER_H, TUI_BAR_BG);
	tui_hline(0.0f, y, w, TUI_BORDER);

	float x = 14.0f;
	for(int i = 0; i < count; ++i)
	{
		char kbuf[32];
		snprintf(kbuf, sizeof(kbuf), " %s ", hints[i].key);
		const Vector2 ksz = MeasureTextEx(bold, kbuf, 12.5f, 0.0f);
		const Vector2 dsz = MeasureTextEx(reg, hints[i].desc, 12.5f, 0.0f);
		if((x + ksz.x + dsz.x + 20.0f) > w)
		{
			break;
		}
		DrawRectangle((int)x, (int)(y + 5.0f), (int)ksz.x, 18, TUI_SEL_BG);
		DrawTextEx(bold, kbuf, (Vector2){ x, y + 7.0f }, 12.5f, 0.0f, TUI_CYAN);
		x += ksz.x + 6.0f;
		DrawTextEx(reg, hints[i].desc, (Vector2){ x, y + 7.0f }, 12.5f, 0.0f, TUI_MUTED);
		x += dsz.x + 18.0f;
	}
}

void ui_picker_open(ui_picker_t *p, const char *dir)
{
	if(!p->entries)
	{
		p->entries = malloc(sizeof(plat_dirent_t) * PICKER_MAX_ENTRIES);
	}
	snprintf(p->cwd, sizeof(p->cwd), "%s", dir);
	p->num_entries = p->entries ? plat_list_dir(p->cwd, p->entries, PICKER_MAX_ENTRIES) : 0;
	text_edit_init(&p->filter, PICKER_FILTER_MAX, TEXT_EDIT_ASCII | TEXT_EDIT_FILTER);
	p->cursor = 0;
	p->scroll = 0;
	while(GetCharPressed())
	{
	}
}

void ui_picker_free(ui_picker_t *p)
{
	free(p->entries);
	p->entries = NULL;
	p->num_entries = 0;
}

static bool has_parent(const char *dir)
{
	const size_t len = strlen(dir);
	if(len <= 1)
	{
		return false;
	}
	// Windows drive root like "C:\"
	if((3 == len) && (':' == dir[1]) && (('/' == dir[2]) || ('\\' == dir[2])))
	{
		return false;
	}
	return true;
}

static void go_parent(char *dir)
{
	size_t len = strlen(dir);
	while((len > 1) && (('/' == dir[len - 1]) || ('\\' == dir[len - 1])))
	{
		dir[--len] = 0;
	}
	char *slash = strrchr(dir, '/');
	char *bslash = strrchr(dir, '\\');
	char *sep = (bslash && (!slash || (bslash > slash))) ? bslash : slash;
	if(sep && (sep > dir))
	{
		// Keep trailing slash for Windows drive root "C:\"
		if((sep == (dir + 2)) && (':' == dir[1]))
		{
			sep[1] = 0;
		}
		else
		{
			*sep = 0;
		}
	}
	else if(sep == dir)
	{
		dir[1] = 0;
	}
}

static void join_dir_entry(const char *cwd, const char *name, char out[1024])
{
	const size_t cl = strlen(cwd);
	const size_t el = strlen(name);
	const bool trailing_sep = (cl > 0) && (('/' == cwd[cl - 1]) || ('\\' == cwd[cl - 1]));
	const size_t need = cl + (trailing_sep ? 0 : 1) + el + 1;
	if(need > 1024)
	{
		out[0] = 0;
		return;
	}
	memcpy(out, cwd, cl);
	size_t pos = cl;
	if(!trailing_sep)
	{
		out[pos++] = '/';
	}
	memcpy(out + pos, name, el + 1);
}

ui_picker_result_t ui_picker_draw(ui_picker_t *p, Rectangle r, const char *title, const char *exts, Font reg, Font bold)
{
	// Drag-and-drop support
	if(IsFileDropped())
	{
		FilePathList dropped = LoadDroppedFiles();
		bool picked = false;
		for(unsigned int i = 0; i < dropped.count; ++i)
		{
			if(matches_exts(dropped.paths[i], exts))
			{
				snprintf(p->selected, sizeof(p->selected), "%s", dropped.paths[i]);
				picked = true;
				break;
			}
		}
		UnloadDroppedFiles(dropped);
		if(picked)
		{
			return PICKER_SELECTED;
		}
	}

	// Typing filters at once: the keyboard is the filter's, but for what moves in the list. Backspace on an
	// empty filter is the way up.
	const text_field_style_t filter_st = { bold, 14.0f, TUI_AMBER, TUI_TEXT_SEL, TUI_CYAN };
	const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
	char filter_was[PICKER_FILTER_MAX + 1];
	const bool was_empty = (0 == p->filter.len);
	memcpy(filter_was, p->filter.text, p->filter.len + 1);
	if(tui_key_repeat(KEY_BACKSPACE, &p->bs_repeat_ms) && was_empty && has_parent(p->cwd))
	{
		char parent[1024];
		snprintf(parent, sizeof(parent), "%s", p->cwd);
		go_parent(parent);
		ui_picker_open(p, parent);
		return PICKER_NONE;
	}
	text_field_keys(&p->filter, &filter_st);
	if(was_empty && ('/' == p->filter.text[0]))
	{
		// The '/' that is reached for to get to a filter is not part of it.
		text_edit_set(&p->filter, p->filter.text + 1);
	}

	if(IsKeyPressed(KEY_ESCAPE))
	{
		if(0 == p->filter.len)
		{
			return PICKER_BACK;
		}
		text_edit_set(&p->filter, "");
	}
	const bool filter_changed = (0 != strcmp(filter_was, p->filter.text));

	// Build filtered index list (-1 = virtual ".." parent dir)
	static int vis[PICKER_MAX_ENTRIES + 1];
	int nvis = 0;
	if(has_parent(p->cwd) && (0 == p->filter.len))
	{
		vis[nvis++] = -1;
	}
	for(int i = 0; i < p->num_entries; ++i)
	{
		if('.' == p->entries[i].name[0])
		{
			continue;
		}
		if(!p->entries[i].is_dir && !matches_exts(p->entries[i].name, exts))
		{
			continue;
		}
		if(!contains_ci(p->entries[i].name, p->filter.text))
		{
			continue;
		}
		vis[nvis++] = i;
	}

	if(filter_changed)
	{
		p->cursor = 0;
		p->scroll = 0;
	}
	if(p->cursor >= nvis) p->cursor = (nvis > 0) ? (nvis - 1) : 0;
	if(p->cursor < 0) p->cursor = 0;

	const float row_h = 24.0f;
	const Rectangle list_r = { r.x + 12.0f, r.y + 68.0f, r.width - 24.0f, r.height - 80.0f };
	int visible_rows = (int)(list_r.height / row_h);
	if(visible_rows < 1) visible_rows = 1;

	// Keyboard navigation (auto-scrolls to keep cursor in view)
	bool moved = false;
	if(tui_key_repeat(KEY_DOWN, &p->nav_repeat_ms))
	{
		if((p->cursor + 1) < nvis) { ++p->cursor; moved = true; }
	}
	else if(tui_key_repeat(KEY_UP, &p->nav_repeat_ms))
	{
		if(p->cursor > 0) { --p->cursor; moved = true; }
	}
	else if(tui_key_repeat(KEY_PAGE_DOWN, &p->nav_repeat_ms))
	{
		p->cursor += visible_rows;
		if(p->cursor >= nvis) p->cursor = (nvis > 0) ? (nvis - 1) : 0;
		moved = true;
	}
	else if(tui_key_repeat(KEY_PAGE_UP, &p->nav_repeat_ms))
	{
		p->cursor -= visible_rows;
		if(p->cursor < 0) p->cursor = 0;
		moved = true;
	}
	else if(!shift && IsKeyPressed(KEY_HOME))
	{
		p->cursor = 0;
		moved = true;
	}
	else if(!shift && IsKeyPressed(KEY_END))
	{
		p->cursor = (nvis > 0) ? (nvis - 1) : 0;
		moved = true;
	}

	if(moved)
	{
		if(p->cursor < p->scroll) p->scroll = p->cursor;
		if(p->cursor >= (p->scroll + visible_rows)) p->scroll = p->cursor - visible_rows + 1;
	}

	// Mouse wheel scrolling anywhere over the picker box
	if(CheckCollisionPointRec(GetMousePosition(), r))
	{
		const float wheel = GetMouseWheelMove();
		if(0.0f != wheel)
		{
			p->scroll -= (wheel > 0.0f) ? 3 : -3;
		}
	}
	const int max_scroll = (nvis > visible_rows) ? (nvis - visible_rows) : 0;
	if(p->scroll > max_scroll) p->scroll = max_scroll;
	if(p->scroll < 0) p->scroll = 0;

	// Draw outer TUI box with item counter on top right
	char count_str[64];
	if(nvis > 0)
	{
		snprintf(count_str, sizeof(count_str), "%d/%d  |  drag & drop supported", p->cursor + 1, nvis);
	}
	else
	{
		snprintf(count_str, sizeof(count_str), "0 matches  |  drag & drop supported");
	}
	tui_box(r, title, count_str, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, bold);

	// Line 1: CWD path + filter prompt
	{
		char cwd_line[1100];
		snprintf(cwd_line, sizeof(cwd_line), "DIR: %s", p->cwd);
		DrawTextEx(reg, cwd_line, (Vector2){ r.x + 16.0f, r.y + 14.0f }, 13.5f, 0.0f, TUI_MUTED);

		const float fy = r.y + 36.0f;
		const Rectangle fbar = { r.x + 12.0f, fy, r.width - 24.0f, 24.0f };
		DrawRectangleRec(fbar, TUI_BG);
		DrawRectangleLines((int)fbar.x, (int)fbar.y, (int)fbar.width, (int)fbar.height, p->filter.len ? TUI_CYAN : TUI_BORDER);

		const float slash_w = MeasureTextEx(bold, "/ ", 14.0f, 0.0f).x;
		const Rectangle text_r = { fbar.x + 8.0f + slash_w, fbar.y + 2.0f, fbar.width - 16.0f - slash_w, fbar.height - 4.0f };
		DrawTextEx(bold, "/ ", (Vector2){ fbar.x + 8.0f, fbar.y + 5.0f }, 14.0f, 0.0f, p->filter.len ? TUI_AMBER : TUI_MUTED);
		if(0 == p->filter.len)
		{
			char hint[192];
			snprintf(hint, sizeof(hint), "type to filter (%s)...", exts);
			DrawTextEx(reg, hint, (Vector2){ text_r.x, fbar.y + 5.0f }, 13.5f, 0.0f, TUI_MUTED);
		}
		text_field_mouse(&p->filter, text_r, &filter_st);
		text_field_draw(&p->filter, text_r, &filter_st, true);
	}

	// File list area + TUI scrollbar
	DrawRectangleRec(list_r, TUI_BG);
	DrawRectangleLines((int)list_r.x, (int)list_r.y, (int)list_r.width, (int)list_r.height, TUI_BORDER);

	const float sb_w = 12.0f;
	const float inner_w = list_r.width - sb_w - 4.0f;
	int activate_idx = -2;

	if(IsKeyPressed(KEY_ENTER) && (nvis > 0))
	{
		activate_idx = p->cursor;
	}

	BeginScissorMode((int)list_r.x + 1, (int)list_r.y + 1, (int)inner_w + 2, (int)list_r.height - 2);
	const Vector2 mp = GetMousePosition();
	for(int row_i = 0; (row_i < visible_rows) && ((p->scroll + row_i) < nvis); ++row_i)
	{
		const int vi = p->scroll + row_i;
		const int ei = vis[vi];
		const Rectangle row = { list_r.x + 2.0f, list_r.y + 2.0f + ((float)row_i * row_h), inner_w, row_h };
		const bool hov = CheckCollisionPointRec(mp, row);
		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			p->cursor = vi;
		}
		const bool sel = (vi == p->cursor);

		if(sel || hov)
		{
			DrawRectangleRec(row, sel ? TUI_SEL_BG : TUI_HOV_BG);
		}

		const bool is_parent = (-1 == ei);
		const bool is_dir = is_parent || p->entries[ei].is_dir;
		const char *name = is_parent ? ".." : p->entries[ei].name;

		char left_txt[320];
		snprintf(left_txt, sizeof(left_txt), "%s %s%s", sel ? ">" : " ", name, is_dir ? "/" : "");
		const Color col = sel ? (is_dir ? TUI_AMBER : TUI_BRIGHT) : (is_dir ? TUI_CYAN : TUI_GREEN);
		DrawTextEx(sel ? bold : reg, left_txt, (Vector2){ row.x + 6.0f, row.y + 4.0f }, 14.0f, 0.0f, col);

		// Right-aligned metadata (<DIR> or file size)
		char meta[32];
		if(is_parent) snprintf(meta, sizeof(meta), " <UP>   ");
		else if(is_dir) snprintf(meta, sizeof(meta), " <DIR>  ");
		else fmt_size(p->entries[ei].size, meta, sizeof(meta));

		const Vector2 msz = MeasureTextEx(reg, meta, 13.0f, 0.0f);
		DrawTextEx(reg, meta, (Vector2){ row.x + row.width - msz.x - 8.0f, row.y + 5.0f }, 13.0f, 0.0f, sel ? TUI_TEXT : TUI_MUTED);

		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			activate_idx = vi;
		}
	}

	if(0 == nvis)
	{
		DrawTextEx(reg, p->filter.len ? "  No matching files for current filter. Press Esc to clear filter."
									  : "  No matching files here. Navigate with .. or drag & drop a file onto the window.",
			(Vector2){ list_r.x + 12.0f, list_r.y + 14.0f }, 14.0f, 0.0f, TUI_MUTED);
	}
	EndScissorMode();

	// Scrollbar track & thumb
	{
		const float sx = list_r.x + list_r.width - sb_w;
		DrawLine((int)sx, (int)list_r.y, (int)sx, (int)(list_r.y + list_r.height), TUI_BORDER);
		if(nvis > visible_rows)
		{
			const float track_h = list_r.height - 6.0f;
			float thumb_h = track_h * ((float)visible_rows / (float)nvis);
			if(thumb_h < 20.0f) thumb_h = 20.0f;
			const float frac = (float)p->scroll / (float)max_scroll;
			const float ty = list_r.y + 3.0f + ((track_h - thumb_h) * frac);
			DrawRectangle((int)(sx + 3.0f), (int)ty, 6, (int)thumb_h, TUI_CYAN);
		}
	}

	if(activate_idx >= 0)
	{
		const int ei = vis[activate_idx];
		if(-1 == ei)
		{
			char parent[1024];
			snprintf(parent, sizeof(parent), "%s", p->cwd);
			go_parent(parent);
			ui_picker_open(p, parent);
		}
		else if(p->entries[ei].is_dir)
		{
			char next[1024];
			join_dir_entry(p->cwd, p->entries[ei].name, next);
			if(next[0])
			{
				ui_picker_open(p, next);
			}
		}
		else
		{
			join_dir_entry(p->cwd, p->entries[ei].name, p->selected);
			if(p->selected[0])
			{
				return PICKER_SELECTED;
			}
		}
	}

	return PICKER_NONE;
}
