#ifndef __PNES_DEBUG_H_DEF__
#define __PNES_DEBUG_H_DEF__

#include "pnes.h"

//
// Interpreter debugging: single stepping and watchpoints.
//
// Watches cost nothing while they are not in use. pnes_debug_run() hooks the watched
// pages for the duration of the call and unhooks them before it returns, so the page
// table is untouched in between and the JIT is free to run.
//

#define PNES_DEBUG_READ		0x01
#define PNES_DEBUG_WRITE	0x02
#define PNES_DEBUG_EXEC		0x04

#define PNES_DEBUG_MAX_WATCHES	32
#define PNES_DEBUG_MAX_HITS		16

typedef struct pnes_debug_access
{
	u16 pc;		// instruction that made the access
	u16 addr;
	u8 value;	// value read or written (the opcode for PNES_DEBUG_EXEC)
	u8 kind;	// PNES_DEBUG_READ / WRITE / EXEC
	s8 watch;	// id of the watch it matched
	u8 bank;	// PRG bank mapped at addr when it happened (PNES_DEBUG_NO_BANK below $8000)
	u8 pc_bank;	// PRG bank the instruction ran from
}
pnes_debug_access_t;

typedef enum pnes_debug_stop
{
	pnes_debug_stop_steps,	// max_steps instructions executed
	pnes_debug_stop_watch,	// a watch matched (hits[] has the accesses of that instruction)
	pnes_debug_stop_frame	// the frame ended (the frame boundary has been processed)
}
pnes_debug_stop_t;

typedef struct pnes_debug_result
{
	pnes_debug_stop_t reason;
	u64 steps;		// instructions executed by this call
	bool frame_ended;	// the frame boundary was processed (can come with a watch stop too)
	u32 num_hits;
	pnes_debug_access_t hits[PNES_DEBUG_MAX_HITS];
}
pnes_debug_result_t;

#define PNES_DEBUG_NO_BANK	0xFF
#define PNES_DEBUG_ANY_BANK	(-1)

// The PRG bank mapped at addr right now, PNES_DEBUG_NO_BANK below $8000. Banks are numbered the
// way the mapper switches them: 16K ones, 8K ones on MMC2.
u8 pnes_debug_bank(u16 addr);

// Watch [first, last] for the given kinds of access. Returns the watch id, or -1.
int pnes_debug_watch_add(u16 first, u16 last, u8 kinds);
// The same, for ROM addresses only while that PRG bank is mapped there (the same CPU address
// is different code in every bank). Addresses below $8000 match whatever the bank.
int pnes_debug_watch_add_bank(u16 first, u16 last, u8 kinds, int bank);
// The watch's bank, PNES_DEBUG_ANY_BANK if it has none (or is not a watch).
int pnes_debug_watch_bank(int id);
bool pnes_debug_watch_remove(int id);
void pnes_debug_watch_clear(void);
// Returns false if id is not a watch.
bool pnes_debug_watch_get(int id, u16 *first, u16 *last, u8 *kinds);

//
// Execution coverage: while set, pnes_debug_run() marks every instruction it executes.
// Code is told apart by PRG bank, not just by CPU address: map has PNES_DEBUG_COVERAGE_SIZE
// entries, indexed by pnes_debug_coverage_index(). An executed entry holds 1 + the 16K slot
// it ran in (1: $8000 or below ROM, 2: $C000), so pnes_debug_coverage_addr() gives the CPU
// address back. NULL turns it off.
//
#define PNES_DEBUG_COVERAGE_SIZE	(0x8000 + (MAX_BANKS * 0x4000))

static pnes_inline u32 pnes_debug_coverage_index(u16 addr, u8 bank)
{
	return (addr < 0x8000) ? addr : (0x8000 + ((u32)bank * 0x4000) + (addr & 0x3FFF));
}

// Bank of an index, PNES_DEBUG_NO_BANK below $8000.
static pnes_inline u8 pnes_debug_coverage_bank(u32 index)
{
	return (index < 0x8000) ? PNES_DEBUG_NO_BANK : (u8)((index - 0x8000) / 0x4000);
}

// CPU address of an executed entry (value: what the map holds there).
static pnes_inline u16 pnes_debug_coverage_addr(u32 index, u8 value)
{
	return (index < 0x8000) ? (u16)index : (u16)(((value > 1) ? 0xC000 : 0x8000) + ((index - 0x8000) & 0x3FFF));
}

void pnes_debug_set_coverage(u8 *map);

//
// Run the interpreter for at most max_steps instructions. Stops early after an instruction
// that matched a watch (unless ignore_watches) and at the end of the frame. If the last
// instruction of a frame matches a watch the reason is the watch and frame_ended is set. An exec watch
// stops before the instruction runs, except for the very first instruction of the call, so
// that running again from a breakpoint moves on.
//
// The caller starts the frame (input, start-of-frame work); this never does.
//
void pnes_debug_run(u64 max_steps, bool ignore_watches, pnes_debug_result_t *out);

#endif // __PNES_DEBUG_H_DEF__
