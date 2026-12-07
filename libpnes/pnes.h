#ifndef __PNES_H_DEF__
#define __PNES_H_DEF__

#include "pheap/pheap.h"

#include "types.h"
#include "gen_types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(PNES_WIN)
	#define pnes_tls			__declspec(thread)
	#define pnes_inline 		__forceinline
	#define pnes_no_inline 		__noinline
	#define pnes_likely(x)		(x)
	#define pnes_unlikely(x)	(x)
	#define pnes_trap()			__debugbreak()
	#define pnes_bswap64(x)		_byteswap_uint64(x)
#elif defined(PNES_LNX)
	#define pnes_tls			__thread
	#define pnes_inline 		__attribute__((always_inline)) inline 
	#define pnes_no_inline		__attribute__ ((noinline))
	#define pnes_likely(x)      __builtin_expect((x),1)
	#define pnes_unlikely(x)    __builtin_expect((x),0)
	#define pnes_trap()			__asm__("int3")
	#define pnes_bswap64(x)		__builtin_bswap64(x)
#else
	#error Must define what platform to build for
#endif

#ifndef PNES_X64
	#error Must defined what architecture to jit for.
#endif

#define pnes_trap_assert(cond, ...) \
	if(!(cond)) \
	{ \
		pnes_errorf(__VA_ARGS__); \
		fflush(stdout); \
		pnes_trap(); \
	}

#define pnes_fatal(...) \
	do { \
		pnes_errorf("[PNES FATAL]: " __VA_ARGS__); \
		fflush(stdout); \
		exit(0xb00b5); \
	} while(0)

#define PNES_NES_WIDTH 256
#define PNES_NES_HEIGHT 240

// CPU cycles the OAM DMA ($4014) halts the CPU for (1 dummy + 256*2 transfer).
#define PNES_OAM_DMA_STALL 513

#define PNES_CPU_CLK_MULT 12
#define PNES_PPU_CLK_MULT 4
#define PNES_PPU_TO_MASTER(n) ((n)*PNES_PPU_CLK_MULT)
#define PNES_CPU_TO_MASTER(n) ((n)*PNES_CPU_CLK_MULT)

#define PPU_W 341

#define PNES_PAGE_RW 0x01
#define PNES_PAGE_IO 0x02

#define PNES_FLAG_N 0x80
#define PNES_FLAG_V 0x40
#define PNES_FLAG_X 0x20 // always 1
#define PNES_FLAG_B 0x10
#define PNES_FLAG_D 0x08
#define PNES_FLAG_I 0x04
#define PNES_FLAG_Z 0x02
#define PNES_FLAG_C 0x01

#define PNES_REG_A 0x01
#define PNES_REG_X 0x02
#define PNES_REG_Y 0x04
#define PNES_REG_SP 0x08

typedef u8 (*page_read_u8_proto)(u16);
typedef void (*page_write_u8_proto)(u16, u8);

#define PT_IDX(v) ((v) / PNES_PAGE_SIZE)
#define PT_OFF(v) ((v) & (PNES_PAGE_SIZE - 1))

#define pnes_offsetof(t, m) ((u32)(uptr)(&(((const t *)0)->m)))
#define pnes_countof(x) ((u32)(sizeof((x)) / sizeof(x[0])))

typedef enum mirroring
{
	mirroring_vertical,
	mirroring_horizontal,
	mirroring_one_lower,	// single screen, CIRAM $000
	mirroring_one_upper		// single screen, CIRAM $400
}
mirroring_t;

#pragma pack(push, 1)

struct pnes_state;

//
// IO handlers get the instance they act on (the JIT passes its pnes register).
//
typedef u8 (*read_cb)(struct pnes_state *s, u16 addr);
typedef void (*write_cb)(struct pnes_state *s, u16 addr, u8 v);

//
// IO handler for a register known up front (the JIT calls it directly). A fixed handler
// serves one register and takes no address: u8 fn(s) / void fn(s, u8 v). An open one is
// shared by several and gets it: read_cb / write_cb.
//
typedef void (*io_fn_t)(void);

typedef enum io_arg
{
	io_arg_fixed,
	io_arg_open,
}
io_arg_t;

typedef struct io_handler
{
	io_fn_t fn;
	io_arg_t arg;
}
io_handler_t;

typedef union ppu_addr
{
	struct
	{
		uint16_t cx : 5;
		uint16_t cy : 5;
		uint16_t nt : 2;
		uint16_t y : 3;
	};

	struct
	{
		uint16_t lo : 8;
		uint16_t hi : 7;
	};

	struct
	{
		uint16_t addr : 14;
	};

	uint16_t reg;
}
ppu_addr_t;

typedef void (*pnes_on_frame)(struct pnes_state *inst, void *context);

// pnes.hybrid is shared verbatim with the assembler, so it can hold no comments.
// Layout: fields before the save_state_offset marker are pure value state (the snapshot
// is a memcpy of that prefix); fields after it are pointers/JIT/ROM and are not saved.
#include "hybrid.h"
#include "pnes.hybrid"

#pragma pack(pop)

#ifdef PNES_DEBUG
	#define PNES_WITH_LOGGING
#endif

#define PNES_WITH_LOGGING

