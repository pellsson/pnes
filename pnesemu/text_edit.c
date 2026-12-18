#include "text_edit.h"

#include <string.h>

#define UNDO_OTHER		0
#define UNDO_TYPE		1
#define UNDO_BACKSPACE	2
#define UNDO_DELETE		3

#define CLICK_AGAIN_MS	400
#define CLICK_AGAIN_PX	4.0f

#define CLASS_BREAK		0
#define CLASS_SPACE		1
#define CLASS_WORD		2
#define CLASS_OTHER		3

typedef struct undo_rec
{
	u32 size;	// of all of it: this, what was removed, what was inserted, and the size once more
	u32 pos;
	u32 removed;
	u32 inserted;
	u32 caret;	// as they were before it
	u32 anchor;
	u32 kind;
}
undo_rec_t;

static bool is_cont(char c)
{
	return 0x80 == ((u8)c & 0xC0);
}

// The character at s, where n bytes are left, and its size. 0 and a size of 1 for a byte that starts nothing
// well formed.
static u32 utf8_decode(const char *s, u32 n, u32 *size)
{
	const u8 lead = (u8)s[0];
	u32 more, cp, min;

	*size = 1;
	if(lead < 0x80)
	{
		return lead;
	}
	if(0xC0 == (lead & 0xE0))
	{
		more = 1;
		cp = lead & 0x1Fu;
		min = 0x80;
	}
	else if(0xE0 == (lead & 0xF0))
	{
		more = 2;
		cp = lead & 0x0Fu;
		min = 0x800;
	}
	else if(0xF0 == (lead & 0xF8))
	{
		more = 3;
		cp = lead & 0x07u;
		min = 0x10000;
	}
	else
	{
		return 0;
	}
	if(more >= n)
	{
		return 0;
	}
	for(u32 i = 1; i <= more; ++i)
	{
		if(!is_cont(s[i]))
		{
			return 0;
		}
		cp = (cp << 6) | ((u8)s[i] & 0x3Fu);
	}
	if((cp < min) || (cp > 0x10FFFF) || ((cp >= 0xD800) && (cp <= 0xDFFF)))
	{
		return 0;
	}
	*size = more + 1;
	return cp;
}

static u32 utf8_encode(u32 cp, char *out)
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

// What of src the field takes, in at most room bytes: line breaks as it has them, no control characters,
// nothing that is not UTF-8. A character goes in whole or not at all.
static u32 clean(const text_edit_t *te, const char *src, char *out, u32 room)
{
	const bool multi = 0 != (te->flags & TEXT_EDIT_MULTILINE);
	u32 n = (u32)strlen(src);
	u32 len = 0;

	// A line copied with its line break is that line.
	while(!multi && (n > 0) && (('\n' == src[n - 1]) || ('\r' == src[n - 1])))
	{
		--n;
	}
	for(u32 i = 0, size = 1; i < n; i += size)
	{
		char enc[4];
		u32 cp = utf8_decode(src + i, n - i, &size);
		if('\r' == cp)
		{
			if(((i + 1) < n) && ('\n' == src[i + 1]))
			{
				continue;
			}
			cp = '\n';
		}
		if(('\t' == cp) || (('\n' == cp) && !multi))
		{
			cp = ' ';
		}
		if((('\n' != cp) && (cp < 0x20)) || ((cp >= 0x7F) && (cp < 0xA0)))
		{
			continue;
		}
		if((cp > 0x7E) && (0 != (te->flags & TEXT_EDIT_ASCII)))
		{
			continue;
		}
		const u32 e = utf8_encode(cp, enc);
		if((len + e) > room)
		{
			break;
		}
		memcpy(out + len, enc, e);
		len += e;
	}
	return len;
}

static u32 char_class(char c)
{
	const u8 b = (u8)c;
	if('\n' == b)
	{
		return CLASS_BREAK;
	}
	if(' ' == b)
	{
		return CLASS_SPACE;
	}
	if((b >= 0x80) || ('_' == b) || ((b >= '0') && (b <= '9')) || ((b >= 'A') && (b <= 'Z')) || ((b >= 'a') && (b <= 'z')))
	{
		return CLASS_WORD;
	}
	return CLASS_OTHER;
}

static bool is_blank(char c)
{
	return char_class(c) <= CLASS_SPACE;
}

