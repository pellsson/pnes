#include <text_field.h>

#include <stdio.h>
#include <string.h>

// text_field without a window. The raylib it calls is the one in this file: a key is down because a test says
// so, the clock is at what a test puts it at, and what is drawn is written down to be looked at.

void test_text_field(int *checks_out, int *failed_out);

#define KEY_COUNT	512
#define FONT_BASE	10

typedef struct drawn_glyph
{
	int cp;
	float x;
	float y;
}
drawn_glyph_t;

static int checks = 0;
static int failed = 0;

static u64 clock_ms = 100000;
static bool key_down[KEY_COUNT];
static bool key_pressed[KEY_COUNT];
static int typed_chars[16];
static int num_typed;
static int typed_at;
static Vector2 mouse;
static bool mouse_down;
static bool mouse_pressed;
static float wheel;
static char clipboard[256];

static drawn_glyph_t glyphs[128];
static int num_glyphs;
static Rectangle rects[16];
static Color rect_colors[16];
static int num_rects;
static Rectangle scissor;
static int scissors_begun;
static int scissors_open;

static GlyphInfo font_glyphs[128];
static Rectangle font_recs[128];

double GetTime(void)
{
	return ((double)clock_ms + 0.5) / 1000.0;
}

int GetGlyphIndex(Font font, int codepoint)
{
	(void)font;
	return ((codepoint >= 0) && (codepoint < 128)) ? codepoint : '?';
}

bool IsKeyDown(int key)
{
	return key_down[key];
}

bool IsKeyPressed(int key)
{
	return key_pressed[key];
}

int GetCharPressed(void)
{
	return (typed_at < num_typed) ? typed_chars[typed_at++] : 0;
}

const char *GetClipboardText(void)
{
	return clipboard;
}

void SetClipboardText(const char *text)
{
	snprintf(clipboard, sizeof(clipboard), "%s", text);
}

Vector2 GetMousePosition(void)
{
	return mouse;
}

bool CheckCollisionPointRec(Vector2 point, Rectangle rec)
{
	return (point.x >= rec.x) && (point.x < (rec.x + rec.width)) && (point.y >= rec.y) && (point.y < (rec.y + rec.height));
}

bool IsMouseButtonPressed(int button)
{
	return (MOUSE_BUTTON_LEFT == button) && mouse_pressed;
}

bool IsMouseButtonDown(int button)
{
	return (MOUSE_BUTTON_LEFT == button) && mouse_down;
}

float GetMouseWheelMove(void)
{
	return wheel;
}

void BeginScissorMode(int x, int y, int width, int height)
{
	scissor = (Rectangle){ (float)x, (float)y, (float)width, (float)height };
	++scissors_begun;
	++scissors_open;
}

void EndScissorMode(void)
{
	--scissors_open;
}

void DrawRectangleRec(Rectangle rec, Color color)
{
	if(num_rects < 16)
	{
		rects[num_rects] = rec;
		rect_colors[num_rects] = color;
		++num_rects;
	}
}

int GetCodepointNext(const char *text, int *codepointSize)
{
	const unsigned char lead = (unsigned char)text[0];
	*codepointSize = (lead < 0x80) ? 1 : ((lead < 0xE0) ? 2 : ((lead < 0xF0) ? 3 : 4));
	return (lead < 0x80) ? lead : '?';
}

void DrawTextCodepoint(Font font, int codepoint, Vector2 position, float fontSize, Color tint)
{
	(void)font;
	(void)fontSize;
	(void)tint;
	if(num_glyphs < 128)
	{
		glyphs[num_glyphs].cp = codepoint;
		glyphs[num_glyphs].x = position.x;
		glyphs[num_glyphs].y = position.y;
		++num_glyphs;
	}
}

Color Fade(Color color, float alpha)
{
	color.a = (unsigned char)(255.0f * alpha);
	return color;
}

static void ok(bool cond, const char *what)
{
	++checks;
	if(!cond)
	{
		++failed;
		printf("  FAIL: %s\n", what);
	}
}

static bool near(float a, float b)
{
	return ((a - b) < 0.01f) && ((b - a) < 0.01f);
}

static bool rect_is(int at, float x, float y, float w, float h)
{
	return (at < num_rects) && near(rects[at].x, x) && near(rects[at].y, y) && near(rects[at].width, w) && near(rects[at].height, h);
}

