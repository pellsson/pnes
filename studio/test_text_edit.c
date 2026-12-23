#include <text_edit.h>

#include <stdio.h>
#include <string.h>

// The text field, as text_field drives it: keys, characters, pastes and clicks in, the text, the caret, the
// selection and the lines out. Nothing of it needs a window.

#define K(name)	TEXT_EDIT_KEY_##name
#define SHIFT	TEXT_EDIT_SHIFT
#define CTRL	TEXT_EDIT_CTRL

#define FUZZ_OPS	20000
#define SEEN_SIZE	(1u << 17)

void test_text_edit(int *checks_out, int *failed_out);

static int checks = 0;
static int failed = 0;
static char clip[4096];
static u64 seen[SEEN_SIZE];

static void ok(bool cond, const char *what)
{
	++checks;
	if(!cond)
	{
		++failed;
		printf("  FAIL: %s\n", what);
	}
}

// The field as one string: | is the caret, ^ the other end of a selection, / a line break.
static void is(const text_edit_t *te, const char *want, const char *what)
{
	char got[(TEXT_EDIT_CAP * 2) + 4];
	u32 n = 0;
	for(u32 i = 0; i <= te->len; ++i)
	{
		if((i == te->anchor) && (te->anchor != te->caret))
		{
			got[n++] = '^';
		}
		if(i == te->caret)
		{
			got[n++] = '|';
		}
		if(i < te->len)
		{
			got[n++] = ('\n' == te->text[i]) ? '/' : te->text[i];
		}
	}
	got[n] = 0;
	++checks;
	if(0 != strcmp(got, want))
	{
		++failed;
		printf("  FAIL: %s\n    got  %s\n    want %s\n", what, got, want);
	}
}

static void where(const text_edit_t *te, u32 line, float x, const char *what)
{
	float got_x = -1.0f;
	const u32 got = text_edit_caret_at(te, &got_x);
	++checks;
	if((got != line) || (got_x < (x - 0.001f)) || (got_x > (x + 0.001f)))
	{
		++failed;
		printf("  FAIL: %s\n    got  line %u, x %.2f\n    want line %u, x %.2f\n", what, got, got_x, line, x);
	}
}

static const char *clip_get(void)
{
	return clip;
}

static void clip_set(const char *text)
{
	snprintf(clip, sizeof(clip), "%s", text);
}

static void fresh(text_edit_t *te, u32 max_len, u32 flags)
{
	text_edit_init(te, max_len, flags);
	te->clip_get = clip_get;
	te->clip_set = clip_set;
}

static void type(text_edit_t *te, const char *ascii)
{
	for(const char *p = ascii; *p; ++p)
	{
		text_edit_char(te, (u8)*p);
	}
}

static void key(text_edit_t *te, text_edit_key_t k, u32 mods)
{
	text_edit_key(te, k, mods);
}

static void keys(text_edit_t *te, text_edit_key_t k, u32 mods, int times)
{
	for(int i = 0; i < times; ++i)
	{
		text_edit_key(te, k, mods);
	}
}

// Characters that are not all as wide: the narrow ones half, what is far up in Unicode double.
static float uneven(const void *ctx, u32 cp)
{
	(void)ctx;
	if(('i' == cp) || ('l' == cp) || ('.' == cp) || (',' == cp))
	{
		return 0.5f;
	}
	return (cp >= 0x1100) ? 2.0f : 1.0f;
}

static void test_typing(void)
{
	text_edit_t te;
	fresh(&te, 80, 0);
	type(&te, "hello");
	is(&te, "hello|", "typed, the caret after it");
	keys(&te, K(LEFT), 0, 2);
	type(&te, "X");
	is(&te, "helX|lo", "typed in the middle");

	key(&te, K(HOME), 0);
	const u32 rev = te.revision;
	key(&te, K(LEFT), 0);
	key(&te, K(BACKSPACE), 0);
	is(&te, "|helXlo", "nothing is before the start");
	ok(rev == te.revision, "a key that changes nothing is no change");
	key(&te, K(END), 0);
	key(&te, K(RIGHT), 0);
	key(&te, K(DELETE), 0);
	is(&te, "helXlo|", "nothing is after the end");

	key(&te, K(BACKSPACE), 0);
	is(&te, "helXl|", "backspace");
	key(&te, K(HOME), 0);
	key(&te, K(DELETE), 0);
	is(&te, "|elXl", "delete");
	ok((4 == te.len) && (0 == te.text[4]) && (rev != te.revision), "the length, the terminator, the changes counted");
}

static void test_selection(void)
{
	text_edit_t te;
	u32 start = 99;
	fresh(&te, 80, 0);
	type(&te, "hello world");
	keys(&te, K(LEFT), SHIFT, 5);
	is(&te, "hello |world^", "Shift+Left selects");
	ok((5 == text_edit_selection(&te, &start)) && (6 == start), "the selection: its length and its start");
	type(&te, "X");
	is(&te, "hello X|", "typing replaces the selection");
	ok(0 == text_edit_selection(&te, &start), "and leaves none");

	key(&te, K(A), CTRL);
	is(&te, "^hello X|", "Ctrl+A selects all");
	key(&te, K(LEFT), 0);
	is(&te, "|hello X", "Left goes to the start of the selection");
	key(&te, K(A), CTRL);
	key(&te, K(RIGHT), 0);
	is(&te, "hello X|", "Right to its end");

	key(&te, K(HOME), SHIFT);
	is(&te, "|hello X^", "Shift+Home");
	key(&te, K(RIGHT), SHIFT);
	is(&te, "h|ello X^", "Shift+Right moves the caret, not the other end");
	key(&te, K(BACKSPACE), 0);
	is(&te, "h|", "backspace removes the selection");
	type(&te, "abc");
	key(&te, K(LEFT), SHIFT);
	key(&te, K(DELETE), 0);
	is(&te, "hab|", "delete removes the selection");
	key(&te, K(HOME), 0);
	key(&te, K(END), SHIFT);
	is(&te, "^hab|", "Shift+End");
	key(&te, K(HOME), CTRL | SHIFT);
	is(&te, "|hab", "a selection drawn back to where it began is none");
}