static u32 next_char(const text_edit_t *te, u32 i)
{
	u32 size;
	if(i >= te->len)
	{
		return te->len;
	}
	utf8_decode(te->text + i, te->len - i, &size);
	return i + size;
}

static u32 prev_char(const text_edit_t *te, u32 i)
{
	u32 at = i, size;
	if(0 == i)
	{
		return 0;
	}
	do
	{
		--at;
	}
	while((at > 0) && is_cont(te->text[at]) && ((i - at) < 4));
	utf8_decode(te->text + at, te->len - at, &size);
	return ((at + size) == i) ? at : (i - 1);
}

// To the start of the word, as Ctrl+Left goes: over the blanks before the caret, then over what is of one kind.
static u32 word_left(const text_edit_t *te, u32 i)
{
	while((i > 0) && is_blank(te->text[i - 1]))
	{
		--i;
	}
	if(i > 0)
	{
		const u32 kind = char_class(te->text[i - 1]);
		while((i > 0) && (kind == char_class(te->text[i - 1])))
		{
			--i;
		}
	}
	return i;
}

// To the start of the next word, as Ctrl+Right goes.
static u32 word_right(const text_edit_t *te, u32 i)
{
	if((i < te->len) && !is_blank(te->text[i]))
	{
		const u32 kind = char_class(te->text[i]);
		while((i < te->len) && (kind == char_class(te->text[i])))
		{
			++i;
		}
	}
	while((i < te->len) && is_blank(te->text[i]))
	{
		++i;
	}
	return i;
}

// What is of one kind around i: a word, the spaces between two, a run of punctuation. Nothing on an empty line.
static void run_at(const text_edit_t *te, u32 i, u32 *from, u32 *to)
{
	u32 kind;
	*from = i;
	*to = i;
	if((i < te->len) && ('\n' != te->text[i]))
	{
		kind = char_class(te->text[i]);
	}
	else if((i > 0) && ('\n' != te->text[i - 1]))
	{
		kind = char_class(te->text[i - 1]);
	}
	else
	{
		return;
	}
	while((*from > 0) && (kind == char_class(te->text[*from - 1])))
	{
		--*from;
	}
	while((*to < te->len) && (kind == char_class(te->text[*to])))
	{
		++*to;
	}
}

static void paragraph_at(const text_edit_t *te, u32 i, u32 *from, u32 *to)
{
	*from = i;
	*to = i;
	while((*from > 0) && ('\n' != te->text[*from - 1]))
	{
		--*from;
	}
	while((*to < te->len) && ('\n' != te->text[*to]))
	{
		++*to;
	}
}

static float advance(const text_edit_t *te, u32 cp)
{
	return te->advance ? te->advance(te->advance_ctx, cp) : 1.0f;
}

static u32 rows(const text_edit_t *te)
{
	const u32 n = ((te->line_h > 0.0f) && (te->view_h > 0.0f)) ? (u32)(te->view_h / te->line_h) : 0;
	return n ? n : 1;
}

bool text_edit_line_at(const text_edit_t *te, u32 start, text_edit_line_t *line)
{
	const bool wrap = (0 != (te->flags & TEXT_EDIT_MULTILINE)) && (te->view_w > 0.0f);
	float x = 0.0f;
	u32 brk = start;

	line->start = start;
	line->hard = false;
	for(u32 i = start, size = 1; i < te->len; i += size)
	{
		const u32 cp = utf8_decode(te->text + i, te->len - i, &size);
		if('\n' == cp)
		{
			line->end = i;
			line->next = i + 1;
			line->hard = true;
			return true;
		}
		const float w = advance(te, cp);
		if(wrap && (i > start) && ((x + w) > te->view_w))
		{
			if(' ' != cp)
			{
				line->end = (brk > start) ? brk : i;
				line->next = line->end;
				return true;
			}
			// One space hangs over the edge: the word that just fits stays where it is when the space after
			// it is typed.
			line->end = i + 1;
			line->next = i + 1;
			if((i + 1) == te->len)
			{
				return false;
			}
			if('\n' == te->text[i + 1])
			{
				line->next = i + 2;
				line->hard = true;
			}
			return true;
		}
		if(' ' == cp)
		{
			brk = i + size;
		}
		x += w;
	}
	line->end = te->len;
	line->next = te->len;
	return false;
}

