#include "pnes.h"
#include "jit_private.h"
#include "emulator.h"
#include "graph.h"

#include <stdlib.h>
#include <stdarg.h>

static const char *op_to_name[] =
{
	"CFL", "SFL", "LD ", "STR", "CMP", "ADD", "NOP", "ADC", "SBC",
	"AND", "XOR", "OR ", "ASL", "LSR", "ROL", "ROR", "PSH",
	"POP", "BIT", "RET", "JCC", "JND", "CCE", "INF", "CYC", "CCY", "DRP"
};

static const char *oper_to_name[] =
{
	" ", "A", "X", "Y", "S", "P", "n", "v", "o", "d", "i", "z", "c", "?", "#", "M", "J", "R"
};

static const char *state_to_name[] =
{
	"U", "D", "C"
};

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
	const instruction_t *inst = b->instr;
	for(u32 i = 0; i < b->num_instr; ++i)
	{
		printf("%04X: ", inst->org_addr);
		printf_cols(14, "%s", decode_at_get_disasm(&d, inst->org_addr));
		printf_cols(24, "=> %s %s %s (%04X, %04X)",
			op_to_name[inst->operation],
			oper_to_name[inst->operand[0].type], oper_to_name[inst->operand[1].type],
			(u16)inst->operand[0].value, (u16)inst->operand[1].value);
		printf(" ; ");
		for(il_oper_type_t reg = il_oper_a; reg < il_oper_num_regs; ++reg)
		{
			const il_regcontent_t *r = inst->state.reg + reg;
#ifndef PNES_WIN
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
#endif
			printf_cols(7, "%s:%s:%02X", oper_to_name[reg], state_to_name[r->state], r->value);
		}

		if (inst->flags)
		{
			printf(" ; ");

			if (inst->flags & JIT_IFLAG_BRANCH_TARGET)
			{
				printf(" TARGET ");
			}
			if (inst->flags & JIT_IFLAG_COMPOSITE)
			{
				printf(" COMP ");
			}
			if (inst->flags & JIT_IFLAG_DONT_ASSEMBLE)
			{
				printf(" NO_ASS");
			}
		}
#ifndef PNES_WIN
		printf("\x1b[0m\n");
#else
		printf("\n");
#endif
		++inst;
	}

	// static const char *op_to_name[] =
	// static const char *oper_to_name[] =
	// static const char *state_to_name[] =
}

//
// Outcome of a branch whose flag is known at translation time: 1 taken, 0 not taken, -1 unknown.
//
#define flag_outcome(flag, taken_value) \
	{ \
		const il_regcontent_t *f = (cs->reg + il_oper_flag_##flag); \
		if(il_regstate_const != f->state) \
		{ \
			return -1; \
		} \
		return (taken_value == f->value) ? 1 : 0; \
	}

static int branch_outcome(const il_cpustate_t *cs, const decode_t *d)
{
	switch(d->op->mnem)
	{
		case mnem_bcc: flag_outcome(c, 0);
		case mnem_bcs: flag_outcome(c, 1);
		case mnem_bne: flag_outcome(z, 0);
		case mnem_beq: flag_outcome(z, 1);
		case mnem_bpl: flag_outcome(n, 0);
		case mnem_bmi: flag_outcome(n, 1);
		case mnem_bvc: flag_outcome(v, 0);
		case mnem_bvs: flag_outcome(v, 1);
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

static void set_const_nz(il_cpustate_t *cs, u8 v)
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

#define DEFAULT_NUM_INSTR 8 

static void insert_instruction(block_t **block, u32 index, il_op_t op,
	il_oper_type_t dst_type, u32 dst, il_oper_type_t src_type, u32 src,
	u16 org_addr, const il_cpustate_t *cs);

static block_t *create_block(u16 addr)
{
	block_t *b = malloc(sizeof(*b) + sizeof(b->instr[0]) * DEFAULT_NUM_INSTR);
	memset(b, 0, sizeof(*b));
	b->alloc_instr = DEFAULT_NUM_INSTR;
	b->bank_id = JIT_FIXED_BANK;
	b->addr = addr;
	return b;
}

//
// Bank dependence while decoding. Touching a switchable page (code bytes, a baked read
// operand, a vector) makes the block a variant for the bank mapped there now. A pure block
// that has written a mapper register may not touch one after it (the bank may have changed):
// the touch is refused and the block is cut in front of the instruction.
//
static bool block_touch(block_t *b, u16 addr)
{
	if(!pnes_addr_is_banked(addr))
	{
		return true;
	}
	if(b->switched)
	{
		return false;
	}
	b->bank_dep = 1;
	return true;
}

// Decoding may go on at addr (inlined JMP/JSR, folded or forward Bcc): the touch happens there.
static bool block_can_follow(const block_t *b, u16 addr)
{
	return pnes_addr_is_jit_rom(addr) && !(b->switched && pnes_addr_is_banked(addr));
}

// Pages a read operand bakes: the base and, indexed, the one at base + $FF.
static bool block_touch_operand(block_t *b, const decode_t *d)
{
	const u32 last = (u32)d->operand.as_u16 + 0xFF;
	switch(d->op->oper)
	{
		case oper_abs:
			return block_touch(b, d->operand.as_u16);
		case oper_abs_x:
		case oper_abs_y:
			return block_touch(b, d->operand.as_u16) && ((last > 0xFFFF) || block_touch(b, (u16)last));
		default:
			return true;
	}
}

static bool is_store(mnem_t m)
{
	return (mnem_sta == m) || (mnem_stx == m) || (mnem_sty == m);
}

static bool is_rmw(mnem_t m)
{
	return (mnem_inc == m) || (mnem_dec == m) || (mnem_asl == m) || (mnem_lsr == m) || (mnem_rol == m) || (mnem_ror == m);
}

// Ends the block with a dispatch to target that is never chained (the bank decides what runs there).
static void add_unchained_end(block_t **b, u16 target, u16 org_addr, const il_cpustate_t *cs)
{
	insert_instruction(b, (*b)->num_instr, op_jmpend, il_oper_jmp, target, il_oper_none, 0, org_addr, cs);
	(*b)->instr[(*b)->num_instr - 1].flags |= JIT_IFLAG_NO_CHAIN | JIT_IFLAG_COMPOSITE;
}

static block_t *ensure_free_instruction(block_t **block)
{
	block_t *b = *block;

	if(b->num_instr >= b->alloc_instr)
	{
		b->alloc_instr = (b->alloc_instr * 2);
		if(NULL == (b = realloc(b, sizeof(*b) + (sizeof(b->instr[0]) * b->alloc_instr))))
		{
			pnes_fatal("Out of mem (allocating instruction)\n");
		}
		*block = b;
	}

	return *block;
}

static void add_instruction_with_flags(block_t** block, il_op_t op,
	il_oper_type_t dst_type, u32 dst, il_oper_type_t src_type, u32 src,
	const decode_t* d, const il_cpustate_t* cs, u8 flags)
{
	instruction_t* p;
	block_t* b = ensure_free_instruction(block);

	p = b->instr + b->num_instr;

	p->operation = op;
	p->org_addr = d->addr.addr;
	p->operand[0].type = dst_type;
	p->operand[0].value = dst;
	p->operand[1].type = src_type;
	p->operand[1].value = src;
	p->org_op = (d ? d->op : NULL);
	p->commit_flags = d->op->wflags;
	p->host_flags = 0;
	p->ctx = b->cur_ctx;
	p->flags = flags;
	p->emit_offset = 0;
	memcpy(&p->state, cs, sizeof(p->state));

	++b->num_instr;
}

static void add_instruction(block_t **block, il_op_t op,
	il_oper_type_t dst_type, u32 dst, il_oper_type_t src_type, u32 src,
	const decode_t *d, const il_cpustate_t *cs)
{
	add_instruction_with_flags(block, op, dst_type, dst, src_type, src, d, cs, 0);
}

#define set_flags_on_last(block, flg) \
	b->instr[b->num_instr - 1].flags |= flg

static void insert_instruction(block_t **block, u32 index, il_op_t op,
	il_oper_type_t dst_type, u32 dst, il_oper_type_t src_type, u32 src,
	u16 org_addr, const il_cpustate_t *cs)
{
	block_t *b = ensure_free_instruction(block);
	instruction_t *p;
	if(index > b->num_instr)
	{
		pnes_fatal("Insert got strange index...");
	}

	// Same copy as the instruction it goes in front of.
	const u16 ctx = (index < b->num_instr) ? b->instr[index].ctx : b->cur_ctx;

	for(int i = b->num_instr; i > (int)index; --i)
	{
		b->instr[i] = b->instr[i - 1];
	}

	p = b->instr + index;

	p->operation = op;
	p->org_addr = org_addr;
	p->operand[0].type = dst_type;
	p->operand[0].value = dst;
	p->operand[1].type = src_type;
	p->operand[1].value = src;
	p->org_op = NULL;
	p->commit_flags = 0;
	p->host_flags = 0;
	p->ctx = ctx;
	p->flags = 0;
	p->emit_offset = 0;
	memcpy(&p->state, cs, sizeof(p->state));

	++b->num_instr;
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
			out->value = d->operand.as_u16;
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

	pnes_fatal("Unconvertable load-operand %d\n", d->op->oper);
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
		out->value = d->operand.as_u8;
		return;
	}

	memset(out, 0, sizeof(*out)); // Silence warning.
	pnes_errorf("Unconvertable load-operand %d\n", d->op->oper);
	pnes_trap();
}

static void add_clear_flag_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t flag)
{
	make_constant(cs, flag, 0);
	add_instruction(b, op_cflag, flag, 0, il_oper_none, 0, d, cs);
}

static void add_set_flag_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d , il_oper_type_t flag)
{
	make_constant(cs, flag, 1);
	add_instruction(b, op_sflag, flag, 0, il_oper_none, 0, d, cs);
}

