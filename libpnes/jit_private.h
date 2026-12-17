#ifndef __JIT_PRIVATE_H_DEF__
#define __JIT_PRIVATE_H_DEF__

#include "types.h"
#include "decode.h"

typedef enum il_op
{
	op_cflag,
	op_sflag,
	op_load,
	op_store,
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
	op_pop,
	op_bit,
	op_ret,
	op_jcc,
	op_jmpend,
	op_ccend,
	op_inf,
	op_cycles,	// just add cycles.
	op_ccycles,	// add cycles, conditionally check for exit.
	op_drop,
}
il_op_t;

typedef enum il_oper_type
{
	il_oper_none,
	il_oper_a,
	il_oper_x,
	il_oper_y,
	il_oper_sp,
	il_oper_p,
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
	il_oper_jmp_ind,
	il_oper_jmp,
	il_oper_clocks
}
il_oper_type_t;

typedef enum il_regstate
{
	il_regstate_unchanged,
	il_regstate_dirty,
	il_regstate_const
}
il_regstate_t;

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

#define JIT_IFLAG_BRANCH_TARGET	0x01
#define JIT_IFLAG_COMPOSITE 0x02
#define JIT_IFLAG_DONT_ASSEMBLE 0x04
#define JIT_IFLAG_FOLDED 0x08
#define JIT_IFLAG_KNOWN_C0 0x10
#define JIT_IFLAG_KNOWN_C1 0x20
#define JIT_IFLAG_LOOP_HEAD 0x40
#define JIT_IFLAG_NO_CHAIN 0x80

#define JIT_OFLAG_NO_RAM_WRAP 0x0001
#define JIT_OFLAG_CONST_IDX 0x0002
#define JIT_OFLAG_CONST_SRC 0x0004
#define JIT_OFLAG_HOIST_LOOP 0x0008
#define JIT_OFLAG_LOOP_HOST_C 0x0010
#define JIT_OFLAG_LOOP_NOT_C 0x0020
#define JIT_OFLAG_LOOP_COMMIT_C 0x0040
#define JIT_OFLAG_INCDEC32 0x0080
#define JIT_OFLAG_DEC32_BPL 0x0100
#define JIT_OFLAG_TEST_MEM 0x0200
#define JIT_OFLAG_CMP0_MEM 0x0400
#define JIT_OFLAG_FWD_ZP_SAVE 0x0800
#define JIT_OFLAG_FWD_ZP_USE 0x1000
#define JIT_OFLAG_FWD_PHA 0x2000
#define JIT_OFLAG_FWD_PLA 0x4000

#define JIT_MAX_FWD_BRANCHES 8

bool jit_is_wait_loop(u16 head, u16 last);

#define JIT_MAX_INLINE_DEPTH 8
#define JIT_MAX_INLINE_INSTRS 1024

typedef struct instruction
{
	il_op_t operation;
	il_operand_t operand[2];
	const opcode_t *org_op;
	il_cpustate_t state;
	u32 emit_offset;
	u32 loop_max_clocks;
	u16 org_addr;
	u16 ctx;
	u16 loop_back;
	u16 opt_flags;
	u8 flags;
	u8 commit_flags;	// flags that must be stored to memory
	u8 host_flags;		// flags the following in-block branch reads from host EFLAGS
	u8 const_idx;
	u8 const_src;
	u8 dead_regs;
	u16 pending;
}
instruction_t;

static pnes_inline u32 jit_branch_penalty(const instruction_t *p)
{
	if(!pnes->jit_exact_timing || (il_oper_jmp != p->operand[0].type)
		|| ((op_jcc != p->operation) && (op_ccend != p->operation) && !((op_nop == p->operation) && (p->flags & JIT_IFLAG_FOLDED))))
	{
		return 0;
	}
	return 1 + ((((u16)p->operand[0].value ^ (u16)(p->org_addr + 2)) & 0xFF00) ? 1 : 0);
}

static pnes_inline bool jit_page_cross_site(const instruction_t *p)
{
	if(!pnes->jit_exact_timing || !p->org_op || (p->flags & (JIT_IFLAG_COMPOSITE | JIT_IFLAG_FOLDED)))
	{
		return false;
	}
	switch(p->org_op->oper)
	{
		case oper_abs_x: case oper_abs_y: case oper_ind_y: break;
		default: return false;
	}
	switch(p->org_op->mnem)
	{
		case mnem_sta: case mnem_stx: case mnem_sty:
		case mnem_asl: case mnem_lsr: case mnem_rol: case mnem_ror:
		case mnem_inc: case mnem_dec:
			return false;
		default:
			return true;
	}
}

// Bank domain: JIT_FIXED_BANK (pure, valid under any mapping) or the 16K bank mapped when the block was made.
#define JIT_FIXED_BANK 0x7F

typedef struct block
{
	u32 num_instr;
	u32 alloc_instr;
	u8 bank_id;
	u8 bank_dep;
	u8 switched;
	u16 addr;
	u16 cur_ctx;
	instruction_t instr[0];
}
block_t;

jit_page_t *jit_assemble_block(block_t *b);

#define JIT_INDEX(bank, addr) \
	((ROM_SIZE * (u64)(bank)) + ((addr) - ROM_BASE))

typedef struct jit_bank_list
{
	u16 *addrs;
	u32 count;
	u32 capacity;
}
jit_bank_list_t;

typedef struct jit_bank_table
{
	jit_bank_list_t banks[MAX_BANKS];
}
jit_bank_table_t;

typedef struct jit_patch_site
{
	u8 *rel32;		// of a jump that goes through the dispatcher until its target is translated
	u16 addr;
	u8 domain;
	bool after_jcc;	// a jmp right behind a jcc: may trade places with it
}
jit_patch_site_t;

typedef struct jit_patch_list
{
	jit_patch_site_t *entries;
	u32 count;
	u32 capacity;
}
jit_patch_list_t;

u8 jit_cur_bank(void);
jit_page_t *jit_slot(u8 bank, u16 addr);	// may be empty (allocation NULL)
jit_page_t *jit_find_block(u16 addr);
void jit_note_bank_block(u8 bank, u16 addr);

#endif // __JIT_PRIVATE_H_DEF__

