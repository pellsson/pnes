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

typedef struct instruction
{
	il_op_t operation;
	il_operand_t operand[2];
	const opcode_t *org_op;
	il_cpustate_t state;
	u32 emit_offset;
	u16 org_addr;
	u8 flags;
	u8 commit_flags;
}
instruction_t;

typedef struct block
{
	u32 num_instr;
	u32 alloc_instr;
	u8 bank_id;
	u16 addr;
	instruction_t instr[0];
}
block_t;

jit_page_t *jit_assemble_block(block_t *b);

#define JIT_INDEX(addr) \
	((ROM_SIZE * (u64)pnes->addr_to_bank_id[(addr) >> PAGE_SHIFT]) + (addr - ROM_BASE))

#endif // __JIT_PRIVATE_H_DEF__