static void test_words(void)
{
	static const u32 right[] = { 4, 7, 9, 16, 19, 19 };
	static const u32 left[] = { 16, 9, 7, 4, 0, 0 };
	text_edit_t te;
	bool as_wanted = true;
	fresh(&te, 80, 0);
	type(&te, "foo bar, baz_1  qux");
	key(&te, K(HOME), 0);
	for(u32 i = 0; i < 6; ++i)
	{
		key(&te, K(RIGHT), CTRL);
		as_wanted = as_wanted && (right[i] == te.caret);
	}
	ok(as_wanted, "Ctrl+Right: to the start of each next word, punctuation a word of its own");
	as_wanted = true;
	for(u32 i = 0; i < 6; ++i)
	{
		key(&te, K(LEFT), CTRL);
		as_wanted = as_wanted && (left[i] == te.caret);
	}
	ok(as_wanted, "Ctrl+Left: back the same way");

	key(&te, K(RIGHT), CTRL | SHIFT);
	is(&te, "^foo |bar, baz_1  qux", "Ctrl+Shift+Right selects a word");
	key(&te, K(END), 0);
	key(&te, K(BACKSPACE), CTRL);
	is(&te, "foo bar, baz_1  |", "Ctrl+Backspace removes the word before");
	key(&te, K(BACKSPACE), CTRL);
	is(&te, "foo bar, |", "and the blanks with the word before them");
	key(&te, K(HOME), 0);
	key(&te, K(DELETE), CTRL);
	is(&te, "|bar, ", "Ctrl+Delete removes the word after");
}

static void test_utf8(void)
{
	static const u32 back[] = { 6, 3, 2, 0, 0 };
	text_edit_t te;
	bool as_wanted = true;
	fresh(&te, 80, 0);
	text_edit_char(&te, 0xE5);
	text_edit_char(&te, 'b');
	text_edit_char(&te, 0x2192);
	text_edit_char(&te, 0x1F600);
	ok((10 == te.len) && (0 == memcmp(te.text, "\xC3\xA5" "b" "\xE2\x86\x92" "\xF0\x9F\x98\x80", 11)), "characters of 1, 2, 3 and 4 bytes");
	for(u32 i = 0; i < 5; ++i)
	{
		key(&te, K(LEFT), 0);
		as_wanted = as_wanted && (back[i] == te.caret);
	}
	ok(as_wanted, "Left steps over whole characters");
	key(&te, K(RIGHT), 0);
	ok(2 == te.caret, "and so does Right");
	key(&te, K(END), 0);
	key(&te, K(BACKSPACE), 0);
	ok((6 == te.len) && (6 == te.caret), "backspace removes a whole character");
	key(&te, K(HOME), 0);
	key(&te, K(DELETE), 0);
	ok((4 == te.len) && (0 == strcmp(te.text, "b" "\xE2\x86\x92")), "and so does delete");

	ok(!text_edit_char(&te, 0x1B) && !text_edit_char(&te, 0x7F) && !text_edit_char(&te, 0x85) && !text_edit_char(&te, 0)
		&& !text_edit_char(&te, 0xD800) && !text_edit_char(&te, 0x110000) && (4 == te.len), "control characters and what is no character are not typed");

	fresh(&te, 80, TEXT_EDIT_ASCII);
	ok(!text_edit_char(&te, 0xE5) && (0 == te.len), "an ASCII field takes nothing else typed");
	text_edit_insert(&te, "a" "\xC3\xA5" "b");
	is(&te, "ab|", "nor pasted");

	fresh(&te, 4, 0);
	text_edit_insert(&te, "a" "\xE2\x86\x92" "\xE2\x86\x92");
	ok((4 == te.len) && (0 == strcmp(te.text, "a" "\xE2\x86\x92")), "a character that does not fit whole does not go in");
	fresh(&te, 3, 0);
	type(&te, "ab");
	ok(!text_edit_char(&te, 0x2192) && (2 == te.len), "typed neither");
}

static void test_limits(void)
{
	static char big[TEXT_EDIT_CAP + 2001];
	text_edit_t te;
	fresh(&te, 5, 0);
	type(&te, "abcdefg");
	is(&te, "abcde|", "no more typed than the field holds");
	keys(&te, K(LEFT), SHIFT, 2);
	type(&te, "X");
	is(&te, "abcX|", "what replaces a selection has its room");
	text_edit_insert(&te, "12345");
	is(&te, "abcX1|", "as much of a paste as there is room for");
	key(&te, K(A), CTRL);
	text_edit_insert(&te, "123456789");
	is(&te, "12345|", "a paste over everything");

	memset(big, 'x', sizeof(big) - 1);
	fresh(&te, TEXT_EDIT_CAP + 1000, 0);
	text_edit_insert(&te, big);
	ok(((TEXT_EDIT_CAP - 1) == te.max_len) && ((TEXT_EDIT_CAP - 1) == te.len) && (strlen(te.text) == te.len), "a field is never larger than its buffer");

	fresh(&te, 0, 0);
	type(&te, "a");
	ok(!text_edit_insert(&te, "abc") && (0 == te.len), "a field of nothing takes nothing");
}

static void test_paste(void)
{
	text_edit_t te;
	fresh(&te, 80, TEXT_EDIT_MULTILINE);
	ok(text_edit_insert(&te, "a\r\nb\rc\td\x01" "e\n"), "a paste");
	is(&te, "a/b/c de/|", "line ends of every kind are line breaks, a tab is a space, control characters go");

	fresh(&te, 80, 0);
	text_edit_insert(&te, "a\r\nb\nc\n\r\n");
	is(&te, "a b c|", "one line: line breaks are spaces, those at the end are nothing");

	fresh(&te, 80, 0);
	text_edit_insert(&te, "a\xFF" "b\x80" "c\xC0\x80" "d\xED\xA0\x80" "e\xE2\x86");
	is(&te, "abcde|", "what is not UTF-8 goes: stray bytes, overlong forms, surrogates, a cut off end");

	type(&te, "!");
	key(&te, K(A), CTRL);
	ok(!text_edit_insert(&te, "\x01\x02") && !text_edit_insert(&te, ""), "a paste of nothing that can go in");
	is(&te, "^abcde!|", "leaves the selection as it is");
}

