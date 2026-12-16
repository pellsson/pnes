#ifndef __PNES_DEBUG_H_DEF__
#define __PNES_DEBUG_H_DEF__

#include "pnes.h"

#define PNES_DEBUG_READ		0x01
#define PNES_DEBUG_WRITE	0x02
#define PNES_DEBUG_EXEC		0x04

#define PNES_DEBUG_MAX_WATCHES	32
#define PNES_DEBUG_MAX_HITS		16

typedef struct pnes_debug_access
{
	u16 pc;
	u16 addr;
	u8 value;
	u8 kind;
	s8 watch;
	u8 bank;
	u8 pc_bank;
}
pnes_debug_access_t;

typedef enum pnes_debug_stop
{
	pnes_debug_stop_steps,
	pnes_debug_stop_watch,
	pnes_debug_stop_frame
}
pnes_debug_stop_t;

typedef struct pnes_debug_result
{
	pnes_debug_stop_t reason;
	u64 steps;
	bool frame_ended;
	u32 num_hits;
	pnes_debug_access_t hits[PNES_DEBUG_MAX_HITS];
}
pnes_debug_result_t;

#define PNES_DEBUG_NO_BANK	0xFF
#define PNES_DEBUG_ANY_BANK	(-1)

u8 pnes_debug_bank(u16 addr);

int pnes_debug_watch_add(u16 first, u16 last, u8 kinds);
int pnes_debug_watch_add_bank(u16 first, u16 last, u8 kinds, int bank);
int pnes_debug_watch_bank(int id);
bool pnes_debug_watch_remove(int id);
void pnes_debug_watch_clear(void);
bool pnes_debug_watch_get(int id, u16 *first, u16 *last, u8 *kinds);

#define PNES_DEBUG_COVERAGE_SIZE	(0x8000 + (MAX_BANKS * 0x4000))

static pnes_inline u32 pnes_debug_coverage_index(u16 addr, u8 bank)
{
	return (addr < 0x8000) ? addr : (0x8000 + ((u32)bank * 0x4000) + (addr & 0x3FFF));
}

static pnes_inline u8 pnes_debug_coverage_bank(u32 index)
{
	return (index < 0x8000) ? PNES_DEBUG_NO_BANK : (u8)((index - 0x8000) / 0x4000);
}

static pnes_inline u16 pnes_debug_coverage_addr(u32 index, u8 value)
{
	return (index < 0x8000) ? (u16)index : (u16)(((value > 1) ? 0xC000 : 0x8000) + ((index - 0x8000) & 0x3FFF));
}

void pnes_debug_set_coverage(u8 *map);

// The caller starts the frame. An exec watch stops before its instruction, except the call's first.
void pnes_debug_run(u64 max_steps, bool ignore_watches, pnes_debug_result_t *out);

#endif