static void add_compare_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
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

static void add_load_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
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
	add_instruction(b, op_load, reg, 0, src.type, src.value, d, cs);
}

static void add_store_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t reg)
{
	il_operand_t dst;
	convert_store_operand(&dst, d);
	add_instruction(b, op_store, dst.type, dst.value, reg, 0, d, cs);
}

static void add_bit_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d)
{
	il_operand_t src;
	//
	// Since we dont track memory we need to flag all as dirty (bit is memory only)
	//
	set_dirty_nz(cs);
	cs->reg[il_oper_flag_v].state = il_regstate_dirty;

	convert_store_operand(&src, d);
	add_instruction(b, op_bit, il_oper_none, 0, src.type, src.value, d, cs);
}

static void add_transfer_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t src, il_oper_type_t dst)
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
	add_instruction(b, op_store, dst, 0, src, 0, d, cs);
}

static void add_mem_add_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d, u8 v)
{
	// TODO : Techincally decodes more memory modes than inc/dec supports, but whatever
	il_operand_t dst;
	convert_store_operand(&dst, d);
	dst.value_hi = (u16)v;
	set_dirty_nz(cs);
	add_instruction(b, op_add, dst.type, dst.value, il_oper_imm, v, d, cs);
}


static void add_reg_add_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d, il_oper_type_t dst, u8 v)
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
	add_instruction(b, op_add, dst, 0, il_oper_imm, v, d, cs);
}

static void add_nop_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d)
{
	add_instruction(b, op_nop, il_oper_none, 0, il_oper_none, 0, d, cs); 
}

static void add_arith_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d)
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
		if((op_adc == opcode) || (op_sbc == opcode))
		{
			set_dirty_cv(cs);
		}
	}

	add_instruction(b, opcode, il_oper_a, 0, src.type, src.value, d, cs);
}

static void add_shift_instruction(block_t **b, il_cpustate_t *cs, const decode_t *d)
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

	//
	// Shifting a known accumulator. ASL/LSR do not read the carry, so the result is known
	// either way; ROL/ROR need a known carry too. In every other case the accumulator is
	// no longer the constant it was.
	//
	const bool acc = (oper_acc == d->op->oper);
	const bool a_known = acc && (il_regstate_const == a->state);
	const bool reads_c = (op_rol == opcode) || (op_ror == opcode);

	if(a_known && (!reads_c || (il_regstate_const == c->state)))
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
		c->state = il_regstate_const;
		set_const_nz(cs, a->value);
	}
	else
	{
		if(acc)
		{
			a->state = il_regstate_dirty;
		}
		set_dirty_nz(cs);
		c->state = il_regstate_dirty;
	}

	if(op_lsr == opcode)
	{
		make_constant(cs, il_oper_flag_n, 0);
	}

	add_instruction(b, opcode, dst.type, dst.value, il_oper_imm, 1, d, cs);
}

