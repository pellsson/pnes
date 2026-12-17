#include "pnes.h"
#include "jit_private.h"
#include "emulator.h"
#include "graph.h"
#include "io.h"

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
	if(!b)
	{
		pnes_fatal("Out of mem (block)\n");
	}
	memset(b, 0, sizeof(*b));
	b->alloc_instr = DEFAULT_NUM_INSTR;
	b->bank_id = JIT_FIXED_BANK;
	b->addr = addr;
	return b;
}

// A block that touches a switchable page is a variant for the bank mapped now.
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

static bool block_can_follow(const block_t *b, u16 addr)
{
	return pnes_addr_is_jit_rom(addr) && !(b->switched && pnes_addr_is_banked(addr));
}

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

static bool reads_plain_memory(const decode_t *d)
{
	const u32 last = (u32)d->operand.as_u16 + 0xFF;
	switch(d->op->oper)
	{
		case oper_imm:
		case oper_zpg:
		case oper_zpg_x:
		case oper_zpg_y:
			return true;
		case oper_abs:
			return 0 == (pnes_page(d->operand.as_u16).flags & PAGE_FLAG_IO_READ);
		case oper_abs_x:
		case oper_abs_y:
			return (0 == (pnes_page(d->operand.as_u16).flags & PAGE_FLAG_IO_READ))
				&& (0 == (pnes_page(last & 0xFFFF).flags & PAGE_FLAG_IO_READ));
		default:
			return false;
	}
}

// The code from head to the jump back at last only loads, compares and branches ahead: it changes
// A, X, Y and the flags, and nothing else. Once a turn leaves those as they were, only an interrupt ends it.
bool jit_is_wait_loop(u16 head, u16 last)
{
	u64 starts = 0;
	u64 targets = 0;

	if((head >= last) || ((last - head) > JIT_WAIT_LOOP_MAX) || !pnes_addr_is_jit_rom(head)
	|| ((pnes_page_idx(head) != pnes_page_idx(last)) && (pnes_addr_is_banked(head) || pnes_addr_is_banked(last))))
	{
		return false;
	}

	u16 addr = head;
	while(addr < last)
	{
		decode_t d;
		if(!decode_at(&d, addr))
		{
			return false;
		}
		switch(d.op->mnem)
		{
			case mnem_lda: case mnem_ldx: case mnem_ldy:
			case mnem_cmp: case mnem_cpx: case mnem_cpy:
			case mnem_bit: case mnem_and: case mnem_ora:
				if(!reads_plain_memory(&d))
				{
					return false;
				}
				break;
			case mnem_tax: case mnem_tay: case mnem_txa: case mnem_tya: case mnem_tsx:
			case mnem_clc: case mnem_sec: case mnem_clv: case mnem_nop:
				break;
			case mnem_bcc: case mnem_bcs: case mnem_beq: case mnem_bne:
			case mnem_bmi: case mnem_bpl: case mnem_bvc: case mnem_bvs:
				if(d.operand.as_u16 <= addr)
				{
					return false;
				}
				if(d.operand.as_u16 <= last)
				{
					targets |= 1ULL << (d.operand.as_u16 - head);
				}
				break;
			default:
				return false;
		}
		starts |= 1ULL << (addr - head);
		addr += (u16)d.size;
	}
	starts |= 1ULL << (last - head);

	return (addr == last) && (0 == (targets & ~starts));
}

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
	p->opt_flags = 0;
	p->const_idx = 0;
	p->const_src = 0;
	p->loop_max_clocks = 0;
	p->loop_back = 0;
	p->emit_offset = 0;
	p->pending = 0;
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
	p->opt_flags = 0;
	p->const_idx = 0;
	p->const_src = 0;
	p->loop_max_clocks = 0;
	p->loop_back = 0;
	p->emit_offset = 0;
	p->pending = 0;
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
	if(il_oper_sp == dst)
	{
		// Pushes and pulls are not tracked: SP is never a known value.
		cs->reg[dst].state = il_regstate_dirty;
	}
	else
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
		(*b)->instr[(*b)->num_instr - 1].flags |= JIT_IFLAG_NO_CHAIN;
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

	// The same instruction twice, on a register or on plain RAM: an IO page has to see both writes.
	const bool same_mode = a->org_op && b->org_op && (a->org_op->oper == b->org_op->oper);
	const bool plain = (il_oper_mem != adst->type) || (adst->addr < 0x1F00);
	const u8 a_bad = JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_COMPOSITE | JIT_IFLAG_FOLDED;
	const u8 b_bad = a_bad | JIT_IFLAG_BRANCH_TARGET | JIT_IFLAG_LOOP_HEAD;

	if (a->operation == b->operation
		&& adst->type == bdst->type && adst->value == bdst->value
		&& asrc->type == bsrc->type
		&& 0 == (a->flags & a_bad)
		&& 0 == (b->flags & b_bad)
		&& 0 == ((a->host_flags | b->host_flags) & PNES_FLAG_C)
		&& same_mode && plain)
	{
		if ((op_add != a->operation) && (((u32)asrc->immidiate + (u32)bsrc->immidiate) > 7))
		{
			return false;
		}
		if ((asrc->immidiate & 0x80) != ((asrc->immidiate + bsrc->immidiate) & 0x80))
		{
			return false;
		}
		asrc->immidiate += bsrc->immidiate;
		a->commit_flags |= b->commit_flags;
		a->host_flags |= b->host_flags;
		a->opt_flags &= (u16)~(JIT_OFLAG_INCDEC32 | JIT_OFLAG_DEC32_BPL);

		b->flags |= JIT_IFLAG_DONT_ASSEMBLE;

		return true;
	}

	return false;
}

#define FLAGS_NVZC (PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C)

static bool can_feed_branch_in_host(const instruction_t *w, u8 flag)
{
	if(!w->org_op || !(w->org_op->wflags & flag) || !(flag & (PNES_FLAG_N | PNES_FLAG_Z | PNES_FLAG_C)))
	{
		return false;
	}

	// rol / ror test the value for N and Z, which clears the host carry.
	if((flag & PNES_FLAG_C) && ((op_rol == w->operation) || (op_ror == w->operation)))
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
		case op_store:
		case op_asl:
		case op_lsr:
		case op_rol:
		case op_ror:
		case op_bit:
			break;
		default:
			return false;
	}

	if((il_oper_mem == w->operand[0].type) && (w->operand[0].addr >= 0x2000))
	{
		return false;
	}

	if((oper_ind_x == w->org_op->oper) || (oper_ind_y == w->org_op->oper))
	{
		return false;
	}

	return true;
}

static bool is_direct_no_wrap_mem(const instruction_t *q, bool is_write)
{
	if(!q->org_op)
	{
		return false;
	}
	const oper_t oper = q->org_op->oper;
	if(oper_imm == oper)
	{
		return !is_write;
	}
	if((oper_ind_x == oper) || (oper_ind_y == oper))
	{
		return false;
	}
	const u16 addr = (il_oper_mem == q->operand[0].type) ? q->operand[0].addr : q->operand[1].addr;
	if((oper_zpg == oper) || (oper_zpg_x == oper) || (oper_zpg_y == oper))
	{
		return addr < 0x100;
	}
	if(oper_abs == oper)
	{
		const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
		if(is_write ? (pg->flags & PAGE_FLAG_IO_WRITE) : (pg->flags & PAGE_FLAG_IO_READ))
		{
			return false;
		}
		return NULL != pg->data;
	}
	if((oper_abs_x == oper) || (oper_abs_y == oper))
	{
		if(q->opt_flags & JIT_OFLAG_CONST_IDX)
		{
			const u16 eff = (u16)(addr + q->const_idx);
			const page_info_t *pg = pnes->page_table + pnes_page_idx(eff);
			if(is_write ? (pg->flags & PAGE_FLAG_IO_WRITE) : (pg->flags & PAGE_FLAG_IO_READ))
			{
				return false;
			}
			return NULL != pg->data;
		}
		if(addr < 0x2000)
		{
			return (0 != (q->opt_flags & JIT_OFLAG_NO_RAM_WRAP)) || (((addr & 0x7FF) + 0xFF) <= 0x7FF);
		}
		const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
		if(is_write ? (pg->flags & PAGE_FLAG_IO_WRITE) : (pg->flags & PAGE_FLAG_IO_READ))
		{
			return false;
		}
		const u32 last = (u32)addr + 0xFF;
		if(last > 0xFFFF)
		{
			return false;
		}
		const page_info_t *pg2 = pnes->page_table + pnes_page_idx(last);
		if((pg2 != pg) && (!pg2->data || (is_write ? (pg2->flags & PAGE_FLAG_IO_WRITE) : (pg2->flags & PAGE_FLAG_IO_READ)) || (pg2->data != (pg->data + PAGE_SIZE))))
		{
			return false;
		}
		return NULL != pg->data;
	}
	return false;
}