u32 text_edit_lines(const text_edit_t *te)
{
	text_edit_line_t line;
	u32 n = 1;
	for(u32 at = 0; text_edit_line_at(te, at, &line); at = line.next)
	{
		++n;
	}
	return n;
}

float text_edit_line_x(const text_edit_t *te, const text_edit_line_t *line, u32 index)
{
	float x = 0.0f;
	for(u32 i = line->start, size = 1; (i < index) && (i < line->end); i += size)
	{
		x += advance(te, utf8_decode(te->text + i, te->len - i, &size));
	}
	return x;
}

// Line n, or the last one when there are fewer. False when it is the last.
static bool line_no(const text_edit_t *te, u32 n, text_edit_line_t *line)
{
	bool more = text_edit_line_at(te, 0, line);
	for(u32 i = 0; more && (i < n); ++i)
	{
		more = text_edit_line_at(te, line->next, line);
	}
	return more;
}

// The place in the line that is nearest to x.
static u32 line_index(const text_edit_t *te, const text_edit_line_t *line, float x)
{
	float at = 0.0f;
	for(u32 i = line->start, size = 1; i < line->end; i += size)
	{
		const float w = advance(te, utf8_decode(te->text + i, te->len - i, &size));
		if(x < (at + (w * 0.5f)))
		{
			return i;
		}
		at += w;
	}
	return line->end;
}

static u32 caret_line(const text_edit_t *te, text_edit_line_t *line, bool *more)
{
	u32 n = 0;
	*more = text_edit_line_at(te, 0, line);
	while(*more)
	{
		const bool here = line->hard ? (te->caret <= line->end) : ((te->caret < line->next) || (te->caret_eol && (te->caret == line->next)));
		if(here)
		{
			break;
		}
		*more = text_edit_line_at(te, line->next, line);
		++n;
	}
	return n;
}

u32 text_edit_caret_at(const text_edit_t *te, float *x)
{
	text_edit_line_t line;
	bool more;
	const u32 n = caret_line(te, &line, &more);
	*x = text_edit_line_x(te, &line, te->caret);
	return n;
}

static u32 index_at(const text_edit_t *te, float x, float y, bool *eol)
{
	text_edit_line_t line;
	u32 n = 0;
	if((0 != (te->flags & TEXT_EDIT_MULTILINE)) && (te->line_h > 0.0f))
	{
		const float row = y / te->line_h;
		if(row < 0.0f)
		{
			n = te->scroll_line ? (te->scroll_line - 1) : 0;
		}
		else
		{
			n = te->scroll_line + ((row < 65536.0f) ? (u32)row : 65536);
		}
	}
	const bool more = line_no(te, n, &line);
	const u32 at = line_index(te, &line, x + te->scroll_x);
	*eol = more && !line.hard && (at == line.end);
	return at;
}

u32 text_edit_selection(const text_edit_t *te, u32 *start)
{
	const u32 from = (te->caret < te->anchor) ? te->caret : te->anchor;
	if(start)
	{
		*start = from;
	}
	return (te->caret + te->anchor) - (2 * from);
}

static void caret_to(text_edit_t *te, u32 at, bool extend)
{
	te->caret = at;
	if(!extend)
	{
		te->anchor = at;
	}
	te->caret_eol = false;
	te->want_x = -1.0f;
	te->undo_open = false;
	te->reveal = true;
}

static void splice(text_edit_t *te, u32 pos, u32 del, const char *ins, u32 ins_len)
{
	memmove(te->text + pos + ins_len, te->text + pos + del, te->len - pos - del);
	memcpy(te->text + pos, ins, ins_len);
	te->len = te->len - del + ins_len;
	te->text[te->len] = 0;
	++te->revision;
	te->caret_eol = false;
	te->want_x = -1.0f;
	te->reveal = true;
	// What a click selected is not where it was: a drag that is still on goes on from the caret.
	te->clicks = 0;
}

static u32 undo_last(const text_edit_t *te)
{
	u32 size;
	memcpy(&size, te->undo + te->undo_at - sizeof(size), sizeof(size));
	return te->undo_at - size;
}

