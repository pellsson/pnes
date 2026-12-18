#include "text_field.h"

#define REPEAT_FIRST_MS	400
#define REPEAT_NEXT_MS	30
#define BLINK_MS		530
#define DRAG_SCROLL_MS	50
#define WHEEL_LINES		3
#define SCROLLBAR_W		3.0f

// The keyboard and the mouse are one each, whatever number of fields there is.
static int repeat_key;
static u64 repeat_at;
static u64 caret_since;
static const text_edit_t *dragged;
static u64 drag_scroll_at;

static u64 now_ms(void)
{
	return (u64)(GetTime() * 1000.0);
}

// As DrawTextEx advances.
static float glyph_advance(const void *ctx, u32 codepoint)
{
	const text_field_style_t *st = ctx;
	const int at = GetGlyphIndex(st->font, (int)codepoint);
	const float w = (0 != st->font.glyphs[at].advanceX) ? (float)st->font.glyphs[at].advanceX : st->font.recs[at].width;
	return w * (st->size / (float)st->font.baseSize);
}

// The field measures with the font of the style for as long as a call here lasts, and with nothing after it:
// the style is the caller's and may be gone.
static void measure_with(text_edit_t *te, const text_field_style_t *st)
{
	te->advance = st ? glyph_advance : NULL;
	te->advance_ctx = st;
}

static bool is_multiline(const text_edit_t *te)
{
	return 0 != (te->flags & TEXT_EDIT_MULTILINE);
}

static float line_height(const text_edit_t *te, const text_field_style_t *st)
{
	return is_multiline(te) ? (st->size * 1.35f) : st->size;
}

// One line is in the middle of the box, lines start at its top.
static float text_top(const text_edit_t *te, Rectangle r, const text_field_style_t *st)
{
	return is_multiline(te) ? r.y : (r.y + ((r.height - st->size) * 0.5f));
}

static void lay_out(text_edit_t *te, Rectangle r, const text_field_style_t *st)
{
	// Lines wrap short of the edge: a space may hang over it, and the scrollbar is there.
	const float w = is_multiline(te) ? (r.width - glyph_advance(st, ' ') - SCROLLBAR_W - 3.0f) : r.width;
	text_edit_layout(te, (w > 1.0f) ? w : 1.0f, r.height, line_height(te, st));
}

void text_field_keys(text_edit_t *te, const text_field_style_t *st)
{
	static const struct
	{
		int key;
		text_edit_key_t to;
		bool with_ctrl;
	}
	keys[] = {
		{ KEY_LEFT, TEXT_EDIT_KEY_LEFT, false },
		{ KEY_RIGHT, TEXT_EDIT_KEY_RIGHT, false },
		{ KEY_UP, TEXT_EDIT_KEY_UP, false },
		{ KEY_DOWN, TEXT_EDIT_KEY_DOWN, false },
		{ KEY_HOME, TEXT_EDIT_KEY_HOME, false },
		{ KEY_END, TEXT_EDIT_KEY_END, false },
		{ KEY_PAGE_UP, TEXT_EDIT_KEY_PAGE_UP, false },
		{ KEY_PAGE_DOWN, TEXT_EDIT_KEY_PAGE_DOWN, false },
		{ KEY_BACKSPACE, TEXT_EDIT_KEY_BACKSPACE, false },
		{ KEY_DELETE, TEXT_EDIT_KEY_DELETE, false },
		{ KEY_ENTER, TEXT_EDIT_KEY_ENTER, false },
		{ KEY_KP_ENTER, TEXT_EDIT_KEY_ENTER, false },
		{ KEY_INSERT, TEXT_EDIT_KEY_INSERT, false },
		{ KEY_A, TEXT_EDIT_KEY_A, true },
		{ KEY_C, TEXT_EDIT_KEY_C, true },
		{ KEY_V, TEXT_EDIT_KEY_V, true },
		{ KEY_X, TEXT_EDIT_KEY_X, true },
		{ KEY_Y, TEXT_EDIT_KEY_Y, true },
		{ KEY_Z, TEXT_EDIT_KEY_Z, true }
	};
	// AltGr is Ctrl and Alt on Windows, and types: Ctrl with Alt is not Ctrl here.
	const bool alt = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
	const bool ctrl = !alt && (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL));
	const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
	const u32 mods = (shift ? TEXT_EDIT_SHIFT : 0) | (ctrl ? TEXT_EDIT_CTRL : 0);
	const u64 now = now_ms();
	bool acted = false;

	measure_with(te, st);
	te->clip_get = GetClipboardText;
	te->clip_set = SetClipboardText;
	for(int ch = GetCharPressed(); ch; ch = GetCharPressed())
	{
		if(!ctrl && text_edit_char(te, (u32)ch))
		{
			acted = true;
		}
	}
	for(u32 i = 0; i < (sizeof(keys) / sizeof(keys[0])); ++i)
	{
		const int key = keys[i].key;
		bool fire = false;
		if(keys[i].with_ctrl && !ctrl)
		{
			continue;
		}
		if(IsKeyPressed(key))
		{
			repeat_key = key;
			repeat_at = now + REPEAT_FIRST_MS;
			fire = true;
		}
		else if((key == repeat_key) && IsKeyDown(key) && (now >= repeat_at))
		{
			repeat_at = now + REPEAT_NEXT_MS;
			fire = true;
		}
		if(fire && text_edit_key(te, keys[i].to, mods))
		{
			acted = true;
		}
	}
	if(repeat_key && !IsKeyDown(repeat_key))
	{
		repeat_key = 0;
	}
	if(acted)
	{
		caret_since = now;
	}
	measure_with(te, NULL);
}