static bool can_feed_in_host(const instruction_t *w, u8 flag)
{
	if(w->flags & JIT_IFLAG_DONT_ASSEMBLE)
	{
		return false;
	}
	if((op_bit == w->operation) && w->host_flags && (w->host_flags != flag))
	{
		return false;
	}
	if((flag & (PNES_FLAG_N | PNES_FLAG_Z)) && (w->host_flags & PNES_FLAG_C)
	&& ((op_load == w->operation) || (op_pop == w->operation) || (op_rol == w->operation) || (op_ror == w->operation)
		|| ((op_store == w->operation) && (il_oper_mem != w->operand[0].type))))
	{
		return false;
	}
	if((PNES_FLAG_C == flag) && ((op_cflag == w->operation) || (op_sflag == w->operation))
	&& (il_oper_flag_c == w->operand[0].type))
	{
		return true;
	}
	if((PNES_FLAG_C == flag) && ((op_rol == w->operation) || (op_ror == w->operation)))
	{
		if(((w->commit_flags | w->host_flags) & (PNES_FLAG_N | PNES_FLAG_Z))
		|| ((il_oper_mem == w->operand[0].type) && (w->operand[0].addr >= 0x2000))
		|| !w->org_op || (oper_ind_x == w->org_op->oper) || (oper_ind_y == w->org_op->oper))
		{
			return false;
		}
		return true;
	}
	return can_feed_branch_in_host(w, flag);
}

static bool preserves_host_flag(const instruction_t *q, u8 flag, s32 target_q, u32 idx_q, u8 host_read_q, u8 is_tgt_q)
{
	if(is_tgt_q || jit_page_cross_site(q))
	{
		return false;
	}
	if(q->flags & JIT_IFLAG_DONT_ASSEMBLE)
	{
		return true;
	}
	switch(q->operation)
	{
		case op_nop:
		case op_cycles:
		case op_drop:
			return true;
		case op_jcc:
			// Only walk past a forward branch that itself reads host flags (no cmp emitted).
			return (0 != host_read_q) && (target_q > (s32)idx_q);
		case op_cflag:
		case op_sflag:
			if(il_oper_flag_c == q->operand[0].type)
			{
				return (0 == (flag & PNES_FLAG_C));
			}
			return true;
		case op_store:
			if(il_oper_mem == q->operand[0].type)
			{
				return is_direct_no_wrap_mem(q, true);
			}
			if(q->org_op && (mnem_txs == q->org_op->mnem))
			{
				return true;
			}
			return (PNES_FLAG_C == flag) && (0 == ((q->commit_flags | q->host_flags) & (PNES_FLAG_N | PNES_FLAG_Z)));
		case op_load:
			return (PNES_FLAG_C == flag) && (0 == ((q->commit_flags | q->host_flags) & (PNES_FLAG_N | PNES_FLAG_Z)))
				&& is_direct_no_wrap_mem(q, false);
		case op_push:
			return (PNES_FLAG_C == flag) && (il_oper_a == q->operand[1].type);
		case op_pop:
			return (PNES_FLAG_C == flag) && (il_oper_a == q->operand[0].type)
				&& (0 == ((q->commit_flags | q->host_flags) & (PNES_FLAG_N | PNES_FLAG_Z)));
		case op_add:
			return (PNES_FLAG_C == flag) && (il_oper_imm == q->operand[1].type)
				&& ((1 == q->operand[1].immidiate) || (0xFF == q->operand[1].immidiate))
				&& ((il_oper_mem != q->operand[0].type) || is_direct_no_wrap_mem(q, true));
		default:
			return false;
	}
}

static bool consumer_preserves_c_before_load(const instruction_t *p)
{
	if(!p->org_op || jit_page_cross_site(p))
	{
		return false;
	}
	if(oper_acc == p->org_op->oper)
	{
		return true;
	}
	const bool is_write = (op_rol == p->operation) || (op_ror == p->operation);
	return is_direct_no_wrap_mem(p, is_write);
}

