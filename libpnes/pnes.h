#ifndef __PNES_H_DEF__
#define __PNES_H_DEF__

#include "types.h"

#include "gen_types.h"

#include <stdio.h>
#include <string.h>

#if defined(PNES_WIN)
	#define pnes_inline __forceinline
#elif defined(PNES_LNX)
	#define pnes_inline __attribute__((always_inline)) inline 
#else
	#error Must define what platform to build for
#endif

#define PNES_FLAG_N 0x80
#define PNES_FLAG_V 0x40
#define PNES_FLAG_X 0x20 // always 1
#define PNES_FLAG_B 0x10
#define PNES_FLAG_D 0x08
#define PNES_FLAG_I 0x04
#define PNES_FLAG_Z 0x02
#define PNES_FLAG_C 0x01

typedef u8 (*mapper_read_u8_proto)(u16);
typedef void (*mapper_write_u8_proto)(u16, u8);

typedef struct pnes_state
{
	u16 pc;
	u8 status;
	u8 a;
	u8 x;
	u8 y;
	u8 sp;
	u8 ram[0x800];

	mapper_read_u8_proto mapper_read_u8;
	mapper_write_u8_proto mapper_write_u8;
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

typedef struct decode
{
	const opcode_t *op;
	// add bank here??
	u16 addr;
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

u8 ppu_read_reg(u32 reg);
void ppu_write_reg(u32 reg, u8 v);
void ppu_dma_oam(u8 v);

bool decode_at(decode_t *dis, u16 addr);
const char *decode_get_disasm(const decode_t *dis);
const char *decode_at_get_disasm(decode_t *dis, u16 addr);

void emu_init(void);
void emu_step(void);
void emu_dump(void);

#endif // __PNES_H_DEF__