static bool glyph_is(int at, int cp, float x, float y)
{
	return (at < num_glyphs) && (cp == glyphs[at].cp) && near(glyphs[at].x, x) && near(glyphs[at].y, y);
}

// Every character 10 wide at size 10, but an i of 5, and a w that has no advance: its box of 14 is its width.
static text_field_style_t style(float size)
{
	text_field_style_t st;
	memset(&st, 0, sizeof(st));
	for(int i = 0; i < 128; ++i)
	{
		font_glyphs[i].value = i;
		font_glyphs[i].advanceX = 10;
		font_recs[i].width = 8.0f;
	}
	font_glyphs['i'].advanceX = 5;
	font_glyphs['w'].advanceX = 0;
	font_recs['w'].width = 14.0f;
	st.font.baseSize = FONT_BASE;
	st.font.glyphCount = 128;
	st.font.glyphs = font_glyphs;
	st.font.recs = font_recs;
	st.size = size;
	st.text = (Color){ 1, 1, 1, 255 };
	st.select = (Color){ 2, 2, 2, 255 };
	st.caret = (Color){ 3, 3, 3, 255 };
	return st;
}

// The next frame: what was pressed in the last one is held, what was typed is gone.
static void next_frame(u64 ms)
{
	clock_ms += ms;
	memset(key_pressed, 0, sizeof(key_pressed));
	num_typed = 0;
	typed_at = 0;
	mouse_pressed = false;
	wheel = 0.0f;
}

static void all_up(void)
{
	memset(key_down, 0, sizeof(key_down));
	mouse_down = false;
	next_frame(5000);
}

static void press(int key)
{
	key_down[key] = true;
	key_pressed[key] = true;
}

static void type(int cp)
{
	typed_chars[num_typed++] = cp;
}

// A key pressed and let go, in a frame of its own.
static void tap(text_edit_t *te, const text_field_style_t *st, int key)
{
	press(key);
	text_field_keys(te, st);
	key_down[key] = false;
	next_frame(16);
}

static bool click(text_edit_t *te, Rectangle r, const text_field_style_t *st, float x, float y)
{
	mouse = (Vector2){ x, y };
	mouse_pressed = true;
	mouse_down = true;
	const bool clicked = text_field_mouse(te, r, st);
	next_frame(16);
	return clicked;
}

static void draw(text_edit_t *te, Rectangle r, const text_field_style_t *st, bool focused)
{
	num_glyphs = 0;
	num_rects = 0;
	scissors_begun = 0;
	text_field_draw(te, r, st, focused);
}

static void test_keys(void)
{
	const text_field_style_t st = style(10.0f);
	text_edit_t te;
	text_edit_init(&te, 100, 0);
	all_up();

	type('h');
	type('i');
	text_field_keys(&te, &st);
	next_frame(16);
	ok(0 == strcmp(te.text, "hi"), "what is typed goes in");
	ok((NULL == te.advance) && (NULL == te.advance_ctx), "the field keeps nothing of the style it was called with");

	key_down[KEY_LEFT_CONTROL] = true;
	tap(&te, &st, KEY_A);
	ok((0 == te.anchor) && (2 == te.caret), "Ctrl+A");
	clipboard[0] = 0;
	tap(&te, &st, KEY_C);
	ok(0 == strcmp(clipboard, "hi"), "Ctrl+C: to the clipboard of the window");
	type('x');
	text_field_keys(&te, &st);
	next_frame(16);
	ok(0 == strcmp(te.text, "hi"), "a character that comes with Ctrl is not typed");
	snprintf(clipboard, sizeof(clipboard), "yo");
	tap(&te, &st, KEY_V);
	ok(0 == strcmp(te.text, "yo"), "Ctrl+V: from it, over the selection");
	tap(&te, &st, KEY_Z);
	ok(0 == strcmp(te.text, "hi"), "Ctrl+Z");
	key_down[KEY_LEFT_SHIFT] = true;
	tap(&te, &st, KEY_Z);
	key_down[KEY_LEFT_SHIFT] = false;
	ok(0 == strcmp(te.text, "yo"), "Ctrl+Shift+Z");

	// AltGr is Ctrl with Alt on Windows: it types, and is no shortcut.
	key_down[KEY_RIGHT_ALT] = true;
	type('@');
	press(KEY_A);
	text_field_keys(&te, &st);
	ok((0 == strcmp(te.text, "yo@")) && (3 == te.caret) && (3 == te.anchor), "AltGr types its character and selects nothing");
	all_up();

	press(KEY_A);
	type('a');
	text_field_keys(&te, &st);
	ok((0 == strcmp(te.text, "yo@a")) && (4 == te.anchor), "a letter without Ctrl is a letter");
	all_up();

	key_down[KEY_RIGHT_SHIFT] = true;
	tap(&te, &st, KEY_LEFT);
	tap(&te, &st, KEY_LEFT);
	key_down[KEY_RIGHT_SHIFT] = false;
	ok((2 == te.caret) && (4 == te.anchor), "Shift with an arrow selects");
	tap(&te, &st, KEY_DELETE);
	ok(0 == strcmp(te.text, "yo"), "Delete");
	tap(&te, &st, KEY_HOME);
	tap(&te, &st, KEY_RIGHT);
	tap(&te, &st, KEY_BACKSPACE);
	ok((0 == strcmp(te.text, "o")) && (0 == te.caret), "Home, Right, Backspace");
	tap(&te, &st, KEY_END);
	ok(1 == te.caret, "End");

	// Enter is the caller's, Shift+Enter a line break where there are lines.
	text_edit_init(&te, 100, TEXT_EDIT_MULTILINE);
	type('a');
	text_field_keys(&te, &st);
	next_frame(16);
	tap(&te, &st, KEY_ENTER);
	tap(&te, &st, KEY_KP_ENTER);
	ok(0 == strcmp(te.text, "a"), "Enter alone is not the field's");
	key_down[KEY_LEFT_SHIFT] = true;
	tap(&te, &st, KEY_ENTER);
	tap(&te, &st, KEY_KP_ENTER);
	ok(0 == strcmp(te.text, "a\n\n"), "Shift+Enter is a line break, on either Enter");
	all_up();
}

