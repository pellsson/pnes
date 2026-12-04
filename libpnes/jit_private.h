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
	op_drop,	// collapsed RTS: drop the return address (SP += 2), the block continues at the return site.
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
#define JIT_IFLAG_FOLDED 0x08 // Branch with a known outcome, emitted as a nop.
// ADC with C known 0 (emitted as add) / SBC #imm with C known 1 (emitted as sub): C is not read.
#define JIT_IFLAG_KNOWN_C0 0x10
#define JIT_IFLAG_KNOWN_C1 0x20
#define JIT_IFLAG_LOOP_HEAD 0x40 // Branch target reached by a backward branch: checks the cycle budget.
#define JIT_IFLAG_NO_CHAIN 0x80 // Exit after a mapper write / before banked code: always dispatches through jit_entry.

// Forward in-block branches whose target is not decoded / emitted yet, at most.
#define JIT_MAX_FWD_BRANCHES 8

// Inlined JSRs a block nests at most, and the IL size after which it stops inlining them.
#define JIT_MAX_INLINE_DEPTH 8
#define JIT_MAX_INLINE_INSTRS 1024

typedef struct instruction
{
	il_op_t operation;
	il_operand_t operand[2];
	const opcode_t *org_op;
	il_cpustate_t state;
	u32 emit_offset;
	u16 org_addr;
	u16 ctx;			// inlined copy the instruction belongs to (0: the block's own code)
	u8 flags;
	u8 commit_flags;	// flags that must be stored to memory
	u8 host_flags;		// flags the following in-block branch reads from host EFLAGS
	u16 pending;		// exact timing: cycles the segment was charged for this and later instructions
}
instruction_t;

//
// Exact timing (pnes_jit_set_exact_timing): the extra cycles of a taken branch, 0 when off.
// For op_jcc / op_ccend and for a folded always-taken branch (an op_nop that keeps its target
// in operand 0). The segment that holds the branch is charged these up front; the not-taken
// path gets them back (a negative op_cycles after an op_jcc, a cmov before an op_ccend exit).
//
static pnes_inline u32 jit_branch_penalty(const instruction_t *p)
{
	if(!pnes->jit_exact_timing || (il_oper_jmp != p->operand[0].type)
		|| ((op_jcc != p->operation) && (op_ccend != p->operation) && !((op_nop == p->operation) && (p->flags & JIT_IFLAG_FOLDED))))
	{
		return 0;
	}
	return 1 + ((((u16)p->operand[0].value ^ (u16)(p->org_addr + 2)) & 0xFF00) ? 1 : 0);
}

//
// Exact timing: an indexed read costs one more cycle when it crosses a page. Stores and
// read-modify-writes always take the long way and have it in their base cost.
//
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

//
// Bank domain of a translation. A block that touches no switchable PRG page at translation
// time (code bytes, baked read operands, inlined targets, vectors) is pure: JIT_FIXED_BANK,
// valid under any mapping. Otherwise it is a variant for the 16K bank mapped in the switchable
// slot when it was made (jit_cur_bank), and only runs while that bank is mapped. Variants are
// kept per bank; a switch re-points jit_entry (jit_sync_entries), nothing is retranslated.
//
#define JIT_FIXED_BANK 0x7F

typedef struct block
{
	u32 num_instr;
	u32 alloc_instr;
	u8 bank_id;			// domain: JIT_FIXED_BANK or the bank (set after decoding)
	u8 bank_dep;		// while decoding: touched a switchable page
	u8 switched;		// while decoding: wrote a mapper register (pure block: no banked touch after it)
	u16 addr;
	u16 cur_ctx;		// while decoding: copy new instructions go to
	instruction_t instr[0];
}
block_t;

jit_page_t *jit_assemble_block(block_t *b);

// Translation slot of (domain, address).
#define JIT_INDEX(bank, addr) \
	((ROM_SIZE * (u64)(bank)) + ((addr) - ROM_BASE))

// Addresses of the bank dependent blocks per domain (pnes->jit_bank_table), for jit_sync_entries.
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

//
// Backpatch registry (pnes->jit_patch_table): exits emitted before their target block existed.
// domain is the exiting block's: a target is only linked when the chaining rules allow it.
//
typedef struct jit_patch_site
{
	u8 *epilogue_addr;
	u16 taken_addr;
	u16 fallthrough_addr;
	u8 cc;
	u8 epilogue_size;
	u8 is_conditional;
	u8 domain;
}
jit_patch_site_t;

typedef struct jit_patch_list
{
	jit_patch_site_t *entries;
	u32 count;
	u32 capacity;
}
jit_patch_list_t;

u8 jit_cur_bank(void);						// domain a translation made now gets
jit_page_t *jit_slot(u8 bank, u16 addr);	// may be empty (allocation NULL)
jit_page_t *jit_find_block(u16 addr);		// current bank's variant, else the pure block, else NULL
void jit_note_bank_block(u8 bank, u16 addr);

#endif // __JIT_PRIVATE_H_DEF__

