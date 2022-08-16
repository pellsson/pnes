#include "pnes.h"
#include "jit_private.h"

#include <stdlib.h>

#define is_gpr(x) ((x) >= il_oper_a && (x) <= il_oper_y)
#define is_gpr_or_sp(x) ((x) >= il_oper_a && (x) <= il_oper_sp)

#define x64_ah 4

#define x64_a_reg 0 
#define x64_p_reg 3 // ebx
#define x64_clobber0_reg 8
#define x64_clobber1_reg 9

static u8 to_x64reg(il_oper_type_t r)
{
	switch(r)
	{
		case il_oper_a:		return x64_a_reg; // eax
		case il_oper_x:		return 1; // ecx
		case il_oper_y:		return 2; // edx
		case il_oper_sp:	return 6; // esi
		default:			break;
	}

	pnes_fatal("Impossible register\n");
}

static bool emit_add_al_i8(u8 imm)
{
	printf("04 %02X\n", imm);
	return true;
}

static bool emit_add_r8_i8(u8 r, u8 imm)
{
	if(r >= 8)
	{
		printf("41 ");
		r -= 8;
	}
	printf("80 %02X %02X\n", 0xC0 | r, imm);
	return true;
}

static void emit_and_r8_i8(u8 r, u8 imm)
{
	if(r >= 8)
	{
		printf("41 ");
		r -= 8;
	}
	printf("80 %02X %02X\n", (0xE0 | r), imm);
}

static void emit_sete_r8(u8 r)
{
	if(r >= 8)
	{
		printf("41 ");
		r -= 8;
	}
	printf("0F 94 %02X\n", (0xC0 | r));
}

static void emit_shl_r8_1(u8 r)
{
	if(r >= 8)
	{
		printf("41 ");
		r -= 8;
	}
	printf("D0 %02X\n", 0xE0 | r);
}

static void emit_or_r8_r8(u8 dst, u8 src)
{
	u8 rex = 0;

	if(dst >= 8)
	{
		rex |= 0x44;
		dst -= 8;
	}
	if(src >= 8)
	{
		rex |= 0x41;
		src -= 8;
	}

	if(rex)
	{
		printf("%02X ", rex);
	}

	printf("08 %02X\n", 0xC0 | (dst << 3) | src);
}

static void emit_sahf(void)
{
	printf("9E\n");
}

static void clear_nz(u8 wf)
{
	pnes_trap_assert((0 == (wf & ~(PNES_FLAG_N | PNES_FLAG_Z))), "Impossible flags for clear_nz\n");
	if(!wf)
	{
		return;
	}
	//
	// Clear the affected flags (and r, ~flags)
	//
	emit_and_r8_i8(x64_p_reg, ~wf);
}

static void update_nz(u8 wf)
{
	pnes_trap_assert(0 == (wf & ~(PNES_FLAG_N | PNES_FLAG_Z)), "Impossible flags for update_nz\n");

	if(wf & PNES_FLAG_Z)
	{
		emit_sete_r8(x64_clobber0_reg);
		emit_shl_r8_1(x64_clobber0_reg);
		emit_or_r8_r8(x64_p_reg, x64_clobber0_reg);
	}

	if(wf & PNES_FLAG_N)
	{
		emit_sahf();
		emit_and_r8_i8(x64_ah, 0x80);
		emit_or_r8_r8(x64_p_reg, x64_ah);
	}
}

static bool mov_r_i(u8 r, u8 imm)
{
	if(r >= 8)
	{
		printf("41 ");
		r -= 8;
	}
	printf("%02X %02X\n", 0xB0 + r, imm);
	return true;
}

static bool mov_r_r(u8 dst, u8 src)
{
	u8 rex = 0;
	if(dst >= 8)
	{
		rex |= 0x41;
		dst -= 8;
	}
	if(src >= 8)
	{
		rex |= 0x44;
		src -= 8;
	}
	if(rex)
	{
		printf("%02X ", rex);
	}

	printf("%02X %02X\n", 0x88, 0xC0 | ((dst & 0x07) << 3) | (src & 0x07));
	return true;
}

static bool mov_m_i(u8 *ptr, u8 imm)
{
	// TODO XXX [rip+ptr]
	u32 wrt_addr = (u32)(uptr)ptr;
	printf("C6 05 %02X %02X %02X %02X %02X\n",
		wrt_addr & 0xFF, (wrt_addr >> 8) & 0xFF, (wrt_addr >> 16) & 0xFF, (wrt_addr >> 24) & 0xFF,
		imm);
	return true;
}