static bool add_jmp_instruction(block_t **b, u16 *inline_addr, il_cpustate_t *cs, const decode_t *d)
{
	// u16 start = (*b)->addr;
	// u16 end = (u16)(d->addr.addr + d->size); // todo xxx wrap around? possible?
	u16 target = d->operand.as_u16;
	
	if(d->addr.addr == target)
	{
		pnes_logf("Infinite jump found.\n");
		//
		// TODO XXX - Improve upon this in case its a single linear block that is being jmped too.
		//
		add_instruction(b, op_inf, il_oper_jmp, d->operand.as_u16, il_oper_none, 0, d, cs);
		return true;
	}

	if(block_can_follow(*b, target))
	{
		pnes_logf("Inline'ing JMP\n");
		*inline_addr = target;
		return false;
	}

	pnes_logf("Cant inline JMP - Target flags are too volatile...\n");
	add_instruction(b, op_jmpend, il_oper_jmp, target, il_oper_none, 0, d, cs);
	if(pnes_addr_is_banked(target))
	{
		(*b)->instr[(*b)->num_instr - 1].flags |= JIT_IFLAG_NO_CHAIN; // what is there depends on the bank
	}
	return true;
}

static bool try_trivial_merge(instruction_t *a, instruction_t *b)
{
	switch (a->operation)
	{
	case op_add:
	case op_asl:
	case op_lsr:
	case op_rol:
	case op_ror:
		break;
	default:
		return false;
	}

	il_operand_t *adst = a->operand + 0;
	il_operand_t *asrc = a->operand + 1;

	if(asrc->type != il_oper_imm)
	{
		return false;
	}

	il_operand_t *bdst = b->operand + 0;
	il_operand_t *bsrc = b->operand + 1;

	if (a->operation == b->operation
		&& adst->type == bdst->type && adst->value == bdst->value
		&& asrc->type == bsrc->type
		&& a->flags == b->flags)
	{
		if ((asrc->immidiate & 0x80) != ((asrc->immidiate + bsrc->immidiate) & 0x80))
		{
			return false;
		}
		asrc->immidiate += bsrc->immidiate;
		a->commit_flags |= b->commit_flags;
		a->host_flags |= b->host_flags;

		b->flags |= JIT_IFLAG_DONT_ASSEMBLE;

		return true;
	}

	return false;
}

#define FLAGS_NVZC (PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C)

//
// Can writer w hand flag to the in-block branch right after it in host EFLAGS?
// Only N/Z, and only for writers whose emitters are known to leave N/Z valid when asked.
//
static bool can_feed_branch_in_host(const instruction_t *w, u8 flag)
{
	if(!w->org_op || !(w->org_op->wflags & flag) || !(flag & (PNES_FLAG_N | PNES_FLAG_Z)))
	{
		return false;
	}

	switch(w->operation)
	{
		case op_add:
		case op_cmp:
		case op_adc:
		case op_sbc:
		case op_and:
		case op_xor:
		case op_or:
		case op_load:
		case op_store: // TAX etc. Plain stores do not write flags.
		case op_asl:
		case op_lsr:
		case op_rol:
		case op_ror:
		case op_bit:
			break;
		default:
			return false;
	}

	// Read-modify-write on IO: the write-back call after the op clobbers host flags.
	if((il_oper_mem == w->operand[0].type) && (w->operand[0].addr >= 0x2000))
	{
		return false;
	}

	// Through a pointer: the access has a memory and an IO path that leave different host flags.
	if((oper_ind_x == w->org_op->oper) || (oper_ind_y == w->org_op->oper))
	{
		return false;
	}

	return true;
}

#define JIT_NO_GRAPH_CTX 0xFFFF

//
// Flags live after the block's last instruction: what its successors read, from the region
// graph of the block's entry. gctx is the graph context the block exits in.
//
static u8 block_live_out(const block_t *b, const graph_t *g, u16 gctx)
{
	const instruction_t *last = b->instr + (b->num_instr - 1);

	if(JIT_NO_GRAPH_CTX == gctx)
	{
		return FLAGS_NVZC;
	}

	switch(last->operation)
	{
		case op_ccend:
		{
			u16 taken = last->operand[0].addr;
			u16 fallthrough = last->operand[1].addr;
			if(taken == last->org_addr)
			{
				return FLAGS_NVZC; // branch to itself: infinite loop exit to C
			}
			return graph_live_in_at(g, taken, gctx) | graph_live_in_at(g, fallthrough, gctx);
		}
		case op_jmpend:
			if((il_oper_jmp == last->operand[0].type) && last->org_op && (mnem_brk != last->org_op->mnem))
			{
				return graph_live_in_at(g, (u16)last->operand[0].addr, gctx);
			}
			return FLAGS_NVZC;
		default:
			return FLAGS_NVZC; // RTS / RTI / JMP (ind) / JMP * / exits to C
	}
}

