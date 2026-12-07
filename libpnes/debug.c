#include "debug.h"
#include "emulator.h"
#include "ppu.h"
#include "decode.h"

typedef struct watch
{
	u16 first;
	u16 last;
	u8 kinds;
	bool used;
	s16 bank;	// PNES_DEBUG_ANY_BANK, or the PRG bank a ROM address must be mapped to
}
watch_t;

#define NUM_PAGES (0x10000 / PAGE_SIZE)

typedef struct debug_state
{
	watch_t watches[PNES_DEBUG_MAX_WATCHES];
	page_info_t saved[NUM_PAGES];
	u8 hooked[NUM_PAGES];	// PNES_DEBUG_READ / WRITE: which hooks the page has
	pnes_debug_result_t *out;
	u16 pc;			// instruction being executed
	u8 pc_bank;		// and the PRG bank it is in
	u16 fetch_end;	// its bytes are [pc, fetch_end)
}
debug_state_t;

static pnes_tls debug_state_t dbg;

u8 pnes_debug_bank(u16 addr)
{
	return (addr < ROM_BASE) ? PNES_DEBUG_NO_BANK : pnes->addr_to_bank_id[pnes_page_idx(addr)];
}

static bool watch_matches(const watch_t *w, u16 addr, u8 kind)
{
	return w->used && (w->kinds & kind) && (addr >= w->first) && (addr <= w->last)
		&& ((w->bank < 0) || (addr < ROM_BASE) || (pnes_debug_bank(addr) == (u8)w->bank));
}

int pnes_debug_watch_add(u16 first, u16 last, u8 kinds)
{
	return pnes_debug_watch_add_bank(first, last, kinds, PNES_DEBUG_ANY_BANK);
}

int pnes_debug_watch_bank(int id)
{
	if((id < 0) || (id >= PNES_DEBUG_MAX_WATCHES) || !dbg.watches[id].used)
	{
		return PNES_DEBUG_ANY_BANK;
	}
	return dbg.watches[id].bank;
}

int pnes_debug_watch_add_bank(u16 first, u16 last, u8 kinds, int bank)
{
	if((bank < PNES_DEBUG_ANY_BANK) || (bank >= MAX_BANKS))
	{
		return -1;
	}
	kinds &= (PNES_DEBUG_READ | PNES_DEBUG_WRITE | PNES_DEBUG_EXEC);
	if((last < first) || (0 == kinds))
	{
		return -1;
	}

	for(int i = 0; i < PNES_DEBUG_MAX_WATCHES; ++i)
	{
		if(!dbg.watches[i].used)
		{
			dbg.watches[i].first = first;
			dbg.watches[i].last = last;
			dbg.watches[i].kinds = kinds;
			dbg.watches[i].bank = (s16)bank;
			dbg.watches[i].used = true;
			return i;
		}
	}
	return -1;
}

bool pnes_debug_watch_remove(int id)
{
	if((id < 0) || (id >= PNES_DEBUG_MAX_WATCHES) || !dbg.watches[id].used)
	{
		return false;
	}
	dbg.watches[id].used = false;
	return true;
}

void pnes_debug_watch_clear(void)
{
	memset(dbg.watches, 0, sizeof(dbg.watches));
}

bool pnes_debug_watch_get(int id, u16 *first, u16 *last, u8 *kinds)
{
	if((id < 0) || (id >= PNES_DEBUG_MAX_WATCHES) || !dbg.watches[id].used)
	{
		return false;
	}
	*first = dbg.watches[id].first;
	*last = dbg.watches[id].last;
	*kinds = dbg.watches[id].kinds;
	return true;
}