#ifdef PNES_WITH_LOGGING
	#define pnes_logf(...)		printf("[LOG] " __VA_ARGS__)
	#define pnes_warnf(...)		printf("[WRN] " __VA_ARGS__)
	#define pnes_errorf(...)	printf("[ERR] " __VA_ARGS__)
#else
	#define pnes_logf(...)
	#define pnes_warnf(...)
	#define pnes_errorf(...)
#endif

#define pnes_page_idx(addr) ((addr) >> PAGE_SHIFT)
#define pnes_page_off(addr) ((addr) & PAGE_OFFSET_MASK)
#define chr_page_idx(addr)	((addr) / CHR_PAGE_SIZE)
#define chr_page_off(addr)	((addr) & (CHR_PAGE_SIZE-1))

#define pnes_page(addr) pnes->page_table[pnes_page_idx((addr))]
#define pnes_page_is_simple_r(addr) \
	(PAGE_FLAG_FIXED == (pnes_page((addr)).flags & (PAGE_FLAG_FIXED | PAGE_FLAG_IO_READ)))

// Code at addr is JIT compiled: ROM (fixed or switchable), not IO, not volatile (RAM code is interpreted).
#define pnes_addr_is_jit_rom(addr) \
	(((addr) >= ROM_BASE) && !(pnes_page((addr)).flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE)))

// Code at addr lives in a switchable PRG slot: what is there depends on the mapper registers.
#define pnes_addr_is_banked(addr) \
	(((addr) >= ROM_BASE) && !(pnes_page((addr)).flags & PAGE_FLAG_FIXED))

// CIRAM index of a nametable address ($2000-$3EFF) under a mirroring mode.
static pnes_inline u16 pnes_ciram_index(mirroring_t mirroring, u16 addr)
{
	switch(mirroring)
	{
		case mirroring_horizontal:	return ((addr >> 1) & 0x400) | (addr & 0x3FF);
		case mirroring_one_lower:	return addr & 0x3FF;
		case mirroring_one_upper:	return 0x400 | (addr & 0x3FF);
		default:					return addr & 0x7FF;
	}
}

bool pnes_initialize(const pheap_alloc_config_t *mem_alloc, const pheap_alloc_config_t *exec_alloc);

void pnes_set_start_of_frame_callback(pnes_on_frame cb, void *context);
void pnes_set_end_of_frame_callback(pnes_on_frame cb, void *context);

// Set a controller's input (0 or 1). The value persists until set again; the controller
// keeps returning it. Replay and the keyboard both drive input through this.
void pnes_set_input(u8 controller_id, u8 value);

u8 pnes_read_u8(u16 addr);
u16 pnes_read_u16(u16 addr);
void pnes_write_u8(u16 addr, u8 v);

void pnes_dump(void);

bool pnes_load_rom(const char *filename);
void pnes_power_on(void); // power cycle the loaded ROM (RAM cleared, CPU/PPU restarted)
void pnes_reset(void); // soft reset: CPU/PPU restarted, memory kept
bool pnes_load_rom_mem(const void *data, size_t size);

// A snapshot is a linear blob (size + memcpy of the saveable prefix), safe to write to
// disk. Use at a frame boundary. Load requires the same ROM; it keeps translations.
typedef struct pnes_snapshot
{
	u32 size;
	u8 data[];
}
pnes_snapshot_t;

pnes_snapshot_t *pnes_snapshot_create(void);
void pnes_snapshot_save(pnes_snapshot_t *out);
bool pnes_snapshot_load(const pnes_snapshot_t *in);

// Draw the frame that just finished into out (PNES_NES_WIDTH * PNES_NES_HEIGHT pixels,
// R,G,B,A bytes). Only valid inside the end-of-frame callback.
void pnes_render_frame(const pnes_state_t *inst, u32 *out);

bool pnes_emu_step(void);
bool pnes_emu_run_frame(void);
bool pnes_jit_run_frame(void);

u32 jit_exec(void);
// Make the JIT charge what the interpreter charges: +1 cycle for a taken branch (+2 across a
// page) and +1 for an indexed read that crosses a page. Off by default: it costs a little speed
// and games rarely depend on it, but a movie only stays in sync over a long run with it on.
// Drops every translation.
void pnes_jit_set_exact_timing(bool on);

void jit_clear_all(void);		// drop every translation (deferred to the next jit_exec while JIT code runs)
void jit_sync_entries(void);	// jit_entry follows the current PRG mapping (mappers call it after a switch)

extern pnes_tls pnes_state_t *pnes;

//
// cpuclk/emuclk from intclk while JIT code runs (intclk is the only clock it maintains).
// pnes_sync_clocks(): call from an IO handler before using cpuclk. No-op under the
// interpreter, which keeps all three current itself.
//
static pnes_inline void pnes_sync_clocks_from(pnes_state_t *s)
{
	const s64 consumed = (s64)s->jit_base_intclk - (s64)s->intclk;
	s->cpuclk = s->jit_base_cpuclk + consumed;
	s->emuclk = s->jit_base_emuclk + consumed;
}

static pnes_inline void pnes_sync_clocks(pnes_state_t *s)
{
	if(s->jit_active)
	{
		pnes_sync_clocks_from(s);
	}
}

#include "stats.h"

#endif // __PNES_H_DEF__