static void run_flag_liveness(block_t *b, const s32 *target, const u8 *host_read, u8 live_out, u8 *live_in, u8 *need_in)
{
	const u32 n = b->num_instr;
	memset(live_in, 0, n);
	memset(need_in, 0, n);

	bool changed;
	do
	{
		u8 live = live_out;
		u8 need = live_out;
		changed = false;

		for(s32 i = (s32)n - 1; i >= 0; --i)
		{
			instruction_t *it = b->instr + i;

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
			// Hoisted loop with loop-carried host C: inside the loop C stays in host CF (loaded once before head).
			if((it->opt_flags & JIT_OFLAG_LOOP_HOST_C) && (live & PNES_FLAG_C))
			{
				need |= PNES_FLAG_C;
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
}

typedef struct reg_range
{
	u8 lo;
	u8 hi;
}
reg_range_t;

static pnes_inline bool range_empty(reg_range_t r)
{
	return r.lo > r.hi;
}

static pnes_inline bool range_const(reg_range_t r)
{
	return r.lo == r.hi;
}

static pnes_inline reg_range_t range_join(reg_range_t a, reg_range_t b)
{
	if(range_empty(a)) return b;
	if(range_empty(b)) return a;
	reg_range_t out;
	out.lo = (a.lo < b.lo) ? a.lo : b.lo;
	out.hi = (a.hi > b.hi) ? a.hi : b.hi;
	return out;
}

static pnes_inline int gpr_slot(il_oper_type_t t)
{
	if(il_oper_a == t) return 0;
	if(il_oper_x == t) return 1;
	if(il_oper_y == t) return 2;
	return -1;
}

static void analyze_ranges(block_t *b, const s32 *target, const u8 *is_tgt, const u8 *is_loop)
{
	const u32 n = b->num_instr;
	reg_range_t (*in_r)[3] = malloc(n * sizeof(*in_r));
	reg_range_t (*exit_r)[3] = malloc(n * sizeof(*exit_r));
	u8 *has_exit_r = calloc(n, 1);
	if(!in_r || !exit_r || !has_exit_r)
	{
		pnes_fatal("Out of mem (ranges)\n");
	}
	for(u32 i = 0; i < n; ++i)
	{
		for(int r = 0; r < 3; ++r)
		{
			in_r[i][r].lo = 255;
			in_r[i][r].hi = 0;
			exit_r[i][r].lo = 0;
			exit_r[i][r].hi = 255;
		}
	}

	reg_range_t cur[3] = { {0, 255}, {0, 255}, {0, 255} };

	for(u32 i = 0; i < n; ++i)
	{
		instruction_t *it = b->instr + i;

		if(is_tgt[i] || is_loop[i])
		{
			reg_range_t entry[3];
			for(int r = 0; r < 3; ++r)
			{
				entry[r] = range_join(cur[r], in_r[i][r]);
			}

			if(is_loop[i])
			{
				// Find unique back-edge to i; conservatively widen any register not proven bounded.
				s32 back = -1;
				u32 num_back = 0;
				bool has_fwd_in_loop = false;
				for(u32 j = i; j < n; ++j)
				{
					if(target[j] == (s32)i)
					{
						back = (s32)j;
						++num_back;
					}
				}

				for(int r = 0; r < 3; ++r)
				{
					cur[r].lo = 0;
					cur[r].hi = 255;
				}

				if((1 == num_back) && (back > (s32)i))
				{
					u32 inc_cnt[3] = {0, 0, 0};
					u32 dec_cnt[3] = {0, 0, 0};
					bool bad_mod[3] = {false, false, false};

					for(u32 k = i; k < (u32)back; ++k)
					{
						const instruction_t *q = b->instr + k;
						if((op_jcc == q->operation) && (target[k] > (s32)k))
						{
							has_fwd_in_loop = true;
						}
						if((op_jcc == q->operation) && (target[k] <= (s32)k) && (target[k] != (s32)i))
						{
							bad_mod[0] = bad_mod[1] = bad_mod[2] = true;
						}
						const int ds = gpr_slot(q->operand[0].type);
						if(ds >= 0)
						{
							if((op_add == q->operation) && (il_oper_imm == q->operand[1].type) && (1 == q->operand[1].immidiate))
							{
								inc_cnt[ds]++;
							}
							else if((op_add == q->operation) && (il_oper_imm == q->operand[1].type) && (0xFF == q->operand[1].immidiate))
							{
								dec_cnt[ds]++;
							}
							else if((op_cmp != q->operation) && (op_bit != q->operation))
							{
								bad_mod[ds] = true;
							}
						}
					}

					// Registers never modified in the loop keep their entry range.
					for(int r = 0; r < 3; ++r)
					{
						if(!bad_mod[r] && (0 == inc_cnt[r]) && (0 == dec_cnt[r]))
						{
							cur[r] = entry[r];
						}
					}

					// Inspect loop back-edge condition (walk back past op_cycles/op_nop/op_drop).
					s32 w = back - 1;
					while((w > (s32)i) && ((op_cycles == b->instr[w].operation) || (op_nop == b->instr[w].operation) || (op_drop == b->instr[w].operation)))
					{
						--w;
					}
					const instruction_t *jcc = b->instr + back;
					const instruction_t *cond = (w >= (s32)i) ? (b->instr + w) : NULL;
					u32 max_iters = 0;
					int ctrl_reg = -1;

					if(cond && jcc->org_op && !(jcc->flags & JIT_IFLAG_BRANCH_TARGET))
					{
						const int cs = gpr_slot(cond->operand[0].type);
						if((cs >= 1) && !bad_mod[cs])
						{
							if((mnem_bpl == jcc->org_op->mnem) && (op_add == cond->operation)
							&& (il_oper_imm == cond->operand[1].type) && (0xFF == cond->operand[1].immidiate)
							&& (1 == dec_cnt[cs]) && (0 == inc_cnt[cs]) && (entry[cs].hi <= 0x7F))
							{
								cur[cs].lo = 0;
								cur[cs].hi = entry[cs].hi;
								ctrl_reg = cs;
								max_iters = (u32)entry[cs].hi + 1;
							}
							else if((mnem_bne == jcc->org_op->mnem) && (op_add == cond->operation)
							&& (il_oper_imm == cond->operand[1].type) && (0xFF == cond->operand[1].immidiate)
							&& (1 == dec_cnt[cs]) && (0 == inc_cnt[cs]) && (entry[cs].lo >= 1))
							{
								cur[cs].lo = 1;
								cur[cs].hi = entry[cs].hi;
								ctrl_reg = cs;
								max_iters = (u32)entry[cs].hi;
							}
							else if((mnem_bcc == jcc->org_op->mnem) && (op_cmp == cond->operation)
							&& (il_oper_imm == cond->operand[1].type)
							&& (1 == inc_cnt[cs]) && (0 == dec_cnt[cs]) && (entry[cs].hi < cond->operand[1].immidiate))
							{
								cur[cs].lo = entry[cs].lo;
								cur[cs].hi = (u8)(cond->operand[1].immidiate - 1);
								ctrl_reg = cs;
								max_iters = (u32)cond->operand[1].immidiate - (u32)entry[cs].lo;
							}
						}
					}

					// Bound auxiliary index registers stepped in lockstep when the loop has no internal branches.
					if((max_iters > 0) && !has_fwd_in_loop)
					{
						for(int r = 1; r <= 2; ++r)
						{
							if((r == ctrl_reg) || bad_mod[r])
							{
								continue;
							}
							if((1 == inc_cnt[r]) && (0 == dec_cnt[r]) && (((u32)entry[r].hi + (max_iters - 1)) <= 255))
							{
								cur[r].lo = entry[r].lo;
								cur[r].hi = (u8)(entry[r].hi + (max_iters - 1));
							}
							else if((1 == dec_cnt[r]) && (0 == inc_cnt[r]) && ((u32)entry[r].lo >= (max_iters - 1)))
							{
								cur[r].lo = (u8)(entry[r].lo - (max_iters - 1));
								cur[r].hi = entry[r].hi;
							}
						}

						// Record exact fallthrough ranges after the loop back-edge.
						has_exit_r[back] = 1;
						for(int r = 0; r < 3; ++r)
						{
							if(!bad_mod[r] && (0 == inc_cnt[r]) && (0 == dec_cnt[r]))
							{
								exit_r[back][r] = entry[r];
							}
							else
							{
								exit_r[back][r].lo = 0;
								exit_r[back][r].hi = 255;
							}
						}
						if(ctrl_reg >= 1)
						{
							u8 end_v = 0;
							if(mnem_bpl == jcc->org_op->mnem) end_v = 0xFF;
							else if(mnem_bne == jcc->org_op->mnem) end_v = 0x00;
							else if(mnem_bcc == jcc->org_op->mnem) end_v = cond->operand[1].immidiate;
							exit_r[back][ctrl_reg].lo = exit_r[back][ctrl_reg].hi = end_v;

							// If ctrl_reg entered as an exact constant, the iteration count is exact too.
							if(range_const(entry[ctrl_reg]))
							{
								for(int r = 1; r <= 2; ++r)
								{
									if((r == ctrl_reg) || bad_mod[r] || !range_const(entry[r]))
									{
										continue;
									}
									if((1 == inc_cnt[r]) && (0 == dec_cnt[r]))
									{
										u8 v = (u8)(entry[r].lo + max_iters);
										exit_r[back][r].lo = exit_r[back][r].hi = v;
									}
									else if((1 == dec_cnt[r]) && (0 == inc_cnt[r]))
									{
										u8 v = (u8)(entry[r].lo - max_iters);
										exit_r[back][r].lo = exit_r[back][r].hi = v;
									}
								}
							}
						}
					}

					// Mark small bounded loops eligible for interrupt-check hoisting (fast JIT only).
					if(!pnes->jit_exact_timing && (max_iters > 0) && (max_iters <= 256)
					&& (op_ccycles == it->operation))
					{
						bool hoist_ok = true;
						u32 iter_clocks = 0;
						for(u32 k = i; k <= (u32)back; ++k)
						{
							const instruction_t *q = b->instr + k;
							if((k > i) && (op_ccycles == q->operation)) { hoist_ok = false; break; }
							if((op_ccycles == q->operation) || (op_cycles == q->operation))
							{
								if((s32)q->operand[0].value > 0)
								{
									iter_clocks += PNES_CPU_TO_MASTER(q->operand[0].value);
								}
								continue;
							}
							if((op_jcc == q->operation) && (k < (u32)back))
							{
								// Forward branch inside loop must stay strictly inside [i..w] so ctrl step always runs.
								if((target[k] <= (s32)k) || (target[k] > w))
								{
									hoist_ok = false;
									break;
								}
							}
							if((op_ret == q->operation) || (op_jmpend == q->operation)
							|| (op_ccend == q->operation) || (op_inf == q->operation)
							|| ((op_push == q->operation) && (il_oper_a != q->operand[1].type))
							|| ((op_pop == q->operation) && (il_oper_a != q->operand[0].type)))
							{
								hoist_ok = false;
								break;
							}
							if((il_oper_mem == q->operand[0].type) || (il_oper_mem == q->operand[1].type))
							{
								const u16 addr = (il_oper_mem == q->operand[0].type) ? q->operand[0].addr : q->operand[1].addr;
								if(!q->org_op || (oper_ind_x == q->org_op->oper) || (oper_ind_y == q->org_op->oper))
								{
									hoist_ok = false;
									break;
								}
								const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
								if(pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_IO_WRITE))
								{
#ifndef PNES_STATS
									const bool pad_read = (il_oper_mem == q->operand[1].type) && io_is_standard_read(pg)
										&& (((oper_abs == q->org_op->oper) && ((0x4016 == addr) || (0x4017 == addr)))
										|| (((oper_abs_x == q->org_op->oper) || (oper_abs_y == q->org_op->oper)) && (0x4016 == addr)));
									if(!pad_read)
#endif
									{
										hoist_ok = false;
										break;
									}
								}
								else if((addr >= 0x2000) && (addr < 0x6000))
								{
									hoist_ok = false;
									break;
								}
							}
						}
						if(hoist_ok && (iter_clocks > 0) && ((u64)iter_clocks * max_iters < 0x100000ULL))
						{
							it->opt_flags |= JIT_OFLAG_HOIST_LOOP;
							it->loop_max_clocks = iter_clocks * max_iters;
							it->loop_back = (u16)back;
						}
					}
				}
			}
			else
			{
				for(int r = 0; r < 3; ++r)
				{
					cur[r] = entry[r];
				}
			}
		}

		// Annotate instruction from cur[] BEFORE applying its effect.
		if(it->org_op && !(it->flags & JIT_IFLAG_DONT_ASSEMBLE))
		{
			const oper_t oper = it->org_op->oper;
			if((oper_zpg_x == oper) || (oper_zpg_y == oper) || (oper_abs_x == oper) || (oper_abs_y == oper))
			{
				const int is = ((oper_zpg_x == oper) || (oper_abs_x == oper)) ? 1 : 2;
				const u16 addr = (il_oper_mem == it->operand[0].type) ? it->operand[0].addr : it->operand[1].addr;

				if(range_const(cur[is]))
				{
					it->opt_flags |= JIT_OFLAG_CONST_IDX;
					it->const_idx = cur[is].lo;
					if(((oper_abs_x == oper) || (oper_abs_y == oper)) && (addr < 0x2000)
					&& (((addr & 0x7FF) + cur[is].lo) <= 0x7FF))
					{
						it->opt_flags |= JIT_OFLAG_NO_RAM_WRAP;
					}
				}
				else if(((oper_abs_x == oper) || (oper_abs_y == oper)) && (addr < 0x2000)
				&& (((addr & 0x7FF) + cur[is].hi) <= 0x7FF))
				{
					it->opt_flags |= JIT_OFLAG_NO_RAM_WRAP;
				}
			}

			if(op_store == it->operation)
			{
				const int ss = gpr_slot(it->operand[1].type);
				if((ss >= 0) && range_const(cur[ss]))
				{
					it->opt_flags |= JIT_OFLAG_CONST_SRC;
					it->const_src = cur[ss].lo;
				}
			}

			if((op_add == it->operation) && (il_oper_imm == it->operand[1].type))
			{
				const int ds_add = gpr_slot(it->operand[0].type);
				if(ds_add >= 1)
				{
					const u8 imm = it->operand[1].immidiate;
					if((1 == imm) && (cur[ds_add].hi <= 0x7E))
					{
						it->opt_flags |= JIT_OFLAG_INCDEC32;
					}
					else if(0xFF == imm)
					{
						if((cur[ds_add].lo >= 1) && (cur[ds_add].hi <= 0x80))
						{
							it->opt_flags |= JIT_OFLAG_INCDEC32;
						}
						else if((cur[ds_add].hi <= 0x7F) && ((i + 1) < n)
						&& (op_jcc == b->instr[i + 1].operation) && b->instr[i + 1].org_op
						&& (mnem_bpl == b->instr[i + 1].org_op->mnem)
						&& !is_tgt[i + 1] && !is_loop[i + 1]
						&& !(b->instr[i + 1].flags & JIT_IFLAG_BRANCH_TARGET)
						&& (target[i + 1] <= (s32)(i + 1)))
						{
							it->opt_flags |= JIT_OFLAG_DEC32_BPL;
						}
					}
				}
			}
		}

		// Propagate forward branch ranges.
		if((op_jcc == it->operation) && (target[i] > (s32)i))
		{
			const u32 t = (u32)target[i];
			for(int r = 0; r < 3; ++r)
			{
				in_r[t][r] = range_join(in_r[t][r], cur[r]);
			}
		}
		if(has_exit_r[i])
		{
			for(int r = 0; r < 3; ++r)
			{
				cur[r] = exit_r[i][r];
			}
			continue;
		}

		// Update cur[] after instruction i.
		if(it->flags & JIT_IFLAG_DONT_ASSEMBLE)
		{
			continue;
		}
		const int ds = gpr_slot(it->operand[0].type);
		switch(it->operation)
		{
			case op_load:
				if(ds >= 0)
				{
					if(il_oper_imm == it->operand[1].type)
					{
						cur[ds].lo = cur[ds].hi = it->operand[1].immidiate;
					}
					else
					{
						cur[ds].lo = 0;
						cur[ds].hi = 255;
					}
				}
				break;
			case op_store:
				if(ds >= 0)
				{
					const int ss = gpr_slot(it->operand[1].type);
					if(ss >= 0)
					{
						cur[ds] = cur[ss];
					}
					else
					{
						cur[ds].lo = 0;
						cur[ds].hi = 255;
					}
				}
				break;
			case op_add:
				if((ds >= 0) && (il_oper_imm == it->operand[1].type))
				{
					const u8 imm = it->operand[1].immidiate;
					if(range_const(cur[ds]))
					{
						const u8 v = (u8)(cur[ds].lo + imm);
						cur[ds].lo = cur[ds].hi = v;
					}
					else if((imm < 0x80) && (((u32)cur[ds].hi + imm) <= 255))
					{
						cur[ds].lo = (u8)(cur[ds].lo + imm);
						cur[ds].hi = (u8)(cur[ds].hi + imm);
					}
					else if((imm >= 0x80) && (cur[ds].lo >= (u8)(0 - imm)))
					{
						const u8 sub = (u8)(0 - imm);
						cur[ds].lo = (u8)(cur[ds].lo - sub);
						cur[ds].hi = (u8)(cur[ds].hi - sub);
					}
					else
					{
						cur[ds].lo = 0;
						cur[ds].hi = 255;
					}
				}
				else if(ds >= 0)
				{
					cur[ds].lo = 0;
					cur[ds].hi = 255;
				}
				break;
			case op_and:
				if((ds >= 0) && (il_oper_imm == it->operand[1].type))
				{
					const u8 imm = it->operand[1].immidiate;
					if(range_const(cur[ds]))
					{
						cur[ds].lo = cur[ds].hi = (u8)(cur[ds].lo & imm);
					}
					else
					{
						cur[ds].lo = 0;
						if(imm < cur[ds].hi) cur[ds].hi = imm;
					}
				}
				else if(ds >= 0)
				{
					cur[ds].lo = 0;
					cur[ds].hi = 255;
				}
				break;
			case op_lsr:
				if((ds >= 0) && (il_oper_imm == it->operand[1].type))
				{
					const u8 sh = it->operand[1].immidiate;
					cur[ds].lo = (sh < 8) ? (u8)(cur[ds].lo >> sh) : 0;
					cur[ds].hi = (sh < 8) ? (u8)(cur[ds].hi >> sh) : 0;
				}
				else if(ds >= 0)
				{
					cur[ds].lo = 0;
					cur[ds].hi = 255;
				}
				break;
			case op_asl:
				if((ds >= 0) && (il_oper_imm == it->operand[1].type))
				{
					const u8 sh = it->operand[1].immidiate;
					if(range_const(cur[ds]))
					{
						const u8 v = (sh < 8) ? (u8)(cur[ds].lo << sh) : 0;
						cur[ds].lo = cur[ds].hi = v;
					}
					else if((sh < 8) && (((u32)cur[ds].hi << sh) <= 255))
					{
						cur[ds].lo = (u8)(cur[ds].lo << sh);
						cur[ds].hi = (u8)(cur[ds].hi << sh);
					}
					else
					{
						cur[ds].lo = 0;
						cur[ds].hi = 255;
					}
				}
				else if(ds >= 0)
				{
					cur[ds].lo = 0;
					cur[ds].hi = 255;
				}
				break;
			case op_adc:
			case op_sbc:
			case op_or:
			case op_xor:
			case op_rol:
			case op_ror:
			case op_pop:
				if(ds >= 0)
				{
					cur[ds].lo = 0;
					cur[ds].hi = 255;
				}
				break;
			default:
				break;
		}
	}

	free(in_r);
	free(exit_r);
	free(has_exit_r);
}

#define JIT_NO_GRAPH_CTX 0xFFFF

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
				return FLAGS_NVZC;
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
			return FLAGS_NVZC;
	}
}