static void optimize_block(block_t *b, const graph_t *g, u16 gctx)
{
	instruction_t *it;
	instruction_t * const last_inst = b->instr + (b->num_instr - 1);
	const u32 n = b->num_instr;

	pnes_trap_assert(0 != b->num_instr, "Empty block...?");

	//
	// Carry known at translation time (CLC; ADC / SEC; SBC #imm), only on the single path
	// from the block entry.
	//
	{
		bool seen_target = false;
		for(u32 i = 0; i < n; ++i)
		{
			it = b->instr + i;
			if(it->flags & JIT_IFLAG_BRANCH_TARGET)
			{
				seen_target = true;
			}
			if(seen_target || (0 == i))
			{
				continue;
			}

			const il_regcontent_t *c = b->instr[i - 1].state.reg + il_oper_flag_c;
			if(il_regstate_const != c->state)
			{
				continue;
			}
			if((op_adc == it->operation) && (0 == c->value))
			{
				it->flags |= JIT_IFLAG_KNOWN_C0;
			}
			else if((op_sbc == it->operation) && (il_oper_imm == it->operand[1].type) && (1 == c->value))
			{
				it->flags |= JIT_IFLAG_KNOWN_C1;
			}
		}
	}

	//
	// Flag liveness, including loops formed by in-block (backward) branches. Two sets:
	//   live - flag value is read later (from host or memory)
	//   need - flag value must be in memory: read from memory, at a loop head (a
	//          cycle-budget exit point) or at the block exit. An in-block Z/N branch fed
	//          directly by its writer reads host EFLAGS and needs no store.
	// Writers store (commit) only what is needed in memory.
	//
	u8 *live_in = calloc(n, 1);
	u8 *need_in = calloc(n, 1);
	s32 *target = malloc(n * sizeof(*target));
	u8 *host_read = calloc(n, 1);

	if(!live_in || !need_in || !target || !host_read)
	{
		pnes_fatal("Out of mem (flag liveness)\n");
	}

	for(u32 i = 0; i < n; ++i)
	{
		it = b->instr + i;
		target[i] = -1;

		if(op_jcc != it->operation)
		{
			continue;
		}

		for(u32 t = 0; t < n; ++t)
		{
			if((b->instr[t].org_addr == it->operand[0].addr) && (b->instr[t].ctx == it->ctx))
			{
				target[i] = (s32)t;
				break;
			}
		}
		pnes_trap_assert(target[i] >= 0, "In-block branch without target?\n");

		u8 r = it->org_op->rflags & FLAGS_NVZC;
		if((i > 0) && can_feed_branch_in_host(it - 1, r))
		{
			pnes_logf("Host fed branch at $%04X\n", it->org_addr);
			host_read[i] = 1;
			(it - 1)->host_flags = r;
		}
	}

	// Exact timing: every flag is stored where the code can be left, so that the state is the
	// interpreter's bit for bit (dead flags too: an NMI pushes them).
	const u8 live_out = pnes->jit_exact_timing ? FLAGS_NVZC : block_live_out(b, g, gctx);

	bool changed;
	do
	{
		u8 live = live_out;
		u8 need = live_out;
		changed = false;

		for(s32 i = (s32)n - 1; i >= 0; --i)
		{
			it = b->instr + i;

			if(target[i] >= 0)
			{
				live |= live_in[target[i]];
				need |= need_in[target[i]];
			}

			if(it->org_op)
			{
				u8 w = it->org_op->wflags & FLAGS_NVZC;
				u8 r = it->org_op->rflags & FLAGS_NVZC;

				if(it->flags & (JIT_IFLAG_KNOWN_C0 | JIT_IFLAG_KNOWN_C1))
				{
					r &= ~PNES_FLAG_C;
				}

				it->commit_flags = w & need;

				live = (live & ~w) | r;
				need &= ~w;
				if(!host_read[i])
				{
					need |= r;
				}
			}

			if(it->flags & JIT_IFLAG_LOOP_HEAD)
			{
				need |= live;
			}
			if(pnes->jit_exact_timing && (op_ccycles == it->operation))
			{
				live |= FLAGS_NVZC;
				need |= FLAGS_NVZC;
			}

			if((live_in[i] != live) || (need_in[i] != need))
			{
				live_in[i] = live;
				need_in[i] = need;
				changed = true;
			}
		}
	}
	while(changed);

	free(live_in);
	free(need_in);
	free(target);
	free(host_read);

	//
	// Merge trivial neighbours.
	//
	it = b->instr;
	while(it < last_inst)
	{
		instruction_t* next = (it + 1);

		if (next->flags & JIT_IFLAG_BRANCH_TARGET)
		{
			++it;
			continue;
		}

		while(try_trivial_merge(it, next))
		{
			next = next + 1;
		}

		it = next;
	}
}

// First instruction of the code at addr in inlined copy ctx (a callee can be in a block twice).
static instruction_t *get_instruction_from_addr(block_t *b, u16 addr, u16 ctx)
{
	for(u32 i = 0; i < b->num_instr; ++i)
	{
		if((b->instr[i].org_addr == addr) && (b->instr[i].ctx == ctx))
		{
			return b->instr + i;
		}
	}
	return NULL;
}

static bool has_folded_from(const block_t *b, const instruction_t *from)
{
	for(const instruction_t *p = from; p < (b->instr + b->num_instr); ++p)
	{
		if(p->flags & JIT_IFLAG_FOLDED)
		{
			return true;
		}
	}
	return false;
}

static bool has_internal_branches(const block_t *b)
{
	for(u32 i = 0; i < b->num_instr; ++i)
	{
		const instruction_t *p = b->instr + i;
		if(p->flags & JIT_IFLAG_BRANCH_TARGET)
		{
			return true;
		}
	}

	return false;
}

//
// Exact timing: does the instruction touch an IO register (absolute or indexed absolute)?
// Its handler may read the clock or move it ($2002 sprite 0 fast-forward, $4014 DMA), so the
// segment ends after it and the next one checks the budget again.
//
static bool touches_io(const instruction_t *p)
{
	if(!p->org_op)
	{
		return false;
	}
	switch(p->org_op->oper)
	{
		case oper_abs: case oper_abs_x: case oper_abs_y: break;
		default: return false;
	}
	const u16 addr = pnes_read_u16((u16)(p->org_addr + 1));
	return (addr >= 0x1F00) && (addr < 0x4020);
}

static bool exact_segment_start(const block_t *b, u32 n)
{
	if(!pnes->jit_exact_timing || (0 == n) || (b->instr[n].flags & JIT_IFLAG_COMPOSITE))
	{
		return false;
	}
	const instruction_t *prev = b->instr + (n - 1);
	return ((prev->org_addr != b->instr[n].org_addr) || (prev->ctx != b->instr[n].ctx)) && touches_io(prev);
}

static u32 add_next_cycles_op(block_t **block, u32 index)
{
	il_cpustate_t cs;
	block_t *b = *block;
	const instruction_t *org = (b->instr + index);
	u32 cycles = (org->flags & JIT_IFLAG_COMPOSITE) ? 0 : (org->org_op->cycles + jit_branch_penalty(org));
	// Exact timing: the most the segment can cost on top of what it is charged (page crossings).
	u32 slack = jit_page_cross_site(org) ? 1 : 0;

	// Block entries and loop heads check the budget, forward branch targets only start a new
	// segment. With exact timing every segment checks: the frame must end on the instruction
	// the interpreter ends it on.
	il_op_t op = ((0 == index) || (org->flags & JIT_IFLAG_LOOP_HEAD) || pnes->jit_exact_timing)
		? op_ccycles
		: op_cycles;

	if(0 == index)
	{
		memset(&cs, 0, sizeof(cs));
	}
	else
	{
		memcpy(&cs, &b->instr[index - 1].state, sizeof(cs));
		set_dirty_nz(&cs);
		set_dirty_cv(&cs);
	}

	// A segment that starts with a branch is that branch alone: what follows it is not run
	// when it is taken.
	if(op_jcc == org->operation)
	{
		insert_instruction(block, index, op, il_oper_clocks,
			cycles, il_oper_none, slack, org->org_addr, &cs);
		return (index + 2); // skip inserted, skip jcc.
	}

	for(u32 n = (index + 1); n < b->num_instr; ++n)
	{
		const instruction_t *next = (b->instr + n);

		if (next->flags & JIT_IFLAG_COMPOSITE)
		{
			continue;
		}

		if((next->flags & JIT_IFLAG_BRANCH_TARGET) || exact_segment_start(b, n))
		{
			insert_instruction(block, index, op, il_oper_clocks,
				cycles, il_oper_none, slack, org->org_addr, &cs);
			return (n + 1);
		}

		cycles += next->org_op->cycles + jit_branch_penalty(next);
		slack += jit_page_cross_site(next) ? 1 : 0;

		if(op_jcc == next->operation)
		{
			insert_instruction(block, index, op, il_oper_clocks,
				cycles, il_oper_none, slack, org->org_addr, &cs);
			return (n + 2); // skip inserted, skip jcc.
		}
	}

	insert_instruction(block, index, op, il_oper_clocks,
		cycles, il_oper_none, slack, org->org_addr, &cs); // cs fucked.
	return 0;
}