static void test_repeat(void)
{
	const text_field_style_t st = style(10.0f);
	text_edit_t te;
	text_edit_init(&te, 100, 0);
	text_edit_set(&te, "0123456789012345678901234567890123456789");
	all_up();

	press(KEY_LEFT);
	text_field_keys(&te, &st);
	for(int ms = 10; ms <= 390; ms += 10)
	{
		next_frame(10);
		text_field_keys(&te, &st);
	}
	ok(39 == te.caret, "a key that is held: once, then a wait");
	next_frame(10);
	text_field_keys(&te, &st);
	ok(38 == te.caret, "then again");
	for(int ms = 410; ms <= 1000; ms += 10)
	{
		next_frame(10);
		text_field_keys(&te, &st);
	}
	ok(18 == te.caret, "and again, at the rate of a keyboard and not of the frames");

	// Another key that is pressed is the one that repeats.
	press(KEY_RIGHT);
	text_field_keys(&te, &st);
	for(int ms = 10; ms <= 420; ms += 10)
	{
		next_frame(10);
		text_field_keys(&te, &st);
	}
	ok(20 == te.caret, "the key pressed last is the one that repeats");
	key_down[KEY_RIGHT] = false;
	for(int ms = 0; ms < 1000; ms += 10)
	{
		next_frame(10);
		text_field_keys(&te, &st);
	}
	ok(20 == te.caret, "a key that was let go is not");
	key_down[KEY_LEFT] = false;
	next_frame(10);
	text_field_keys(&te, &st);

	// A key that was down before the field had the keyboard was not pressed in it.
	key_down[KEY_BACKSPACE] = true;
	for(int ms = 0; ms < 1000; ms += 10)
	{
		next_frame(10);
		text_field_keys(&te, &st);
	}
	ok(40 == te.len, "a key held from before does nothing");
	all_up();
}

