#include "pnes.h"

#include <stdlib.h>
#include <stdarg.h>

typedef enum il_op
{
	op_clear_flag,
	op_set_flag,
	op_move,
	op_jmp,
	op_cmp,
	op_add,
	op_nop,
	op_adc,
	op_sbc,
	op_and,
	op_xor,
	op_or,
	op_asl,
	op_lsr,
	op_rol,
	op_ror,
	op_push,
	op_pop
}
il_op_t;

static const char *op_to_name[] =
{
	"CFL", "SFL", "MOV", "JMP", "CMP", "ADD", "NOP", "ADC", "SBC", "AND", "XOR", "OR ", "ASL", "LSR", "ROL", "ROR", "PSH", "POP"
};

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
	il_oper_p,
	il_oper_num_regs,
	il_oper_imm,
	il_oper_mem,
	il_oper_jmp_ind
}
il_oper_type_t;

static const char *oper_to_name[] =
{
	" ", "A", "X", "Y", "S", "n", "v", "o", "d", "i", "z", "c", "P", "?", "#", "M", "J"
};

typedef enum il_regstate
{
	il_regstate_unchanged,
	il_regstate_dirty,
	il_regstate_const
}
il_regstate_t;

static const char *state_to_name[] =
{
	"U", "D", "C"
};

typedef struct il_regcontent
{
	il_regstate_t state;
	u8 value;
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
	u16 org_addr;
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

void printf_cols(size_t n, const char *format, ...)
{
	size_t len;
	char v[128];
	va_list args;
	va_start(args, format);

	vsnprintf(v, sizeof(v), format, args);
	len = strlen(v);

	for(size_t i = 0; i < n; ++i)
	{
		v[len + i] = ' ';
	}

	v[n] = 0;
	printf("%s", v);
	va_end(args);
}

void dump_block(const block_t *b)
{
	decode_t d;
	printf("Block instructions: %d (%d)\n", b->num_instr, b->alloc_instr);

	for(u32 i = 0; i < b->num_instr; ++i)
	{
		const instruction_t *inst = (i < pnes_countof(b->instr))
			? (b->instr + i)
			: (b->instr_buf + (i - pnes_countof(b->instr)));

		printf("%04X: ", inst->org_addr);
		printf_cols(14, "%s", decode_at_get_disasm(&d, inst->org_addr));
		printf_cols(24, "=> %s %s %s (%04X, %04X)",
			op_to_name[inst->operation],
			oper_to_name[inst->operand[0].type], oper_to_name[inst->operand[1].type],
			inst->operand[0].value, inst->operand[1].value);
		printf(" ; ");
		for(il_oper_type_t reg = il_oper_a; reg < il_oper_num_regs; ++reg)
		{
			const il_regcontent_t *r = inst->state.reg + reg;
			if(il_regstate_unchanged == r->state)
			{
				printf("\x1b[91m");
			}
			else if(il_regstate_dirty == r->state)
			{
				printf("\x1b[93m");
			}
			else
			{
				printf("\x1b[92m");
			}
			printf_cols(7, "%s:%s:%02X", oper_to_name[reg], state_to_name[r->state], r->value);
		}

		printf("\x1b[0m\n");
	}

	// static const char *op_to_name[] =
	// static const char *oper_to_name[] =
	// static const char *state_to_name[] =
}

#define flag_const_and_eq(flag, v) \
	{ \
		const il_regcontent_t *f = (cs->reg + il_oper_flag_##flag); \
		if(il_regstate_const != f->state) \
		{ \
			return false; \
		} \
		return (v == f->value); \
	}

static bool is_unconditional(const il_cpustate_t *cs, const decode_t *d)
{
	switch(d->op->mnem)
	{
		case mnem_bcc: flag_const_and_eq(c, 0);
		case mnem_bcs: flag_const_and_eq(c, 1);
		case mnem_bne: flag_const_and_eq(z, 0);
		case mnem_beq: flag_const_and_eq(z, 1);
		case mnem_bpl: flag_const_and_eq(n, 0);
		case mnem_bmi: flag_const_and_eq(n, 1);
		case mnem_bvc: flag_const_and_eq(v, 0);
		case mnem_bvs: flag_const_and_eq(v, 1);
		default:
			break;
	}
	pnes_fatal("Not like this.\n");
}

static void make_constant(il_cpustate_t *cs, il_oper_type_t oper, u8 value)
{
	cs->reg[oper].state = il_regstate_const;
	cs->reg[oper].value = value;
}

static void set_const_nz(il_cpustate_t *cs, uint8_t v)
{
	il_regcontent_t *n = (cs->reg + il_oper_flag_n);
	il_regcontent_t *z = (cs->reg + il_oper_flag_z);

	z->state = n->state = il_regstate_const;
	n->value = (0x80 & v) ? 1 : 0;
	z->value = (0 == v) ? 1 : 0;
}

static void set_const_cv(il_cpustate_t *cs, u8 x, u8 y, s16 r)
{
	il_regcontent_t *c = (cs->reg + il_oper_flag_c);
	il_regcontent_t *v = (cs->reg + il_oper_flag_v);

	v->state = c->state = il_regstate_const;

	c->value = (((u16)r) >> 8) & 1;
	v->value = (~(x ^ y) & (x ^ r) & 0x80) ? 1 : 0;
}

static void set_dirty_nz(il_cpustate_t *cs)
{
	cs->reg[il_oper_flag_n].state = il_regstate_dirty;	
	cs->reg[il_oper_flag_z].state = il_regstate_dirty;
}

static void set_dirty_cv(il_cpustate_t *cs)
{
	cs->reg[il_oper_flag_c].state = il_regstate_dirty;
	cs->reg[il_oper_flag_v].state = il_regstate_dirty;
}

static void add_instruction(block_t *block, il_op_t op,
	il_oper_type_t dst_type, u32 dst, il_oper_type_t src_type, u32 src,
	const decode_t *d, const il_cpustate_t *cs)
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
	p->org_addr = d->addr.addr;
	p->operand[0].type = dst_type;
	p->operand[0].value = dst;
	p->operand[1].type = src_type;
	p->operand[1].value = src;
	p->org_op = d->op;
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
		out->immidiate = d->operand.as_u8;
		return;
	}

	memset(out, 0, sizeof(*out)); // Silence warning.
	pnes_errorf("Unconvertable load-operand %d\n", d->op->oper);
	pnes_trap();
}