static void insert_cycle_counts(block_t **block)
{
	{
		block_t *b = *block;
		if(0 == b->num_instr)
		{
			pnes_fatal("No instructions!?\n");
		}

		//
		// Does the block branch internally? If not, just subtract everything at the top.
		//
		if(!has_internal_branches(b) && !pnes->jit_exact_timing)
		{
			u32 cycles = 0;
			il_cpustate_t cs;
			memset(&cs, 0, sizeof(cs));

			for(u32 i = 0; i < b->num_instr; ++i)
			{
				if(b->instr[i].flags & JIT_IFLAG_COMPOSITE)
				{
					continue;
				}
				cycles += b->instr[i].org_op->cycles + jit_branch_penalty(b->instr + i);
			}

			insert_instruction(block, 0, op_ccycles, il_oper_clocks, cycles, il_oper_none, 0,
				b->instr[0].org_addr, &cs);
			return;
		}
	}

	u32 index = 0;
	while(index < (*block)->num_instr)
	{
		if(0 == (index = add_next_cycles_op(block, index)))
		{
			break;
		}
	}

	//
	// Exact timing: the segments were charged for every in-block branch being taken. Give the
	// penalty back on the fall-through path, right after the branch (under the branch's own
	// address, so that jumps to the next instruction still land on that instruction).
	//
	for(u32 i = 0; i < (*block)->num_instr; ++i)
	{
		const instruction_t *p = (*block)->instr + i;
		const u32 penalty = (op_jcc == p->operation) ? jit_branch_penalty(p) : 0;

		if(penalty)
		{
			const u16 addr = p->org_addr;
			const u16 ctx = p->ctx;
			il_cpustate_t cs;
			memcpy(&cs, &p->state, sizeof(cs));
			insert_instruction(block, i + 1, op_cycles, il_oper_clocks, (u32)(0 - penalty), il_oper_none, 0, addr, &cs);
			(*block)->instr[i + 1].ctx = ctx;
			++i;
		}
	}

	//
	// Exact timing: what each instruction's segment was charged for it and what follows it.
	// An IO handler called from the instruction gets the clock without that (begin_call).
	//
	s32 rem = 0;
	for(u32 i = 0; i < (*block)->num_instr; ++i)
	{
		instruction_t *p = (*block)->instr + i;

		p->pending = 0;
		if(!pnes->jit_exact_timing)
		{
			continue;
		}
		if((op_ccycles == p->operation) || (op_cycles == p->operation))
		{
			if((s32)p->operand[0].value > 0)
			{
				pnes_trap_assert(0 == rem, "Segment charged more than it holds\n");
				rem = (s32)p->operand[0].value;
			}
			continue;
		}
		p->pending = (u16)rem;
		if(p->org_op && !(p->flags & JIT_IFLAG_COMPOSITE))
		{
			rem -= (s32)(p->org_op->cycles + jit_branch_penalty(p));
			pnes_trap_assert(rem >= 0, "Segment charged less than it holds\n");
		}
	}
	pnes_trap_assert(0 == rem, "Last segment charged more than it holds\n");
}

// A JSR the decoder inlined (decoding went on in the callee).
typedef struct inline_call
{
	u16 ret;			// return site
	u16 ctx;			// copy of the caller
	u16 gctx;			// the caller's context in the region graph (JIT_NO_GRAPH_CTX: not in it)
	bool collapse;		// the graph proved the RTS can be collapsed
}
inline_call_t;

// Verdict of the JSR at jsr in graph context gctx, and the callee's context.
static u8 call_verdict(const graph_t *g, u16 gctx, u16 jsr, u16 *callee_gctx)
{
	*callee_gctx = JIT_NO_GRAPH_CTX;
	if(JIT_NO_GRAPH_CTX == gctx)
	{
		return gverdict_unknown;
	}
	for(u32 i = 0; i < g->num_calls; ++i)
	{
		const gcall_t *c = g->calls + i;
		if((c->caller_ctx == gctx) && (c->jsr_addr == jsr))
		{
			*callee_gctx = c->callee_ctx;
			return c->verdict;
		}
	}
	return gverdict_unknown;
}