static void test_clipboard(void)
{
	text_edit_t te;
	fresh(&te, 80, 0);
	type(&te, "hello world");
	key(&te, K(LEFT), CTRL | SHIFT);
	clip[0] = 0;
	key(&te, K(C), CTRL);
	ok(0 == strcmp(clip, "world"), "Ctrl+C copies the selection");
	is(&te, "hello |world^", "and leaves it");
	key(&te, K(HOME), 0);
	key(&te, K(V), CTRL);
	is(&te, "world|hello world", "Ctrl+V pastes at the caret");
	key(&te, K(A), CTRL);
	key(&te, K(X), CTRL);
	is(&te, "|", "Ctrl+X cuts");
	ok(0 == strcmp(clip, "worldhello world"), "to the clipboard");
	key(&te, K(INSERT), SHIFT);
	is(&te, "worldhello world|", "Shift+Insert pastes");

	keys(&te, K(LEFT), SHIFT, 5);
	clip_set("x");
	key(&te, K(INSERT), CTRL);
	ok(0 == strcmp(clip, "world"), "Ctrl+Insert copies");
	clip_set("x");
	key(&te, K(DELETE), SHIFT);
	is(&te, "worldhello |", "Shift+Delete cuts");
	ok(0 == strcmp(clip, "world"), "to the clipboard too");

	clip_set("keep");
	key(&te, K(C), CTRL);
	key(&te, K(X), CTRL);
	ok(0 == strcmp(clip, "keep"), "nothing selected: the clipboard is left alone");
	is(&te, "worldhello |", "and so is the text");

	ok(!text_edit_key(&te, K(A), 0) && !text_edit_key(&te, K(C), SHIFT) && !text_edit_key(&te, K(V), 0) && !text_edit_key(&te, K(X), 0)
		&& !text_edit_key(&te, K(Y), 0) && !text_edit_key(&te, K(Z), SHIFT) && !text_edit_key(&te, K(INSERT), 0), "the letters are keys with Ctrl only");

	te.clip_get = NULL;
	te.clip_set = NULL;
	key(&te, K(A), CTRL);
	key(&te, K(X), CTRL);
	key(&te, K(DELETE), SHIFT);
	key(&te, K(V), CTRL);
	is(&te, "^worldhello |", "without a clipboard nothing is cut and nothing pasted");

	fresh(&te, 80, TEXT_EDIT_ASCII);
	clip_set("a" "\xC3\xA5" "\nb\n");
	key(&te, K(V), CTRL);
	is(&te, "a b|", "a paste is cleaned as the field wants it");
}

static int undo_all(text_edit_t *te)
{
	int steps = 0;
	for(;;)
	{
		const u32 rev = te->revision;
		key(te, K(Z), CTRL);
		if(rev == te->revision)
		{
			return steps;
		}
		++steps;
	}
}

static void test_undo(void)
{
	char block[101];
	text_edit_t te;
	fresh(&te, 80, 0);
	type(&te, "hello world");
	key(&te, K(Z), CTRL);
	is(&te, "hello |", "undo takes back a word");
	key(&te, K(Z), CTRL);
	is(&te, "|", "and the one before it");
	key(&te, K(Z), CTRL);
	is(&te, "|", "and then nothing");
	key(&te, K(Y), CTRL);
	is(&te, "hello |", "Ctrl+Y does again");
	key(&te, K(Z), CTRL | SHIFT);
	is(&te, "hello world|", "and so does Ctrl+Shift+Z");
	key(&te, K(Y), CTRL);
	is(&te, "hello world|", "until nothing is left to");

	key(&te, K(Z), CTRL);
	type(&te, "x");
	key(&te, K(Y), CTRL);
	is(&te, "hello x|", "a change after an undo: what was undone is gone");
	key(&te, K(Z), CTRL);
	is(&te, "hello |", "and the change is what is undone");

	fresh(&te, 80, 0);
	type(&te, "abcdef");
	keys(&te, K(BACKSPACE), 0, 3);
	key(&te, K(Z), CTRL);
	is(&te, "abcdef|", "a run of backspaces is one change");
	keys(&te, K(Y), CTRL, 1);
	is(&te, "abc|", "done again as one");

	fresh(&te, 80, 0);
	type(&te, "abcdef");
	key(&te, K(HOME), 0);
	keys(&te, K(DELETE), 0, 2);
	key(&te, K(Z), CTRL);
	is(&te, "|abcdef", "and so is a run of deletes");

	fresh(&te, 80, 0);
	type(&te, "ab");
	key(&te, K(LEFT), 0);
	key(&te, K(RIGHT), 0);
	type(&te, "cd");
	key(&te, K(Z), CTRL);
	is(&te, "ab|", "moving the caret ends a change");

	fresh(&te, 80, 0);
	type(&te, "a");
	key(&te, K(LEFT), 0);
	key(&te, K(RIGHT), 0);
	type(&te, "b");
	key(&te, K(Z), CTRL);
	type(&te, "c");
	key(&te, K(Z), CTRL);
	is(&te, "a|", "what is typed after an undo is a change of its own");
	key(&te, K(Y), CTRL);
	type(&te, "d");
	key(&te, K(Z), CTRL);
	is(&te, "ac|", "and so is what is typed after a redo");

	fresh(&te, 80, 0);
	type(&te, "hello");
	key(&te, K(HOME), SHIFT);
	type(&te, "X");
	key(&te, K(Z), CTRL);
	is(&te, "|hello^", "undo brings the selection back");

	fresh(&te, 80, 0);
	type(&te, "foo bar");
	key(&te, K(BACKSPACE), CTRL);
	key(&te, K(Z), CTRL);
	is(&te, "foo bar|", "a word removed comes back");
	clip_set("PASTE");
	key(&te, K(HOME), SHIFT);
	key(&te, K(V), CTRL);
	is(&te, "PASTE|", "a paste over a selection");
	key(&te, K(Z), CTRL);
	is(&te, "|foo bar^", "is undone in one");

	fresh(&te, 80, TEXT_EDIT_MULTILINE);
	type(&te, "a");
	key(&te, K(ENTER), SHIFT);
	type(&te, "b");
	key(&te, K(Z), CTRL);
	is(&te, "a/|", "a line break is typed like a blank");

	// More changes than are kept: the oldest are forgotten, the others are whole.
	memset(block, 'x', sizeof(block) - 1);
	block[sizeof(block) - 1] = 0;
	fresh(&te, 1000, 0);
	for(int i = 0; i < 300; ++i)
	{
		text_edit_insert(&te, block);
		key(&te, K(A), CTRL);
		key(&te, K(BACKSPACE), 0);
	}
	const int steps = undo_all(&te);
	// A change is its record (seven numbers), the text it took out or put in, and its size once more.
	ok((int)(TEXT_EDIT_UNDO_SIZE / ((7 * sizeof(u32)) + (sizeof(block) - 1) + sizeof(u32))) == steps, "as many changes are kept as there is room for");
	ok((0 == te.len) && (0 == te.undo_at), "and they are undone to the last");
	keys(&te, K(Y), CTRL, steps);
	ok((0 == te.len) && (te.undo_at == te.undo_end), "and done again");
	keys(&te, K(Z), CTRL, 1);
	ok((100 == te.len) && (0 == strcmp(te.text, block)), "each of them whole");
}