static void add_clear_flag_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t flag)
{
	make_constant(cs, flag, 0);
	add_instruction(b, op_clear_flag, flag, 0, il_oper_none, 0, d, cs);
}

static void add_set_flag_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d , il_oper_type_t flag)
{
	make_constant(cs, flag, 1);
	add_instruction(b, op_set_flag, flag, 0, il_oper_none, 0, d, cs);
}

static void add_compare_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
{
	il_operand_t src;
	il_regcontent_t * const p = (cs->reg + reg);
	convert_load_operand(&src, d);
	if((il_oper_imm == src.type)
	&& (il_regstate_const == p->state))
	{
		set_const_nz(cs, p->value - (u8)src.value);
		make_constant(cs, il_oper_flag_c, p->value >= (u8)src.value);
	}
	else
	{
		set_dirty_nz(cs);
		cs->reg[il_oper_flag_c].state = il_regstate_dirty;
	}
	add_instruction(b, op_cmp, reg, 0, src.type, src.value, d, cs);
}

static void add_load_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
{
	il_operand_t src;
	convert_load_operand(&src, d);
	if(il_oper_imm == src.type)
	{
		make_constant(cs, reg, (u8)src.value);
		set_const_nz(cs, (u8)src.value);
	}
	else
	{
		cs->reg[reg].state = il_regstate_dirty;
		set_dirty_nz(cs);
	}
	add_instruction(b, op_move, reg, 0, src.type, src.value, d, cs);
}

static void add_store_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
{
	il_operand_t dst;
	convert_store_operand(&dst, d);
	add_instruction(b, op_move, dst.type, dst.value, reg, 0, d, cs);
}

static void add_transfer_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t src, il_oper_type_t dst)
{
	cs->reg[dst] = cs->reg[src];
	if(il_oper_sp != dst)
	{
		if(il_regstate_const == cs->reg[dst].state)
		{
			set_const_nz(cs, cs->reg[dst].value);
		}
		else
		{
			set_dirty_nz(cs);
		}
	}
	add_instruction(b, op_move, dst, 0, src, 0, d, cs);
}