static jit_page_t *translate_at(u16 addr)
{
	const u16 start = addr;
	jit_page_t *page = NULL;
	bool follow_banked = true;

	block_t *b;
	graph_t *g;
	il_cpustate_t cs;

restart:
	addr = start;
	b = create_block(addr);
	memset(&cs, 0, sizeof(cs));

	// Region graph of the entry: which inlined calls collapse, and the flags live at the exits.
	g = graph_build_ex(start, NULL, follow_banked);

	// Inlined JSRs the decoder is inside of, innermost last.
	inline_call_t calls[JIT_MAX_INLINE_DEPTH];
	u32 num_calls = 0;
	u16 num_ctx = 0;
	u16 gctx = GRAPH_ROOT_CTX;

	// Targets of forward in-block branches, not decoded yet (see the Bcc case).
	struct { u16 addr; u16 ctx; } fwd_pending[JIT_MAX_FWD_BRANCHES];
	u32 num_fwd = 0;

	for(;;)
	{
		//
		// Merge point: forget all constants.
		//
		for(u32 f = 0; f < num_fwd;)
		{
			if((fwd_pending[f].addr != addr) || (fwd_pending[f].ctx != b->cur_ctx))
			{
				++f;
				continue;
			}
			fwd_pending[f] = fwd_pending[--num_fwd];
			for(u32 r = 0; r < pnes_countof(cs.reg); ++r)
			{
				cs.reg[r].state = il_regstate_dirty;
			}
		}

		//
		// TODO XXX - Bcc can jump back into RAM; 0xFFFF can wrap to RAM.
		//
		decode_t d;
		if(!decode_at(&d, addr))
		{
			pnes_errorf("Unable to translate at %04x:%04X\n", pnes->addr_to_bank_id[addr >> PAGE_SHIFT], addr);
			goto cleanup;
		}

		//
		// Switchable pages the instruction bakes: its own bytes and a read operand. Refused
		// (fixed code after a mapper write): the block is cut in front of it.
		//
		const bool reads_operand = !is_store(d.op->mnem) && (mnem_jmp != d.op->mnem) && (mnem_jsr != d.op->mnem);
		if(!block_touch(b, addr) || !block_touch(b, (u16)(addr + d.size - 1))
		|| (reads_operand && !block_touch_operand(b, &d)))
		{
			goto cut_before;
		}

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
				// TODO XXX - Not technically true if they were pushed in this block (and unmodified).
				//            But we need to expand tracking to memory & stack then.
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
					// Already decoded in this block.
					if(get_instruction_from_addr(b, d.operand.as_u16, b->cur_ctx))
					{
						add_instruction(&b, op_jmpend, il_oper_jmp, d.operand.as_u16, il_oper_none, 0, &d, &cs);
					}
					else if(!add_jmp_instruction(&b, &addr, &cs, &d))
					{
						pnes_logf("Inlining unconditional jump => 0x%08X\n", addr);
						add_nop_instruction(&b, &cs, &d); // no code, but the jump takes its 3 cycles
						continue;
					}
				}
				else if(oper_ind == d.op->oper)
				{
					if(!block_touch(b, d.operand.as_u16) || !block_touch(b, (u16)(d.operand.as_u16 + 1)))
					{
						goto cut_before;
					}
					add_instruction(&b, op_jmpend, il_oper_jmp_ind, d.operand.as_u16, il_oper_none, 0, &d, &cs);
				}
				else
				{
					pnes_fatal("Eeeh? What kind of jump is this?\n");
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
				add_instruction(&b, op_push, il_oper_none, 0, il_oper_imm, (addr + 2) >> 8, &d, &cs);
				add_instruction_with_flags(&b, op_push, il_oper_none, 0, il_oper_imm, (addr + 2) & 0xFF, &d, &cs, JIT_IFLAG_COMPOSITE);
				//
				// Inline the callee in a new copy. The return address is pushed for real.
				//
				if((num_calls >= JIT_MAX_INLINE_DEPTH) || (b->num_instr >= JIT_MAX_INLINE_INSTRS))
				{
					add_instruction(&b, op_jmpend, il_oper_jmp, d.operand.as_u16, il_oper_none, 0, &d, &cs);
					if(pnes_addr_is_banked(d.operand.as_u16))
					{
						set_flags_on_last(b, JIT_IFLAG_NO_CHAIN);
					}
				}
				else if(!add_jmp_instruction(&b, &addr, &cs, &d))
				{
					u16 callee_gctx;
					inline_call_t *c = calls + num_calls++;
					c->ret = (u16)(d.addr.addr + d.size);
					c->ctx = b->cur_ctx;
					c->gctx = gctx;
					c->collapse = (gverdict_collapsible == call_verdict(g, gctx, d.addr.addr, &callee_gctx));
					gctx = callee_gctx;
					b->cur_ctx = ++num_ctx;
					pnes_logf("Inlined JSR...\n");
					continue;
				}
				set_flags_on_last(b, JIT_IFLAG_COMPOSITE);
				goto end_of_block;

			case mnem_rts:
				//
				// Collapsed return from an inlined callee: drop the return address and go on
				// at the return site.
				//
				if(num_calls && calls[num_calls - 1].collapse)
				{
					const inline_call_t *c = calls + --num_calls;
					add_instruction(&b, op_drop, il_oper_sp, 0, il_oper_imm, 2, &d, &cs);
					cs.reg[il_oper_sp].state = il_regstate_dirty;
					addr = c->ret;
					b->cur_ctx = c->ctx;
					gctx = c->gctx;
					pnes_logf("Collapsed RTS at $%04X\n", d.addr.addr);
					continue;
				}
				add_instruction(&b, op_ret, il_oper_imm, 1, il_oper_none, 0, &d, &cs);
				goto end_of_block;
			case mnem_brk:
			{
				u16 brk_addr;
				if(pnes_page(0xFFFE).flags & PAGE_FLAG_IO_READ)
				{
					pnes_fatal("Solve. Emulate only????");
				}
				// The vector is baked: in a switchable page it makes the block that bank's.
				if(!block_touch(b, 0xFFFE) || !block_touch(b, 0xFFFF))
				{
					goto cut_before;
				}
				brk_addr = pnes_read_u16(0xFFFE);
				// BRK actually increments by 2.
				add_instruction(&b, op_push, il_oper_none, 0, il_oper_imm, (addr + 2) >> 8, &d, &cs);
				add_instruction_with_flags(&b, op_push, il_oper_none, 0, il_oper_imm, (addr + 2) & 0xFF, &d, &cs, JIT_IFLAG_COMPOSITE);
				add_instruction_with_flags(&b, op_push, il_oper_none, 0, il_oper_p, 0, &d, &cs, JIT_IFLAG_COMPOSITE);
				add_set_flag_instruction(&b, &cs, &d, il_oper_flag_i);
				set_flags_on_last(b, JIT_IFLAG_COMPOSITE);
				add_instruction_with_flags(&b, op_jmpend, il_oper_jmp, brk_addr, il_oper_none, 0, &d, &cs, JIT_IFLAG_COMPOSITE);
			}
			goto end_of_block;
			case mnem_rti:
				add_instruction(&b, op_pop, il_oper_p, 0, il_oper_none, 0, &d, &cs);
				add_instruction_with_flags(&b, op_ret, il_oper_imm, 0, il_oper_none, 0, &d, &cs, JIT_IFLAG_COMPOSITE);
				goto end_of_block;
			case mnem_bcc:
			case mnem_bcs:
			case mnem_beq:
			case mnem_bmi:
			case mnem_bne:
			case mnem_bpl:
			case mnem_bvc:
			case mnem_bvs:
			{
				u16 target = d.operand.as_u16;
				instruction_t *to = get_instruction_from_addr(b, target, b->cur_ctx);
				//
				// If this branches to an already seen instruction in this block, inline
				// the bcc and have the target check for interrupts.
				//
				if(to)
				{
					//
					// No loops over a folded branch, the fold only holds for the first pass.
					//
					if(!has_folded_from(b, to))
					{
						pnes_logf("BRANCHING IN BLOCK MAKE SURE THIS WORKS\n");
						to->flags |= JIT_IFLAG_BRANCH_TARGET | JIT_IFLAG_LOOP_HEAD;
						add_instruction(&b, op_jcc, il_oper_jmp, d.operand.as_u16,
							il_oper_none, 0, &d, &cs);
						break;
					}
				}
				//
				// Branch on a flag known at translation time (CLC; BCC / LDA #0; BEQ): fold it.
				// Only before the first in-block branch target.
				//
				else if(!has_internal_branches(b) && (target != d.addr.addr))
				{
					int outcome = branch_outcome(&cs, &d);

					if(0 == outcome)
					{
						pnes_logf("Folding never taken Bcc at $%04X\n", d.addr.addr);
						add_instruction_with_flags(&b, op_nop, il_oper_none, 0, il_oper_none, 0, &d, &cs, JIT_IFLAG_FOLDED);
						break;
					}
					if((1 == outcome) && block_can_follow(b, target))
					{
						pnes_logf("Folding always taken Bcc at $%04X -> $%04X\n", d.addr.addr, target);
						// The target stays in operand 0: jit_branch_penalty charges the taken branch.
						add_instruction_with_flags(&b, op_nop, il_oper_jmp, target, il_oper_none, 0, &d, &cs, JIT_IFLAG_FOLDED);
						addr = target;
						continue;
					}
				}
				//
				// Forward branch: keep decoding the fall-through, the target becomes a merge point.
				// If it is never reached the block is cut back to end here (end_of_block).
				//
				if(!to && (target > d.addr.addr) && (num_fwd < JIT_MAX_FWD_BRANCHES) && block_can_follow(b, target))
				{
					fwd_pending[num_fwd].addr = target;
					fwd_pending[num_fwd].ctx = b->cur_ctx;
					++num_fwd;
					add_instruction(&b, op_jcc, il_oper_jmp, target, il_oper_none, 0, &d, &cs);
					break;
				}
				add_instruction(&b, op_ccend, il_oper_jmp, d.operand.as_u16, il_oper_jmp, d.addr.addr + d.size, &d, &cs);
			}
			goto end_of_block;
			case mnem_bit:
				add_bit_instruction(&b, &cs, &d);
				break;
			default:
				pnes_errorf("Unable to translate opcode!\n");
				exit(123);
		}

		//
		// Mapper write (store / RMW into ROM). A bank variant must not go on, the bank may
		// have changed: it ends after the write, unchained. Pure code goes on, but may not
		// touch a switchable page after it (block_touch).
		//
		if((is_store(d.op->mnem) || is_rmw(d.op->mnem))
		&& ((oper_abs == d.op->oper) || (oper_abs_x == d.op->oper) || (oper_abs_y == d.op->oper))
		&& (d.operand.as_u16 >= ROM_BASE))
		{
			if(b->bank_dep)
			{
				add_unchained_end(&b, (u16)(addr + d.size), d.addr.addr, &cs);
				goto end_of_block;
			}
			b->switched = 1;
		}

		addr += (u16)d.size;
		continue;

cut_before:
		pnes_trap_assert(b->num_instr > 0, "Cut an empty block?\n");
		pnes_logf("Cut before banked access at $%04X\n", addr);
		add_unchained_end(&b, addr, addr, &cs);
		break;
	}