static void test_lines(void)
{
	text_edit_t te;
	text_edit_line_t line;
	fresh(&te, 200, TEXT_EDIT_MULTILINE);
	type(&te, "hello world foo");
	ok(1 == text_edit_lines(&te), "no box yet: nothing wraps");
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	ok(2 == text_edit_lines(&te), "a line wraps at the edge");
	ok(text_edit_line_at(&te, 0, &line) && (0 == line.start) && (6 == line.end) && (6 == line.next) && !line.hard, "between two words");
	ok(!text_edit_line_at(&te, 6, &line) && (15 == line.end) && (15 == line.next), "the last line");
	where(&te, 1, 9.0f, "the caret is on the second line");

	key(&te, K(UP), 0);
	ok((6 == te.caret) && te.caret_eol, "Up, to a shorter line: to its end");
	where(&te, 0, 6.0f, "which is on the upper line");
	key(&te, K(DOWN), 0);
	where(&te, 1, 9.0f, "Down again: to the column it came from");
	key(&te, K(HOME), 0);
	ok((6 == te.caret) && !te.caret_eol, "Home on a wrapped line");
	where(&te, 1, 0.0f, "is the start of that line");
	key(&te, K(UP), 0);
	where(&te, 0, 0.0f, "Up from there");
	key(&te, K(END), 0);
	where(&te, 0, 6.0f, "End on a wrapped line is its end");
	type(&te, "X");
	is(&te, "hello X|world foo", "and typing there is typing after it");
	where(&te, 1, 1.0f, "on the line the text is then on");

	key(&te, K(UP), 0);
	key(&te, K(UP), 0);
	is(&te, "|hello Xworld foo", "Up on the first line: to the start");
	key(&te, K(DOWN), SHIFT);
	is(&te, "^hello |Xworld foo", "Shift+Down selects a line");
	key(&te, K(DOWN), 0);
	key(&te, K(DOWN), 0);
	is(&te, "hello Xworld foo|", "Down on the last line: to the end");

	text_edit_layout(&te, 5.0f, 3.0f, 1.0f);
	ok(3 == text_edit_lines(&te), "a narrower box: more lines");
	text_edit_layout(&te, 100.0f, 3.0f, 1.0f);
	ok(1 == text_edit_lines(&te), "a wider one: fewer");

	// The column is kept over a line that is too short for it.
	fresh(&te, 200, TEXT_EDIT_MULTILINE);
	text_edit_layout(&te, 20.0f, 3.0f, 1.0f);
	text_edit_insert(&te, "abcdef\nab\nabcdef");
	ok(3 == text_edit_lines(&te), "line breaks");
	key(&te, K(HOME), CTRL);
	key(&te, K(END), 0);
	key(&te, K(DOWN), 0);
	is(&te, "abcdef/ab|/abcdef", "Down to a short line");
	key(&te, K(DOWN), 0);
	is(&te, "abcdef/ab/abcdef|", "and on: the column of before");
	key(&te, K(LEFT), 0);
	keys(&te, K(UP), 0, 2);
	is(&te, "abcde|f/ab/abcdef", "Left gives a new column to keep");

	fresh(&te, 200, TEXT_EDIT_MULTILINE);
	text_edit_layout(&te, 20.0f, 3.0f, 1.0f);
	text_edit_insert(&te, "ab\n\ncd");
	ok(text_edit_line_at(&te, 0, &line) && line.hard && (2 == line.end) && (3 == line.next), "a line that ends in a line break");
	ok(text_edit_line_at(&te, 3, &line) && line.hard && (3 == line.end) && (4 == line.next), "an empty line");
	keys(&te, K(LEFT), 0, 3);
	where(&te, 1, 0.0f, "the caret on an empty line");
	text_edit_set(&te, "ab\n");
	ok(2 == text_edit_lines(&te), "a line break at the end starts a line");
	where(&te, 1, 0.0f, "which the caret is on");

	// A word longer than the box breaks where it has to, and a place is then two: the end of the upper line and
	// the start of the lower.
	fresh(&te, 200, TEXT_EDIT_MULTILINE);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	text_edit_insert(&te, "abcdefghijklmno");
	ok(text_edit_line_at(&te, 0, &line) && (10 == line.end) && (10 == line.next) && !line.hard, "a long word breaks at the edge");
	key(&te, K(HOME), CTRL);
	key(&te, K(END), 0);
	ok(10 == te.caret, "End");
	where(&te, 0, 10.0f, "is at the end of the upper line");
	key(&te, K(DOWN), 0);
	where(&te, 1, 5.0f, "Down from the end of a line");
	key(&te, K(HOME), 0);
	ok(10 == te.caret, "Home");
	where(&te, 1, 0.0f, "is at the start of the lower line");
	key(&te, K(RIGHT), 0);
	where(&te, 1, 1.0f, "Right from there");

	// A space at the edge hangs over it.
	text_edit_set(&te, "abcdefghij klm");
	ok(text_edit_line_at(&te, 0, &line) && (11 == line.end) && (11 == line.next) && (2 == text_edit_lines(&te)), "a space over the edge stays on its line");
	text_edit_set(&te, "abcdefghij ");
	ok(1 == text_edit_lines(&te), "and starts no line when nothing follows");
	where(&te, 0, 11.0f, "the caret after it");
	text_edit_set(&te, "abcdefghij \nx");
	ok(text_edit_line_at(&te, 0, &line) && line.hard && (11 == line.end) && (12 == line.next) && (2 == text_edit_lines(&te)), "nor an empty one before a line break");
	text_edit_set(&te, "abcdefghij  k");
	ok(text_edit_line_at(&te, 0, &line) && (11 == line.next) && !text_edit_line_at(&te, 11, &line) && (13 == line.end), "a second space is on the next line");
}

static void ten_lines(text_edit_t *te)
{
	fresh(te, 200, TEXT_EDIT_MULTILINE);
	text_edit_layout(te, 10.0f, 3.0f, 1.0f);
	text_edit_insert(te, "0\n1\n2\n3\n4\n5\n6\n7\n8\n9");
	text_edit_layout(te, 10.0f, 3.0f, 1.0f);
}

