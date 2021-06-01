#include "pnes.h"

#include <stdlib.h>

typedef enum int_type
{
	int_type_nmi,
	int_type_rst,
	int_type_brk,
	int_type_irq
}
int_type_t;

static const u16 int_vectors[] = { 0xFFFA, 0xFFFC, 0xFFFE, 0xFFFE };

static void invalid_write_u8(u16 addr, u8 v)
{
	pnes_errorf("Unmapped page 0x%04X written (%02X)\n", addr, v);
	exit(200);
}

static u8 invalid_read_u8(u16 addr)
{
	pnes_errorf("Unmapped page 0x%04X read\n", addr);
	exit(201);
}

static void shared_write_u8(u16 addr, u8 v)
{
	if(0x4016 == addr
	|| 0x4017 == addr)		{ joy_strobe_pad(addr & 1, v); }
	else if(0x4014 == addr)	{ ppu_dma_oam(v); }
	else if(addr < 0x4020)	{ apu_write_u8(addr, v); }
	// Write to PRG... 
}

static u8 shared_read_u8(u16 addr)
{
	if(0x4016 == addr || 0x4017 == addr)
	{
		return joy_read_pad(addr & 1);
	}
	else if(addr < 0x4020)
	{
		// Buggy OAM-access sent to APU
		return apu_read_u8(addr);
	}
	// TODO : Are there carts that actually use the 0x4020-0x4400 range?
	return 0xFF;
}

pnes_inline static void write_u8(u16 addr, u8 v)
{
	page_entry_t * const pe = pnes.page_table[PT_IDX(addr)];
	if(pnes_likely(NULL == pe->header.write))
	{
		pe->data[PT_OFF(addr)] = v;
		return;
	}
	pe->header.write(addr, v);
}

pnes_inline static u8 read_u8(u16 addr)
{
	const page_entry_t * const pe = pnes.page_table[PT_IDX(addr)];
	if(pnes_likely(NULL == pe->header.read))
	{
		return pe->data[PT_OFF(addr)];
	}
	return pe->header.read(addr);
}

pnes_inline static void push(u8 v)
{
	pnes.page_table[0]->data[0x100 | pnes.sp--] = v;
}

pnes_inline static u8 pop(void)
{
	return pnes.page_table[0]->data[0x100 | (++pnes.sp)];
}

pnes_inline static u16 read_u16(u16 addr)
{
	const page_entry_t * const pe = pnes.page_table[PT_IDX(addr)];
	if(pe->header.read)
	{
		return ((u16)read_u8(addr)) | (((u16)read_u8(addr + 1)) << 8);
	}
	if((PNES_PAGE_SIZE-1) == PT_OFF(addr))
	{
		return pe->data[PT_OFF(addr)] | read_u8(addr + 1);
	}
	return *((u16 *)(pe->data + PT_OFF(addr)));
}

pnes_inline static u16 read_u16_no_carry(u16 addr)
{
	u16 lo = ((u16)read_u8(addr));
	return lo | (((u16)read_u8((addr & 0xFF00) | ((addr + 1) & 0xFF))) << 8);	
}

pnes_inline static void interrupt(int_type_t type)
{
	if(int_type_rst != type)
	{
		if(int_type_brk == type)
		{
			pnes.pc += 1;
		}
		push(pnes.pc >> 8);
		push(pnes.pc & 0xFF);
		push(pnes.status | PNES_FLAG_X | ((int_type_brk == type) ? PNES_FLAG_B : 0));
	}
	pnes.status |= PNES_FLAG_I;
	pnes.pc = read_u16(int_vectors[type]);
}

#include "gen_lookups.h"

pnes_inline static void update_nz(u8 v)
{
	pnes.status &= ~(PNES_FLAG_N | PNES_FLAG_Z);
	// pnes.status |= (v & 0x80) | ((0 == v) << 1);
	pnes.status |= nz_lookup[v];
}

