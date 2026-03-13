#include "pnes.h"
#include "jit_private.h"
#include "emulator.h"

#include <stdlib.h>
#include <stdarg.h>

static const char *op_to_name[] =
{
	"CFL", "SFL", "LD ", "STR", "CMP", "ADD", "NOP", "ADC", "SBC",
	"AND", "XOR", "OR ", "ASL", "LSR", "ROL", "ROR", "PSH",
	"POP", "BIT", "RET", "JCC", "JND", "CCE", "INF", "CYC", "CCY"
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

static block_t *create_block(u16 addr)
{
	block_t *b = malloc(sizeof(*b) + sizeof(b->instr[0]) * DEFAULT_NUM_INSTR);
	memset(b, 0, sizeof(*b));
	b->alloc_instr = DEFAULT_NUM_INSTR;
	b->bank_id = pnes->addr_to_bank_id[addr >> PAGE_SHIFT];
	b->addr = addr;
	return b;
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

	if(PAGE_FLAG_FIXED == (pnes_page(d->operand.as_u16).flags & (PAGE_FLAG_FIXED | PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE)))
	{
		pnes_logf("Inline'ing JMP\n");
		*inline_addr = d->operand.as_u16;
		return false;
	}

	pnes_logf("Cant inline JMP - Target flags are too volatile...\n");
	add_instruction(b, op_jmpend, il_oper_jmp, d->operand.as_u16, il_oper_none, 0, d, cs);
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

		b->flags |= JIT_IFLAG_DONT_ASSEMBLE;

		return true;
	}

	return false;
}

static block_t *optimize_block(block_t *b)
{
	block_t *opt = create_block(b->addr);
	instruction_t *it;
	instruction_t * const last_inst = b->instr + (b->num_instr - 1);

	// u8 unsaved_regs = 0;
	u8 unsaved_flags = PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C;

	pnes_trap_assert(0 != b->num_instr, "Empty block...?");

	//
	// Figure out what flags we have to keep, and what flags can be omitted.
	//
	for(it = last_inst; it >= b->instr; --it)
	{
		if(it->org_op)
		{
			u8 f = it->commit_flags;
			it->commit_flags &= unsaved_flags;
			unsaved_flags &= ~(f);
			unsaved_flags |= it->org_op->rflags;
		}
	}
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
	return opt;
}

