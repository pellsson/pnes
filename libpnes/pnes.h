#ifndef __PNES_H_DEF__
#define __PNES_H_DEF__

#include "types.h"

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

typedef struct pnes_state
{
	u16 pc;
	u8 status;
	u8 a;
	u8 x;
	u8 y;
	u8 sp;
	u8 ram[0x800];
}
pnes_state_t;

extern pnes_state_t pnes;

#define pnes_logf(...)		printf("[LOG] " __VA_ARGS__)
#define pnes_errorf(...)	printf("[ERR] " __VA_ARGS__)

u8 joy_read_pad(u32 pad);
void joy_strobe_pad(u32 pad, u8 value);

u8 apu_read_u8(u16 addr);
void apu_write_u8(u16 addr, u8 v);

u8 ppu_read_reg(u32 reg);
void ppu_write_reg(u32 reg, u8 v);
void ppu_dma_oam(u8 v);

u8 cart_read_u8(u16 addr);
void cart_write_u8(u16 addr, u8 v);

#endif // __PNES_H_DEF__