pnes_inline static void update_cv(u8 x, u8 y, s16 r)
{
	pnes.status &= ~(PNES_FLAG_C | PNES_FLAG_V);
	pnes.status |= (((u16)r) >> 8) & 1;
	pnes.status |= (~(x ^ y) & (x ^ r) & 0x80) >> 1;
}

#define DECODE_NONE()
#define DECODE_ACC() uint8_t v = pnes.a
#define DECODE_IMM() uint8_t v = read_u8(pnes.pc++)
#define DECODE_REL() DECODE_IMM()
#define DECODE_ZPG() uint16_t addr = read_u8(pnes.pc++)
#define DECODE_ZPG_X() uint16_t addr = (read_u8(pnes.pc++) + pnes.x) & 0xFF
#define DECODE_ZPG_Y() uint16_t addr = (read_u8(pnes.pc++) + pnes.y) & 0xFF
#define DECODE_ABS() uint16_t addr = read_u16((pnes.pc += 2) - 2)
#define DECODE_ABS_X() uint16_t addr = read_u16((pnes.pc += 2) - 2) + pnes.x
#define DECODE_ABS_Y() uint16_t addr = read_u16((pnes.pc += 2) - 2) + pnes.y
#define DECODE_JMP() uint16_t addr = read_u16((pnes.pc += 2) - 2)
#define DECODE_IND() \
	uint16_t addr = read_u16((pnes.pc += 2) - 2); \
	addr = read_u16_no_carry(addr);
#define DECODE_IND_X() \
	DECODE_ZPG_X(); \
	addr = read_u16_no_carry(addr)
#define DECODE_IND_Y() \
	DECODE_ZPG(); \
	addr = read_u16_no_carry(addr) + pnes.y

#define EXECUTE_INVALID() \
	pnes_errorf("Executing invalid instruction\n");

#define EXECUTE_COMPARE(reg) \
	update_nz(reg - v); \
	pnes.status = (pnes.status & ~PNES_FLAG_C) | ((reg >= v) ? PNES_FLAG_C : 0)
#define EXECUTE_LOAD(reg) update_nz(reg = v)
#define EXECUTE_STORE(reg) write_u8(addr, reg)
#define EXECUTE_BRANCH(flag, c) if((c) == (pnes.status & (flag))) { pnes.pc += ((s8)v); }
#define EXECUTE_NOP()
#define EXECUTE_BRK() interrupt(int_type_brk)
#define EXECUTE_JMP() pnes.pc = addr

#define EXECUTE_PLP() pnes.status = pop()
#define EXECUTE_PHP() push(pnes.status | PNES_FLAG_B | PNES_FLAG_X)

#define EXECUTE_PLA() update_nz(pnes.a = pop())
#define EXECUTE_PHA() push(pnes.a)

#define EXECUTE_RTS() pnes.pc = (((u16)pop()) | (((u16)pop()) << 8)) + 1
#define EXECUTE_RTI() \
	EXECUTE_PLP(); \
	pnes.pc = ((u16)pop()) | (((u16)pop()) << 8)

#define EXECUTE_CLD() pnes.status &= ~PNES_FLAG_D
#define EXECUTE_SED() pnes.status |= PNES_FLAG_D
#define EXECUTE_CLC() pnes.status &= ~PNES_FLAG_C
#define EXECUTE_SEC() pnes.status |= PNES_FLAG_C
#define EXECUTE_CLI() pnes.status &= ~PNES_FLAG_I
#define EXECUTE_SEI() pnes.status |= PNES_FLAG_I
#define EXECUTE_CLV() pnes.status &= ~PNES_FLAG_V

#define EXECUTE_CMP() EXECUTE_COMPARE(pnes.a)
#define EXECUTE_CPX() EXECUTE_COMPARE(pnes.x)
#define EXECUTE_CPY() EXECUTE_COMPARE(pnes.y)
#define EXECUTE_LDA() EXECUTE_LOAD(pnes.a)
#define EXECUTE_LDX() EXECUTE_LOAD(pnes.x)
#define EXECUTE_LDY() EXECUTE_LOAD(pnes.y)
#define EXECUTE_ORA() update_nz(pnes.a |= v)
#define EXECUTE_EOR() update_nz(pnes.a ^= v)
#define EXECUTE_AND() update_nz(pnes.a &= v)
#define EXECUTE_JSR() \
	push((u8)((pnes.pc - 1) >> 8)); \
	push((u8)(pnes.pc - 1)); \
	pnes.pc = addr