bool text_field_mouse(text_edit_t *te, Rectangle r, const text_field_style_t *st)
{
	const Vector2 m = GetMousePosition();
	const bool inside = CheckCollisionPointRec(m, r);
	const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
	const float top = text_top(te, r, st);
	const u64 now = now_ms();
	bool clicked = false;

	measure_with(te, st);
	lay_out(te, r, st);
	if(IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
	{
		dragged = inside ? te : ((dragged == te) ? NULL : dragged);
		if(inside)
		{
			text_edit_click(te, m.x - r.x, m.y - top, shift ? TEXT_EDIT_SHIFT : 0, now);
			caret_since = now;
			clicked = true;
		}
	}
	else if((dragged == te) && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
	{
		// Out of the box the text scrolls after the mouse: a step at a time, not a step a frame.
		if(inside || (now >= drag_scroll_at))
		{
			text_edit_drag(te, m.x - r.x, m.y - top);
			drag_scroll_at = now + DRAG_SCROLL_MS;
			caret_since = now;
		}
	}
	else if(dragged == te)
	{
		dragged = NULL;
	}
	if(inside && is_multiline(te))
	{
		const float wheel = GetMouseWheelMove();
		if(0.0f != wheel)
		{
			text_edit_wheel(te, (wheel > 0.0f) ? -WHEEL_LINES : WHEEL_LINES);
		}
	}
	measure_with(te, NULL);
	return clicked;
}

void text_field_draw(text_edit_t *te, Rectangle r, const text_field_style_t *st, bool focused)
{
	const bool multi = is_multiline(te);
	const float line_h = line_height(te, st);
	const float pad = (line_h - st->size) * 0.5f;
	const float top = text_top(te, r, st);
	const float bottom = r.y + r.height;
	text_edit_line_t line;
	u32 sel_from = 0;
	const u32 sel = focused ? text_edit_selection(te, &sel_from) : 0;
	const u32 sel_to = sel_from + sel;
	float caret_x = 0.0f;
	bool more = true;
	u32 n = 0;

	measure_with(te, st);
	lay_out(te, r, st);
	const u32 caret_line = text_edit_caret_at(te, &caret_x);
	const float left = r.x - te->scroll_x;

	BeginScissorMode((int)r.x - 1, (int)r.y, (int)r.width + 4, (int)r.height);
	for(u32 at = 0; more; at = line.next, ++n)
	{
		more = text_edit_line_at(te, at, &line);
		if(n < te->scroll_line)
		{
			continue;
		}
		const float y = top + ((float)(n - te->scroll_line) * line_h);
		if(y >= bottom)
		{
			break;
		}

		// What of the selection is on this line, and its line break when that is selected too.
		const u32 from = (sel_from > line.start) ? sel_from : line.start;
		const u32 to = (sel_to < line.end) ? sel_to : line.end;
		const bool with_break = line.hard && (sel_from <= line.end) && (sel_to > line.end);
		if(sel && ((from < to) || with_break))
		{
			const float x0 = text_edit_line_x(te, &line, from);
			const float x1 = text_edit_line_x(te, &line, to) + (with_break ? (glyph_advance(st, ' ') * 0.5f) : 0.0f);
			DrawRectangleRec((Rectangle){ left + x0, y - (multi ? 0.0f : 2.0f), x1 - x0, multi ? line_h : (st->size + 4.0f) }, st->select);
		}

		float x = left;
		for(u32 i = line.start; i < line.end;)
		{
			int size = 0;
			const int cp = GetCodepointNext(te->text + i, &size);
			const float w = glyph_advance(st, (u32)cp);
			if((' ' != cp) && ((x + w) >= r.x) && (x <= (r.x + r.width)))
			{
				DrawTextCodepoint(st->font, cp, (Vector2){ x, y + pad }, st->size, st->text);
			}
			x += w;
			i += (u32)((size > 0) ? size : 1);
		}

		if(focused && (n == caret_line) && (0 == (((now_ms() - caret_since) / BLINK_MS) & 1)))
		{
			DrawRectangleRec((Rectangle){ left + caret_x, y + pad - 1.0f, 2.0f, st->size + 2.0f }, st->caret);
		}
	}
	EndScissorMode();

	// More lines than are shown: where in them the box is.
	const u32 all = multi ? text_edit_lines(te) : 1;
	const u32 shown = (u32)(r.height / line_h);
	if((shown > 0) && (all > shown))
	{
		const float bar_h = (r.height * (float)shown) / (float)all;
		const float bar_y = r.y + (((r.height - bar_h) * (float)te->scroll_line) / (float)(all - shown));
		DrawRectangleRec((Rectangle){ r.x + r.width - SCROLLBAR_W, bar_y, SCROLLBAR_W, bar_h }, Fade(st->text, 0.35f));
	}
	measure_with(te, NULL);
}
