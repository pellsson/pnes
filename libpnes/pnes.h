#ifndef __PNES_H_DEF__
#define __PNES_H_DEF__

#include "types.h"
#include "gen_types.h"

#include <stdio.h>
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

#define PNES_PAGE_SIZE 0x400
#define PNES_NUM_PAGES (0x10000 / PNES_PAGE_SIZE)
#define PT_IDX(v) ((v) / PNES_PAGE_SIZE)
#define PT_OFF(v) ((v) & (PNES_PAGE_SIZE - 1))

#define pnes_countof(x) ((u32)(sizeof((x)) / sizeof(x[0])))

typedef struct page_header
{
	u32 flags;
	page_read_u8_proto read;
	page_write_u8_proto write;
}
page_header_t;

typedef struct page_entry
{
	page_header_t header;
	u8 data[PNES_PAGE_SIZE];
}
page_entry_t;

#define JIT_FLAG_FORCE_EMU 0x01

typedef struct jit_page
{
	u32 flags;
	u32 cycles;
	u16 next_addr;
	u8 jcc_mask;
	u8 jcc_value;
	u8 *ptr;
}
jit_page_t;

typedef struct pnes_state
{
	u16 pc;
	u8 status;
	u8 a;
	u8 x;
	u8 y;
	u8 sp;

	u64 cpu_cycles;

	u8 prg_bank;
	u8 num_prg_banks;

	jit_page_t *jit_pages;

	page_header_t *invalid_page;
	page_entry_t *page_table[PNES_NUM_PAGES];
}
pnes_state_t;

extern pnes_state_t pnes;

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

u8 joy_read_pad(u32 pad);
void joy_strobe_pad(u32 pad, u8 value);

u8 apu_read_u8(u16 addr);
void apu_write_u8(u16 addr, u8 v);

u8 ppu_read_u8(u16 reg);
void ppu_write_u8(u16 reg, u8 v);
void ppu_dma_oam(u8 v);

bool decode_at(decode_t *dis, u16 addr);
const char *decode_get_disasm(const decode_t *dis);
const char *decode_at_get_disasm(decode_t *dis, u16 addr);

bool emu_init(void);
void emu_power(void);
void emu_step(void);
void emu_dump(void);

u8 emu_read_u8(u16 addr);
u16 emu_read_u16(u16 addr);

void jit_init(void);
bool jit_exec(u16 addr);

#endif // __PNES_H_DEF__