static void add_mem_add_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, u8 v)
{
	// TODO : Techincally decodes more memory modes than inc/dec supports, but whatever
	il_operand_t dst;
	convert_store_operand(&dst, d);
	dst.value_hi = (u16)v;
	set_dirty_nz(cs);
	add_instruction(b, op_add, dst.type, dst.value, il_oper_imm, v, d, cs);
}


static void add_reg_add_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t dst, u8 v)
{
	il_regcontent_t * const p = cs->reg + dst;

	if(il_regstate_const == p->state)
	{
		p->value = (p->value + v) & 0xFF;
		set_const_nz(cs, p->value);
	}
	else
	{
		p->state = il_regstate_dirty;
		set_dirty_nz(cs);
	}
	add_instruction(b, op_add, dst, v, il_oper_none, 0, d, cs);
}

static void add_nop_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d)
{
	add_instruction(b, op_nop, il_oper_none, 0, il_oper_none, 0, d, cs); 
}

static void add_arith_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d)
{
	il_operand_t src;
	il_regcontent_t * const a = (cs->reg + il_oper_a);
	il_op_t opcode;

	convert_load_operand(&src, d);

	switch(d->op->mnem)
	{
		case mnem_adc: opcode = op_adc; break;
		case mnem_sbc: opcode = op_sbc; break;
		case mnem_and: opcode = op_and; break;
		case mnem_eor: opcode = op_xor; break;
		case mnem_ora: opcode = op_or;  break;
		default:
			pnes_fatal("add arith instruction borked\n");
	}

	if((il_regstate_const == a->state) && (oper_imm == d->op->oper))
	{
		const il_regcontent_t * const c = (cs->reg + il_oper_flag_c);

		if((op_adc == opcode) || (op_sbc == opcode))
		{
			if(il_regstate_const == c->state)
			{
				s16 tmp;
				u8 v = d->operand.as_u8;
				if(op_adc == opcode)
				{
					tmp = (s16)a->value + d->operand.as_u8 + c->value;
				}
				else
				{
					v ^= 0xFF;
					tmp = (s16)a->value + v + c->value;
				}

				set_const_cv(cs, a->value, v, tmp);
				set_const_nz(cs, a->value = (u8)tmp);
			}
			else
			{
				set_dirty_cv(cs);
				set_dirty_nz(cs);
				a->state = il_regstate_dirty;
			}
		}
		else if(op_and == opcode)
		{
			set_const_nz(cs, a->value &= d->operand.as_u8);
		}
		else if(op_xor == opcode)
		{
			set_const_nz(cs, a->value ^= d->operand.as_u8);
		}
		else if(op_or == opcode)
		{
			set_const_nz(cs, a->value |= d->operand.as_u8);
		}
		else
		{
			pnes_trap();
		}
	}
	else
	{
		a->state = il_regstate_dirty;
		set_dirty_nz(cs);
	}

	add_instruction(b, opcode, il_oper_a, 0, src.type, src.value, d, cs);
}