static void undo_put(text_edit_t *te, u32 at, const undo_rec_t *rec)
{
	memcpy(te->undo + at, rec, sizeof(*rec));
	memcpy(te->undo + at + rec->size - sizeof(rec->size), &rec->size, sizeof(rec->size));
	te->undo_at = at + rec->size;
	te->undo_end = te->undo_at;
}

// A key more of what the last change was is part of that change: a word typed, a run erased.
static bool undo_grow(text_edit_t *te, u32 pos, u32 removed, const char *ins, u32 inserted, u32 kind)
{
	undo_rec_t rec;
	if(!te->undo_open || (0 == te->undo_at) || ((te->undo_at + removed + inserted) > TEXT_EDIT_UNDO_SIZE))
	{
		return false;
	}
	const u32 at = undo_last(te);
	u8 *body = te->undo + at + sizeof(rec);
	memcpy(&rec, te->undo + at, sizeof(rec));
	if(rec.kind != kind)
	{
		return false;
	}
	if((UNDO_TYPE == kind) && (0 == removed) && (pos == (rec.pos + rec.inserted)))
	{
		// A word and the blanks after it are one change, the next word is the next.
		if(is_blank((char)body[rec.removed + rec.inserted - 1]) && !is_blank(ins[0]))
		{
			return false;
		}
		memcpy(body + rec.removed + rec.inserted, ins, inserted);
		rec.inserted += inserted;
	}
	else if((UNDO_BACKSPACE == kind) && (0 == rec.inserted) && ((pos + removed) == rec.pos))
	{
		memmove(body + removed, body, rec.removed);
		memcpy(body, te->text + pos, removed);
		rec.pos = pos;
		rec.removed += removed;
	}
	else if((UNDO_DELETE == kind) && (0 == rec.inserted) && (pos == rec.pos))
	{
		memcpy(body + rec.removed, te->text + pos, removed);
		rec.removed += removed;
	}
	else
	{
		return false;
	}
	rec.size += removed + inserted;
	undo_put(te, at, &rec);
	return true;
}

static void undo_record(text_edit_t *te, u32 pos, u32 removed, const char *ins, u32 inserted, u32 kind)
{
	undo_rec_t rec;
	const u32 size = (u32)sizeof(rec) + removed + inserted + (u32)sizeof(rec.size);

	te->undo_end = te->undo_at;
	if(undo_grow(te, pos, removed, ins, inserted, kind))
	{
		return;
	}
	if(size > TEXT_EDIT_UNDO_SIZE)
	{
		te->undo_at = 0;
		te->undo_end = 0;
		return;
	}
	// The oldest go when there is no room.
	while((te->undo_end + size) > TEXT_EDIT_UNDO_SIZE)
	{
		memcpy(&rec, te->undo, sizeof(rec));
		memmove(te->undo, te->undo + rec.size, te->undo_end - rec.size);
		te->undo_end -= rec.size;
	}
	const u32 at = te->undo_end;
	rec.size = size;
	rec.pos = pos;
	rec.removed = removed;
	rec.inserted = inserted;
	rec.caret = te->caret;
	rec.anchor = te->anchor;
	rec.kind = kind;
	memcpy(te->undo + at + sizeof(rec), te->text + pos, removed);
	memcpy(te->undo + at + sizeof(rec) + removed, ins, inserted);
	undo_put(te, at, &rec);
}

static void undo(text_edit_t *te)
{
	undo_rec_t rec;
	if(0 == te->undo_at)
	{
		return;
	}
	const u32 at = undo_last(te);
	memcpy(&rec, te->undo + at, sizeof(rec));
	splice(te, rec.pos, rec.inserted, (const char *)te->undo + at + sizeof(rec), rec.removed);
	te->caret = rec.caret;
	te->anchor = rec.anchor;
	te->undo_at = at;
	te->undo_open = false;
}

static void redo(text_edit_t *te)
{
	undo_rec_t rec;
	if(te->undo_at == te->undo_end)
	{
		return;
	}
	memcpy(&rec, te->undo + te->undo_at, sizeof(rec));
	splice(te, rec.pos, rec.removed, (const char *)te->undo + te->undo_at + sizeof(rec) + rec.removed, rec.inserted);
	te->caret = rec.pos + rec.inserted;
	te->anchor = te->caret;
	te->undo_at += rec.size;
}