static void optimize_block(block_t *b, const graph_t *g, u16 gctx)
{
	instruction_t *it;
	instruction_t * const last_inst = b->instr + (b->num_instr - 1);
	const u32 n = b->num_instr;

	pnes_trap_assert(0 != b->num_instr, "Empty block...?");

	{
		// The tracked state holds up to the first branch target; a clc / sec in the same run of instructions always does.
		bool seen_target = false;
		s32 set_c = -1;
		for(u32 i = 0; i < n; ++i)
		{
			it = b->instr + i;
			if(it->flags & JIT_IFLAG_BRANCH_TARGET)
			{
				seen_target = true;
				set_c = -1;
			}

			s32 c = set_c;
			if(!seen_target && (i > 0) && (il_regstate_const == b->instr[i - 1].state.reg[il_oper_flag_c].state))
			{
				c = b->instr[i - 1].state.reg[il_oper_flag_c].value;
			}

			if((op_adc == it->operation) && (0 == c))
			{
				it->flags |= JIT_IFLAG_KNOWN_C0;
			}
			else if((op_sbc == it->operation) && (1 == c))
			{
				it->flags |= JIT_IFLAG_KNOWN_C1;
			}

			if(((op_cflag == it->operation) || (op_sflag == it->operation)) && (il_oper_flag_c == it->operand[0].type))
			{
				set_c = (op_sflag == it->operation) ? 1 : 0;
			}
			else if(it->org_op && (it->org_op->wflags & PNES_FLAG_C))
			{
				set_c = -1;
			}
		}
	}

	// live: read later. need: must be in memory (loop head, block exit, read from memory).
	u8 *live_in = calloc(n, 1);
	u8 *need_in = calloc(n, 1);
	s32 *target = malloc(n * sizeof(*target));
	u8 *host_read = calloc(n, 1);
	u8 *is_tgt = calloc(n, 1);
	u8 *is_loop = calloc(n, 1);

	if(!live_in || !need_in || !target || !host_read || !is_tgt || !is_loop)
	{
		pnes_fatal("Out of mem (flag liveness)\n");
	}

	for(u32 i = 0; i < n; ++i)
	{
		it = b->instr + i;
		target[i] = -1;

		if((op_jcc != it->operation) && (op_ccend != it->operation))
		{
			continue;
		}

		for(u32 t = 0; (op_jcc == it->operation) && (t < n); ++t)
		{
			if((b->instr[t].org_addr == it->operand[0].addr) && (b->instr[t].ctx == it->ctx))
			{
				target[i] = (s32)t;
				if(t <= i)
				{
					is_loop[t] = 1;
				}
				else
				{
					is_tgt[t] = 1;
				}
				break;
			}
		}
		pnes_trap_assert((target[i] >= 0) || (op_ccend == it->operation), "In-block branch without target?\n");

		// A collapsed RTS only moves the stack pointer, which keeps the host flags.
		instruction_t *w = it - ((i > 0) ? 1 : 0);
		while((w > b->instr) && (op_drop == w->operation))
		{
			--w;
		}

		u8 r = it->org_op->rflags & FLAGS_NVZC;
		if((i > 0) && can_feed_branch_in_host(w, r))
		{
			pnes_logf("Host fed branch at $%04X\n", it->org_addr);
			host_read[i] = 1;
			for(instruction_t *k = w; k < it; ++k)
			{
				k->host_flags |= r;
			}
		}
	}

	// Exact timing stores every flag: an NMI pushes them.
	const u8 live_out = pnes->jit_exact_timing ? FLAGS_NVZC : block_live_out(b, g, gctx);

	analyze_ranges(b, target, is_tgt, is_loop);

	run_flag_liveness(b, target, host_read, live_out, live_in, need_in);

	// Second pass: propagate host flags (N/Z/C) across flag-preserving instructions and into ADC/SBC/ROL/ROR.
	bool host_added = false;
	for(u32 i = 1; i < n; ++i)
	{
		it = b->instr + i;
		if(host_read[i] || !it->org_op || is_tgt[i] || is_loop[i] || (it->flags & JIT_IFLAG_BRANCH_TARGET))
		{
			continue;
		}

		u8 r = 0;
		if((op_jcc == it->operation) || (op_ccend == it->operation))
		{
			r = it->org_op->rflags & (PNES_FLAG_N | PNES_FLAG_Z | PNES_FLAG_C);
		}
		else if(((op_adc == it->operation) || (op_sbc == it->operation)
			|| (op_rol == it->operation) || (op_ror == it->operation))
			&& !(it->flags & (JIT_IFLAG_KNOWN_C0 | JIT_IFLAG_KNOWN_C1))
			&& consumer_preserves_c_before_load(it))
		{
			r = PNES_FLAG_C;
		}

		if(!r)
		{
			continue;
		}

		s32 w = (s32)i - 1;
		while((w > 0) && preserves_host_flag(b->instr + w, r, target[w], (u32)w, host_read[w], (u8)(is_tgt[w] | is_loop[w])))
		{
			--w;
		}

		if((w >= 0) && can_feed_in_host(b->instr + w, r))
		{
			host_read[i] = 1;
			host_added = true;
			for(s32 k = w; k < (s32)i; ++k)
			{
				b->instr[k].host_flags |= r;
			}
		}
	}

	if(host_added)
	{
		run_flag_liveness(b, target, host_read, live_out, live_in, need_in);
	}

	// Third pass: for hoisted loops with a single carry-transforming op (ADC/SBC/ROL/ROR)
	// and all other instructions preserving host CF, keep C in host CF across iterations.
	for(u32 h = 0; h < n; ++h)
	{
		if(!(b->instr[h].opt_flags & JIT_OFLAG_HOIST_LOOP))
		{
			continue;
		}
		const u32 back = b->instr[h].loop_back;
		s32 c_idx = -1;
		bool ok = true;
		for(u32 k = h + 1; k <= back; ++k)
		{
			const instruction_t *q = b->instr + k;
			if((op_jcc == q->operation) && (k < back))
			{
				ok = false;
				break;
			}
			if(k == back)
			{
				// Back-edge branch must be in-host and not clobber CF.
				if(!host_read[k])
				{
					ok = false;
				}
				break;
			}
			if((op_adc == q->operation) || (op_sbc == q->operation)
			|| (op_rol == q->operation) || (op_ror == q->operation))
			{
				if((c_idx >= 0) || !consumer_preserves_c_before_load(q) || !can_feed_in_host(q, PNES_FLAG_C))
				{
					ok = false;
					break;
				}
				c_idx = (s32)k;
				continue;
			}
			if(!preserves_host_flag(q, PNES_FLAG_C, target[k], k, host_read[k], (u8)(is_tgt[k] | is_loop[k])))
			{
				ok = false;
				break;
			}
		}
		if(ok && (c_idx >= 0))
		{
			instruction_t *cop = b->instr + c_idx;
			const bool live_after = ((back + 1) < n) ? (0 != (live_in[back + 1] & PNES_FLAG_C)) : (0 != (live_out & PNES_FLAG_C));
			b->instr[h].opt_flags |= JIT_OFLAG_LOOP_HOST_C;
			if(op_sbc == cop->operation)
			{
				b->instr[h].opt_flags |= JIT_OFLAG_LOOP_NOT_C;
			}
			if(live_after)
			{
				b->instr[h].opt_flags |= JIT_OFLAG_LOOP_COMMIT_C;
			}
			// Suppress per-iteration C commit inside the hot loop (committed once on exit if live_after).
			cop->commit_flags &= (u8)~PNES_FLAG_C;
			for(u32 k = h; k <= back; ++k)
			{
				b->instr[k].host_flags |= PNES_FLAG_C;
			}
		}
	}

	free(live_in);
	free(need_in);
	free(host_read);

	// A clc / sec that nothing reads (neither memory nor host carry): no code.
	for(u32 i = 0; i < n; ++i)
	{
		it = b->instr + i;
		if(((op_cflag == it->operation) || (op_sflag == it->operation)) && (il_oper_flag_c == it->operand[0].type)
		&& !(it->commit_flags & PNES_FLAG_C) && !(it->host_flags & PNES_FLAG_C))
		{
			it->flags |= JIT_IFLAG_DONT_ASSEMBLE;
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

		while((next <= last_inst) && try_trivial_merge(it, next))
		{
			next = next + 1;
		}

		it = next;
	}

	//
	// 6502 Superoptimization & Multi-Instruction Peephole Pass
	//

	// Pass A: Redundant shift-mask, adjacent bitwise immediate folding, and no-op ADC #0.
	for(u32 i = 0; i < n; ++i)
	{
		instruction_t *a = b->instr + i;
		if(a->flags & (JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_COMPOSITE | JIT_IFLAG_FOLDED))
		{
			continue;
		}
		if((op_adc == a->operation) && (a->flags & JIT_IFLAG_KNOWN_C0)
		&& (il_oper_a == a->operand[0].type) && (il_oper_imm == a->operand[1].type) && (0 == a->operand[1].immidiate)
		&& (0 == (a->commit_flags | a->host_flags)))
		{
			a->flags |= JIT_IFLAG_DONT_ASSEMBLE;
			continue;
		}

		if((i + 1) >= n)
		{
			continue;
		}
		instruction_t *c = b->instr + i + 1;
		if(is_tgt[i + 1] || is_loop[i + 1]
		|| (c->flags & (JIT_IFLAG_BRANCH_TARGET | JIT_IFLAG_LOOP_HEAD | JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_COMPOSITE | JIT_IFLAG_FOLDED)))
		{
			continue;
		}

		// LSR/ASL A #sh; AND #mask where mask preserves all non-zero bits of the shifted value.
		if(((op_lsr == a->operation) || (op_asl == a->operation))
		&& (il_oper_a == a->operand[0].type) && (il_oper_imm == a->operand[1].type)
		&& (op_and == c->operation) && (il_oper_a == c->operand[0].type) && (il_oper_imm == c->operand[1].type))
		{
			const u8 sh = a->operand[1].immidiate;
			const u8 mask = c->operand[1].immidiate;
			const u8 live_bits = (sh >= 8) ? 0 : (u8)((op_lsr == a->operation) ? (0xFFu >> sh) : ((0xFFu << sh) & 0xFFu));
			if((live_bits & mask) == live_bits)
			{
				a->commit_flags |= (u8)(c->commit_flags & (PNES_FLAG_N | PNES_FLAG_Z));
				a->host_flags |= (u8)(c->host_flags & (PNES_FLAG_N | PNES_FLAG_Z));
				c->flags |= JIT_IFLAG_DONT_ASSEMBLE;
				continue;
			}
		}

		// Adjacent AND/ORA/EOR #m1; AND/ORA/EOR #m2 on A.
		if((a->operation == c->operation)
		&& ((op_and == a->operation) || (op_or == a->operation) || (op_xor == a->operation))
		&& (il_oper_a == a->operand[0].type) && (il_oper_imm == a->operand[1].type)
		&& (il_oper_a == c->operand[0].type) && (il_oper_imm == c->operand[1].type)
		&& (0 == (a->commit_flags | a->host_flags)))
		{
			if(op_and == a->operation) a->operand[1].immidiate &= c->operand[1].immidiate;
			else if(op_or == a->operation) a->operand[1].immidiate |= c->operand[1].immidiate;
			else a->operand[1].immidiate ^= c->operand[1].immidiate;
			a->commit_flags |= c->commit_flags;
			a->host_flags |= c->host_flags;
			c->flags |= JIT_IFLAG_DONT_ASSEMBLE;
		}
	}

	// Pass B: Conservative backward register liveness for A (bit 0), X (bit 1), Y (bit 2).
	{
		u8 *reg_live_in = calloc(n, 1);
		u8 *reg_use = calloc(n, 1);
		u8 *reg_def = calloc(n, 1);
		if(!reg_live_in || !reg_use || !reg_def)
		{
			pnes_fatal("Out of mem (reg liveness)\n");
		}

		for(u32 i = 0; i < n; ++i)
		{
			const instruction_t *q = b->instr + i;
			if(q->flags & JIT_IFLAG_DONT_ASSEMBLE)
			{
				continue;
			}
			u8 u = 0;
			u8 d = 0;
			bool conservative = false;

			switch(q->operation)
			{
				case op_ccycles:
				case op_ret:
				case op_jmpend:
				case op_ccend:
				case op_inf:
					conservative = true;
					break;
				case op_cycles:
				case op_nop:
				case op_cflag:
				case op_sflag:
				case op_jcc:
				case op_drop:
					break;
				case op_push:
					if(il_oper_a == q->operand[1].type) u |= 1;
					break;
				case op_pop:
					if(il_oper_a == q->operand[0].type) d |= 1;
					break;
				default:
				{
					// Check for potential C-calling IO or indirect memory accesses.
					const bool has_mem = (il_oper_mem == q->operand[0].type) || (il_oper_mem == q->operand[1].type);
					if(has_mem)
					{
						const bool is_w = (il_oper_mem == q->operand[0].type);
						if(!is_direct_no_wrap_mem(q, is_w))
						{
							bool ok_inline = false;
#ifndef PNES_STATS
							if(!is_w && q->org_op)
							{
								const u16 addr = q->operand[1].addr;
								const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
								if(io_is_standard_read(pg)
								&& (((oper_abs == q->org_op->oper) && ((0x4016 == addr) || (0x4017 == addr)))
								|| (((oper_abs_x == q->org_op->oper) || (oper_abs_y == q->org_op->oper)) && (0x4016 == addr))))
								{
									ok_inline = true;
								}
							}
#endif
							if(!ok_inline)
							{
								conservative = true;
								break;
							}
						}
					}

					if(q->org_op)
					{
						const oper_t oper = q->org_op->oper;
						if((oper_zpg_x == oper) || (oper_abs_x == oper) || (oper_ind_x == oper))
						{
							if(!(q->opt_flags & JIT_OFLAG_CONST_IDX)) u |= 2;
						}
						else if((oper_zpg_y == oper) || (oper_abs_y == oper) || (oper_ind_y == oper))
						{
							if(!(q->opt_flags & JIT_OFLAG_CONST_IDX)) u |= 4;
						}
					}

					const int ds = gpr_slot(q->operand[0].type);
					const int ss = gpr_slot(q->operand[1].type);
					switch(q->operation)
					{
						case op_load:
							if(ds >= 0) d |= (u8)(1u << ds);
							break;
						case op_store:
							if(il_oper_mem == q->operand[0].type)
							{
								const bool uses_const = (0 != (q->opt_flags & JIT_OFLAG_CONST_SRC))
									&& q->org_op && (oper_ind_x != q->org_op->oper) && (oper_ind_y != q->org_op->oper)
									&& (q->operand[0].addr < 0x2000);
								if(!uses_const && (ss >= 0)) u |= (u8)(1u << ss);
							}
							else
							{
								if(!(q->opt_flags & JIT_OFLAG_CONST_SRC) && (ss >= 0)) u |= (u8)(1u << ss);
								if(ds >= 0) d |= (u8)(1u << ds);
							}
							break;
						case op_cmp:
							if(ds >= 0) u |= (u8)(1u << ds);
							break;
						case op_add:
							if(ds >= 0) { u |= (u8)(1u << ds); d |= (u8)(1u << ds); }
							break;
						case op_adc:
						case op_sbc:
						case op_and:
						case op_xor:
						case op_or:
							u |= 1;
							d |= 1;
							break;
						case op_asl:
						case op_lsr:
						case op_rol:
						case op_ror:
							if(il_oper_a == q->operand[0].type) { u |= 1; d |= 1; }
							break;
						case op_bit:
							u |= 1;
							break;
						default:
							conservative = true;
							break;
					}
					break;
				}
			}

			if(conservative)
			{
				reg_use[i] = 7;
				reg_def[i] = 0;
			}
			else
			{
				reg_use[i] = u;
				reg_def[i] = d;
			}
		}

		bool changed = true;
		while(changed)
		{
			changed = false;
			for(s32 i = (s32)n - 1; i >= 0; --i)
			{
				const instruction_t *q = b->instr + i;
				u8 out = 0;
				if((op_ret == q->operation) || (op_jmpend == q->operation)
				|| (op_ccend == q->operation) || (op_inf == q->operation))
				{
					out = 7;
				}
				else
				{
					out = ((u32)(i + 1) < n) ? reg_live_in[i + 1] : 7;
					if((op_jcc == q->operation) && (target[i] >= 0))
					{
						out |= reg_live_in[target[i]];
					}
				}
				const u8 in = (u8)(reg_use[i] | (out & ~reg_def[i]));
				if(in != reg_live_in[i])
				{
					reg_live_in[i] = in;
					changed = true;
				}
			}
		}

		for(u32 i = 0; i < n; ++i)
		{
			const instruction_t *q = b->instr + i;
			u8 out = 0;
			if((op_ret == q->operation) || (op_jmpend == q->operation)
			|| (op_ccend == q->operation) || (op_inf == q->operation))
			{
				out = 7;
			}
			else
			{
				out = ((i + 1) < n) ? reg_live_in[i + 1] : 7;
				if((op_jcc == q->operation) && (target[i] >= 0))
				{
					out |= reg_live_in[target[i]];
				}
			}
			b->instr[i].dead_regs = (u8)(7 & ~out);
		}

		free(reg_live_in);
		free(reg_use);
		free(reg_def);
	}

	// Pass C: Dead-register fusions (RMW, memory bit-test/cmp, flags-only load, load+transfer, dead loads).
	for(u32 i = 0; i < n; ++i)
	{
		instruction_t *a = b->instr + i;
		if(a->flags & (JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_COMPOSITE | JIT_IFLAG_FOLDED))
		{
			continue;
		}
		if((op_load == a->operation) && (il_oper_mem == a->operand[1].type)
		&& is_direct_no_wrap_mem(a, false) && !jit_page_cross_site(a))
		{
			const int ds = gpr_slot(a->operand[0].type);
			const u8 reg_bit = (ds >= 0) ? (u8)(1u << ds) : 0;

			// Find next active instruction (skipping dead DONT_ASSEMBLE like eliminated CLC/SEC).
			u32 j = i + 1;
			bool clean_gap = true;
			while((j < n) && (b->instr[j].flags & JIT_IFLAG_DONT_ASSEMBLE))
			{
				if(is_tgt[j] || is_loop[j] || (b->instr[j].flags & JIT_IFLAG_BRANCH_TARGET))
				{
					clean_gap = false;
					break;
				}
				++j;
			}

			if(clean_gap && (j < n) && (0 == (a->commit_flags | a->host_flags))
			&& !is_tgt[j] && !is_loop[j]
			&& !(b->instr[j].flags & (JIT_IFLAG_BRANCH_TARGET | JIT_IFLAG_LOOP_HEAD | JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_COMPOSITE | JIT_IFLAG_FOLDED)))
			{
				instruction_t *op = b->instr + j;

				// Rule 3: LDA mem; [CLC/SEC]; (ORA/AND/EOR/ADC/SBC) #imm; STA mem (A dead after STA).
				if((0 == ds) && (a->operand[1].addr < 0x2000) && ((j + 1) < n)
				&& (il_oper_a == op->operand[0].type) && (il_oper_imm == op->operand[1].type)
				&& ((op_or == op->operation) || (op_and == op->operation) || (op_xor == op->operation)
				|| ((op_adc == op->operation) && (op->flags & JIT_IFLAG_KNOWN_C0))
				|| ((op_sbc == op->operation) && (op->flags & JIT_IFLAG_KNOWN_C1))))
				{
					instruction_t *st = b->instr + j + 1;
					if((op_store == st->operation) && (il_oper_mem == st->operand[0].type) && (il_oper_a == st->operand[1].type)
					&& !is_tgt[j + 1] && !is_loop[j + 1]
					&& !(st->flags & (JIT_IFLAG_BRANCH_TARGET | JIT_IFLAG_LOOP_HEAD | JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_COMPOSITE | JIT_IFLAG_FOLDED))
					&& !(st->opt_flags & JIT_OFLAG_CONST_SRC)
					&& (st->dead_regs & 1)
					&& a->org_op && st->org_op && (a->org_op->oper == st->org_op->oper)
					&& (a->operand[1].addr == st->operand[0].addr)
					&& ((a->opt_flags & (JIT_OFLAG_CONST_IDX | JIT_OFLAG_NO_RAM_WRAP)) == (st->opt_flags & (JIT_OFLAG_CONST_IDX | JIT_OFLAG_NO_RAM_WRAP)))
					&& (a->const_idx == st->const_idx))
					{
						op->operand[0] = st->operand[0];
						op->org_op = st->org_op;
						op->opt_flags = (u16)((op->opt_flags & ~(JIT_OFLAG_NO_RAM_WRAP | JIT_OFLAG_CONST_IDX))
							| (st->opt_flags & (JIT_OFLAG_NO_RAM_WRAP | JIT_OFLAG_CONST_IDX)));
						op->const_idx = st->const_idx;
						a->flags |= JIT_IFLAG_DONT_ASSEMBLE;
						st->flags |= JIT_IFLAG_DONT_ASSEMBLE;
						i = j + 1;
						continue;
					}
				}

				// Rule 4a: LDA mem; AND #imm (A dead) -> test byte [mem], imm.
				if((0 == ds) && (j == (i + 1)) && (op_and == op->operation)
				&& (il_oper_a == op->operand[0].type) && (il_oper_imm == op->operand[1].type)
				&& (op->dead_regs & 1))
				{
					op->operand[0] = a->operand[1];
					op->org_op = a->org_op;
					op->opt_flags = (u16)((op->opt_flags & ~(JIT_OFLAG_NO_RAM_WRAP | JIT_OFLAG_CONST_IDX))
						| (a->opt_flags & (JIT_OFLAG_NO_RAM_WRAP | JIT_OFLAG_CONST_IDX)) | JIT_OFLAG_TEST_MEM);
					op->const_idx = a->const_idx;
					a->flags |= JIT_IFLAG_DONT_ASSEMBLE;
					i = j;
					continue;
				}

				// Rule 4b: LDA/LDX/LDY mem; CMP/CPX/CPY #imm (reg dead) -> cmp byte [mem], imm.
				if((ds >= 0) && (j == (i + 1)) && (op_cmp == op->operation)
				&& (op->operand[0].type == a->operand[0].type) && (il_oper_imm == op->operand[1].type)
				&& (op->dead_regs & reg_bit))
				{
					op->operand[0] = a->operand[1];
					op->org_op = a->org_op;
					op->opt_flags = (u16)((op->opt_flags & ~(JIT_OFLAG_NO_RAM_WRAP | JIT_OFLAG_CONST_IDX))
						| (a->opt_flags & (JIT_OFLAG_NO_RAM_WRAP | JIT_OFLAG_CONST_IDX)));
					op->const_idx = a->const_idx;
					a->flags |= JIT_IFLAG_DONT_ASSEMBLE;
					i = j;
					continue;
				}

				// Rule 2: LDA/LDX/LDY mem; TAX/TAY/TXA/TYA (src reg dead) -> direct load into dst reg.
				if((ds >= 0) && (j == (i + 1)) && (op_store == op->operation)
				&& (gpr_slot(op->operand[0].type) >= 0) && (op->operand[1].type == a->operand[0].type)
				&& !(op->opt_flags & JIT_OFLAG_CONST_SRC)
				&& (op->dead_regs & reg_bit))
				{
					a->operand[0] = op->operand[0];
					a->commit_flags = op->commit_flags;
					a->host_flags = op->host_flags;
					op->flags |= JIT_IFLAG_DONT_ASSEMBLE;
					i = j;
					continue;
				}
			}

			// Rule 4c: Flags-only memory load (reg dead, live N/Z, dead host C) -> cmp byte [mem], 0.
			if((ds >= 0) && (a->dead_regs & reg_bit) && (0 != (a->commit_flags | a->host_flags))
			&& (0 == (a->host_flags & PNES_FLAG_C)))
			{
				a->opt_flags |= JIT_OFLAG_CMP0_MEM;
				continue;
			}
		}

		// Rule 1: Dead pure load / register transfer (dst dead, flags dead, non-IO).
		if(((op_load == a->operation) && ((il_oper_imm == a->operand[1].type) || is_direct_no_wrap_mem(a, false)))
		|| ((op_store == a->operation) && (gpr_slot(a->operand[0].type) >= 0)))
		{
			const int ds = gpr_slot(a->operand[0].type);
			if((ds >= 0) && (a->dead_regs & (1u << ds))
			&& (0 == (a->commit_flags | a->host_flags)) && !jit_page_cross_site(a))
			{
				a->flags |= JIT_IFLAG_DONT_ASSEMBLE;
			}
		}
	}

	// Pass D1: Store-reload forwarding killer (STA $zp; <short ops>; <OP> $zp -> forward via r9).
	for(u32 i = 0; i < n; ++i)
	{
		instruction_t *st = b->instr + i;
		if((op_store != st->operation) || (st->flags & JIT_IFLAG_DONT_ASSEMBLE)
		|| !st->org_op || (oper_zpg != st->org_op->oper)
		|| (il_oper_mem != st->operand[0].type) || (st->operand[0].addr >= 0x100)
		|| (gpr_slot(st->operand[1].type) < 0))
		{
			continue;
		}
		const u16 zp = st->operand[0].addr;
		const u32 lim = ((i + 7) < n) ? (i + 7) : n;
		for(u32 k = i + 1; k < lim; ++k)
		{
			instruction_t *q = b->instr + k;
			if(is_tgt[k] || is_loop[k] || (q->flags & JIT_IFLAG_BRANCH_TARGET))
			{
				break;
			}
			if(q->flags & JIT_IFLAG_DONT_ASSEMBLE)
			{
				continue;
			}
			if(((op_or == q->operation) || (op_and == q->operation) || (op_xor == q->operation)
			|| (op_adc == q->operation) || (op_sbc == q->operation) || (op_cmp == q->operation)
			|| (op_load == q->operation))
			&& !(q->opt_flags & (JIT_OFLAG_TEST_MEM | JIT_OFLAG_CMP0_MEM))
			&& q->org_op && (oper_zpg == q->org_op->oper)
			&& (il_oper_mem == q->operand[1].type) && (q->operand[1].addr == zp))
			{
				st->opt_flags |= JIT_OFLAG_FWD_ZP_SAVE;
				q->opt_flags |= JIT_OFLAG_FWD_ZP_USE;
				i = k;
				break;
			}
			if((op_jcc == q->operation) || (op_ccend == q->operation) || (op_jmpend == q->operation)
			|| (op_ret == q->operation) || (op_inf == q->operation) || (op_ccycles == q->operation))
			{
				break;
			}
			// Stop on any potential C-call IO or write that could alias zp.
			const bool has_mem = (il_oper_mem == q->operand[0].type) || (il_oper_mem == q->operand[1].type);
			if(has_mem)
			{
				const bool is_w = (il_oper_mem == q->operand[0].type);
				if(!is_direct_no_wrap_mem(q, is_w))
				{
					break;
				}
				if(is_w && !(q->opt_flags & JIT_OFLAG_TEST_MEM) && (op_cmp != q->operation))
				{
					const bool diff_direct = q->org_op && ((oper_zpg == q->org_op->oper) || (oper_abs == q->org_op->oper))
						&& ((q->operand[0].addr & 0x7FF) != zp);
					if(!diff_direct)
					{
						break;
					}
				}
			}
		}
	}

	// Pass D2: PHA; <short non-stack, non-branch, non-C-call>; PLA -> forward A via r10, skip SP dec/inc.
	for(u32 i = 0; i < n; ++i)
	{
		instruction_t *ph = b->instr + i;
		if((op_push != ph->operation) || (ph->flags & JIT_IFLAG_DONT_ASSEMBLE)
		|| (il_oper_a != ph->operand[1].type))
		{
			continue;
		}
		const u32 lim = ((i + 18) < n) ? (i + 18) : n;
		for(u32 k = i + 1; k < lim; ++k)
		{
			instruction_t *q = b->instr + k;
			if(is_tgt[k] || is_loop[k] || (q->flags & JIT_IFLAG_BRANCH_TARGET))
			{
				break;
			}
			if(q->flags & JIT_IFLAG_DONT_ASSEMBLE)
			{
				continue;
			}
			if((op_pop == q->operation) && (il_oper_a == q->operand[0].type))
			{
				ph->opt_flags |= JIT_OFLAG_FWD_PHA;
				q->opt_flags |= JIT_OFLAG_FWD_PLA;
				i = k;
				break;
			}
			if((op_jcc == q->operation) || (op_ccend == q->operation) || (op_jmpend == q->operation)
			|| (op_ret == q->operation) || (op_inf == q->operation) || (op_ccycles == q->operation)
			|| (op_push == q->operation) || (op_pop == q->operation) || (op_drop == q->operation)
			|| (q->org_op && ((mnem_txs == q->org_op->mnem) || (mnem_tsx == q->org_op->mnem))))
			{
				break;
			}
			const bool has_mem = (il_oper_mem == q->operand[0].type) || (il_oper_mem == q->operand[1].type);
			if(has_mem)
			{
				const bool is_w = (il_oper_mem == q->operand[0].type);
				if(!is_direct_no_wrap_mem(q, is_w))
				{
					bool ok_pad = false;
#ifndef PNES_STATS
					if(!is_w && q->org_op)
					{
						const u16 addr = q->operand[1].addr;
						const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
						if(io_is_standard_read(pg)
						&& (((oper_abs == q->org_op->oper) && ((0x4016 == addr) || (0x4017 == addr)))
						|| (((oper_abs_x == q->org_op->oper) || (oper_abs_y == q->org_op->oper)) && (0x4016 == addr))))
						{
							ok_pad = true;
						}
					}
#endif
					if(!ok_pad)
					{
						break;
					}
				}
				// Ensure no write can touch the stack page $0100-$01FF.
				if(is_w && !(q->opt_flags & JIT_OFLAG_TEST_MEM) && (op_cmp != q->operation))
				{
					const u16 addr = q->operand[0].addr;
					const bool safe_non_stack = q->org_op
						&& ((oper_zpg == q->org_op->oper) || (oper_zpg_x == q->org_op->oper) || (oper_zpg_y == q->org_op->oper)
						|| ((oper_abs == q->org_op->oper) && (((addr & 0x7FF) < 0x100) || ((addr & 0x7FF) >= 0x200))));
					if(!safe_non_stack)
					{
						break;
					}
				}
			}
		}
	}

	free(target);
	free(is_tgt);
	free(is_loop);
}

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

// An IO handler may read or move the clock: the segment ends after it.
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
	u32 slack = jit_page_cross_site(org) ? 1 : 0;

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

	s32 rem = 0;
	for(u32 i = 0; i < (*block)->num_instr; ++i)
	{
		instruction_t *p = (*block)->instr + i;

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

typedef struct inline_call
{
	u16 ret;			// return site
	u16 ctx;
	u16 gctx;
	bool collapse;
}
inline_call_t;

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

	g = graph_build_ex(start, NULL, follow_banked);

	inline_call_t calls[JIT_MAX_INLINE_DEPTH];
	u32 num_calls = 0;
	u16 num_ctx = 0;
	u16 gctx = GRAPH_ROOT_CTX;

	// The graph context of each inlined call, for the context the block ends in once it is cut.
	u16 gctx_of[JIT_MAX_INLINE_INSTRS + 1];
	gctx_of[0] = GRAPH_ROOT_CTX;

	struct { u16 addr; u16 ctx; } fwd_pending[JIT_MAX_FWD_BRANCHES];
	u32 num_fwd = 0;

	for(;;)
	{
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
					if(jit_is_wait_loop(d.operand.as_u16, d.addr.addr))
					{
						add_instruction(&b, op_inf, il_oper_jmp, d.operand.as_u16, il_oper_none, 0, &d, &cs);
					}
					else if(get_instruction_from_addr(b, d.operand.as_u16, b->cur_ctx))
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
					gctx_of[num_ctx] = gctx;
					pnes_logf("Inlined JSR...\n");
					continue;
				}
				set_flags_on_last(b, JIT_IFLAG_COMPOSITE);
				goto end_of_block;

			case mnem_rts:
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
				if(jit_is_wait_loop(target, d.addr.addr))
				{
					add_instruction(&b, op_ccend, il_oper_jmp, target, il_oper_jmp, d.addr.addr + d.size, &d, &cs);
					goto end_of_block;
				}
				instruction_t *to = get_instruction_from_addr(b, target, b->cur_ctx);
				//
				// If this branches to an already seen instruction in this block, inline
				// the bcc and have the target check for interrupts.
				//
				if(to)
				{
					// No loops over a folded branch: the fold only holds for the first pass.
					if(!has_folded_from(b, to))
					{
						pnes_logf("BRANCHING IN BLOCK MAKE SURE THIS WORKS\n");
						to->flags |= JIT_IFLAG_BRANCH_TARGET | JIT_IFLAG_LOOP_HEAD;
						add_instruction(&b, op_jcc, il_oper_jmp, d.operand.as_u16,
							il_oper_none, 0, &d, &cs);
						break;
					}
				}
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
						add_instruction_with_flags(&b, op_nop, il_oper_jmp, target, il_oper_none, 0, &d, &cs, JIT_IFLAG_FOLDED);
						addr = target;
						continue;
					}
				}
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
				// Not an instruction: it jams the CPU if it is ever run (get_next_jit_page).
				goto cut_before;
		}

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

	if(!b->bank_dep && g->bank_dep && follow_banked)
	{
		pnes_logf("Retranslating $%04X with a bank agnostic graph\n", start);
		follow_banked = false;
		graph_free(g);
		free(b);
		goto restart;
	}
	b->bank_id = b->bank_dep ? jit_cur_bank() : JIT_FIXED_BANK;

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
		gctx = gctx_of[p->ctx];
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

