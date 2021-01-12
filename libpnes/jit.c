#include "pnes.h"

#include <stdlib.h>
#include <windows.h>

typedef enum il_op
{
	op_clear_flag,
	op_set_flag,
	op_move,
	op_jmp,
	op_cmp,
	op_add,
	op_nop,
}
il_op_t;

typedef enum il_oper_type
{
	il_oper_none,
	il_oper_a,
	il_oper_x,
	il_oper_y,
	il_oper_sp,
	il_oper_flag_n,
	il_oper_flag_v,
	il_oper_flag_o,
	il_oper_flag_d,
	il_oper_flag_i,
	il_oper_flag_z,
	il_oper_flag_c,
	il_oper_num_regs,
	il_oper_imm,
	il_oper_mem,
	il_oper_jmp_ind
}
il_oper_type_t;

typedef enum il_regstate
{
	il_regstate_uninit,
	il_regstate_init,
	il_regstate_const
}
il_regstate_t;

typedef struct il_regcontent
{
	il_regstate_t state;
	u32 value;
}
il_regcontent_t;

typedef struct il_cpustate
{
	il_regcontent_t	reg[il_oper_num_regs];
}
il_cpustate_t;

typedef struct il_operand
{
	il_oper_type_t type;
	union
	{
		struct
		{
			u16 value_lo;
			u16 value_hi;
		};
		u16 addr;
		u8 immidiate;
		u32 value;
	};
}
il_operand_t;

typedef struct instruction
{
	il_op_t operation;
	il_operand_t operand[2];
	il_cpustate_t state;
	const opcode_t *org_op;
}
instruction_t;

typedef struct block
{
	instruction_t instr[64];
	instruction_t *instr_buf;
	u32 num_instr;
	u32 alloc_instr;
}
block_t;

static void make_constant(il_cpustate_t *cs, il_oper_type_t oper, u32 value)
{
	cs->reg[oper].state = il_regstate_const;
	cs->reg[oper].value = value;
}

static void add_instruction(block_t *block, il_op_t op,
	il_oper_type_t dst_type, u32 dst, il_oper_type_t src_type, u32 src,
	const opcode_t *org_op, const il_cpustate_t *cs)
{
	instruction_t *p;

	if(block->num_instr < pnes_countof(block->instr))
	{
		p = block->instr + block->num_instr;
	}
	else
	{
		u32 index = (block->num_instr - pnes_countof(block->instr));

		if(index >= block->alloc_instr)
		{
			block->alloc_instr = (block->num_instr * 2);
			block->instr_buf = realloc(block->instr_buf, block->alloc_instr);
		}

		p = block->instr_buf + index;
	}

	p->operation = op;
	p->operand[0].type = dst_type;
	p->operand[0].value = dst;
	p->operand[1].type = src_type;
	p->operand[1].value = src;
	p->org_op = org_op;
	memcpy(&p->state, cs, sizeof(p->state));

	++block->num_instr;
}

static bool _conv_store_operand(il_operand_t *out, const decode_t *d)
{
	switch(d->op->oper)
	{
		case oper_abs:
		case oper_abs_x:
		case oper_abs_y:
		case oper_ind_x:
		case oper_ind_y:
		case oper_zpg:
		case oper_zpg_x:
		case oper_zpg_y:
			out->type = il_oper_mem;
			out->addr = d->operand.as_u16;
			break;
		default:
			return false;
	}
	return true;
}

static void convert_store_operand(il_operand_t *out, const decode_t *d)
{
	if(_conv_store_operand(out, d))
	{
		return;
	}

	pnes_errorf("Unconvertable load-operand %d\n", d->op->oper);
	pnes_trap();
}

static void convert_load_operand(il_operand_t *out, const decode_t *d)
{
	if(_conv_store_operand(out, d))
	{
		return;
	}

	if(oper_imm == d->op->oper)
	{
		out->type = il_oper_imm;
		out->immidiate = (u8)d->operand.as_u8;
		return;
	}

	pnes_errorf("Unconvertable load-operand %d\n", d->op->oper);
	pnes_trap();
}

static void add_clear_flag_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t flag)
{
	make_constant(cs, flag, 0);
	add_instruction(b, op_clear_flag, flag, 0, il_oper_none, 0, d->op, cs);
}