static void record(u16 addr, u8 value, u8 kind)
{
	for(int i = 0; i < PNES_DEBUG_MAX_WATCHES; ++i)
	{
		const watch_t *w = dbg.watches + i;

		if(!watch_matches(w, addr, kind))
		{
			continue;
		}

		pnes_debug_result_t *out = dbg.out;
		if(out->num_hits < PNES_DEBUG_MAX_HITS)
		{
			pnes_debug_access_t *a = out->hits + out->num_hits;
			a->pc = dbg.pc;
			a->addr = addr;
			a->value = value;
			a->kind = kind;
			a->watch = (s8)i;
			a->bank = pnes_debug_bank(addr);
			a->pc_bank = dbg.pc_bank;
		}
		++out->num_hits;
		return; // one hit per access, the lowest matching watch
	}
}

//
// Page hooks: do what the page did before, then report the access.
//
static u8 hook_read(pnes_state_t *s, u16 addr)
{
	const page_info_t *pg = dbg.saved + pnes_page_idx(addr);
	const u8 v = (pg->flags & PAGE_FLAG_IO_READ)
		? pg->io_read(s, addr)
		: pg->data[pnes_page_off(addr)];

	// The instruction's own bytes are fetched through here too; those are not data reads.
	if(!((addr >= dbg.pc) && (addr < dbg.fetch_end)))
	{
		record(addr, v, PNES_DEBUG_READ);
	}
	return v;
}

static void hook_write(pnes_state_t *s, u16 addr, u8 v)
{
	const page_info_t *pg = dbg.saved + pnes_page_idx(addr);

	if(pg->flags & PAGE_FLAG_IO_WRITE)
	{
		pg->io_write(s, addr, v);
	}
	else
	{
		pg->data[pnes_page_off(addr)] = v;
	}
	record(addr, v, PNES_DEBUG_WRITE);
}

static void hook_page(u32 p)
{
	page_info_t *pg = pnes->page_table + p;
	if(dbg.hooked[p] & PNES_DEBUG_READ)
	{
		pg->flags |= PAGE_FLAG_IO_READ;
		pg->io_read = hook_read;
	}
	if(dbg.hooked[p] & PNES_DEBUG_WRITE)
	{
		pg->flags |= PAGE_FLAG_IO_WRITE;
		pg->io_write = hook_write;
	}
}

static void install_hooks(void)
{
	for(int i = 0; i < PNES_DEBUG_MAX_WATCHES; ++i)
	{
		const watch_t *w = dbg.watches + i;

		if(!w->used || !(w->kinds & (PNES_DEBUG_READ | PNES_DEBUG_WRITE)))
		{
			continue;
		}

		for(u32 p = (u32)pnes_page_idx(w->first); p <= (u32)pnes_page_idx(w->last); ++p)
		{
			if(!dbg.hooked[p])
			{
				dbg.saved[p] = pnes->page_table[p];
			}
			dbg.hooked[p] |= (u8)(w->kinds & (PNES_DEBUG_READ | PNES_DEBUG_WRITE));
			hook_page(p);
		}
	}
}

//
// A mapper that switches banks rewrites the page table entries of the ROM, hooks and all.
// Pick up what it wrote as the page's real mapping and hook it again.
//
static void rehook_remapped(void)
{
	for(u32 p = pnes_page_idx(ROM_BASE); p < NUM_PAGES; ++p)
	{
		const page_info_t *pg = pnes->page_table + p;
		const u8 kinds = dbg.hooked[p];

		if(kinds
			&& (((kinds & PNES_DEBUG_READ) && (pg->io_read != hook_read))
			|| ((kinds & PNES_DEBUG_WRITE) && (pg->io_write != hook_write))))
		{
			dbg.saved[p] = *pg;
			hook_page(p);
		}
	}
}

static void remove_hooks(void)
{
	for(u32 p = 0; p < NUM_PAGES; ++p)
	{
		if(dbg.hooked[p])
		{
			pnes->page_table[p] = dbg.saved[p];
			dbg.hooked[p] = 0;
		}
	}
}