// A bank's table starts as the fixed code's; the bank's own variants go on top.
static void **bank_entries(u8 bank)
{
	jit_bank_table_t *t = get_bank_table();
	if(pnes_unlikely(!t->entries[bank]))
	{
		if(NULL == (t->entries[bank] = malloc(sizeof(pnes->jit_entry))))
		{
			pnes_fatal("Out of mem (bank entries)\n");
		}
		memcpy(t->entries[bank], pnes->jit_entry, sizeof(pnes->jit_entry));
	}
	return t->entries[bank];
}

void jit_set_entry(u8 bank, u16 addr, void *ep)
{
	if(JIT_FIXED_BANK != bank)
	{
		bank_entries(bank)[addr] = ep;
		return;
	}

	pnes->jit_entry[addr] = ep;
	if(pnes->jit_bank_table)
	{
		jit_bank_table_t *t = pnes->jit_bank_table;
		for(u32 i = 0; i < pnes_countof(t->entries); ++i)
		{
			if(t->entries[i] && !jit_slot((u8)i, addr)->allocation)
			{
				t->entries[i][addr] = ep;
			}
		}
	}
}

extern void jit_not_translated(void);

void jit_sync_entries(void)
{
	const u8 cur = jit_cur_bank();

	if(cur == pnes->jit_entry_bank)
	{
		return;
	}
	pnes->jit_entry_cur = (JIT_FIXED_BANK == cur) ? (void *)pnes->jit_entry : (void *)bank_entries(cur);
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
		emu_sync_to_status();
		while((pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE)) && (pnes->intclk > 0))
		{
			emu_step();
			PNES_STAT(pnes_stats->interp_steps++);
			pg = pnes->page_table + pnes_page_idx(pnes->pc);
		}
		emu_sync_from_status();
		if(pg->flags & (PAGE_FLAG_IO_READ | PAGE_FLAG_VOLATILE))
		{
			return NULL;
		}
	}

	if((page = jit_find_block(pnes->pc)))
	{
		return page;
	}

	decode_t d;
	if(pnes->jammed || (decode_at(&d, pnes->pc) && (mnem_invalid == d.op->mnem)))
	{
		emu_sync_to_status();
		emu_step();
		emu_sync_from_status();
		return NULL;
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
	memset(&pnes->hot_code, 0, sizeof(pnes->hot_code));
	memset(&pnes->cold_code, 0, sizeof(pnes->cold_code));
}