static void test_scrolling(void)
{
	static const u32 down_caret[] = { 6, 12, 18, 19 };
	static const u32 down_scroll[] = { 1, 4, 7, 7 };
	static const u32 up_caret[] = { 13, 7, 1, 0 };
	static const u32 up_scroll[] = { 6, 3, 0, 0 };
	text_edit_t te;
	bool as_wanted = true;

	ten_lines(&te);
	ok((10 == text_edit_lines(&te)) && (7 == te.scroll_line), "more lines than the box shows: the last ones are shown");
	key(&te, K(HOME), CTRL);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	ok(0 == te.scroll_line, "Ctrl+Home scrolls to the top");
	for(u32 i = 0; i < 4; ++i)
	{
		key(&te, K(PAGE_DOWN), 0);
		text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
		as_wanted = as_wanted && (down_caret[i] == te.caret) && (down_scroll[i] == te.scroll_line);
	}
	ok(as_wanted, "Page Down: a box of lines at a time, then the end");
	as_wanted = true;
	for(u32 i = 0; i < 4; ++i)
	{
		key(&te, K(PAGE_UP), 0);
		text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
		as_wanted = as_wanted && (up_caret[i] == te.caret) && (up_scroll[i] == te.scroll_line);
	}
	ok(as_wanted, "Page Up: back on the column it was on, then the start");
	key(&te, K(PAGE_DOWN), SHIFT);
	is(&te, "^0/1/2/|3/4/5/6/7/8/9", "Shift+Page Down selects");

	key(&te, K(END), CTRL);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	text_edit_wheel(&te, -100);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	ok((0 == te.scroll_line) && (19 == te.caret), "the wheel scrolls and leaves the caret");
	text_edit_wheel(&te, 2);
	ok(2 == te.scroll_line, "by lines");
	text_edit_wheel(&te, 100);
	ok(7 == te.scroll_line, "and not past the end");
	text_edit_wheel(&te, -100);
	type(&te, "!");
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	ok(7 == te.scroll_line, "typing scrolls back to the caret");
	key(&te, K(A), CTRL);
	key(&te, K(BACKSPACE), 0);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	ok(0 == te.scroll_line, "less text than the box: nothing is scrolled");

	// One line scrolls sideways.
	fresh(&te, 200, 0);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	type(&te, "0123456789012345678901234");
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	ok(15.0f == te.scroll_x, "a line longer than the box: its end is shown");
	key(&te, K(HOME), 0);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	ok(0.0f == te.scroll_x, "Home scrolls to its start");
	key(&te, K(END), 0);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	keys(&te, K(LEFT), 0, 11);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	ok(11.5f == te.scroll_x, "going left out of the box shows some of what is before the caret");
	key(&te, K(END), 0);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	keys(&te, K(BACKSPACE), 0, 10);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	ok(5.0f == te.scroll_x, "a line that gets shorter is pulled back into the box");
	key(&te, K(A), CTRL);
	key(&te, K(BACKSPACE), 0);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	ok(0.0f == te.scroll_x, "and an empty one is not scrolled");
}

static void test_mouse(void)
{
	text_edit_t te;
	fresh(&te, 200, TEXT_EDIT_MULTILINE);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	type(&te, "hello world foo");

	text_edit_click(&te, 2.2f, 0.5f, 0, 1000);
	is(&te, "he|llo world foo", "a click puts the caret between two characters");
	text_edit_click(&te, 2.6f, 0.5f, 0, 2000);
	is(&te, "hel|lo world foo", "the nearer of the two sides");
	text_edit_click(&te, 50.0f, 0.5f, 0, 3000);
	ok(6 == te.caret, "a click right of a line");
	where(&te, 0, 6.0f, "is at the end of that line");
	text_edit_click(&te, 3.0f, 1.5f, 0, 4000);
	is(&te, "hello wor|ld foo", "a click on the second line");
	text_edit_click(&te, 3.0f, 10.0f, 0, 5000);
	is(&te, "hello wor|ld foo", "one below the text is on the last line");
	text_edit_click(&te, -5.0f, -5.0f, 0, 6000);
	is(&te, "|hello world foo", "one above and left of it is at the start");

	text_edit_click(&te, 1.0f, 0.5f, 0, 7000);
	text_edit_click(&te, 3.0f, 1.5f, SHIFT, 8000);
	is(&te, "h^ello wor|ld foo", "Shift+click selects to where it is");

	text_edit_click(&te, 1.0f, 0.5f, 0, 9000);
	text_edit_drag(&te, 4.0f, 0.5f);
	is(&te, "h^ell|o world foo", "a drag selects");
	text_edit_drag(&te, 2.0f, 1.5f);
	is(&te, "h^ello wo|rld foo", "over lines");
	text_edit_drag(&te, 0.2f, 0.5f);
	is(&te, "|h^ello world foo", "and backwards");

	text_edit_click(&te, 2.2f, 1.5f, 0, 10000);
	text_edit_click(&te, 2.2f, 1.5f, 0, 10100);
	is(&te, "hello ^world| foo", "a double click selects the word");
	text_edit_drag(&te, 1.0f, 0.5f);
	is(&te, "|hello world^ foo", "dragged from there: by words, the clicked one stays selected");
	text_edit_drag(&te, 8.9f, 1.5f);
	is(&te, "hello ^world foo|", "to either side");
	text_edit_drag(&te, 3.2f, 1.5f);
	is(&te, "hello ^world| foo", "and back to the word alone");
	text_edit_click(&te, 2.2f, 1.5f, 0, 10200);
	is(&te, "^hello world foo|", "a third click selects the line");
	text_edit_click(&te, 2.2f, 1.5f, 0, 10300);
	is(&te, "hello wo|rld foo", "a fourth is a click again");

	text_edit_click(&te, 2.2f, 1.5f, 0, 20000);
	text_edit_click(&te, 2.2f, 1.5f, 0, 20500);
	is(&te, "hello wo|rld foo", "two slow clicks are two clicks");
	text_edit_click(&te, 2.2f, 1.5f, 0, 30000);
	text_edit_click(&te, 8.2f, 1.5f, 0, 30100);
	is(&te, "hello world fo|o", "and so are two in different places");

	fresh(&te, 200, 0);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	type(&te, "a  b");
	text_edit_click(&te, 1.5f, 0.5f, 0, 1000);
	text_edit_click(&te, 1.5f, 0.5f, 0, 1100);
	is(&te, "a^  |b", "a double click between two words selects the spaces");
	text_edit_click(&te, 1.5f, 0.5f, 0, 1200);
	is(&te, "^a  b|", "a third click in a field of one line selects all");

	fresh(&te, 200, TEXT_EDIT_MULTILINE);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	text_edit_insert(&te, "ab\n\ncd");
	text_edit_click(&te, 0.5f, 1.5f, 0, 1000);
	text_edit_click(&te, 0.5f, 1.5f, 0, 1100);
	is(&te, "ab/|/cd", "a double click on an empty line selects nothing");
	text_edit_set(&te, "ab\ncd\nef");
	text_edit_click(&te, 0.4f, 1.5f, 0, 2000);
	text_edit_click(&te, 0.4f, 1.5f, 0, 2100);
	text_edit_click(&te, 0.4f, 1.5f, 0, 2200);
	is(&te, "ab/^cd|/ef", "a third click selects the line without its line break");

	// Characters of different widths.
	fresh(&te, 200, 0);
	te.advance = uneven;
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	type(&te, "illy");
	text_edit_click(&te, 1.2f, 0.5f, 0, 1000);
	is(&te, "il|ly", "a click among narrow characters");
	key(&te, K(RIGHT), 0);
	where(&te, 0, 1.5f, "the caret is as far in as they are wide");

	// What is scrolled out is clicked where it is.
	fresh(&te, 200, 0);
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	type(&te, "0123456789012345678901234");
	text_edit_layout(&te, 10.0f, 1.0f, 1.0f);
	text_edit_click(&te, 0.4f, 0.5f, 0, 1000);
	ok(15 == te.caret, "a click in a line that is scrolled");
	text_edit_click(&te, 9.6f, 0.5f, 0, 2000);
	ok(25 == te.caret, "and at its end");

	ten_lines(&te);
	text_edit_click(&te, 0.2f, 0.5f, 0, 1000);
	ok(14 == te.caret, "a click in lines that are scrolled");
	text_edit_drag(&te, 0.2f, -1.0f);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	ok((12 == te.caret) && (14 == te.anchor) && (6 == te.scroll_line), "a drag above the box scrolls a line up");
	text_edit_drag(&te, 0.2f, 3.5f);
	text_edit_layout(&te, 10.0f, 3.0f, 1.0f);
	ok((18 == te.caret) && (7 == te.scroll_line), "and one below it a line down");
}

