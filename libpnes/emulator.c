#include "pnes.h"

#include <stdlib.h>

pnes_inline static void push(u8 v)
{
	pnes->ram[0x100 | pnes->sp--] = v;
}

pnes_inline static u8 pop(void)
{
	return pnes->ram[0x100 | (++pnes->sp)];
}

pnes_inline static u16 read_u16_no_carry(u16 addr)
{
	u16 lo = ((u16)pnes_read_u8(addr));
	return lo | (((u16)pnes_read_u8((addr & 0xFF00) | ((addr + 1) & 0xFF))) << 8);	
}

#include "gen_lookups.h"

typedef enum int_type
{
	int_type_nmi,
	int_type_rst,
	int_type_brk,
	int_type_irq
}
int_type_t;

static const u16 int_vectors[] = { 0xFFFA, 0xFFFC, 0xFFFE, 0xFFFE };

pnes_inline static void update_nz(u8 v)
{
	pnes->status &= ~(PNES_FLAG_N | PNES_FLAG_Z);
	pnes->status |= nz_lookup[v];
}

pnes_inline static void update_cv(u8 x, u8 y, s16 r)
{
	pnes->status &= ~(PNES_FLAG_C | PNES_FLAG_V);
	pnes->status |= (((u16)r) >> 8) & 1;
	pnes->status |= (~(x ^ y) & (x ^ r) & 0x80) >> 1;
}

pnes_inline static void interrupt(int_type_t type)
{
	if(int_type_rst != type)
	{
		push(pnes->pc >> 8);
		push(pnes->pc & 0xFF);
		push(pnes->status | PNES_FLAG_X | ((int_type_brk == type) ? PNES_FLAG_B : 0));
	}
	else
	{
		// Reset does the three pushes without writing: SP ends at $FD.
		pnes->sp -= 3;
		pnes->jammed = 0;
	}
	pnes->status |= PNES_FLAG_I;
	pnes->pc = pnes_read_u16(int_vectors[type]);
}

#define DECODE_NONE()
#define DECODE_ACC() 	uint8_t v = pnes->a
#define DECODE_IMM() 	uint8_t v = pnes_read_u8(pnes->pc++)
#define DECODE_REL() 	DECODE_IMM()
#define DECODE_ZPG() 	uint16_t addr = pnes_read_u8(pnes->pc++)
#define DECODE_ZPG_X() 	uint16_t addr = (pnes_read_u8(pnes->pc++) + pnes->x) & 0xFF
#define DECODE_ZPG_Y() 	uint16_t addr = (pnes_read_u8(pnes->pc++) + pnes->y) & 0xFF
#define DECODE_ABS() 	uint16_t addr = pnes_read_u16((pnes->pc += 2) - 2)
#define DECODE_ABS_X() \
	const uint16_t base = pnes_read_u16((pnes->pc += 2) - 2); \
	uint16_t addr = base + pnes->x; \
	(void)base
#define DECODE_ABS_Y() \
	const uint16_t base = pnes_read_u16((pnes->pc += 2) - 2); \
	uint16_t addr = base + pnes->y; \
	(void)base
#define DECODE_JMP() 	uint16_t addr = pnes_read_u16((pnes->pc += 2) - 2)
#define DECODE_IND() \
	uint16_t addr = pnes_read_u16((pnes->pc += 2) - 2); \
	addr = read_u16_no_carry(addr);
#define DECODE_IND_X() \
	DECODE_ZPG_X(); \
	addr = read_u16_no_carry(addr)
#define DECODE_IND_Y() \
	DECODE_ZPG(); \
	const uint16_t base = read_u16_no_carry(addr); \
	addr = base + pnes->y; \
	(void)base

// Not an instruction: the CPU jams on it until reset. Time goes on.
#define EXECUTE_INVALID() \
	pnes->jammed = 1; \
	--pnes->pc; \
	UPDATE_CYCLES(2)

#define EXECUTE_COMPARE(reg) \
	update_nz(reg - v); \
	pnes->status = (pnes->status & ~PNES_FLAG_C) | ((reg >= v) ? PNES_FLAG_C : 0)
#define EXECUTE_LOAD(reg) update_nz(reg = v)
#define EXECUTE_STORE(reg) pnes_write_u8(addr, reg)
#define EXECUTE_BRANCH(flag, c) \
	if((c) == (pnes->status & (flag))) \
	{ \
		const u16 from = pnes->pc; \
		pnes->pc += ((s8)v); \
		UPDATE_CYCLES(1 + (((from ^ pnes->pc) & 0xFF00) ? 1 : 0)); \
	}
