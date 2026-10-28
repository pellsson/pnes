#ifndef __STATS_H_DEF__
#define __STATS_H_DEF__

//
// JIT / IO statistics, stats=yes builds only (PNES_STATS). Otherwise PNES_STAT(...) is nothing.
//

#ifdef PNES_STATS

#include "types.h"
#include <stdio.h>

#define PNES_STATS_MAX_SITES 0x10000

//
// A site is a counter the JIT emits at the start of a code segment (every cycle op):
// a block entry, an in-block loop head (branch target) or the code after a loop exits.
//
#define PNES_STATS_SITE_BLOCK	0x01
#define PNES_STATS_SITE_LOOP	0x02
#define PNES_STATS_SITE_TAIL	0x04

typedef struct pnes_stats_site
{
	u64 count;		// times the segment was entered
	u32 instrs;		// 6502 instructions in the segment
	u16 addr;
	u8 kind;
}
pnes_stats_site_t;

typedef struct pnes_stats
{
	u64 frames;
	u64 exits[8];		// by JIT_EXIT_*
	u64 translations;
	u64 interp_steps;	// emu_step on RAM / volatile pages
	u64 io_read[0x10000];
	u64 io_write[0x10000];
	u32 num_sites;
	pnes_stats_site_t sites[PNES_STATS_MAX_SITES];

	//
	// Block map for host profiling (pnes --blockmap <file>): one line per compiled block,
	// host range, guest address and code bytes. Counters are not emitted while it is on,
	// so the profiled code is what a normal build runs.
	//
	bool emit_counters;
	FILE *block_map;
	FILE *block_il;		// <block map>.il: host offset of every IL instruction (exp/smbdump.py)
}
pnes_stats_t;

extern pnes_tls pnes_stats_t *pnes_stats;

bool pnes_stats_init(void);
void pnes_stats_reset(void);
u64 *pnes_stats_new_site(u16 addr, u8 kind, u32 instrs);
void pnes_stats_dump(FILE *fp);
bool pnes_stats_block_map(const char *path);
void pnes_stats_note_block(u16 addr, const u8 *code, u64 size, u64 entry_offset);

#define PNES_STAT(expr) do { if(pnes_stats) { expr; } } while(0)

#else

#define PNES_STAT(expr) do { } while(0)

#endif // PNES_STATS

#endif // __STATS_H_DEF__