static void test_flags(void)
{
	text_edit_t te;
	fresh(&te, 80, TEXT_EDIT_ASCII | TEXT_EDIT_FILTER);
	type(&te, "abc");
	ok(!text_edit_key(&te, K(HOME), 0) && !text_edit_key(&te, K(END), 0) && !text_edit_key(&te, K(HOME), CTRL), "a filter leaves Home and End to its list");
	is(&te, "abc|", "and does not move for them");
	ok(text_edit_key(&te, K(HOME), SHIFT), "but not with Shift");
	is(&te, "|abc^", "which selects");
	ok(!text_edit_key(&te, K(UP), 0) && !text_edit_key(&te, K(DOWN), SHIFT) && !text_edit_key(&te, K(PAGE_UP), 0) && !text_edit_key(&te, K(PAGE_DOWN), 0)
		&& !text_edit_key(&te, K(ENTER), 0) && !text_edit_key(&te, K(ENTER), SHIFT), "one line: up, down and Enter are not its keys");
	is(&te, "|abc^", "and change nothing");

	fresh(&te, 80, TEXT_EDIT_MULTILINE);
	type(&te, "ab");
	ok(!text_edit_key(&te, K(ENTER), 0) && !text_edit_key(&te, K(ENTER), CTRL), "many lines: Enter alone is still the caller's");
	ok(text_edit_key(&te, K(ENTER), SHIFT), "Shift+Enter is the field's");
	is(&te, "ab/|", "a line break");
	ok(text_edit_key(&te, K(UP), 0) && text_edit_key(&te, K(PAGE_DOWN), 0), "and so are up and down");
}

static void test_set(void)
{
	text_edit_t te;
	fresh(&te, 6, 0);
	type(&te, "old");
	const u32 rev = te.revision;
	text_edit_set(&te, "abc");
	is(&te, "abc|", "set: the text, the caret after it");
	ok(rev != te.revision, "it is a change");
	key(&te, K(Z), CTRL);
	is(&te, "abc|", "that is not undone");
	text_edit_set(&te, te.text + 1);
	is(&te, "bc|", "set from the field's own text");
	text_edit_set(&te, "a\nb" "\x01" "cdefgh");
	is(&te, "a bcde|", "what is set is cleaned and cut like a paste");
	text_edit_set(&te, "");
	is(&te, "|", "set to nothing");
}

static u32 rnd(u64 *state, u32 below)
{
	*state ^= *state << 13;
	*state ^= *state >> 7;
	*state ^= *state << 17;
	return (u32)((*state >> 16) % below);
}

static u64 text_hash(const char *text)
{
	u64 h = 1469598103934665603ull;
	for(const char *p = text; *p; ++p)
	{
		h = (h ^ (u8)*p) * 1099511628211ull;
	}
	return h | 1;
}

static bool seen_text(const char *text, bool add)
{
	const u64 h = text_hash(text);
	u32 at = (u32)(h >> 20) & (SEEN_SIZE - 1);
	while(seen[at] && (h != seen[at]))
	{
		at = (at + 1) & (SEEN_SIZE - 1);
	}
	const bool was = (h == seen[at]);
	if(add)
	{
		seen[at] = h;
	}
	return was;
}

static u32 get32(const u8 *p)
{
	u32 v;
	memcpy(&v, p, sizeof(v));
	return v;
}

// What holds of a field whatever was done to it. NULL, or what does not hold.
static const char *broken(const text_edit_t *te)
{
	const bool multi = 0 != (te->flags & TEXT_EDIT_MULTILINE);
	text_edit_line_t line;
	float x = 0.0f;
	u32 at = 0, count = 0;
	bool more, on_change = (0 == te->undo_at);

	if((strlen(te->text) != te->len) || (te->len > te->max_len))
	{
		return "the length";
	}
	if((te->caret > te->len) || (te->anchor > te->len) || (0x80 == ((u8)te->text[te->caret] & 0xC0)) || (0x80 == ((u8)te->text[te->anchor] & 0xC0)))
	{
		return "the caret or the selection: outside the text or inside a character";
	}
	for(u32 i = 0, n; i < te->len; i += n)
	{
		const u8 lead = (u8)te->text[i];
		u32 cp = lead;
		n = (lead < 0x80) ? 1 : ((0xC0 == (lead & 0xE0)) ? 2 : ((0xE0 == (lead & 0xF0)) ? 3 : ((0xF0 == (lead & 0xF8)) ? 4 : 0)));
		if((0 == n) || ((i + n) > te->len))
		{
			return "not UTF-8: a lead byte";
		}
		if(n > 1)
		{
			cp = lead & (0x7Fu >> n);
		}
		for(u32 k = 1; k < n; ++k)
		{
			if(0x80 != ((u8)te->text[i + k] & 0xC0))
			{
				return "not UTF-8: a byte that should continue";
			}
			cp = (cp << 6) | ((u8)te->text[i + k] & 0x3Fu);
		}
		if(((2 == n) && (cp < 0x80)) || ((3 == n) && (cp < 0x800)) || ((4 == n) && (cp < 0x10000)) || (cp > 0x10FFFF) || ((cp >= 0xD800) && (cp <= 0xDFFF)))
		{
			return "not UTF-8: no character";
		}
		if(('\n' == cp) ? !multi : ((cp < 0x20) || ((cp >= 0x7F) && (cp < 0xA0))))
		{
			return "a character the field does not take";
		}
		if((cp > 0x7E) && (0 != (te->flags & TEXT_EDIT_ASCII)))
		{
			return "not ASCII in an ASCII field";
		}
	}

	while(at < te->undo_end)
	{
		if((at + 32) > te->undo_end)
		{
			return "undo: a change cut short";
		}
		const u32 size = get32(te->undo + at);
		if((size < 32) || ((at + size) > te->undo_end) || (size != get32(te->undo + at + size - 4)))
		{
			return "undo: the size of a change";
		}
		if(size != (32 + get32(te->undo + at + 8) + get32(te->undo + at + 12)))
		{
			return "undo: what a change holds";
		}
		at += size;
		on_change = on_change || (at == te->undo_at);
	}
	if(!on_change || (te->undo_at > te->undo_end) || (te->undo_end > TEXT_EDIT_UNDO_SIZE))
	{
		return "undo: where it is";
	}

	at = 0;
	do
	{
		more = text_edit_line_at(te, at, &line);
		if((line.start != at) || (line.end < at) || (line.end > te->len) || (++count > (te->len + 1)))
		{
			return "a line: where it is";
		}
		if(line.hard ? (!more || ('\n' != te->text[line.end]) || (line.next != (line.end + 1))) : (line.next != line.end))
		{
			return "a line: where the next one starts";
		}
		if(more ? (line.next <= at) : (line.end != te->len))
		{
			return "a line: the text is not all on lines";
		}
		if(multi && (te->view_w > 0.0f))
		{
			// It fits the box, but for a space that hangs over the edge and a character wider than the box.
			const u32 end = ((line.end > at) && (' ' == te->text[line.end - 1])) ? (line.end - 1) : line.end;
			u32 chars = 0;
			for(u32 i = at; i < end; ++i)
			{
				chars += (0x80 != ((u8)te->text[i] & 0xC0)) ? 1 : 0;
			}
			if((chars > 1) && (text_edit_line_x(te, &line, end) > (te->view_w + 0.001f)))
			{
				return "a line: wider than the box";
			}
		}
		at = line.next;
	}
	while(more);
	if((count != text_edit_lines(te)) || (text_edit_caret_at(te, &x) >= count) || (x < 0.0f))
	{
		return "the lines counted, or the line of the caret";
	}
	return NULL;
}