static bool mov_m_r(u8 *ptr, u8 reg)
{
	// TODO XXX [rip+ptr]
	u32 wrt_addr = (u32)(uptr)ptr;
	if(reg >= 8)
	{
		reg -= 8;
		printf("44 ");
	}
	printf("88 %02X %02X %02X %02X %02X\n",
		((reg & 7) << 3) | 0x05,
		wrt_addr & 0xFF, (wrt_addr >> 8) & 0xFF, (wrt_addr >> 16) & 0xFF, (wrt_addr >> 24) & 0xFF);
	return true;
}

static bool mov_r_m(u8 reg, u8 *ptr)
{
	u32 wrt_addr = (u32)(uptr)ptr;
	if(reg >= 8)
	{
		reg -= 8;
		printf("44 ");
	}
	printf("8a %02X %02X %02X %02X %02X\n",
		(((reg & 7) << 3) | 0x05),
		wrt_addr & 0xFF, (wrt_addr >> 8) & 0xFF, (wrt_addr >> 16) & 0xFF, (wrt_addr >> 24) & 0xFF);
	return true;
}

static bool incdec_r(bool inc, u8 reg, u8 wf)
{
	clear_nz(wf);
	if(reg >= 8)
	{
		reg -= 8;
		printf("41 ");
	}
	printf("FE %02X\n", (inc ? 0xC0 : 0xC8) | (reg & 0x07));
	update_nz(wf);
	return true;
}

static bool inc_r(u8 reg, u8 wf)
{
	return incdec_r(true, reg, wf);
}

static bool dec_r(u8 reg, u8 wf)
{
	return incdec_r(false, reg, wf);
}

static bool add_r_i(u8 reg, u8 imm, u8 wf)
{
	bool rc = false;

	if(0xFF == imm)
	{
		return dec_r(reg, wf);
	}
	else if(0x01 == imm)
	{
		return inc_r(reg, wf);
	}

	clear_nz(wf);

	if(0 == reg) // al
	{
		rc = emit_add_al_i8(imm);
	}
	else
	{
		rc = emit_add_r8_i8(reg, imm);
	}

	if(rc)
	{
		update_nz(wf);
	}

	return rc;
}

static bool cmp_r_i(u8 reg, u8 imm)
{
	if(0 == reg)
	{
		printf("3C %02X\n", imm);
		return true;
	}

	if(reg >= 8)
	{
		printf("41 ");
		reg -= 8;
	}

	printf("80 %02X %02X\n", 0xF8 | (reg & 0x07), imm);
	return true;
}

static bool adc_r_i(u8 reg, u8 imm)
{
	pnes_trap_assert(x64_a_reg == reg, "Impossible ADC against non-A reg?\n");
	printf("14 %02X\n", imm);
	return true;
}

static bool xor_r_i(u8 reg, u8 imm)
{
	pnes_trap_assert(x64_a_reg == reg, "Impossible ADC against non-A reg?\n");
	printf("34 %02X\n", imm);
	return true;
}

typedef bool (*enc_nomem)(u8, u8, u8);
typedef bool (*enc_dstmem)(u8 *, u8, u8);
typedef bool (*enc_srcmem)(u8, u8 *, u8);

static bool encode_x64(const instruction_t *p,
	enc_nomem enc_r_i, enc_nomem enc_r_r,
	enc_dstmem enc_m_i, enc_dstmem enc_m_r,
	enc_srcmem enc_r_m)
{
	const il_operand_t * const dst = p->operand + 0;
	const il_operand_t * const src = p->operand + 1;

	u8 wflags = p->org_op->wflags;

	if(il_oper_imm == src->type)
	{
		if(is_gpr(dst->type))
		{
			return enc_r_i ? enc_r_i(to_x64reg(dst->type), src->immidiate, wflags) : false;
		}
	}
	else if(il_oper_mem == src->type)
	{
		page_entry_t * const pe = pnes.page_table[PT_IDX(dst->addr)];

		if(PAGE_FLAG_JIT_DIRECT_READ & pe->header.flags)
		{
			u8 *target = pe->data + PT_OFF(src->addr);

			if(is_gpr(dst->type))
			{
				return enc_r_m ? enc_r_m(to_x64reg(dst->type), target, wflags) : false;
			}
		}
	}
	else if(is_gpr_or_sp(src->type) && is_gpr_or_sp(dst->type))
	{
		return enc_r_r ? enc_r_r(to_x64reg(dst->type), to_x64reg(src->type), wflags) : false;
	}
	else if(il_oper_mem == dst->type)
	{
		page_entry_t * const pe = pnes.page_table[PT_IDX(dst->addr)];

		if(PAGE_FLAG_JIT_DIRECT_WRITE & pe->header.flags)
		{
			u8 *target = pe->data + PT_OFF(dst->addr);
			if(is_gpr(src->type))
			{
				return enc_m_r ? enc_m_r(target, to_x64reg(src->type), wflags) : false;
			}
			else if(il_oper_imm == src->type)
			{
				return enc_m_i ? enc_m_i(target, src->immidiate, wflags) : false;
			}
		}
	}
	return false;
}

