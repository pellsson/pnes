#ifndef __STATS_H_DEF__
#define __STATS_H_DEF__

#ifdef PNES_STATS

#include "types.h"
#include <stdio.h>

#define PNES_STATS_MAX_SITES 0x10000

#define PNES_STATS_SITE_BLOCK	0x01
#define PNES_STATS_SITE_LOOP	0x02
#define PNES_STATS_SITE_TAIL	0x04

typedef struct pnes_stats_site
{
	u64 count;
	u32 instrs;
	u16 addr;
	u8 kind;
}
pnes_stats_site_t;

typedef struct pnes_stats
{
	u64 frames;
	u64 exits[8];
	u64 translations;
	u64 interp_steps;
	u64 io_read[0x10000];
	u64 io_write[0x10000];
	u32 num_sites;
	pnes_stats_site_t sites[PNES_STATS_MAX_SITES];

	bool emit_counters;
	FILE *block_map;
	FILE *block_il;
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

#endif

#endif
