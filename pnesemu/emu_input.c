#include "emu_input.h"

#include <raylib.h>

#include <stdio.h>
#include <string.h>

// The first controller on the keyboard as it always was, and on the first pad: B and A where the thumb has them,
// left and below. The second controller on the second pad. Going back and saving are not on a pad until someone
// puts them there: a button pressed by mistake is not to cost the game.
#define PAD_BUTTONS(key_a, key_b, key_select, key_start, key_up, key_down, key_left, key_right, pad) \
	{ key_a, pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN }, \
	{ key_b, pad, GAMEPAD_BUTTON_RIGHT_FACE_LEFT }, \
	{ key_select, pad, GAMEPAD_BUTTON_MIDDLE_LEFT }, \
	{ key_start, pad, GAMEPAD_BUTTON_MIDDLE_RIGHT }, \
	{ key_up, pad, GAMEPAD_BUTTON_LEFT_FACE_UP }, \
	{ key_down, pad, GAMEPAD_BUTTON_LEFT_FACE_DOWN }, \
	{ key_left, pad, GAMEPAD_BUTTON_LEFT_FACE_LEFT }, \
	{ key_right, pad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT }

#define DEFAULTS \
{ \
	PAD_BUTTONS(KEY_X, KEY_Z, KEY_A, KEY_S, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, 0), \
	PAD_BUTTONS(0, 0, 0, 0, 0, 0, 0, 0, 1), \
	{ KEY_SPACE, 0, 0 }, \
	{ KEY_PERIOD, 0, 0 }, \
	{ KEY_COMMA, 0, 0 }, \
	{ KEY_F, 0, 0 }, \
	{ KEY_B, 0, 0 }, \
	{ 0, 0, 0 }, \
	{ 0, 0, 0 } \
}

static const emu_binding_t defaults[EMU_ACTION_COUNT] = DEFAULTS;
emu_binding_t emu_bindings[EMU_ACTION_COUNT] = DEFAULTS;

static const struct
{
	const char *name;
	const char *id;
}
actions[EMU_ACTION_COUNT] = {
	{ "A", "p1_a" },
	{ "B", "p1_b" },
	{ "Select", "p1_select" },
	{ "Start", "p1_start" },
	{ "Up", "p1_up" },
	{ "Down", "p1_down" },
	{ "Left", "p1_left" },
	{ "Right", "p1_right" },
	{ "A", "p2_a" },
	{ "B", "p2_b" },
	{ "Select", "p2_select" },
	{ "Start", "p2_start" },
	{ "Up", "p2_up" },
	{ "Down", "p2_down" },
	{ "Left", "p2_left" },
	{ "Right", "p2_right" },
	{ "Pause / resume", "pause" },
	{ "Step a frame", "step" },
	{ "Rewind", "rewind" },
	{ "Fast forward", "fast_forward" },
	{ "Bookmark", "bookmark" },
	{ "Save state", "save_state" },
	{ "Load state", "load_state" }
};

void emu_bindings_default(emu_binding_t *all, emu_action_t first, emu_action_t end)
{
	for(int a = first; (a < end) && (a < EMU_ACTION_COUNT); ++a)
	{
		all[a] = (emu_binding_t){ 0, 0, 0 };
	}
	// One at a time, as someone would: a key that an action outside of these has taken since, is taken back.
	for(int a = first; (a < end) && (a < EMU_ACTION_COUNT); ++a)
	{
		const emu_binding_t key = { defaults[a].key, 0, 0 };
		const emu_binding_t button = { 0, defaults[a].pad, defaults[a].button };
		emu_binding_set(all, (emu_action_t)a, &key);
		emu_binding_set(all, (emu_action_t)a, &button);
	}
}

const char *emu_action_name(emu_action_t action)
{
	return actions[action].name;
}

const char *emu_action_id(emu_action_t action)
{
	return actions[action].id;
}

