#ifndef __PNES_DECODE_H_DEF__
#define __PNES_DECODE_H_DEF__

#include "pnes.h"

typedef struct opcode
{
	mnem_t mnem;
	oper_t oper;
	u8 rflags;
	u8 wflags;
	u8 rregs;
	u8 wregs;
	u8 cycles;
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

bool decode_at(decode_t *dis, u16 addr);
const char *decode_get_disasm(const decode_t *dis);
const char *decode_at_get_disasm(decode_t *dis, u16 addr);

#endif // __PNES_DECODE_H_DEF__

