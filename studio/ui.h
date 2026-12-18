#ifndef __STUDIO_UI_H_DEF__
#define __STUDIO_UI_H_DEF__

#include <raylib.h>

#include <text_edit.h>

#include "plat.h"

#include <stdbool.h>

// High-contrast TUI palette (matches embedded terminal in term.c)
#define TUI_BG			((Color){ 17, 20, 28, 255 })
#define TUI_PANEL		((Color){ 21, 25, 35, 255 })
#define TUI_SEL_BG		((Color){ 35, 48, 74, 255 })
#define TUI_HOV_BG		((Color){ 28, 36, 54, 255 })
#define TUI_TEXT_SEL	((Color){ 46, 84, 138, 255 })
#define TUI_BUTTON		((Color){ 34, 42, 60, 255 })
#define TUI_BUTTON_EDGE	((Color){ 78, 92, 122, 255 })
#define TUI_BAR_BG		((Color){ 13, 16, 23, 255 })
#define TUI_BORDER		((Color){ 54, 66, 90, 255 })
#define TUI_BORDER_HI	((Color){ 125, 211, 252, 255 })
#define TUI_CYAN		((Color){ 125, 211, 252, 255 })
#define TUI_TEAL		((Color){ 148, 226, 213, 255 })
#define TUI_GREEN		((Color){ 166, 227, 161, 255 })
#define TUI_AMBER		((Color){ 249, 226, 175, 255 })
#define TUI_MAUVE		((Color){ 203, 166, 247, 255 })
#define TUI_RED			((Color){ 243, 139, 168, 255 })
#define TUI_BLUE		((Color){ 137, 180, 250, 255 })
#define TUI_TEXT		((Color){ 226, 232, 240, 255 })
#define TUI_BRIGHT		((Color){ 248, 250, 252, 255 })
#define TUI_MUTED		((Color){ 108, 122, 148, 255 })

#define TUI_FOOTER_H	28.0f

typedef struct tui_hint
{
	const char *key;
	const char *desc;
}
tui_hint_t;

void tui_box(Rectangle r, const char *title, const char *right_title, Color border, Color title_col, Color fill, Font bold);
void tui_hline(float x, float y, float w, Color col);
void tui_badge(float x, float y, const char *text, Color bg, Color fg, Font bold);
// A button: true when it is clicked. Its key is only shown: pressing it is the caller's to see.
bool tui_action(Rectangle r, const char *key, const char *label, Font reg, Font bold, Color accent, bool focused, bool enabled);
// A button for what is on or off, with a switch that shows which. True when it is clicked: flipping it is the caller's.
bool tui_toggle(Rectangle r, const char *label, bool on, Font reg, Font bold, Color accent, bool enabled);
void tui_footer(const tui_hint_t *hints, int count, Font reg, Font bold);
// Something is being waited for: a ring with a part of it going round.
void tui_spinner(Vector2 at, float radius, Color col);
bool tui_key_repeat(int key, u64 *next_ms);
bool tui_mouse_moved(void);

#define PICKER_MAX_ENTRIES 4096
#define PICKER_FILTER_MAX 127

typedef enum ui_picker_result
{
	PICKER_NONE = 0,
	PICKER_SELECTED,
	PICKER_BACK
}
ui_picker_result_t;

typedef struct ui_picker
{
	char cwd[1024];
	plat_dirent_t *entries;
	int num_entries;
	text_edit_t filter;
	int cursor;
	int scroll;
	u64 nav_repeat_ms;
	u64 bs_repeat_ms;
	char selected[1024];
}
ui_picker_t;

void ui_picker_open(ui_picker_t *p, const char *dir);
void ui_picker_free(ui_picker_t *p);
ui_picker_result_t ui_picker_draw(ui_picker_t *p, Rectangle r, const char *title, const char *exts, Font reg, Font bold);

#endif