static void add_set_flag_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d , il_oper_type_t flag)
{
	make_constant(cs, flag, 1);
	add_instruction(b, op_set_flag, flag, 0, il_oper_none, 0, d->op, cs);
}

static void add_compare_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
{
	il_operand_t src;
	convert_load_operand(&src, d);
	add_instruction(b, op_cmp, reg, 0, src.type, src.value, d->op, cs);
}

static void add_load_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
{
	il_operand_t src;
	convert_load_operand(&src, d);
	if(il_oper_imm == src.type)
	{
		make_constant(cs, reg, src.value);
	}
	else
	{
		cs->reg[reg].state = il_regstate_init;
	}
	add_instruction(b, op_move, reg, 0, src.type, src.value, d->op, cs);
}

static void add_store_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
{
	il_operand_t dst;
	convert_store_operand(&dst, d);
	add_instruction(b, op_move, dst.type, dst.value, reg, 0, d->op, cs);
}

static void add_transfer_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t src, il_oper_type_t dst)
{
	cs->reg[dst] = cs->reg[src];
	add_instruction(b, op_move, dst, 0, src, 0, d->op, cs);
}

static void add_mem_add_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, s32 v)
{
	// TODO : Techincally decodes more memory modes than inc/dec supports, but whatever
	il_operand_t dst;
	convert_store_operand(&dst, d);
	dst.value_hi = (u16)v;
	add_instruction(b, op_add, dst.type, dst.value, il_oper_none, 0, d->op, cs);
}


static void add_reg_add_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t dst, s32 v)
{
	if(il_regstate_const == cs->reg[dst].state)
	{
		cs->reg[dst].value += v;
	}
	else
	{
		cs->reg[dst].state = il_regstate_init;
	}
	add_instruction(b, op_add, dst, v, il_oper_none, 0, d->op, cs);
}

static void add_nop_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d)
{
	add_instruction(&b, op_nop, il_oper_none, 0, il_oper_none, 0, d->op, cs); 
}