// Every change of the text by a key or the mouse: what is at pos, del bytes of it, becomes ins.
static void edit(text_edit_t *te, u32 pos, u32 del, const char *ins, u32 ins_len, u32 kind)
{
	if(0 == (del + ins_len))
	{
		return;
	}
	undo_record(te, pos, del, ins, ins_len, kind);
	splice(te, pos, del, ins, ins_len);
	te->caret = pos + ins_len;
	te->anchor = te->caret;
	te->undo_open = (UNDO_OTHER != kind);
}

static bool copy(const text_edit_t *te)
{
	char sel[TEXT_EDIT_CAP];
	u32 start;
	const u32 n = text_edit_selection(te, &start);
	if((0 == n) || !te->clip_set)
	{
		return false;
	}
	memcpy(sel, te->text + start, n);
	sel[n] = 0;
	te->clip_set(sel);
	return true;
}

static void paste(text_edit_t *te)
{
	const char *clip = te->clip_get ? te->clip_get() : NULL;
	if(clip)
	{
		text_edit_insert(te, clip);
	}
}

static void put(text_edit_t *te, const char *utf8, u32 kind)
{
	char in[TEXT_EDIT_CAP];
	u32 start;
	const u32 sel = text_edit_selection(te, &start);
	const u32 n = clean(te, utf8, in, te->max_len - (te->len - sel));
	if(n)
	{
		edit(te, start, sel, in, n, kind);
	}
}

bool text_edit_insert(text_edit_t *te, const char *utf8)
{
	const u32 was = te->revision;
	put(te, utf8, UNDO_OTHER);
	return was != te->revision;
}

bool text_edit_char(text_edit_t *te, u32 codepoint)
{
	char one[5];
	const u32 was = te->revision;
	if((codepoint > 0x10FFFF) || ((codepoint >= 0xD800) && (codepoint <= 0xDFFF)))
	{
		return false;
	}
	one[utf8_encode(codepoint, one)] = 0;
	put(te, one, UNDO_TYPE);
	return was != te->revision;
}

// Up and down by lines, on the column the first of them started from. From the first line up is to the start
// of the text, from the last line down to its end.
static void move_lines(text_edit_t *te, s32 by, bool extend)
{
	text_edit_line_t line;
	bool more;
	const u32 from = caret_line(te, &line, &more);
	const u32 last = text_edit_lines(te) - 1;
	const float x = (te->want_x >= 0.0f) ? te->want_x : text_edit_line_x(te, &line, te->caret);
	const s64 want = (s64)from + by;
	const u32 to = (want < 0) ? 0 : ((want > (s64)last) ? last : (u32)want);
	u32 at;
	bool eol;

	if(to == from)
	{
		caret_to(te, (by < 0) ? 0 : te->len, extend);
		return;
	}
	more = line_no(te, to, &line);
	at = line_index(te, &line, x);
	eol = more && !line.hard && (at == line.end);
	caret_to(te, at, extend);
	te->caret_eol = eol;
	te->want_x = x;
}