end_of_block:

	//
	// Pure code whose graph ran through a switchable bank: what it inlined and what it commits
	// at its exits hold for this bank only. Redo it over a graph that stops at banked code so
	// the block is valid under any bank.
	//
	if(!b->bank_dep && g->bank_dep && follow_banked)
	{
		pnes_logf("Retranslating $%04X with a bank agnostic graph\n", start);
		follow_banked = false;
		graph_free(g);
		free(b);
		goto restart;
	}
	b->bank_id = b->bank_dep ? jit_cur_bank() : JIT_FIXED_BANK;

	//
	// Forward branches whose target was never reached: the block ends at the first one, as a
	// conditional exit. Then mark the targets of what is left.
	//
	for(;;)
	{
		u32 cut = b->num_instr;
		for(u32 i = 0; i < b->num_instr; ++i)
		{
			const instruction_t *p = b->instr + i;
			if((op_jcc == p->operation) && !get_instruction_from_addr(b, (u16)p->operand[0].value, p->ctx))
			{
				cut = i;
				break;
			}
		}
		if(cut == b->num_instr)
		{
			break;
		}
		instruction_t *p = b->instr + cut;
		pnes_logf("Forward branch at $%04X ends the block\n", p->org_addr);
		p->operation = op_ccend;
		p->operand[1].type = il_oper_jmp;
		p->operand[1].value = (u16)(p->org_addr + 2);
		b->num_instr = cut + 1;
	}
	for(u32 i = 0; i < b->num_instr; ++i)
	{
		b->instr[i].flags &= ~(JIT_IFLAG_BRANCH_TARGET | JIT_IFLAG_LOOP_HEAD);
	}
	for(u32 i = 0; i < b->num_instr; ++i)
	{
		if(op_jcc == b->instr[i].operation)
		{
			instruction_t *to = get_instruction_from_addr(b, (u16)b->instr[i].operand[0].value, b->instr[i].ctx);
			to->flags |= JIT_IFLAG_BRANCH_TARGET | ((to <= (b->instr + i)) ? JIT_IFLAG_LOOP_HEAD : 0);
		}
	}

	//
	// Successfully found the entire block, JIT it!
	//
#ifdef PNES_DEBUG
	pnes_logf("---  PRE optimization ---\n");
	dump_block(b);
#endif

	insert_cycle_counts(&b);

	optimize_block(b, g, gctx);

#ifdef PNES_DEBUG
	pnes_logf("--- POST optimization ---\n");
	dump_block(b);
	pnes_logf("-------------------------\n\n");
#endif

	page = jit_assemble_block(b);
	PNES_STAT(pnes_stats->translations++);
cleanup:
	graph_free(g);
	if(b)
	{
		free(b);
	}
	return page;
}

u8 jit_cur_bank(void)
{
	return pnes->prg_switch_page ? pnes->addr_to_bank_id[pnes->prg_switch_page] : JIT_FIXED_BANK;
}

jit_page_t *jit_slot(u8 bank, u16 addr)
{
	pnes_trap_assert((addr >= ROM_BASE) && (bank < MAX_BANKS), "wat?");
	return pnes->jit_pages + JIT_INDEX(bank, addr);
}

jit_page_t *jit_find_block(u16 addr)
{
	const u8 cur = jit_cur_bank();
	jit_page_t *page;

	if((JIT_FIXED_BANK != cur) && (page = jit_slot(cur, addr))->allocation)
	{
		return page;
	}
	page = jit_slot(JIT_FIXED_BANK, addr);
	return page->allocation ? page : NULL;
}

static jit_bank_table_t *get_bank_table(void)
{
	if(pnes_unlikely(!pnes->jit_bank_table))
	{
		pnes->jit_bank_table = calloc(1, sizeof(jit_bank_table_t));
		if(!pnes->jit_bank_table)
		{
			pnes_fatal("Out of mem (bank table)\n");
		}
	}
	return (jit_bank_table_t *)pnes->jit_bank_table;
}

