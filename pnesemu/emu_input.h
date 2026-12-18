#ifndef __PNESEMU_EMU_INPUT_H_DEF__
#define __PNESEMU_EMU_INPUT_H_DEF__

#include <types.h>

#include <stdbool.h>
#include <stddef.h>

// What the keys and the controllers are for where a game is shown: which of them is which button. There is one
// set of bindings, as there is one keyboard. Nothing is asked of a window here: emu_view does that.

typedef enum emu_action
{
	// The buttons of the two controllers, each in the order of the bits of its byte.
	EMU_P1_A = 0,
	EMU_P1_B,
	EMU_P1_SELECT,
	EMU_P1_START,
	EMU_P1_UP,
	EMU_P1_DOWN,
	EMU_P1_LEFT,
	EMU_P1_RIGHT,
	EMU_P2_A,
	EMU_P2_B,
	EMU_P2_SELECT,
	EMU_P2_START,
	EMU_P2_UP,
	EMU_P2_DOWN,
	EMU_P2_LEFT,
	EMU_P2_RIGHT,
	// The emulator's own.
	EMU_PAUSE,
	EMU_STEP,
	EMU_REWIND,
	EMU_FAST_FORWARD,
	EMU_BOOKMARK,
	EMU_SAVE_STATE,
	EMU_LOAD_STATE,
	EMU_ACTION_COUNT
}
emu_action_t;

#define EMU_GAMEPADS	4
#define EMU_STICK		32	// a button from here on is a stick pushed one way: EMU_STICK + axis * 2, and 1 more for right or down
#define EMU_STICK_END	(EMU_STICK + 8)

// An action has a key, a button of a controller, or both.
typedef struct emu_binding
{
	s32 key;	// as raylib numbers the keys, 0 for none
	s32 pad;	// which controller the button is of
	s32 button;	// as raylib numbers the buttons, or a stick pushed one way, 0 for none
}
emu_binding_t;

extern emu_binding_t emu_bindings[EMU_ACTION_COUNT];

// What the actions from `first` up to `end` are bound to before anyone changes it. A key or a button of theirs
// that another action has by now is taken from that one.
void emu_bindings_default(emu_binding_t *all, emu_action_t first, emu_action_t end);

// What an action is called: on the screen, and where the bindings are written down.
const char *emu_action_name(emu_action_t action);
const char *emu_action_id(emu_action_t action);

// "X", "Pad1 A", "X / Pad1 A", and "--" for an action that has nothing.
void emu_binding_name(const emu_binding_t *b, char *out, size_t size);
void emu_key_name(s32 key, char *out, size_t size);

// A binding that names a key and a button there are.
bool emu_binding_valid(const emu_binding_t *b);

// Gives an action the key of `got`, or its button: whichever it has. No other action keeps it: a key does one thing.
void emu_binding_set(emu_binding_t *all, emu_action_t action, const emu_binding_t *got);

#endif