static bool translate_at(u16 addr)
{
	block_t b;
	memset(&b, 0, sizeof(b));

	il_cpustate_t cs;
	memset(&cs, 0, sizeof(cs));

	for(;;)
	{
		decode_t d;
		if(!decode_at(&d, addr))
		{
			pnes_errorf("Unable to translate at %04x:%04X\n", pnes.prg_bank, addr);
			return false;
		}
		//
		// TODO XXX : Make sure the instruction starts and end in the same bank
		//
		printf("%04X: %s\n", d.addr.addr, decode_get_disasm(&d));

		switch(d.op->mnem)
		{
/*
	mnem_brk,

	mnem_jmp,
	mnem_jsr,

	mnem_pha,
	mnem_php,
	mnem_pla,
	mnem_plp,

	mnem_rti,
	mnem_rts,
*/
			case mnem_adc: add_arith_instruction(&b, &cs, &d); break;
			case mnem_sbc: add_arith_instruction(&b, &cs, &d); break;
			case mnem_and: add_arith_instruction(&b, &cs, &d); break;
			case mnem_eor: add_arith_instruction(&b, &cs, &d); break;
			case mnem_ora: add_arith_instruction(&b, &cs, &d); break;

			case mnem_nop: add_nop_instruction(&b, &cs, &d); break;

			case mnem_lsr: add_shift_instruction(&b, &cs, &d); break;
			case mnem_asl: add_shift_instruction(&b, &cs, &d); break;
			case mnem_rol: add_shift_instruction(&b, &cs, &d); break;
			case mnem_ror: add_shift_instruction(&b, &cs, &d); break;

			case mnem_inc: add_mem_add_instruction(&b, &cs, &d, 1); break;
			case mnem_dec: add_mem_add_instruction(&b, &cs, &d, -1); break;

			case mnem_inx: add_reg_add_instruction(&b, &cs, &d, il_oper_x, 1); break;
			case mnem_iny: add_reg_add_instruction(&b, &cs, &d, il_oper_y, 1); break;
			case mnem_dex: add_reg_add_instruction(&b, &cs, &d, il_oper_x, -1); break;
			case mnem_dey: add_reg_add_instruction(&b, &cs, &d, il_oper_y, -1); break;

			case mnem_cmp: add_compare_instruction(&b, &cs, &d, il_oper_a); break;
			case mnem_cpx: add_compare_instruction(&b, &cs, &d, il_oper_x); break;
			case mnem_cpy: add_compare_instruction(&b, &cs, &d, il_oper_y); break;

			case mnem_clc: add_clear_flag_instruction(&b, &cs, &d, il_oper_flag_c); break;
			case mnem_cld: add_clear_flag_instruction(&b, &cs, &d, il_oper_flag_d); break;
			case mnem_cli: add_clear_flag_instruction(&b, &cs, &d, il_oper_flag_i); break;
			case mnem_clv: add_clear_flag_instruction(&b, &cs, &d, il_oper_flag_v); break;

			case mnem_sec: add_set_flag_instruction(&b, &cs, &d, il_oper_flag_c); break;
			case mnem_sed: add_set_flag_instruction(&b, &cs, &d, il_oper_flag_d); break;
			case mnem_sei: add_set_flag_instruction(&b, &cs, &d, il_oper_flag_i); break;

			case mnem_lda: add_load_instruction(&b, &cs, &d, il_oper_a); break;
			case mnem_ldx: add_load_instruction(&b, &cs, &d, il_oper_x); break;
			case mnem_ldy: add_load_instruction(&b, &cs, &d, il_oper_y); break;

			case mnem_jmp:
			{
				if(oper_jmp == d.op->oper)
				{
					// TODO XXX : If jump to self --- Fast forward entire frame!

					pnes_logf("Inlining unconditional jump => 0x%08X\n", d.operand.as_u16);
					// TODO XXX : Make sure it is the same bank
					addr = d.operand.as_u16;
					continue;
				}
				else
				{
					pnes_trap_assert(oper_ind == d.op->oper, "Unexpected JMP-operand");
					pnes_logf("END OF BLOCK FIX ME!\n");
					pnes_trap();
				}
			}
			break;

			case mnem_sta: add_store_instruction(&b, &cs, &d, il_oper_a); break;
			case mnem_stx: add_store_instruction(&b, &cs, &d, il_oper_x); break;
			case mnem_sty: add_store_instruction(&b, &cs, &d, il_oper_y); break;

			case mnem_tax: add_transfer_instruction(&b, &cs, &d, il_oper_a, il_oper_x); break;
			case mnem_tay: add_transfer_instruction(&b, &cs, &d, il_oper_a, il_oper_y); break;
			case mnem_tsx: add_transfer_instruction(&b, &cs, &d, il_oper_sp, il_oper_x); break;
			case mnem_txa: add_transfer_instruction(&b, &cs, &d, il_oper_x, il_oper_a); break;
			case mnem_txs: add_transfer_instruction(&b, &cs, &d, il_oper_x, il_oper_sp); break;
			case mnem_tya: add_transfer_instruction(&b, &cs, &d, il_oper_y, il_oper_a); break;

			case mnem_bcc:
			case mnem_bcs:
			case mnem_beq:
			case mnem_bmi:
			case mnem_bne:
			case mnem_bpl:
			case mnem_bvc:
			case mnem_bvs:
				pnes_logf("TODO FIX ME - Determine if a Jcc is actually cc\n");
				pnes_logf("End of block!\n");
				goto end_of_block;
			default:
				pnes_errorf("Unable to translate opcode!\n");
				exit(123);
		}

		addr += (u16)d.size;
	}
end_of_block:
	//
	// Successfully found the entire block, JIT it!
	//
	// assemble_block(&b);
	return true;
}

bool jit_exec(u16 addr)
{
	if(addr < 0x8000)
	{
		return false;
	}

	jit_page_t * const jit = pnes.jit_pages + (pnes.prg_bank * 0x8000) + (addr - 0x8000);
	if(JIT_FLAG_FORCE_EMU & jit->flags)
	{
		// pnes_logf("Saw page before - FORCE EMULATOR\n");
		return false;
	}
	if(!translate_at(addr))
	{
		jit->flags |= JIT_FLAG_FORCE_EMU;
		return false;
	}
	return true;
}