//
// The stack is accessed directly by the interpreter (no page lookup), so pushes and pops
// are reported from how the stack pointer moved.
//
static void record_stack(u8 sp_before, u8 opcode)
{
	const u8 sp_after = pnes->sp;

	if((sp_before == sp_after) || (0x9A == opcode)) // TXS moves it without an access
	{
		return;
	}

	if((u8)(sp_before - sp_after) < 0x80)
	{
		for(u8 sp = sp_before; sp != sp_after; --sp)
		{
			record((u16)(0x100 | sp), pnes->ram[0x100 | sp], PNES_DEBUG_WRITE);
		}
	}
	else
	{
		for(u8 sp = (u8)(sp_before + 1); ; ++sp)
		{
			record((u16)(0x100 | sp), pnes->ram[0x100 | sp], PNES_DEBUG_READ);
			if(sp == sp_after)
			{
				break;
			}
		}
	}
}

static bool exec_watched(u16 pc)
{
	for(int i = 0; i < PNES_DEBUG_MAX_WATCHES; ++i)
	{
		if(watch_matches(dbg.watches + i, pc, PNES_DEBUG_EXEC))
		{
			return true;
		}
	}
	return false;
}

static pnes_tls u8 *g_coverage;

void pnes_debug_set_coverage(u8 *map)
{
	g_coverage = map;
}

void pnes_debug_run(u64 max_steps, bool ignore_watches, pnes_debug_result_t *out)
{
	memset(out, 0, sizeof(*out));
	out->reason = pnes_debug_stop_steps;

	if(!pnes || !pnes->is_powered)
	{
		return;
	}

	dbg.out = out;
	if(!ignore_watches)
	{
		install_hooks();
	}

	while(out->steps < max_steps)
	{
		decode_t d;
		const u16 pc = pnes->pc;
		const u8 sp = pnes->sp;
		const u8 opcode = pnes_page(pc).data ? pnes_page(pc).data[pnes_page_off(pc)] : 0;

		if(!ignore_watches && out->steps && exec_watched(pc))
		{
			dbg.pc = pc;
			dbg.pc_bank = pnes_debug_bank(pc);
			record(pc, opcode, PNES_DEBUG_EXEC);
			out->reason = pnes_debug_stop_watch;
			break;
		}

		dbg.pc_bank = pnes_debug_bank(pc);
		if(g_coverage)
		{
			g_coverage[pnes_debug_coverage_index(pc, dbg.pc_bank)] = (u8)(1 + ((pc >= 0xC000) ? 1 : 0));
		}

		// Decoding reads the instruction through the hooks as well: cover the longest
		// instruction first, then narrow it down.
		dbg.pc = pc;
		dbg.fetch_end = (u16)(pc + 3);
		dbg.fetch_end = (u16)(pc + (decode_at(&d, pc) ? d.size : 1));

		emu_step();
		++out->steps;

		if(!ignore_watches)
		{
			record_stack(sp, opcode);
			if(pnes->mapper_id)
			{
				rehook_remapped();
			}
		}

		const bool frame_end = (pnes->intclk <= 0);
		if(frame_end)
		{
			// The interrupt's own pushes belong to no instruction; report them at the vector.
			const u8 sp_nmi = pnes->sp;
			dbg.pc = pnes->pc; dbg.pc_bank = pnes_debug_bank(dbg.pc);
			dbg.fetch_end = dbg.pc;
			ppu_raise_nmi();
			out->frame_ended = true;
			if(!ignore_watches)
			{
				dbg.pc = pnes->pc; dbg.pc_bank = pnes_debug_bank(dbg.pc);
				record_stack(sp_nmi, 0);

				// A breakpoint on the first instruction of the next frame (the interrupt
				// handler) is reported now: the next call would step over it as its first.
				if(exec_watched(pnes->pc))
				{
					record(pnes->pc, pnes_page(pnes->pc).data ? pnes_page(pnes->pc).data[pnes_page_off(pnes->pc)] : 0, PNES_DEBUG_EXEC);
				}
			}
		}

		if(out->num_hits)
		{
			out->reason = pnes_debug_stop_watch;
			break;
		}
		if(frame_end)
		{
			out->reason = pnes_debug_stop_frame;
			break;
		}
	}

	if(!ignore_watches)
	{
		remove_hooks();
	}
	dbg.out = NULL;
}