void jit_note_bank_block(u8 bank, u16 addr)
{
	jit_bank_list_t *l = get_bank_table()->banks + bank;
	if(l->count == l->capacity)
	{
		l->capacity = l->capacity ? l->capacity * 2 : 256;
		l->addrs = realloc(l->addrs, l->capacity * sizeof(*l->addrs));
		if(!l->addrs)
		{
			pnes_fatal("Out of mem (bank list)\n");
		}
	}
	l->addrs[l->count++] = addr;
}

extern void jit_not_translated(void);

//
// The bank switch, from the mapper. jit_entry[a] is the pure block at a, replaced by the
// current bank's variant where there is one: unmap the variants of the bank that was
// mapped, map the ones of the bank that is. Nothing is freed or retranslated.
//
void jit_sync_entries(void)
{
	const u8 cur = jit_cur_bank();
	const u8 old = pnes->jit_entry_bank;

	if(cur == old)
	{
		return;
	}

	jit_bank_table_t *t = get_bank_table();
	if(old < MAX_BANKS)
	{
		const jit_bank_list_t *l = t->banks + old;
		for(u32 i = 0; i < l->count; ++i)
		{
			const u16 a = l->addrs[i];
			const jit_page_t *p = jit_slot(JIT_FIXED_BANK, a);
			pnes->jit_entry[a] = p->allocation ? (void *)p->entrypoint : (void *)jit_not_translated;
		}
	}
	if(JIT_FIXED_BANK != cur)
	{
		const jit_bank_list_t *l = t->banks + cur;
		for(u32 i = 0; i < l->count; ++i)
		{
			const u16 a = l->addrs[i];
			pnes->jit_entry[a] = jit_slot(cur, a)->entrypoint;
		}
	}
	pnes->jit_entry_bank = cur;
}

typedef u32 (*jit_code_proto)(pnes_state_t *state);

u32 jit_enter(pnes_state_t *state, jit_code_proto code);

jit_page_t *get_next_jit_page(void)
{
	jit_page_t *page;
	const page_info_t *pg = pnes->page_table + pnes_page_idx(pnes->pc);
	if(pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE))
	{
		// Exact timing: code in RAM is charged like any other, the frame can end inside it.
		const bool exact = pnes->jit_exact_timing;
		emu_sync_to_status();
		while((pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE)) && !(exact && (pnes->intclk <= 0)))
		{
			emu_step();
			PNES_STAT(pnes_stats->interp_steps++);
			pg = pnes->page_table + pnes_page_idx(pnes->pc);
		}
		emu_sync_from_status();
		if(pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE))
		{
			return NULL; // the frame is over
		}
	}

	if((page = jit_find_block(pnes->pc)))
	{
		return page;
	}
	return translate_at(pnes->pc);
}

static void reset_exec_heap(void)
{
	if(pnes->exec)
	{
		pheap_destroy(pnes->exec);
	}
	pnes->exec = pnes->exec_alloc_config
		? pheap_create_custom(PHEAP_FLAG_EXEC, (const pheap_alloc_config_t *)pnes->exec_alloc_config)
		: pheap_create(PHEAP_FLAG_EXEC);
	if(!pnes->exec)
	{
		pnes_fatal("Unable to recreate exec heap while clearing translations.\n");
	}
	memset(&pnes->emitter, 0, sizeof(pnes->emitter));
}

//
// Drop every translation. On ROM load, and from a mapper when a PRG slot changes fixedness.
// The latter happens inside JIT code (an IO handler): the entries and slots go now, so the
// running block exits to C at its next dispatch, and the code backing it is freed there.
//
void jit_clear_all(void)
{
	memset(pnes->jit_pages, 0, sizeof(pnes->jit_pages));

	for(u32 i = 0; i < pnes_countof(pnes->jit_entry); ++i)
	{
		pnes->jit_entry[i] = (void *)jit_not_translated;
	}
	pnes->jit_entry_bank = 0xFF;

	if(pnes->jit_patch_table)
	{
		free(((jit_patch_list_t *)pnes->jit_patch_table)->entries);
		free(pnes->jit_patch_table);
		pnes->jit_patch_table = NULL;
	}

	if(pnes->jit_bank_table)
	{
		jit_bank_table_t *t = pnes->jit_bank_table;
		for(u32 i = 0; i < pnes_countof(t->banks); ++i)
		{
			free(t->banks[i].addrs);
		}
		free(t);
		pnes->jit_bank_table = NULL;
	}

	if(pnes->jit_active)
	{
		pnes->jit_pending_reset = 1;
		return;
	}
	reset_exec_heap();
}

u32 jit_exec(void)
{
	u32 reason;
	jit_page_t *jit_page;

	if(NULL == (jit_page = get_next_jit_page()))
	{
		if(pnes->jit_exact_timing && (pnes->intclk <= 0))
		{
			return JIT_EXIT_INTERRUPT;
		}
		pnes_fatal("Unable to progress.");
	}

	for(;;)
	{
		// pnes_logf("Entering: 0x%04X\n", pnes->pc);
		//
		// JIT code only counts intclk (in a register). cpuclk/emuclk are derived from it: the
		// clocks consumed since entry are (base_intclk - intclk). IO handlers that need the
		// current time do the same via pnes_sync_clocks(); handlers that move time (sprite 0
		// fast-forward, OAM DMA) adjust intclk, which this picks up. Recomputing from the base
		// (rather than adding to cpuclk) keeps that single-sourced.
		//
		pnes->jit_base_cpuclk = pnes->cpuclk;
		pnes->jit_base_emuclk = pnes->emuclk;
		pnes->jit_base_intclk = pnes->intclk;
		pnes->jit_active = 1;
		reason = jit_enter(pnes, (jit_code_proto)jit_page->entrypoint);
		pnes->jit_active = 0;
		pnes_sync_clocks_from(pnes);
		if(pnes_unlikely(pnes->jit_pending_reset))
		{
			pnes->jit_pending_reset = 0;
			reset_exec_heap();
		}
		PNES_STAT(pnes_stats->exits[reason & 7]++);
		// pnes_logf("Exit reason: %d (0x%04X)\n", reason, pnes->pc);
		if(JIT_EXIT_NOT_TRANSLATED == reason)
		{
			if(NULL == (jit_page = get_next_jit_page()))
			{
				if(pnes->jit_exact_timing && (pnes->intclk <= 0))
				{
					return JIT_EXIT_INTERRUPT;
				}
				break;
			}
		}
		else
		{
			return reason;
		}
	}
	return JIT_EXIT_FATAL;
}

