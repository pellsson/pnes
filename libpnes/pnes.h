#ifndef __PNES_H_DEF__
#define __PNES_H_DEF__

#include "pheap/pheap.h"

#include "types.h"
#include "gen_types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(PNES_WIN)
	#define pnes_inline 		__forceinline
	#define pnes_no_inline 		__noinline
	#define pnes_likely(x)		(x)
	#define pnes_unlikely(x)	(x)
	#define pnes_trap()			__debugbreak()
#elif defined(PNES_LNX)
	#define pnes_inline 		__attribute__((always_inline)) inline 
	#define pnes_no_inline		__attribute__ ((noinline))
	#define pnes_likely(x)      __builtin_expect((x),1)
	#define pnes_unlikely(x)    __builtin_expect((x),0)
	#define pnes_trap()			asm("int3")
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
		pnes_trap(); \
	}

#define pnes_fatal(...) \
	printf("[PNES FATAL]: " __VA_ARGS__); \
	pnes_trap(); \
	exit(0xb00b5)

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

typedef u8 (*page_read_u8_proto)(u16);
typedef void (*page_write_u8_proto)(u16, u8);

#define PT_IDX(v) ((v) / PNES_PAGE_SIZE)
#define PT_OFF(v) ((v) & (PNES_PAGE_SIZE - 1))

#define pnes_offsetof(t, m) ((u32)(uptr)(&(((const t *)0)->m)))
#define pnes_countof(x) ((u32)(sizeof((x)) / sizeof(x[0])))

#pragma pack(push, 1)

typedef u8 (*read_cb)(u16 addr);
typedef void (*write_cb)(u16 addr, u8 v);

#include "hybrid.h"
#include "pnes.hybrid"

#pragma pack(pop)

extern pnes_state_t *pnes;

typedef struct opcode
{
	mnem_t mnem;
	oper_t oper;
	u8 rflags;
	u8 wflags;
}
opcode_t;

typedef union addr
{
	struct
	{
		u16 bank;
		u16 addr;
	};
	u32 full;
}
addr_t;

typedef struct decode
{
	const opcode_t *op;
	addr_t addr;
	u32 size;
	union
	{
		u8 as_u8;
		s8 as_s8;
		u16 as_u16;
		s16 as_s16;
	}
	operand;
}
decode_t;

#define pnes_logf(...)		printf("[LOG] " __VA_ARGS__)
#define pnes_errorf(...)	printf("[ERR] " __VA_ARGS__)

#define pnes_page_idx(addr) ((addr) >> PAGE_SHIFT)
#define pnes_page(addr) pnes->page_table[pnes_page_idx((addr))]
#define pnes_page_is_simple_r(addr) \
	(PAGE_FLAG_FIXED == (pnes_page((addr)).flags & (PAGE_FLAG_FIXED | PAGE_FLAG_IO_READ)))

bool pnes_initialize(void);

u8 pnes_read_u8(u16 addr);
u16 pnes_read_u16(u16 addr);
void pnes_write_u8(u16 addr, u8 v);

void pnes_dump(void);

u8 ppu_read_u8(u16 addr);
void ppu_write_u8(u16 addr, u8 v);

u8 io_read_u8(u16 addr);
void io_write_u8(u16 addr, u8 v);

void pnes_emu_step(void);

bool decode_at(decode_t *dis, u16 addr);
const char *decode_get_disasm(const decode_t *dis);
const char *decode_at_get_disasm(decode_t *dis, u16 addr);

bool jit_exec(void);

#endif // __PNES_H_DEF__

