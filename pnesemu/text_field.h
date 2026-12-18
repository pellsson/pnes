#ifndef __TEXT_FIELD_H_DEF__
#define __TEXT_FIELD_H_DEF__

#include <raylib.h>

#include "text_edit.h"

// A text_edit on the screen: the keyboard and the mouse given to it, and its text drawn.

typedef struct text_field_style
{
	Font font;
	float size;
	Color text;
	Color select;
	Color caret;
}
text_field_style_t;

// The keys and the characters of this frame, for the field that has the keyboard. Enter without Shift, Tab and
// Escape are the caller's, and so is every key text_edit_key says is not the field's.
void text_field_keys(text_edit_t *te, const text_field_style_t *st);

// The mouse over the text in r. True when the text was clicked: a field that does not have the keyboard is
// then to get it.
bool text_field_mouse(text_edit_t *te, Rectangle r, const text_field_style_t *st);

// The text in r: one line in the middle of it, or the lines from its top. With the selection and the caret
// when the field has the keyboard.
void text_field_draw(text_edit_t *te, Rectangle r, const text_field_style_t *st, bool focused);

#endif