// What a character typed is to the field: itself, a space for a tab, or nothing.
static u32 let_in(u32 cp, u32 flags)
{
	if('\t' == cp)
	{
		return ' ';
	}
	if(('\n' == cp) || ('\r' == cp))
	{
		return (0 != (flags & TEXT_EDIT_MULTILINE)) ? '\n' : 0;
	}
	if((cp < 0x20) || ((cp >= 0x7F) && (cp < 0xA0)) || (cp > 0x10FFFF) || ((cp >= 0xD800) && (cp <= 0xDFFF)))
	{
		return 0;
	}
	return ((cp > 0x7E) && (0 != (flags & TEXT_EDIT_ASCII))) ? 0 : cp;
}

static u32 encode(u32 cp, char *out)
{
	if(cp < 0x80)
	{
		out[0] = (char)cp;
		return 1;
	}
	const u32 n = (cp < 0x800) ? 2 : ((cp < 0x10000) ? 3 : 4);
	for(u32 i = n - 1; i > 0; --i)
	{
		out[i] = (char)(0x80 | (cp & 0x3F));
		cp >>= 6;
	}
	out[0] = (char)((0xF00u >> n) | cp);
	return n;
}

// Random keys, characters, pastes and clicks, in fields of every kind. After each of them the field is whole,
// the text is what the plainest way of doing the same gives, and undo only ever goes to a text that was there.
static void fuzz(u64 seed, u32 max_len, u32 flags, const char *what)
{
	static const u32 typed[] = { 'a', 'b', 'Z', '0', '_', ' ', ' ', '.', ',', 'i', '\n', '\r', '\t', 0xE5, 0x2192, 0x1F600, 0x1B, 0x7F, 0x9F, 0xD800, 0x110000, 0 };
	static const char *const pasted[] = {
		"", "x", "two words", "line one\nline two\r\nline three\n", "a\tb", "    ", "a.b,c;d",
		"\xC3\xA5\xC3\xA4\xC3\xB6 \xE2\x86\x92 \xF0\x9F\x98\x80", "bad \xFF\xC0\x80 \xED\xA0\x80 \xE2\x86",
		"a text that is long enough to wrap a few times in a box that is not wide, and then some more of it to get it to scroll as well",
		"0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
	};
	static text_edit_t te;
	char pre[TEXT_EDIT_CAP], enc[4], did[96];
	const char *why = NULL;
	u64 state = seed, now = 1000;
	u32 n = 0;

	memset(seen, 0, sizeof(seen));
	fresh(&te, max_len, flags);
	text_edit_layout(&te, 12.0f, 4.0f, 1.0f);
	seen_text("", true);
	for(; (n < FUZZ_OPS) && !why; ++n)
	{
		u32 start;
		const u32 sel = text_edit_selection(&te, &start);
		const u32 pre_len = te.len, pre_caret = te.caret, rev = te.revision, undone = te.undo_at;
		const u32 op = rnd(&state, 100);
		float w = te.view_w, h = te.view_h;
		memcpy(pre, te.text, te.len + 1);
		did[0] = 0;

		if(op < 30)
		{
			const u32 cp = typed[rnd(&state, (u32)(sizeof(typed) / sizeof(typed[0])))];
			const u32 in = let_in(cp, flags);
			const u32 size = in ? encode(in, enc) : 0;
			const bool fits = in && ((pre_len - sel + size) <= te.max_len);
			const bool took = text_edit_char(&te, cp);
			snprintf(did, sizeof(did), "character %X", cp);
			if(took != fits)
			{
				why = "a character: taken or not";
			}
			else if(took && ((te.len != (pre_len - sel + size)) || (0 != memcmp(te.text, pre, start)) || (0 != memcmp(te.text + start, enc, size))
				|| (0 != strcmp(te.text + start + size, pre + start + sel)) || (te.caret != (start + size)) || (te.anchor != te.caret)))
			{
				why = "a character: the text after it";
			}
			else if(!took && (rev != te.revision))
			{
				why = "a character not taken changed the text";
			}
		}
		else if(op < 70)
		{
			const text_edit_key_t k = (text_edit_key_t)(1 + rnd(&state, 18));
			const u32 mods = rnd(&state, 4);
			const bool plain = (K(LEFT) == k) || (K(RIGHT) == k) || (K(UP) == k) || (K(DOWN) == k) || (K(HOME) == k) || (K(END) == k)
				|| (K(PAGE_UP) == k) || (K(PAGE_DOWN) == k) || (K(A) == k) || (K(C) == k);
			const bool again = (0 != (mods & CTRL)) && ((K(Z) == k) || (K(Y) == k));
			text_edit_key(&te, k, mods);
			snprintf(did, sizeof(did), "key %d with %u", (int)k, mods);
			if(plain && (rev != te.revision))
			{
				why = "a key that moves changed the text";
			}
			else if(again && !seen_text(te.text, false))
			{
				why = "undo or redo: a text that never was";
			}
			else if(((K(BACKSPACE) == k) && (0 == (mods & CTRL))) || ((K(DELETE) == k) && (0 == mods)))
			{
				u32 from = start, to = start + sel;
				if((0 == sel) && (K(BACKSPACE) == k) && (pre_caret > 0))
				{
					for(from = pre_caret - 1; (from > 0) && (0x80 == ((u8)pre[from] & 0xC0)); --from)
					{
					}
				}
				else if((0 == sel) && (K(DELETE) == k) && (pre_caret < pre_len))
				{
					for(to = pre_caret + 1; 0x80 == ((u8)pre[to] & 0xC0); ++to)
					{
					}
				}
				if((te.len != (pre_len - (to - from))) || (0 != memcmp(te.text, pre, from)) || (0 != strcmp(te.text + from, pre + to)) || (te.caret != from) || (te.anchor != from))
				{
					why = "backspace or delete: the text after it";
				}
			}
		}
		else if(op < 78)
		{
			const char *text = pasted[rnd(&state, (u32)(sizeof(pasted) / sizeof(pasted[0])))];
			const bool took = text_edit_insert(&te, text);
			const u32 tail = pre_len - start - sel;
			snprintf(did, sizeof(did), "paste of %.40s", text);
			if(took ? ((te.len < tail) || (0 != memcmp(te.text, pre, start)) || (0 != strcmp(te.text + te.len - tail, pre + start + sel)) || (te.caret != (te.len - tail)))
				: (rev != te.revision))
			{
				why = "a paste: the text around it";
			}
		}
		else if(op < 92)
		{
			const float x = ((float)rnd(&state, 400) * 0.1f) - 5.0f;
			const float y = ((float)rnd(&state, 120) * 0.1f) - 3.0f;
			if(op < 86)
			{
				now += rnd(&state, 600);
				text_edit_click(&te, rnd(&state, 3) ? x : te.click_x, rnd(&state, 3) ? y : te.click_y, rnd(&state, 4) ? 0 : SHIFT, now);
				snprintf(did, sizeof(did), "click");
			}
			else
			{
				text_edit_drag(&te, x, y);
				snprintf(did, sizeof(did), "drag");
			}
			if(rev != te.revision)
			{
				why = "the mouse changed the text";
			}
		}
		else if(op < 94)
		{
			text_edit_wheel(&te, (s32)rnd(&state, 11) - 5);
			snprintf(did, sizeof(did), "wheel");
		}
		else if(op < 97)
		{
			w = (float)rnd(&state, 31);
			h = (float)(1 + rnd(&state, 8));
			snprintf(did, sizeof(did), "box of %.0f by %.0f", w, h);
		}
		else if(op < 98)
		{
			te.advance = te.advance ? NULL : uneven;
			te.reveal = true;
			snprintf(did, sizeof(did), "other widths");
		}
		else if(op < 99)
		{
			// All the way back and all the way forth is where it was.
			int back = 0, forth = 0;
			snprintf(did, sizeof(did), "undo all, redo all");
			for(;;)
			{
				const u32 was = te.revision;
				key(&te, K(Z), CTRL);
				if(was == te.revision)
				{
					break;
				}
				++back;
				if(!seen_text(te.text, false) || broken(&te))
				{
					why = "undo all: a text that never was, or a field not whole";
					break;
				}
			}
			for(; !why && (forth < back); ++forth)
			{
				const u32 was = te.revision;
				key(&te, K(Y), CTRL);
				if(was == te.revision)
				{
					why = "redo all: fewer than were undone";
				}
			}
			if(!why && ((0 != strcmp(te.text, pre)) || (undone != te.undo_at)))
			{
				why = "undo all, redo all: not where it was";
			}
		}
		else
		{
			text_edit_set(&te, pasted[rnd(&state, (u32)(sizeof(pasted) / sizeof(pasted[0])))]);
			snprintf(did, sizeof(did), "set");
		}

		// A frame: the box is laid out, and a caret that moved is in it.
		const bool reveal = te.reveal || (w != te.view_w) || (h != te.view_h);
		text_edit_layout(&te, w, h, 1.0f);
		seen_text(te.text, true);
		if(!why)
		{
			why = broken(&te);
		}
		if(!why && (0 != (flags & TEXT_EDIT_MULTILINE)))
		{
			float x;
			const u32 all = text_edit_lines(&te), shown = (u32)h, line = text_edit_caret_at(&te, &x);
			if((te.scroll_line > ((all > shown) ? (all - shown) : 0)) || (reveal && ((line < te.scroll_line) || (line >= (te.scroll_line + shown)))))
			{
				why = "the lines scrolled: past the end, or the caret not shown";
			}
		}
		else if(!why)
		{
			float x;
			text_edit_caret_at(&te, &x);
			if((te.scroll_x < 0.0f) || (reveal && ((x < (te.scroll_x - 0.001f)) || (x > (te.scroll_x + w + 0.001f)))))
			{
				why = "the line scrolled: before its start, or the caret not shown";
			}
		}
	}
	++checks;
	if(why)
	{
		++failed;
		printf("  FAIL: %s, after %u steps, the last one: %s\n    %s\n", what, n, did, why);
	}
}