static void test_mouse(void)
{
	const text_field_style_t st = style(10.0f);
	const Rectangle r = { 100.0f, 50.0f, 200.0f, 20.0f };
	const Rectangle box = { 100.0f, 50.0f, 100.0f, 40.0f };
	text_edit_t te;
	text_edit_init(&te, 100, 0);
	text_edit_set(&te, "hello world");
	all_up();

	ok(click(&te, r, &st, 124.0f, 60.0f) && (2 == te.caret) && (2 == te.anchor), "a click in the field: the caret is where it was");
	mouse = (Vector2){ 161.0f, 60.0f };
	text_field_mouse(&te, r, &st);
	next_frame(16);
	ok((6 == te.caret) && (2 == te.anchor), "the mouse held and moved selects");
	mouse = (Vector2){ 400.0f, 300.0f };
	text_field_mouse(&te, r, &st);
	ok((6 == te.caret) && (2 == te.anchor), "outside the field too, but not in every frame");
	next_frame(60);
	text_field_mouse(&te, r, &st);
	next_frame(16);
	ok((11 == te.caret) && (2 == te.anchor), "a moment later it does");
	mouse_down = false;
	text_field_mouse(&te, r, &st);
	next_frame(16);
	mouse = (Vector2){ 110.0f, 60.0f };
	text_field_mouse(&te, r, &st);
	next_frame(16);
	ok((11 == te.caret) && (2 == te.anchor), "and no more once it is let go");
	mouse_down = true;
	mouse = (Vector2){ 150.0f, 60.0f };
	text_field_mouse(&te, r, &st);
	next_frame(16);
	ok((11 == te.caret) && (2 == te.anchor), "nor when it is held again, pressed where the field did not see it");

	mouse_down = false;
	ok(!click(&te, r, &st, 50.0f, 60.0f) && (11 == te.caret), "a click outside the field is not the field's");
	text_field_mouse(&te, r, &st);
	mouse = (Vector2){ 110.0f, 60.0f };
	text_field_mouse(&te, r, &st);
	ok((11 == te.caret) && (2 == te.anchor), "nor is what is dragged from there");
	all_up();

	// A press in the field, let go where the field is not asked, and a press elsewhere: that one is not dragged.
	click(&te, r, &st, 124.0f, 60.0f);
	mouse_down = false;
	next_frame(1000);
	click(&te, r, &st, 50.0f, 60.0f);
	mouse = (Vector2){ 180.0f, 60.0f };
	text_field_mouse(&te, r, &st);
	ok((2 == te.caret) && (2 == te.anchor), "a press elsewhere ends what the field was dragging");
	all_up();

	click(&te, r, &st, 124.0f, 60.0f);
	mouse_down = false;
	next_frame(100);
	click(&te, r, &st, 124.0f, 60.0f);
	ok((0 == te.anchor) && (5 == te.caret), "two clicks in a moment select the word");
	all_up();
	key_down[KEY_LEFT_SHIFT] = true;
	click(&te, r, &st, 181.0f, 60.0f);
	ok((0 == te.anchor) && (8 == te.caret), "Shift+click selects to where it is");
	all_up();

	// Lines: the click is on the line under it, the wheel scrolls three of them.
	text_edit_init(&te, 100, TEXT_EDIT_MULTILINE);
	text_edit_set(&te, "aaaa bbbb cccc dddd eeee ffff");
	draw(&te, box, &st, true);
	ok(4 == te.scroll_line, "a box of two lines and a text of six: the last two are shown");
	click(&te, box, &st, 112.0f, 52.0f);
	ok(21 == te.caret, "a click on the first line shown");
	mouse_down = false;
	next_frame(1000);
	click(&te, box, &st, 112.0f, 66.0f);
	ok(26 == te.caret, "and on the second");
	mouse_down = false;
	next_frame(1000);
	wheel = 1.0f;
	text_field_mouse(&te, box, &st);
	next_frame(16);
	ok((1 == te.scroll_line) && (26 == te.caret), "the wheel scrolls up by three lines and leaves the caret");
	mouse = (Vector2){ 10.0f, 10.0f };
	wheel = -1.0f;
	text_field_mouse(&te, box, &st);
	next_frame(16);
	ok(1 == te.scroll_line, "not when the mouse is elsewhere");
	mouse = (Vector2){ 112.0f, 66.0f };
	wheel = -1.0f;
	text_field_mouse(&te, box, &st);
	ok(4 == te.scroll_line, "and down again");
	all_up();
}