void emu_key_name(s32 key, char *out, size_t size)
{
	static const struct
	{
		s32 key;
		const char *name;
	}
	named[] = {
		{ KEY_SPACE, "Space" }, { KEY_ESCAPE, "Esc" }, { KEY_ENTER, "Enter" }, { KEY_TAB, "Tab" }, { KEY_BACKSPACE, "Backspace" },
		{ KEY_INSERT, "Insert" }, { KEY_DELETE, "Delete" }, { KEY_RIGHT, "Right" }, { KEY_LEFT, "Left" }, { KEY_DOWN, "Down" }, { KEY_UP, "Up" },
		{ KEY_PAGE_UP, "PgUp" }, { KEY_PAGE_DOWN, "PgDn" }, { KEY_HOME, "Home" }, { KEY_END, "End" }, { KEY_CAPS_LOCK, "CapsLock" },
		{ KEY_SCROLL_LOCK, "ScrollLock" }, { KEY_NUM_LOCK, "NumLock" }, { KEY_PRINT_SCREEN, "PrtSc" }, { KEY_PAUSE, "Pause" },
		{ KEY_LEFT_SHIFT, "L Shift" }, { KEY_LEFT_CONTROL, "L Ctrl" }, { KEY_LEFT_ALT, "L Alt" }, { KEY_LEFT_SUPER, "L Super" },
		{ KEY_RIGHT_SHIFT, "R Shift" }, { KEY_RIGHT_CONTROL, "R Ctrl" }, { KEY_RIGHT_ALT, "R Alt" }, { KEY_RIGHT_SUPER, "R Super" },
		{ KEY_KB_MENU, "Menu" }, { KEY_KP_DECIMAL, "Num ." }, { KEY_KP_DIVIDE, "Num /" }, { KEY_KP_MULTIPLY, "Num *" },
		{ KEY_KP_SUBTRACT, "Num -" }, { KEY_KP_ADD, "Num +" }, { KEY_KP_ENTER, "Num Enter" }, { KEY_KP_EQUAL, "Num =" }
	};
	for(size_t i = 0; i < (sizeof(named) / sizeof(named[0])); ++i)
	{
		if(key == named[i].key)
		{
			snprintf(out, size, "%s", named[i].name);
			return;
		}
	}
	if((key > 32) && (key < 127))
	{
		snprintf(out, size, "%c", (char)key);
	}
	else if((key >= KEY_F1) && (key <= KEY_F12))
	{
		snprintf(out, size, "F%d", (int)(key - KEY_F1 + 1));
	}
	else if((key >= KEY_KP_0) && (key <= KEY_KP_9))
	{
		snprintf(out, size, "Num %d", (int)(key - KEY_KP_0));
	}
	else
	{
		snprintf(out, size, "Key %d", (int)key);
	}
}

static void button_name(const emu_binding_t *b, char *out, size_t size)
{
	static const char *const buttons[] = {
		"?", "D-Up", "D-Right", "D-Down", "D-Left", "Y", "B", "A", "X", "LB", "LT", "RB", "RT", "Back", "Guide", "Start", "LS", "RS"
	};
	static const char *const ways[] = { "Left", "Right", "Up", "Down" };
	if(b->button >= EMU_STICK)
	{
		const s32 at = b->button - EMU_STICK;
		snprintf(out, size, "Pad%d %s %s", (int)b->pad + 1, (at < 4) ? "LS" : "RS", ways[at & 3]);
	}
	else
	{
		snprintf(out, size, "Pad%d %s", (int)b->pad + 1, buttons[b->button]);
	}
}

void emu_binding_name(const emu_binding_t *b, char *out, size_t size)
{
	char key[24], button[24];
	if(b->key)
	{
		emu_key_name(b->key, key, sizeof(key));
	}
	if(b->button)
	{
		button_name(b, button, sizeof(button));
	}
	if(b->key && b->button)
	{
		snprintf(out, size, "%s / %s", key, button);
	}
	else
	{
		snprintf(out, size, "%s", b->key ? key : (b->button ? button : "--"));
	}
}

bool emu_binding_valid(const emu_binding_t *b)
{
	return (b->key >= 0) && (b->key <= KEY_KB_MENU) && (b->pad >= 0) && (b->pad < EMU_GAMEPADS) && (b->button >= 0)
		&& ((b->button <= GAMEPAD_BUTTON_RIGHT_THUMB) || ((b->button >= EMU_STICK) && (b->button < EMU_STICK_END)));
}

void emu_binding_set(emu_binding_t *all, emu_action_t action, const emu_binding_t *got)
{
	for(int a = 0; a < EMU_ACTION_COUNT; ++a)
	{
		if(got->key && (got->key == all[a].key))
		{
			all[a].key = 0;
		}
		if(got->button && (got->button == all[a].button) && (got->pad == all[a].pad))
		{
			all[a].button = 0;
		}
	}
	if(got->key)
	{
		all[action].key = got->key;
	}
	if(got->button)
	{
		all[action].pad = got->pad;
		all[action].button = got->button;
	}
}