static instruction_t *get_instruction_from_addr(block_t *b, u16 addr)
{
	for(u32 i = 0; i < b->num_instr; ++i)
	{
		if(b->instr[i].org_addr == addr)
		{
			return b->instr + i;
		}
	}
	return NULL;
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

static u32 add_next_cycles_op(block_t **block, u32 index)
{
	il_cpustate_t cs;
	block_t *b = *block;
	const instruction_t *org = (b->instr + index);
	u32 cycles = org->org_op->cycles;

	il_op_t op = (org->flags & JIT_IFLAG_BRANCH_TARGET)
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

	for(u32 n = (index + 1); n < b->num_instr; ++n)
	{
		const instruction_t *next = (b->instr + n);

		if (next->flags & JIT_IFLAG_COMPOSITE)
		{
			continue;
		}

		if(next->flags & JIT_IFLAG_BRANCH_TARGET)
		{
			insert_instruction(block, index, op, il_oper_clocks,
				cycles, il_oper_none, 0, org->org_addr, &cs);
			return (n + 1);
		}
		
		cycles += next->org_op->cycles;

		if(op_jcc == next->operation)
		{
			insert_instruction(block, index, op, il_oper_clocks,
				cycles, il_oper_none, 0, org->org_addr, &cs);
			return (n + 2); // skip inserted, skip jcc.
		}
	}

	insert_instruction(block, index, op, il_oper_clocks,
		cycles, il_oper_none, 0, org->org_addr, &cs); // cs fucked.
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
		if(!has_internal_branches(b))
		{
			u32 cycles = 0;
			il_cpustate_t cs;
			memset(&cs, 0, sizeof(cs));

			for(u32 i = 0; i < b->num_instr; ++i)
			{
				cycles += b->instr[i].org_op->cycles;
			}

			insert_instruction(block, 0, op_cycles, il_oper_clocks, cycles, il_oper_none, 0,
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
}

static jit_page_t *translate_at(u16 addr)
{
	u16 start = addr;

	jit_page_t *page = NULL;

	block_t *optimized = NULL;
	block_t *b = create_block(addr);

	il_cpustate_t cs;
	memset(&cs, 0, sizeof(cs));

	for(;;)
	{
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
		// TODO XXX : Make sure the instruction starts and end in the same bank
		//
		// printf("%04X: %s\n", d.addr.addr, decode_get_disasm(&d));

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
					if(!add_jmp_instruction(&b, &addr, &cs, &d))
					{
						pnes_logf("Inlining unconditional jump => 0x%08X\n", addr);
						continue;
					}
				}
				else if(oper_ind == d.op->oper)
				{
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
				if(!add_jmp_instruction(&b, &addr, &cs, &d))
				{
					pnes_logf("Inlined JSR...\n");
					continue;
				}
				set_flags_on_last(b, JIT_IFLAG_COMPOSITE);
				goto end_of_block;
			
			case mnem_rts:
				add_instruction(&b, op_ret, il_oper_imm, 1, il_oper_none, 0, &d, &cs);
				goto end_of_block;
			case mnem_brk:
			{
				u16 brk_addr;
				if(!pnes_page_is_simple_r(addr))
				{
					pnes_fatal("Solve. Emulate only????");
				}

				pnes_logf("BRK is BRKen. Needs to honor banking. It doesnt.");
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
				instruction_t *to = get_instruction_from_addr(b, target);
				//
				// If this branches to an already seen instruction in this block, inline
				// the bcc and have the target check for interrupts.
				//
				if(to)
				{
					pnes_logf("BRANCHING IN BLOCK MAKE SURE THIS WORKS\n");
					to->flags |= JIT_IFLAG_BRANCH_TARGET;
					add_instruction(&b, op_jcc, il_oper_jmp, d.operand.as_u16,
						il_oper_none, 0, &d, &cs);
					break;
				}
				/*
				else if(is_unconditional(&cs, &d))
				{
					if(target < start)
					{
						pnes_logf("Inlining const (back) Jcc (At 0x%08X in 0x%08X)\n", addr, start);
						start = addr = target;
						continue;
					}
					else if(target > addr)
					{
						pnes_logf("Inlining const (fwd) Jcc (At 0x%08X in 0x%08X)\n", addr, start);
						addr = target;
						continue;
					}
					else if(target == addr)
					{
						dump_block(b);
						pnes_fatal("Fix this!\n");
					}
				}
				*/
				(void)start;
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

		addr += (u16)d.size;
	}
end_of_block:

	//
	// Successfully found the entire block, JIT it!
	//
#ifdef PNES_DEBUG
	pnes_logf("---  PRE optimization ---\n");
	dump_block(b);
#endif

	insert_cycle_counts(&b);

	// todo xxx this return value is not used. its done inplace.
	if(NULL == (optimized = optimize_block(b)))
	{
		pnes_errorf("Optimizer failed...\n");
		goto cleanup;
	}

#ifdef PNES_DEBUG
	pnes_logf("--- POST optimization ---\n");
	dump_block(b);
	pnes_logf("-------------------------\n\n");
#endif

	// getchar();

	// 
	page = jit_assemble_block(b);
cleanup:
	if(optimized)
	{
		free(optimized);
	}
	if(b)
	{
		free(b);
	}
	return page;
}

pnes_inline static jit_page_t *get_curr_jit_page(u16 addr)
{
	pnes_trap_assert(addr >= ROM_BASE, "wat?");
	return pnes->jit_pages + JIT_INDEX(addr);
}

typedef u32 (*jit_code_proto)(pnes_state_t *state);

u32 jit_enter(pnes_state_t *state, jit_code_proto code);

jit_page_t *get_next_jit_page(void)
{
	jit_page_t *page;
	const page_info_t *pg = pnes->page_table + pnes_page_idx(pnes->pc);
	if(pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE))
	{
		emu_sync_to_status();
		do
		{
			emu_step();
			pg = pnes->page_table + pnes_page_idx(pnes->pc);
		}
		while(pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE));
		emu_sync_from_status();
	}

	page = get_curr_jit_page(pnes->pc);
	if(page->allocation)
	{
		return page;
	}
	return translate_at(pnes->pc);
}

u32 jit_exec(void)
{
	u32 reason;
	jit_page_t *jit_page;

	if(NULL == (jit_page = get_next_jit_page()))
	{
		pnes_fatal("Unable to progress.");
	}

	for(;;)
	{
		// pnes_logf("Entering: 0x%04X\n", pnes->pc);
		reason = jit_enter(pnes, (jit_code_proto)jit_page->entrypoint);
		// pnes_logf("Exit reason: %d (0x%04X)\n", reason, pnes->pc);
		if(JIT_EXIT_NOT_TRANSLATED == reason)
		{
			if(NULL == (jit_page = get_next_jit_page()))
			{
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