bool text_edit_key(text_edit_t *te, text_edit_key_t key, u32 mods)
{
	const bool shift = 0 != (mods & TEXT_EDIT_SHIFT);
	const bool ctrl = 0 != (mods & TEXT_EDIT_CTRL);
	const bool multi = 0 != (te->flags & TEXT_EDIT_MULTILINE);
	text_edit_line_t line;
	bool more;
	u32 start;
	const u32 sel = text_edit_selection(te, &start);

	switch(key)
	{
	case TEXT_EDIT_KEY_LEFT:
		if(sel && !shift && !ctrl)
		{
			caret_to(te, start, false);
		}
		else
		{
			caret_to(te, ctrl ? word_left(te, te->caret) : prev_char(te, te->caret), shift);
		}
		return true;

	case TEXT_EDIT_KEY_RIGHT:
		if(sel && !shift && !ctrl)
		{
			caret_to(te, start + sel, false);
		}
		else
		{
			caret_to(te, ctrl ? word_right(te, te->caret) : next_char(te, te->caret), shift);
		}
		return true;

	case TEXT_EDIT_KEY_UP:
	case TEXT_EDIT_KEY_DOWN:
		if(!multi)
		{
			return false;
		}
		move_lines(te, (TEXT_EDIT_KEY_UP == key) ? -1 : 1, shift);
		return true;

	case TEXT_EDIT_KEY_PAGE_UP:
	case TEXT_EDIT_KEY_PAGE_DOWN:
		if(!multi)
		{
			return false;
		}
		move_lines(te, (TEXT_EDIT_KEY_PAGE_UP == key) ? -(s32)rows(te) : (s32)rows(te), shift);
		return true;

	case TEXT_EDIT_KEY_HOME:
	case TEXT_EDIT_KEY_END:
		if(!shift && (0 != (te->flags & TEXT_EDIT_FILTER)))
		{
			return false;
		}
		if(ctrl)
		{
			caret_to(te, (TEXT_EDIT_KEY_HOME == key) ? 0 : te->len, shift);
			return true;
		}
		caret_line(te, &line, &more);
		if(TEXT_EDIT_KEY_HOME == key)
		{
			caret_to(te, line.start, shift);
		}
		else
		{
			caret_to(te, line.end, shift);
			te->caret_eol = more && !line.hard;
		}
		return true;

	case TEXT_EDIT_KEY_BACKSPACE:
		if(sel)
		{
			edit(te, start, sel, "", 0, UNDO_OTHER);
		}
		else
		{
			const u32 from = ctrl ? word_left(te, te->caret) : prev_char(te, te->caret);
			edit(te, from, te->caret - from, "", 0, ctrl ? UNDO_OTHER : UNDO_BACKSPACE);
		}
		return true;

	case TEXT_EDIT_KEY_DELETE:
		if(sel)
		{
			if(!shift || copy(te))
			{
				edit(te, start, sel, "", 0, UNDO_OTHER);
			}
		}
		else
		{
			const u32 to = ctrl ? word_right(te, te->caret) : next_char(te, te->caret);
			edit(te, te->caret, to - te->caret, "", 0, ctrl ? UNDO_OTHER : UNDO_DELETE);
		}
		return true;

	case TEXT_EDIT_KEY_ENTER:
		// Enter alone is the caller's: it is what the text is sent off with.
		if(!multi || !shift)
		{
			return false;
		}
		put(te, "\n", UNDO_TYPE);
		return true;

	case TEXT_EDIT_KEY_INSERT:
		if(shift)
		{
			paste(te);
		}
		else if(ctrl)
		{
			copy(te);
		}
		else
		{
			return false;
		}
		return true;

	case TEXT_EDIT_KEY_A:
	case TEXT_EDIT_KEY_C:
	case TEXT_EDIT_KEY_V:
	case TEXT_EDIT_KEY_X:
	case TEXT_EDIT_KEY_Y:
	case TEXT_EDIT_KEY_Z:
		if(!ctrl)
		{
			return false;
		}
		if(TEXT_EDIT_KEY_A == key)
		{
			te->anchor = 0;
			caret_to(te, te->len, true);
		}
		else if(TEXT_EDIT_KEY_C == key)
		{
			copy(te);
		}
		else if(TEXT_EDIT_KEY_V == key)
		{
			paste(te);
		}
		else if(TEXT_EDIT_KEY_X == key)
		{
			if(copy(te))
			{
				edit(te, start, sel, "", 0, UNDO_OTHER);
			}
		}
		else if((TEXT_EDIT_KEY_Y == key) || shift)
		{
			redo(te);
		}
		else
		{
			undo(te);
		}
		return true;
	}
	return false;
}

void text_edit_click(text_edit_t *te, float x, float y, u32 mods, u64 now_ms)
{
	bool eol;
	const u32 at = index_at(te, x, y, &eol);
	const float dx = x - te->click_x;
	const float dy = y - te->click_y;
	const bool again = (te->clicks > 0) && (te->clicks < 3) && ((now_ms - te->click_ms) <= CLICK_AGAIN_MS)
		&& (((dx * dx) + (dy * dy)) <= (CLICK_AGAIN_PX * CLICK_AGAIN_PX));
	u32 from, to;

	te->clicks = again ? (te->clicks + 1) : 1;
	te->click_ms = now_ms;
	te->click_x = x;
	te->click_y = y;
	if(1 == te->clicks)
	{
		caret_to(te, at, 0 != (mods & TEXT_EDIT_SHIFT));
		te->caret_eol = eol;
		return;
	}
	if(2 == te->clicks)
	{
		run_at(te, at, &from, &to);
	}
	else
	{
		paragraph_at(te, at, &from, &to);
	}
	te->anchor = from;
	caret_to(te, to, true);
	te->drag_from = from;
	te->drag_to = to;
}