static void test_draw(void)
{
	const text_field_style_t st = style(10.0f);
	const Rectangle r = { 100.0f, 50.0f, 200.0f, 20.0f };
	const Rectangle box = { 100.0f, 50.0f, 100.0f, 40.0f };
	text_edit_t te;
	text_edit_init(&te, 100, 0);
	all_up();

	// One line, in the middle of its box.
	type('h');
	type('i');
	type('w');
	type(' ');
	type('b');
	text_field_keys(&te, &st);
	draw(&te, r, &st, true);
	ok((4 == num_glyphs) && glyph_is(0, 'h', 100.0f, 55.0f) && glyph_is(1, 'i', 110.0f, 55.0f) && glyph_is(2, 'w', 115.0f, 55.0f) && glyph_is(3, 'b', 139.0f, 55.0f),
		"each character where the ones before it end, a space not drawn");
	ok((1 == num_rects) && rect_is(0, 149.0f, 54.0f, 2.0f, 12.0f) && (3 == rect_colors[0].r), "the caret after what was typed");
	ok((1 == scissors_begun) && (0 == scissors_open) && near(scissor.x, 99.0f) && near(scissor.y, 50.0f) && near(scissor.width, 204.0f) && near(scissor.height, 20.0f),
		"nothing is drawn outside the box");
	ok(NULL == te.advance, "and nothing of the style is kept");

	next_frame(600);
	draw(&te, r, &st, true);
	ok(0 == num_rects, "the caret blinks: off");
	next_frame(500);
	draw(&te, r, &st, true);
	ok(1 == num_rects, "and on");
	next_frame(600);
	draw(&te, r, &st, true);
	ok(0 == num_rects, "and off again");
	tap(&te, &st, KEY_LEFT);
	draw(&te, r, &st, true);
	ok((1 == num_rects) && rect_is(0, 139.0f, 54.0f, 2.0f, 12.0f), "a key shows it at once, where it then is");

	key_down[KEY_LEFT_SHIFT] = true;
	tap(&te, &st, KEY_HOME);
	all_up();
	tap(&te, &st, KEY_INSERT);
	draw(&te, r, &st, true);
	ok((num_rects >= 1) && rect_is(0, 100.0f, 53.0f, 39.0f, 14.0f) && (2 == rect_colors[0].r), "the selection behind its text");
	draw(&te, r, &st, false);
	ok((0 == num_rects) && (4 == num_glyphs), "a field without the keyboard: the text, no caret and no selection");
	key_down[KEY_LEFT_SHIFT] = true;
	tap(&te, &st, KEY_RIGHT);
	tap(&te, &st, KEY_RIGHT);
	all_up();
	draw(&te, r, &st, true);
	ok((num_rects >= 1) && rect_is(0, 115.0f, 53.0f, 24.0f, 14.0f) && (2 == rect_colors[0].r), "a selection inside the line: from its first character to its last");

	// A line longer than its box is scrolled to the caret, and only what is in the box is drawn.
	text_edit_set(&te, "0123456789012345678901234567890123456789");
	tap(&te, &st, KEY_END);
	draw(&te, r, &st, true);
	ok(near(te.scroll_x, 200.0f) && (21 == num_glyphs) && glyph_is(0, '9', 90.0f, 55.0f) && glyph_is(20, '9', 290.0f, 55.0f), "a long line: its end, and no more than fits");
	ok(rect_is(0, 300.0f, 54.0f, 2.0f, 12.0f), "the caret at the edge of the box");

	// Lines from the top of the box, the selection over a line break, and where in the text the box is.
	text_edit_init(&te, 100, TEXT_EDIT_MULTILINE);
	text_edit_set(&te, "aaaa bbbb\ncc");
	tap(&te, &st, KEY_END);
	draw(&te, box, &st, true);
	ok(1 == te.scroll_line, "three lines in a box of two: the last two are shown");
	ok((6 == num_glyphs) && glyph_is(0, 'b', 100.0f, 51.75f) && glyph_is(3, 'b', 130.0f, 51.75f) && glyph_is(4, 'c', 100.0f, 65.25f), "the lines that are shown, one under the other");
	ok((2 == num_rects) && rect_is(0, 120.0f, 64.25f, 2.0f, 12.0f) && rect_is(1, 197.0f, 63.333f, 3.0f, 26.667f) && (89 == rect_colors[1].a),
		"the caret on its line, and a bar for where the box is in the text");
	key_down[KEY_LEFT_CONTROL] = true;
	tap(&te, &st, KEY_A);
	all_up();
	draw(&te, box, &st, true);
	ok((num_rects >= 2) && rect_is(0, 100.0f, 50.0f, 45.0f, 13.5f) && rect_is(1, 100.0f, 63.5f, 20.0f, 13.5f), "a selection over a line break: the lines, and the break");
}

void test_text_field(int *checks_out, int *failed_out)
{
	printf("=== Text Field ===\n");
	test_keys();
	test_repeat();
	test_mouse();
	test_draw();
	*checks_out += checks;
	*failed_out += failed;
}