static bool nop(const instruction_t *p)
{
	pnes_trap_assert(il_oper_none == p->operand[0].type, "NOP cant have operands?\n");
	printf("90\n");
	return true;
}

static bool encode_x64_ccend(const instruction_t *p)
{
	u32 on_branch = p->operand[0].addr;
	u32 on_no_branch = p->operand[1].addr;

	uint8_t dest_reg = x64_clobber1_reg;
	uint8_t cond_reg = x64_clobber0_reg;

	uint8_t cmov_rex = 0;

	if(cond_reg >= 8)
	{
		printf("41 ");
		cond_reg -= 8;
		cmov_rex |= 0x41;
	}

	printf("%02X %02X %02X %02X %02X\n", 
		0xB8 + cond_reg, 
		on_branch & 0xFF, (on_branch >> 8) & 0xFF,
		(on_branch >> 16) & 0xFF, (on_branch >> 24) & 0xFF);

	if(dest_reg >= 8)
	{
		printf("41 ");
		dest_reg -= 8;
		cmov_rex |= 0x44;
	}

	printf("%02X %02X %02X %02X %02X\n",
		0xB8 + dest_reg,
		on_no_branch & 0xFF, (on_no_branch >> 8) & 0xFF,
		(on_no_branch >> 16) & 0xFF, (on_no_branch >> 24) & 0xFF);

	uint8_t cmov_opcode;

	switch(p->org_op->mnem)
	{
		case mnem_bcc:
			cmov_opcode = 0x43; // CMOVAE
			break;
		case mnem_bcs:
			cmov_opcode = 0x42; // CMOVB
			break;
		case mnem_beq:
			cmov_opcode = 0x44; // CMOVZ
			break;
		case mnem_bmi:
			cmov_opcode = 0x48; // CMOVS
			break;
		case mnem_bne:
			cmov_opcode = 0x45; // CMOVNZ
			break;
		case mnem_bpl:
			cmov_opcode = 0x49; // CMOVNS
			break;
		case mnem_bvc:
			cmov_opcode = 0x41; // CMOVNO
			break;
		case mnem_bvs:
			cmov_opcode = 0x40; // CMOVO
			break;
		default:
			pnes_fatal("Impossible CMOV\n");
			return false;
	}

	if(0 != cmov_rex)
	{
		printf("%02X ", cmov_rex);
	}
	printf("0F %02X %02X\n", cmov_opcode, 
		(0xC0 | ((dest_reg & 0x07) << 3) | (cond_reg & 0x03)));
	// MOV [pnes.pc], reg
	// JMP jit_exec
	return true;
}

bool jit_assemble_block(block_t *b)
{
	u32 i;
	const instruction_t *p = b->instr;
	for(i = 0; i < b->num_instr; ++i)
	{
		bool rc = true;
		switch(p->operation)
		{
			case op_cflag:
				// TODO : Track what flags to set.
				break;
			case op_sflag:
				break;
			case op_add:
				rc = encode_x64(p, add_r_i, NULL, NULL, NULL, NULL);
				break;
			case op_move:
				rc = encode_x64(p, mov_r_i, mov_r_r, mov_m_i, mov_m_r, mov_r_m);
				break;
			case op_cmp:
				rc = encode_x64(p, cmp_r_i, NULL, NULL, NULL, NULL);
				break;
			case op_adc:
				rc = encode_x64(p, adc_r_i, NULL, NULL, NULL, NULL);
				break;
			case op_xor:
				rc = encode_x64(p, xor_r_i, NULL, NULL, NULL, NULL);
				break;
			case op_nop:
				rc = nop(p);
				break;
			case op_ccend:
				rc = encode_x64_ccend(p);
				break;
			default:
				pnes_fatal("Unsupported operation: 0x%02X\n", p->operation);
		}
		if(!rc)
		{
			pnes_fatal("Unsupported operand: 0x%02X\n", p->operation);
		}
		++p;
	}

	return true;	
}