void text_edit_drag(text_edit_t *te, float x, float y)
{
	bool eol;
	const u32 at = index_at(te, x, y, &eol);
	u32 from, to;

	if(te->clicks < 2)
	{
		if((at != te->caret) || (eol != te->caret_eol))
		{
			caret_to(te, at, true);
			te->caret_eol = eol;
		}
		return;
	}
	// A word or a line was clicked: what is dragged over is taken by the word or the line, and the clicked one
	// stays selected.
	if(2 == te->clicks)
	{
		run_at(te, at, &from, &to);
	}
	else
	{
		paragraph_at(te, at, &from, &to);
	}
	if(at < te->drag_from)
	{
		te->anchor = te->drag_to;
		caret_to(te, from, true);
	}
	else
	{
		te->anchor = te->drag_from;
		caret_to(te, (to > te->drag_to) ? to : te->drag_to, true);
	}
}

void text_edit_wheel(text_edit_t *te, s32 lines)
{
	const u32 all = text_edit_lines(te);
	const u32 shown = rows(te);
	const s64 max = (all > shown) ? (s64)(all - shown) : 0;
	const s64 to = (s64)te->scroll_line + lines;
	te->scroll_line = (to < 0) ? 0 : (u32)((to > max) ? max : to);
}

void text_edit_layout(text_edit_t *te, float w, float h, float line_h)
{
	text_edit_line_t line;
	bool more;

	if((w != te->view_w) || (h != te->view_h) || (line_h != te->line_h))
	{
		te->reveal = true;
	}
	te->view_w = w;
	te->view_h = h;
	te->line_h = line_h;
	if(0 != (te->flags & TEXT_EDIT_MULTILINE))
	{
		const u32 all = text_edit_lines(te);
		const u32 shown = rows(te);
		const u32 at = caret_line(te, &line, &more);
		if(te->reveal && (at < te->scroll_line))
		{
			te->scroll_line = at;
		}
		else if(te->reveal && (at >= (te->scroll_line + shown)))
		{
			te->scroll_line = at - shown + 1;
		}
		if((te->scroll_line + shown) > all)
		{
			te->scroll_line = (all > shown) ? (all - shown) : 0;
		}
		te->scroll_x = 0.0f;
	}
	else
	{
		text_edit_line_at(te, 0, &line);
		const float x = text_edit_line_x(te, &line, te->caret);
		const float all = text_edit_line_x(te, &line, te->len);
		if(te->reveal && (x < te->scroll_x))
		{
			// With some of what is before the caret, not with the caret on the edge.
			te->scroll_x = x - (w * 0.25f);
		}
		else if(te->reveal && (x > (te->scroll_x + w)))
		{
			te->scroll_x = x - w;
		}
		if((te->scroll_x + w) > all)
		{
			te->scroll_x = all - w;
		}
		if(te->scroll_x < 0.0f)
		{
			te->scroll_x = 0.0f;
		}
		te->scroll_line = 0;
	}
	te->reveal = false;
}

void text_edit_set(text_edit_t *te, const char *text)
{
	char in[TEXT_EDIT_CAP];
	const u32 n = clean(te, text, in, te->max_len);

	memcpy(te->text, in, n);
	te->text[n] = 0;
	te->len = n;
	++te->revision;
	te->caret = n;
	te->anchor = n;
	te->caret_eol = false;
	te->want_x = -1.0f;
	te->scroll_x = 0.0f;
	te->scroll_line = 0;
	te->reveal = true;
	te->clicks = 0;
	te->undo_at = 0;
	te->undo_end = 0;
	te->undo_open = false;
}

void text_edit_init(text_edit_t *te, u32 max_len, u32 flags)
{
	memset(te, 0, sizeof(*te));
	te->max_len = (max_len < TEXT_EDIT_CAP) ? max_len : (TEXT_EDIT_CAP - 1);
	te->flags = flags;
	te->want_x = -1.0f;
}
