#include "pnes.h"

#include <stdlib.h>

typedef enum il_op
{
	op_clear_flag,
	op_set_flag,
	op_move,
	op_jmp,
}
il_op_t;

typedef enum il_oper
{
	il_oper_none,
	il_oper_a,
	il_oper_x,
	il_oper_y,
	il_oper_sp,
	il_oper_flag_n,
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
il_oper_t;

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

typedef struct il_operand
{
	il_oper_t type;
	union
	{
		struct
		{
			u16 mem_type;
			u16 addr;
		};
		u8 immidiate;
		u32 value;
	};
}
il_operand_t;

typedef struct instruction
{
	il_op_t operation;
	il_operand_t operand[2];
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


static void make_constant(il_regcontent_t *rc, il_oper oper, u32 value)
{
	rc[oper].state = il_regstate_const;
	rc[oper].value = value;
}


static void add_instruction(block_t *block, il_op_t op,
	il_oper_t dst_type, u32 dst, il_oper_t src_type, u32 src)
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
			out->mem_type = (u16)d->op->oper;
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

static void add_clear_flag(block_t *b, il_regcontent_t *rc, il_operand_t flag)
{
	make_constant(rc, flag, 0);
	add_instruction(b, op_clear_flag, flag, 0, il_oper_none, 0);
}

static void add_set_flag(block_t *b, il_regcontent_t *rc, il_operand_t flag)
{
	make_constant(rc, flag, 1);
	add_instruction(b, op_set_flag, flag, 0, il_oper_none, 0);	
}

static void add_load_instruction(block_t *b, il_regcontent_t *rc, const decode_t *d, il_operand_t reg)
{
	il_operand_t tmp;
	convert_load_operand(&tmp, d);
	add_instruction(b, op_move, il_oper_a, 0, tmp_oper.type, tmp_oper.value);
}

static bool translate_at(u16 addr)
{
	block_t b;
	il_operand_t tmp_oper = {0};
	memset(&b, 0, sizeof(b));

	il_regcontent_t regcontent[il_oper_num_regs];
	memset(regcontent, 0, sizeof(regcontent));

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
	mnem_adc,
	mnem_and,
	mnem_asl,
	mnem_bcc,
	mnem_bcs,
	mnem_beq,
	mnem_bit,
	mnem_bmi,
	mnem_bne,
	mnem_bpl,
	mnem_brk,
	mnem_bvc,
	mnem_bvs,

	mnem_cmp,
	mnem_cpx,
	mnem_cpy,
	mnem_dec,
	mnem_dex,
	mnem_dey,
	mnem_eor,
	mnem_inc,
	mnem_inx,
	mnem_iny,
	mnem_jmp,
	mnem_jsr,
	mnem_lda,
	mnem_ldx,
	mnem_ldy,
	mnem_lsr,
	mnem_nop,
	mnem_ora,
	mnem_pha,
	mnem_php,
	mnem_pla,
	mnem_plp,
	mnem_rol,
	mnem_ror,
	mnem_rti,
	mnem_rts,
	mnem_sbc,
	mnem_sta,
	mnem_stx,
	mnem_sty,
	mnem_tax,
	mnem_tay,
	mnem_tsx,
	mnem_txa,
	mnem_txs,
	mnem_tya
*/
			case mnem_clc: add_clear_flag(&b, il_oper_flag_c); break;
			case mnem_cld: add_clear_flag(&b, il_oper_flag_d); break;
			case mnem_cli: add_clear_flag(&b, il_oper_flag_i); break;
			case mnem_clv: add_clear_flag(&b, il_oper_flag_v); break;
			case mnem_sec: add_set_flag(&b, il_oper_flag_c); break;
			case mnem_sed: add_set_flag(&b, il_oper_flag_d); break;
			case mnem_sei: add_set_flag(&b, il_oper_flag_i); break;
			case mnem_lda: add_load_instruction(&b, il_oper_a); break;
				break;
			case mnem_ldx:
				convert_load_operand(&tmp_oper, &d);
				add_instruction(&b, op_move, il_oper_x, 0, tmp_oper.type, tmp_oper.value);
				break;
			case mnem_ldy:
				convert_load_operand(&tmp_oper, &d);
				add_instruction(&b, op_move, il_oper_y, 0, tmp_oper.type, tmp_oper.value);
				break;
			case mnem_jmp:
			{
				if(oper_jmp == d.op->oper)
				{
					pnes_logf("Inlining unconditional jump => 0x%08X\n", d.operand.as_u16);
					// TODO XXX : Make sure it is the same bank
					addr = d.operand.as_u16;
					continue;
				}
				else
				{
					pnes_trap_assert(oper_ind == d.op->oper, "Unexpected JMP-operand");
					add_instruction(&b, op_jmp, il_oper_jmp_ind, d.operand.as_u16, il_oper_none, 0);
				}
			}
			break;
			case mnem_sta:
				convert_store_operand(&tmp_oper, &d);
				add_instruction(&b, op_move, tmp_oper.type, tmp_oper.value, il_oper_a, 0);
				break;
			case mnem_stx:
				convert_store_operand(&tmp_oper, &d);
				add_instruction(&b, op_move, tmp_oper.type, tmp_oper.value, il_oper_x, 0);
				break;
			case mnem_sty:
				convert_store_operand(&tmp_oper, &d);
				add_instruction(&b, op_move, tmp_oper.type, tmp_oper.value, il_oper_y, 0);
				break;
			case mnem_txs:
				add_instruction(&b, op_move, il_oper_sp, 0, il_oper_x, 0);
				break;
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
				return true;
			default:
				pnes_errorf("Unable to translate opcode!\n");
				exit(123);
				return false;
		}

		addr += d.size;
	}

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