static void add_shift_instruction(block_t *b, il_cpustate_t *cs, const decode_t *d)
{
	il_operand_t dst;
	il_regcontent_t * const a = (cs->reg + il_oper_a);
	il_regcontent_t * const c = (cs->reg + il_oper_flag_c);
	il_op_t opcode;

	if(oper_acc == d->op->oper)
	{
		dst.type = il_oper_a;
		dst.value = 0;
	}
	else
	{
		convert_store_operand(&dst, d);
	}

	switch(d->op->mnem)
	{
		case mnem_asl: opcode = op_asl; break;
		case mnem_lsr: opcode = op_lsr; break;
		case mnem_rol: opcode = op_rol; break;
		case mnem_ror: opcode = op_ror; break;
		default:
			pnes_fatal("shift instruction broken to shit\n");
	}

	if((oper_acc == d->op->oper)
	&& (il_regstate_const == a->state)
	&& (il_regstate_const == c->state))
	{
		if(op_asl == opcode)
		{
			c->value = a->value >> 7;
			a->value <<= 1;
		}
		else if(op_lsr == opcode)
		{
			c->value = a->value & 0x01;
			a->value >>= 1;
		}
		else if(op_rol == opcode)
		{
			u8 c_old = c->value;
			c->value = a->value >> 7;
			a->value = (a->value << 1) | c_old;
		}
		else if(op_ror == opcode)
		{
			u8 c_old = (c->value & 0x01);
			c->value = a->value & 0x01;
			a->value = (a->value >> 1) | (c_old << 7);
		}
		set_const_nz(cs, a->value);
	}
	else
	{
		set_dirty_nz(cs);
		c->state = il_regstate_dirty;
	}

	if(op_lsr == opcode)
	{
		make_constant(cs, il_oper_flag_n, 0);
	}

	add_instruction(b, opcode, dst.type, dst.value, il_oper_none, 0, d, cs);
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
			case mnem_pla:
			{
				cs.reg[il_oper_a].state = il_regstate_dirty;
				set_dirty_nz(&cs);
				add_instruction(&b, op_pop, il_oper_a, 0, il_oper_none, 0, &d, &cs);
			}
			break;
			case mnem_plp:
			{
				set_dirty_nz(&cs);
				set_dirty_cv(&cs);
				add_instruction(&b, op_pop, il_oper_p, 0, il_oper_none, 0, &d, &cs);
			}
			break;
			
			case mnem_pha: add_instruction(&b, op_push, il_oper_none, 0, il_oper_a, 0, &d, &cs); break;
			case mnem_php: add_instruction(&b, op_push, il_oper_none, 0, il_oper_p, 0, &d, &cs); break;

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

			case mnem_inc: add_mem_add_instruction(&b, &cs, &d, 0x01); break;
			case mnem_dec: add_mem_add_instruction(&b, &cs, &d, 0xFF); break;

			case mnem_inx: add_reg_add_instruction(&b, &cs, &d, il_oper_x, 0x01); break;
			case mnem_iny: add_reg_add_instruction(&b, &cs, &d, il_oper_y, 0x01); break;
			case mnem_dex: add_reg_add_instruction(&b, &cs, &d, il_oper_x, 0xFF); break;
			case mnem_dey: add_reg_add_instruction(&b, &cs, &d, il_oper_y, 0xFF); break;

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

					pnes_logf("Inlining unconditional jump => 0x%08X (TODO XXX LOOP-CHECK!?!?!?!)\n", d.operand.as_u16);
					// TODO XXX : Make sure it is the same bank
					addr = d.operand.as_u16;
					continue;
				}
			}
			goto end_of_block;

			case mnem_sta: add_store_instruction(&b, &cs, &d, il_oper_a); break;
			case mnem_stx: add_store_instruction(&b, &cs, &d, il_oper_x); break;
			case mnem_sty: add_store_instruction(&b, &cs, &d, il_oper_y); break;

			case mnem_tax: add_transfer_instruction(&b, &cs, &d, il_oper_a, il_oper_x); break;
			case mnem_tay: add_transfer_instruction(&b, &cs, &d, il_oper_a, il_oper_y); break;
			case mnem_tsx: add_transfer_instruction(&b, &cs, &d, il_oper_sp, il_oper_x); break;
			case mnem_txa: add_transfer_instruction(&b, &cs, &d, il_oper_x, il_oper_a); break;
			case mnem_txs: add_transfer_instruction(&b, &cs, &d, il_oper_x, il_oper_sp); break;
			case mnem_tya: add_transfer_instruction(&b, &cs, &d, il_oper_y, il_oper_a); break;

			case mnem_jsr:
				// TODO XXX Implement JSR-inlining
				pnes_logf("TODO XXX INVESTIGATE JSR-inlining!\n");
			case mnem_brk:
			case mnem_rts:
			case mnem_rti:
				goto end_of_block;

			case mnem_bcc:
			case mnem_bcs:
			case mnem_beq:
			case mnem_bmi:
			case mnem_bne:
			case mnem_bpl:
			case mnem_bvc:
			case mnem_bvs:
				if(is_unconditional(&cs, &d))
				{
					pnes_logf("TODO FIX ME -  Jcc is actually JMP\n");
					addr = d.operand.as_u16;
					continue;
				}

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
	dump_block(&b);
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

