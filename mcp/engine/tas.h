#ifndef __PNES_TAS_H_DEF__
#define __PNES_TAS_H_DEF__

#include <pnes.h>
#include <debug.h>

#include "expr.h"

// Frame F is the state at the start of frame F: before its input is applied.
// The engines do not leave bit-identical states: keyframes only come from the interpreter.

#define TAS_KEYFRAME_INTERVAL	128
#define TAS_MAX_BRANCHES		4096

#define TAS_CMD_RESET	0x01
#define TAS_CMD_POWER	0x02

typedef enum tas_engine
{
	tas_engine_emu,
	tas_engine_jit
}
tas_engine_t;

// A keyframe is never written to once it is made: branches that have the same past share it.
typedef struct tas_keyframe
{
	pnes_snapshot_t *snap;
	u32 *refs;
	u32 lag;
}
tas_keyframe_t;

typedef struct tas_branch
{
	bool used;
	u32 num_frames;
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
	bool pure;
	bool mid;
}
tas_t;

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

bool tas_load(tas_t *t, const char *rom, const char *fm2);
void tas_free(tas_t *t);

void tas_run_frame(tas_t *t, tas_engine_t engine);
u64 tas_frames_run(void);

void tas_step(tas_t *t, u64 max_steps, bool ignore_watches, pnes_debug_result_t *out);

void tas_expr_ctx(const tas_t *t, expr_ctx_t *ctx, const pnes_snapshot_t *prev);
bool tas_seek(tas_t *t, u32 frame, tas_engine_t engine);

int tas_branch_new(tas_t *t, int from);
bool tas_branch_delete(tas_t *t, int b);
bool tas_branch_select(tas_t *t, int b);
bool tas_branch_set(tas_t *t, int b, u32 frame, int what, u8 value); // what: 0/1 pad, 2 command
bool tas_branch_set_many(tas_t *t, int b, u32 frame, int what, const u8 *values, u32 n);
bool tas_branch_splice(tas_t *t, int b, u32 frame, u32 del, u32 ins); // later inputs shift, inserted frames are empty
u8 tas_branch_get(const tas_t *t, int b, u32 frame, int what);

bool tas_export_fm2(const tas_t *t, int b, const char *path);
int tas_branch_import(tas_t *t, const char *path);

void tas_canon(const tas_t *t, tas_canon_t *out);
u64 tas_canon_hash(const tas_canon_t *c);
u64 tas_hash(const tas_t *t);
const char *tas_canon_diff(const tas_canon_t *a, const tas_canon_t *b);

void tas_canon_soften(tas_canon_t *c);
u64 tas_soft_hash(const tas_t *t);

#endif