#define EXECUTE_NOP()
#define EXECUTE_BRK() pnes->pc += 1; interrupt(int_type_brk)
#define EXECUTE_JMP() pnes->pc = addr

#define EXECUTE_PLP() pnes->status = pop()
#define EXECUTE_PHP() push(pnes->status | PNES_FLAG_B | PNES_FLAG_X)

#define EXECUTE_PLA() update_nz(pnes->a = pop())
#define EXECUTE_PHA() push(pnes->a)

#define EXECUTE_RTS() pnes->pc = (((u16)pop()) | (((u16)pop()) << 8)) + 1
#define EXECUTE_RTI() \
	EXECUTE_PLP(); \
	pnes->pc = ((u16)pop()) | (((u16)pop()) << 8)

#define EXECUTE_CLD() pnes->status &= ~PNES_FLAG_D
#define EXECUTE_SED() pnes->status |= PNES_FLAG_D
#define EXECUTE_CLC() pnes->status &= ~PNES_FLAG_C
#define EXECUTE_SEC() pnes->status |= PNES_FLAG_C
#define EXECUTE_CLI() pnes->status &= ~PNES_FLAG_I
#define EXECUTE_SEI() pnes->status |= PNES_FLAG_I
#define EXECUTE_CLV() pnes->status &= ~PNES_FLAG_V

#define EXECUTE_CMP() EXECUTE_COMPARE(pnes->a)
#define EXECUTE_CPX() EXECUTE_COMPARE(pnes->x)
#define EXECUTE_CPY() EXECUTE_COMPARE(pnes->y)
#define EXECUTE_LDA() EXECUTE_LOAD(pnes->a)
#define EXECUTE_LDX() EXECUTE_LOAD(pnes->x)
#define EXECUTE_LDY() EXECUTE_LOAD(pnes->y)
#define EXECUTE_ORA() update_nz(pnes->a |= v)
#define EXECUTE_EOR() update_nz(pnes->a ^= v)
#define EXECUTE_AND() update_nz(pnes->a &= v)
#define EXECUTE_JSR() \
	push((u8)((pnes->pc - 1) >> 8)); \
	push((u8)(pnes->pc - 1)); \
	pnes->pc = addr
#define EXECUTE_ADC() \
	s16 r = pnes->a + v + (pnes->status & 0x01); \
	update_cv(pnes->a, v, r); \
	update_nz(pnes->a = (u8)r)
#define EXECUTE_SBC() \
	s16 r = pnes->a + (v ^ 0xFF) + (pnes->status & 0x01); \
	update_cv(pnes->a, (v ^ 0xFF), r); \
	update_nz(pnes->a = (u8)r)
#define EXECUTE_DEC() \
	pnes_write_u8(addr, --v); \
	update_nz(v)
#define EXECUTE_INC() \
	pnes_write_u8(addr, ++v); \
	update_nz(v)
#define EXECUTE_ASL() \
	pnes->status = (pnes->status & ~PNES_FLAG_C) | (v >> 7); \
	v <<= 1; \
	update_nz(v)
#define EXECUTE_LSR() \
	pnes->status = (pnes->status & ~PNES_FLAG_C) | (v & 0x01); \
	v >>= 1; \
	update_nz(v)
#define EXECUTE_ROL() \
	u8 c = pnes->status & 0x01; \
	pnes->status = (pnes->status & ~PNES_FLAG_C) | (v >> 7); \
	v = (v << 1) | c; \
	update_nz(v)
#define EXECUTE_ROR() \
	u8 c = (pnes->status & 0x01) << 7; \
	pnes->status = (pnes->status & ~PNES_FLAG_C) | (v & 0x01); \
	v = (v >> 1) | c; \
	update_nz(v)
#define EXECUTE_STA() EXECUTE_STORE(pnes->a)
#define EXECUTE_STX() EXECUTE_STORE(pnes->x)
#define EXECUTE_STY() EXECUTE_STORE(pnes->y)

#define EXECUTE_DEX() update_nz(--pnes->x)
#define EXECUTE_DEY() update_nz(--pnes->y)
#define EXECUTE_INX() update_nz(++pnes->x)
#define EXECUTE_INY() update_nz(++pnes->y)