void test_text_edit(int *checks_out, int *failed_out)
{
	printf("=== Text Edit ===\n");
	test_typing();
	test_selection();
	test_words();
	test_utf8();
	test_limits();
	test_paste();
	test_clipboard();
	test_undo();
	test_lines();
	test_scrolling();
	test_mouse();
	test_flags();
	test_set();
	fuzz(0x9E3779B97F4A7C15ull, 60, 0, "random use of a short line");
	fuzz(0xD1B54A32D192ED03ull, TEXT_EDIT_CAP - 1, TEXT_EDIT_MULTILINE, "random use of a text of many lines");
	fuzz(0x2545F4914F6CDD1Dull, 127, TEXT_EDIT_ASCII | TEXT_EDIT_FILTER, "random use of a filter");
	fuzz(0x8CB92BA72F3D8DD7ull, 255, TEXT_EDIT_ASCII, "random use of an ASCII line");
	fuzz(0xABCDEF0123456789ull, 40, TEXT_EDIT_MULTILINE, "random use of a small text of many lines");
	fuzz(0x0123456789ABCDEFull, TEXT_EDIT_CAP - 1, TEXT_EDIT_MULTILINE | TEXT_EDIT_ASCII, "random use of an ASCII text of many lines");
	fuzz(0x6A09E667F3BCC909ull, 5, 0, "random use of a line of five");
	fuzz(0xBB67AE8584CAA73Bull, 0, 0, "random use of a field of nothing");
	*checks_out += checks;
	*failed_out += failed;
}
