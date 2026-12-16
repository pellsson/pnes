#ifndef __PNES_TAS_H_DEF__
#define __PNES_TAS_H_DEF__

#include <pnes.h>
#include <debug.h>

#include "expr.h"

//
// TAS session core: a ROM, a movie, branches (edited copies of the movie) and keyframes.
//
// Frame F is the state at the start of frame F: before its input is applied and before
// it is emulated. tas->frame is always the frame about to run.
//
// One session per thread (libpnes keeps its instance in a thread-local).
//
// The two engines do not leave bit-identical states: the JIT takes the frame interrupt at
// a block boundary (a few cycles off) and does not compute flags nobody reads, so the
// status byte an interrupt pushes can differ. The reference timeline is therefore the
// interpreter's: keyframes are only ever saved from a state no JIT frame has touched.
// Use the exact hash to compare interpreter states and the soft hash across engines.
//

#define TAS_KEYFRAME_INTERVAL	128
#define TAS_MAX_BRANCHES		64

#define TAS_CMD_RESET	0x01
#define TAS_CMD_POWER	0x02

typedef enum tas_engine
{
	tas_engine_emu,
	tas_engine_jit
}
tas_engine_t;

typedef struct tas_keyframe
{
	pnes_snapshot_t *snap; // NULL: not computed
	u32 lag;
	u8 owned; // 0: shared with the branch this one was forked from
}
tas_keyframe_t;

typedef struct tas_branch
{
	bool used;
	u32 num_frames; // frames past this have no input and no command
	u32 cap_frames;
	u8 *pad[2];
	u8 *cmd;
	tas_keyframe_t *kf;
	u32 num_kf;
}
tas_branch_t;

typedef struct tas
{
	tas_branch_t br[TAS_MAX_BRANCHES];
	int cur;
	u32 frame;
	bool loaded;
	bool pure; // the live state comes from a keyframe plus interpreter frames only
	bool mid;  // inside frame `frame`: its input is applied and some of it has run
}
tas_t;

// What "the same state" means, for both engines. Zero filled before use.
typedef struct tas_canon
{
	u8 ram[0x800];
	u8 ex_ram[0x2000];
	ppu_t ppu;
	u64 cpuclk;
	u64 frame_start_clk;
	s32 intclk;
	u32 lag;
	u16 pc;
	u8 a, x, y, sp, p;
	u8 pad_input[2], pad_shift[2], pad_strobe;
	u8 mapper_regs[8], mirroring;
	u8 chr_ram[0x2000];
}
tas_canon_t;

// pnes_initialize() must have been called on this thread. fm2 (an FM2 or BK2 movie) may be NULL (empty movie).
// Runs the whole movie on the interpreter to build keyframes; ends at frame 0 of branch 0.
bool tas_load(tas_t *t, const char *rom, const char *fm2);
void tas_free(tas_t *t);

// Runs to the next frame boundary; from inside a frame that is the rest of that frame
// (always on the interpreter).
void tas_run_frame(tas_t *t, tas_engine_t engine);

//
// Run at most max_steps instructions on the interpreter, stopping early on a watch (see
// pnes_debug_run) or at the end of the frame. Never crosses a frame boundary: when
// out->frame_ended is set the session is at the start of the next frame.
//
void tas_step(tas_t *t, u64 max_steps, bool ignore_watches, pnes_debug_result_t *out);

// Expression context for the live state. prev is the reference state for prev(), or NULL
// for "the live state" (prev(x) == x).
void tas_expr_ctx(const tas_t *t, expr_ctx_t *ctx, const pnes_snapshot_t *prev);
bool tas_seek(tas_t *t, u32 frame, tas_engine_t engine);

// Branch 0 is the movie and cannot be edited or deleted.
int tas_branch_new(tas_t *t, int from);
bool tas_branch_delete(tas_t *t, int b);
bool tas_branch_select(tas_t *t, int b); // lands on frame 0
bool tas_branch_set(tas_t *t, int b, u32 frame, int what, u8 value); // what: 0/1 pad, 2 command
u8 tas_branch_get(const tas_t *t, int b, u32 frame, int what);

bool tas_export_fm2(const tas_t *t, int b, const char *path);
// A new branch holding a movie file (FM2 or BK2) of the loaded ROM. Returns the branch, or -1.
int tas_branch_import(tas_t *t, const char *path);

void tas_canon(const tas_t *t, tas_canon_t *out);
u64 tas_canon_hash(const tas_canon_t *c);
u64 tas_hash(const tas_t *t);
// Name of the first differing field, or NULL if equal.
const char *tas_canon_diff(const tas_canon_t *a, const tas_canon_t *b);

// Drop what legitimately differs between the engines at a frame boundary: the stack page,
// the CPU registers, flags and clocks, and the PPU's poll-loop bookkeeping. What is left is
// everything a game can observe on later frames.
void tas_canon_soften(tas_canon_t *c);
u64 tas_soft_hash(const tas_t *t);

#endif // __PNES_TAS_H_DEF__