#define EXECUTE_BIT() \
	pnes->status &= ~(PNES_FLAG_N|PNES_FLAG_V|PNES_FLAG_Z); \
	pnes->status |= (0 == (pnes->a & v)) ? PNES_FLAG_Z : 0; \
	pnes->status |= (v & 0xC0)

#define EXECUTE_BEQ() EXECUTE_BRANCH(PNES_FLAG_Z, PNES_FLAG_Z)
#define EXECUTE_BNE() EXECUTE_BRANCH(PNES_FLAG_Z, 0)
#define EXECUTE_BCS() EXECUTE_BRANCH(PNES_FLAG_C, PNES_FLAG_C)
#define EXECUTE_BCC() EXECUTE_BRANCH(PNES_FLAG_C, 0)
#define EXECUTE_BVS() EXECUTE_BRANCH(PNES_FLAG_V, PNES_FLAG_V)
#define EXECUTE_BVC() EXECUTE_BRANCH(PNES_FLAG_V, 0)
#define EXECUTE_BMI() EXECUTE_BRANCH(PNES_FLAG_N, PNES_FLAG_N)
#define EXECUTE_BPL() EXECUTE_BRANCH(PNES_FLAG_N, 0)

#define EXECUTE_T(src, dst) update_nz(dst = src)
#define EXECUTE_TXA() EXECUTE_T(pnes->x, pnes->a)
#define EXECUTE_TAX() EXECUTE_T(pnes->a, pnes->x)
#define EXECUTE_TYA() EXECUTE_T(pnes->y, pnes->a)
#define EXECUTE_TAY() EXECUTE_T(pnes->a, pnes->y)
#define EXECUTE_TSX() EXECUTE_T(pnes->sp, pnes->x)
#define EXECUTE_TXS() pnes->sp = pnes->x

#define WRITEBACK_SHIFT_MEM() pnes_write_u8(addr, v)
#define WRITEBACK_SHIFT_ACC() pnes->a = v

#define UPDATE_CYCLES(n) \
	pnes->cpuclk += PNES_CPU_TO_MASTER(n); \
	pnes->emuclk += PNES_CPU_TO_MASTER(n); \
	pnes->intclk -= PNES_CPU_TO_MASTER(n)

#define UPDATE_CYCLES_PAGE_CROSS(base, addr) \
	if(((base) ^ (addr)) & 0xFF00) \
	{ \
		UPDATE_CYCLES(1); \
	}

#include "gen_emulator.h"

void emu_sync_to_status(void)
{
	u8 v = (pnes->N << 7) | (pnes->V << 6) | PNES_FLAG_X | PNES_FLAG_B
		 | (pnes->D << 3) | (pnes->I << 2) | (pnes->Z << 1) | pnes->C;
	pnes->status = v;
}

void emu_sync_from_status(void)
{
	*((u64 *)&pnes->C) = *(const u64 *)(plp_to_pnes + pnes->status);
}

void emu_step(void)
{
	dispatch_table[pnes_read_u8(pnes->pc++)]();
}

void emu_raise_nmi(void)
{
	// The interrupt sequence takes 7 cycles. B is only set in what BRK and PHP push.
	pnes->cpuclk += PNES_CPU_TO_MASTER(7);
	pnes->emuclk += PNES_CPU_TO_MASTER(7);
	pnes->status &= (u8)~PNES_FLAG_B;
	push((u8)(pnes->pc >> 8));
	push((u8)(pnes->pc & 0xFF));
	push((u8)(pnes->status | PNES_FLAG_X));
	pnes->status |= PNES_FLAG_I;
	const page_info_t *pg = pnes->page_table + pnes_page_idx(0xFFFA);
	if(pnes_likely(pg->data && !(pg->flags & PAGE_FLAG_IO_READ)))
	{
		u16 vec;
		memcpy(&vec, pg->data + pnes_page_off(0xFFFA), 2);
		pnes->pc = vec;
	}
	else
	{
		pnes->pc = pnes_read_u16(0xFFFA);
	}
	emu_sync_from_status();
}

void emu_reset(void)
{
	interrupt(int_type_rst);
	emu_sync_from_status();
}

void emu_power(void)
{
	pnes->cpuclk = 0;
	pnes->emuclk = 0;
	pnes->is_powered = 1;

	pnes->status = PNES_FLAG_X | PNES_FLAG_B;
	pnes->a = pnes->x = pnes->y = pnes->sp = 0;

	emu_reset();
}