#define EXECUTE_ADC() \
	s16 r = pnes.a + v + (pnes.status & 0x01); \
	update_cv(pnes.a, v, r); \
	update_nz(pnes.a = (u8)r)
#define EXECUTE_SBC() \
	s16 r = pnes.a + (v ^ 0xFF) + (pnes.status & 0x01); \
	update_cv(pnes.a, (v ^ 0xFF), r); \
	update_nz(pnes.a = (u8)r)
#define EXECUTE_DEC() \
	write_u8(addr, --v); \
	update_nz(v)
#define EXECUTE_INC() \
	write_u8(addr, ++v); \
	update_nz(v)
#define EXECUTE_ASL() \
	pnes.status = (pnes.status & ~PNES_FLAG_C) | (v >> 7); \
	v <<= 1; \
	update_nz(v)
#define EXECUTE_LSR() \
	pnes.status = (pnes.status & ~PNES_FLAG_C) | (v & 0x01); \
	v >>= 1; \
	update_nz(v)
#define EXECUTE_ROL() \
	u8 c = pnes.status & 0x01; \
	pnes.status = (pnes.status & ~PNES_FLAG_C) | (v >> 7); \
	v = (v << 1) | c; \
	update_nz(v)
#define EXECUTE_ROR() \
	u8 c = (pnes.status & 0x01) << 7; \
	pnes.status = (pnes.status & ~PNES_FLAG_C) | (v & 0x01); \
	v = (v >> 1) | c; \
	update_nz(v)
#define EXECUTE_STA() EXECUTE_STORE(pnes.a)
#define EXECUTE_STX() EXECUTE_STORE(pnes.x)
#define EXECUTE_STY() EXECUTE_STORE(pnes.y)

#define EXECUTE_DEX() update_nz(--pnes.x)
#define EXECUTE_DEY() update_nz(--pnes.y)
#define EXECUTE_INX() update_nz(++pnes.x)
#define EXECUTE_INY() update_nz(++pnes.y)

#define EXECUTE_BIT() \
	pnes.status &= ~(PNES_FLAG_N|PNES_FLAG_V|PNES_FLAG_Z); \
	pnes.status |= (0 == (pnes.a & v)) ? PNES_FLAG_Z : 0; \
	pnes.status |= (v & 0xC0)

#define EXECUTE_BEQ() EXECUTE_BRANCH(PNES_FLAG_Z, PNES_FLAG_Z)
#define EXECUTE_BNE() EXECUTE_BRANCH(PNES_FLAG_Z, 0)
#define EXECUTE_BCS() EXECUTE_BRANCH(PNES_FLAG_C, PNES_FLAG_C)
#define EXECUTE_BCC() EXECUTE_BRANCH(PNES_FLAG_C, 0)
#define EXECUTE_BVS() EXECUTE_BRANCH(PNES_FLAG_V, PNES_FLAG_V)
#define EXECUTE_BVC() EXECUTE_BRANCH(PNES_FLAG_V, 0)
#define EXECUTE_BMI() EXECUTE_BRANCH(PNES_FLAG_N, PNES_FLAG_N)
#define EXECUTE_BPL() EXECUTE_BRANCH(PNES_FLAG_N, 0)

#define EXECUTE_T(src, dst) update_nz(dst = src)
#define EXECUTE_TXA() EXECUTE_T(pnes.x, pnes.a)
#define EXECUTE_TAX() EXECUTE_T(pnes.a, pnes.x)
#define EXECUTE_TYA() EXECUTE_T(pnes.y, pnes.a)
#define EXECUTE_TAY() EXECUTE_T(pnes.a, pnes.y)
#define EXECUTE_TSX() EXECUTE_T(pnes.sp, pnes.x)
#define EXECUTE_TXS() pnes.sp = pnes.x