void jit_clear_all(void)
{
	memset(pnes->jit_pages, 0, sizeof(pnes->jit_pages));

	for(u32 i = 0; i < pnes_countof(pnes->jit_entry); ++i)
	{
		pnes->jit_entry[i] = (void *)jit_not_translated;
	}
	pnes->jit_entry_cur = pnes->jit_entry;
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
		for(u32 i = 0; i < pnes_countof(t->entries); ++i)
		{
			free(t->entries[i]);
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

static u32 cpu_registers(void)
{
	return ((u32)pnes->a) | (((u32)pnes->x) << 8) | (((u32)pnes->y) << 16) | (((u32)pnes->status) << 24);
}

// The JIT took the jump back of a wait loop (jit_is_wait_loop) that ends at last. Turns on the interpreter
// until one leaves the registers as they were: from there every turn is the same, and only an interrupt ends it.
static bool wait_loop_is_idle(u16 last)
{
	const u16 head = pnes->pc;
	bool idle = false;

	emu_sync_to_status();
	for(u32 turn = 0; (turn < 3) && !idle && (pnes->intclk > 0); ++turn)
	{
		const u32 before = cpu_registers();
		do
		{
			emu_step();
			PNES_STAT(pnes_stats->interp_steps++);
		}
		while((pnes->pc > head) && (pnes->pc <= last) && (pnes->intclk > 0));

		if((pnes->pc != head) || (pnes->intclk <= 0))
		{
			break;
		}
		idle = (before == cpu_registers());
	}
	emu_sync_from_status();
	return idle;
}

u32 jit_exec(void)
{
	u32 reason;
	void *ep = ((void **)pnes->jit_entry_cur)[pnes->pc];

	if(pnes_unlikely(pnes->jammed || (ep == (void *)jit_not_translated)))
	{
		jit_page_t *jit_page;
		if(NULL == (jit_page = get_next_jit_page()))
		{
			if(pnes->jammed)
			{
				return JIT_EXIT_INFINITE_LOOP;
			}
			if(pnes->intclk <= 0)
			{
				return JIT_EXIT_INTERRUPT;
			}
			pnes_fatal("Unable to progress.");
		}
		ep = jit_page->entrypoint;
	}

	for(;;)
	{
		// pnes_logf("Entering: 0x%04X\n", pnes->pc);
		// JIT code only counts intclk; cpuclk and emuclk are derived from it.
		pnes->jit_base_cpuclk = pnes->cpuclk;
		pnes->jit_base_emuclk = pnes->emuclk;
		pnes->jit_base_intclk = pnes->intclk;
		pnes->jit_active = 1;
		reason = jit_enter(pnes, (jit_code_proto)ep);
		pnes->jit_active = 0;
		pnes_sync_clocks_from(pnes);
		if(pnes_unlikely(pnes->jit_pending_reset))
		{
			pnes->jit_pending_reset = 0;
			reset_exec_heap();
		}
		PNES_STAT(pnes_stats->exits[reason & 7]++);
		// pnes_logf("Exit reason: %d (0x%04X)\n", reason, pnes->pc);
		if(JIT_EXIT_WAIT_LOOP == (reason & 0xFF))
		{
			if(wait_loop_is_idle((u16)(reason >> 8)))
			{
				return JIT_EXIT_INFINITE_LOOP;
			}
			if(pnes->intclk <= 0)
			{
				return JIT_EXIT_INTERRUPT;
			}
			reason = JIT_EXIT_NOT_TRANSLATED; // on from where the interpreter stopped
		}
		if(JIT_EXIT_NOT_TRANSLATED == reason)
		{
			jit_page_t *jit_page;
			if(NULL == (jit_page = get_next_jit_page()))
			{
				if(pnes->jammed)
				{
					return JIT_EXIT_INFINITE_LOOP;
				}
				if(pnes->intclk <= 0)
				{
					return JIT_EXIT_INTERRUPT;
				}
				break;
			}
			ep = jit_page->entrypoint;
		}
		else
		{
			return reason;
		}
	}
	return JIT_EXIT_FATAL;
}

