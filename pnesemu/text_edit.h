#ifndef __TEXT_EDIT_H_DEF__
#define __TEXT_EDIT_H_DEF__

#include <types.h>

#include <stdbool.h>
#include <stddef.h>

// A text field without a window: the text, the caret, the selection, undo, and where the lines break. Keys and
// clicks are handed to it and the width of a character is asked for, so all of it runs in a test. text_field
// puts one on the screen.

// A field holds what is pasted into it, a prompt of some pages too: what does not fit is cut off without a word.
#define TEXT_EDIT_CAP		16384
#define TEXT_EDIT_UNDO_SIZE	65536

#define TEXT_EDIT_MULTILINE	0x01	// line breaks are kept and long lines wrap
#define TEXT_EDIT_ASCII		0x02	// nothing but 0x20..0x7E gets in
#define TEXT_EDIT_FILTER	0x04	// filters a list: Home and End without Shift are the list's

#define TEXT_EDIT_SHIFT		0x01
#define TEXT_EDIT_CTRL		0x02

typedef enum text_edit_key
{
	TEXT_EDIT_KEY_LEFT = 1,
	TEXT_EDIT_KEY_RIGHT,
	TEXT_EDIT_KEY_UP,
	TEXT_EDIT_KEY_DOWN,
	TEXT_EDIT_KEY_HOME,
	TEXT_EDIT_KEY_END,
	TEXT_EDIT_KEY_PAGE_UP,
	TEXT_EDIT_KEY_PAGE_DOWN,
	TEXT_EDIT_KEY_BACKSPACE,
	TEXT_EDIT_KEY_DELETE,
	TEXT_EDIT_KEY_ENTER,
	TEXT_EDIT_KEY_INSERT,
	TEXT_EDIT_KEY_A,
	TEXT_EDIT_KEY_C,
	TEXT_EDIT_KEY_V,
	TEXT_EDIT_KEY_X,
	TEXT_EDIT_KEY_Y,
	TEXT_EDIT_KEY_Z
}
text_edit_key_t;

typedef float (*text_edit_advance_t)(const void *ctx, u32 codepoint);

typedef struct text_edit_line
{
	u32 start;
	u32 end;	// one past what is drawn: a line break is not
	u32 next;	// where the line after it starts
	bool hard;	// ended by a line break, not by the edge
}
text_edit_line_t;

typedef struct text_edit
{
	char text[TEXT_EDIT_CAP];	// UTF-8, always terminated
	u32 len;
	u32 max_len;
	u32 flags;
	u32 revision;	// counts the changes of the text

	u32 caret;
	u32 anchor;	// the other end of the selection: where the caret is when there is none
	bool caret_eol;	// where a line wraps: the caret is at the end of the upper line, not at the start of the lower
	float want_x;	// the column Up and Down keep to, negative when there is none

	// The box the text is shown in, in what advance measures. Without advance every character is 1 wide.
	text_edit_advance_t advance;
	const void *advance_ctx;
	float view_w;
	float view_h;
	float line_h;
	float scroll_x;	// of the one line
	u32 scroll_line;	// the first line shown, of many
	bool reveal;	// the caret is to be scrolled to

	const char *(*clip_get)(void);
	void (*clip_set)(const char *text);

	u64 click_ms;
	float click_x;
	float click_y;
	u32 clicks;	// of the click that is dragged: 1, 2 (a word) or 3 (a line)
	u32 drag_from;	// what that click selected
	u32 drag_to;

	// The changes, oldest first. Those before undo_at are done, those after it were undone.
	u32 undo_at;
	u32 undo_end;
	bool undo_open;	// the next key of its kind is part of the last change
	u8 undo[TEXT_EDIT_UNDO_SIZE];
}
text_edit_t;

// An empty field of at most max_len bytes of text.
void text_edit_init(text_edit_t *te, u32 max_len, u32 flags);

// Replaces all of the text, with what of it the field takes. Nothing of before can be undone.
void text_edit_set(text_edit_t *te, const char *text);

// A character typed, and text pasted: in place of the selection. False when nothing of it went in.
bool text_edit_char(text_edit_t *te, u32 codepoint);
bool text_edit_insert(text_edit_t *te, const char *utf8);

// A key. False when it is not the field's: the caller's Enter, the arrows of a list.
bool text_edit_key(text_edit_t *te, text_edit_key_t key, u32 mods);

// The length of the selection, and where it starts.
u32 text_edit_selection(const text_edit_t *te, u32 *start);

// The box the text is shown in, and the caret scrolled into it when it has moved.
void text_edit_layout(text_edit_t *te, float w, float h, float line_h);

// The line that starts at start. False when it is the last one.
bool text_edit_line_at(const text_edit_t *te, u32 start, text_edit_line_t *line);
u32 text_edit_lines(const text_edit_t *te);
float text_edit_line_x(const text_edit_t *te, const text_edit_line_t *line, u32 index);

// The line the caret is on, and how far into it.
u32 text_edit_caret_at(const text_edit_t *te, float *x);

// The mouse, from the top left of the box: a press (again within a moment: the word, then the line), the moves
// while it is held, and the wheel.
void text_edit_click(text_edit_t *te, float x, float y, u32 mods, u64 now_ms);
void text_edit_drag(text_edit_t *te, float x, float y);
void text_edit_wheel(text_edit_t *te, s32 lines);

#endif