#define WRITEBACK_SHIFT_MEM() write_u8(addr, v)
#define WRITEBACK_SHIFT_ACC() pnes.a = v

#define UPDATE_CYCLES(n) pnes.cpu_cycles += (n)

#include "gen_emulator.h"

bool emu_init(void)
{
	int i;

	page_entry_t *ram_lo = calloc(1, sizeof(page_entry_t));
	page_entry_t *ram_hi = calloc(1, sizeof(page_entry_t));
	page_header_t *ppu = calloc(1, sizeof(page_header_t));
	page_entry_t *shared = calloc(1, sizeof(page_entry_t));
	pnes.invalid_page = calloc(1, sizeof(page_header_t));

	memset(pnes.page_table, 0, sizeof(pnes.page_table));

	if(NULL == ram_lo || NULL == ram_hi
	|| NULL == ppu || NULL == shared
	|| NULL == pnes.invalid_page)
	{
		pnes_errorf("Unable to allocate RAM-pages\n");

		free(ram_lo);
		free(ram_hi);
		free(ppu);
		free(shared);
		free(pnes.invalid_page);

		return false;
	}

	//
	// Initialize page flags
	//
	ram_lo->header.flags = ram_hi->header.flags = (PAGE_FLAG_JIT_DIRECT_READ | PAGE_FLAG_JIT_DIRECT_WRITE);

	//
	// Initialize PT for RAM 0x0000-0x1FFFF
	//
	for(i = 0; i < (0x2000/PNES_PAGE_SIZE)/2; ++i)
	{
		pnes.page_table[(i * 2) + 0] = ram_lo;
		pnes.page_table[(i * 2) + 1] = ram_hi;
	}

	ppu->read = ppu_read_u8;
	ppu->write = ppu_write_u8;
	//
	// Initialize PT for PPU access 0x2000-0x3FFF
	//
	for(i = 0; i < 0x2000/PNES_PAGE_SIZE; ++i)
	{
		pnes.page_table[PT_IDX(0x2000) + i] = (page_entry_t *)ppu;
	}

	pnes.invalid_page->read = invalid_read_u8;
	pnes.invalid_page->write = invalid_write_u8;

	for(i = 0; i < 0xC000/PNES_PAGE_SIZE; ++i)
	{
		pnes.page_table[PT_IDX(0x4000) + i] = (page_entry_t *)pnes.invalid_page;
	}

	shared->header.read = shared_read_u8;
	shared->header.write = shared_write_u8;

	pnes.page_table[PT_IDX(0x4000)] = shared;

	return true;
}

void emu_power(void)
{
	pnes.status = 0;
	pnes.a = pnes.x = pnes.y = pnes.sp = 0;

	interrupt(int_type_rst);
}

void emu_step(void)
{
	dispatch_table[read_u8(pnes.pc++)]();
}

void emu_dump(void)
{
	u32 i = 0;
	decode_t d;
	const char *disasm = decode_at_get_disasm(&d, pnes.pc);
	printf("[CPU] %04X: ", pnes.pc);

	for(i = 0; i < 3; ++i)
	{
		if(i < d.size)
		{
			printf("%02X ", read_u8((u16)(pnes.pc + i)));
		}
		else
		{
			printf("   ");
		}
	}

	printf("%s", disasm);

	if(strlen(disasm) < 12)
	{
		for(i = 0; i < 12 - strlen(disasm); ++i)
		{
			putchar(' ');
		}
	}
	printf(" ; A: %02X, X: %02X, Y: %02X, SP: %04X, P: %02X\n",
		pnes.a, pnes.x, pnes.y, 0x100 | pnes.sp, pnes.status);
}

u8 emu_read_u8(u16 addr)
{
	return read_u8(addr);
}

u16 emu_read_u16(u16 addr)
{
	return read_u16(addr);
}

