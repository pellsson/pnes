#include "jit_private.h"
#include "pnes.h"
#include "ppu.h"
#include "io.h"
#include "mapper.h"
#include "gen_lookups.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "jit_emit.h"

//
// Block chaining: a jump that leaves the block goes straight to its target. Until the target is
// translated it goes to a stub in the cold code that asks the dispatcher, and is patched later.
//
typedef struct jit_chain_ctx
{
	// rel32 of the jumps that leave the block, linked when the block has its address
	struct { u32 site; u16 addr; u8 *target; } exits[2];
	u32 num_exits;
	bool cond;	// exits[0] is a jcc, exits[1] the jmp behind it
}
jit_chain_ctx_t;

static pnes_inline u8 cur_domain(void)
{
	return ((const block_t *)pnes->jit_block)->bank_id;
}

// Pure code chains only to pure code; a variant to its own bank or to fixed code.
static u8 *chain_target(u8 domain, u16 addr)
{
	if(addr < ROM_BASE)
	{
		return NULL;
	}
	if(JIT_FIXED_BANK != domain)
	{
		const jit_page_t *page = jit_slot(domain, addr);
		if(page->allocation)
		{
			return page->entrypoint;
		}
		if(pnes_addr_is_banked(addr))
		{
			return NULL;
		}
	}
	const jit_page_t *page = jit_slot(JIT_FIXED_BANK, addr);
	return page->allocation ? page->entrypoint : NULL;
}

static u8 *get_block_entrypoint(u16 addr)
{
	return chain_target(cur_domain(), addr);
}

//
// Backpatch registry — simple growable array. Scanned linearly when a new
// block is compiled. Only runs at translation time, never in the hot path.
//

static jit_patch_list_t *get_patch_list(void)
{
	if(pnes_unlikely(!pnes->jit_patch_table))
	{
		if(NULL == (pnes->jit_patch_table = calloc(1, sizeof(jit_patch_list_t))))
		{
			pnes_fatal("Out of mem (patch list)\n");
		}
	}

	return (jit_patch_list_t *)pnes->jit_patch_table;
}

static void add_pending_patch(jit_patch_site_t *site)
{
	jit_patch_list_t *l = get_patch_list();

	if(l->count == l->capacity)
	{
		l->capacity = l->capacity ? l->capacity * 2 : 64;
		if(NULL == (l->entries = realloc(l->entries, l->capacity * sizeof(jit_patch_site_t))))
		{
			pnes_fatal("Out of mem (patch list)\n");
		}
	}

	l->entries[l->count++] = *site;
}

static void patch_write_rel32(u8 *site, u8 *target)
{
	s64 rel64 = (s64)(target - (site + 4));
	pnes_trap_assert(rel64 >= INT32_MIN && rel64 <= INT32_MAX,
		"Block chain target out of rel32 range");
	s32 rel = (s32)rel64;
	memcpy(site, &rel, 4);
}

static u8 *read_rel32(const u8 *site)
{
	s32 rel;
	memcpy(&rel, site, sizeof(rel));
	return (u8 *)site + 4 + rel;
}

static void resolve_pending_patches(u16 nes_addr)
{
	jit_patch_list_t *l = get_patch_list();

	for(u32 i = 0; i < l->count; )
	{
		const jit_patch_site_t *p = &l->entries[i];
		u8 * const ep = (p->addr == nes_addr) ? chain_target(p->domain, p->addr) : NULL;

		if(!ep)
		{
			++i;
			continue;
		}

		//
		// jcc a / jmp b: the side that runs first is the one that gets here first. If that is
		// b, the two trade places, so the likely side takes one jump and not two.
		//
		jit_patch_site_t *jcc = NULL;
		for(u32 k = 0; p->after_jcc && (k < l->count); ++k)
		{
			if(l->entries[k].rel32 == (p->rel32 - 5))
			{
				jcc = &l->entries[k];
			}
		}

		pnes_logf("Backpatch: -> $%04X\n", p->addr);
		if(jcc)
		{
			u8 * const stub = read_rel32(jcc->rel32);
			jcc->rel32[-1] ^= 1;
			patch_write_rel32(jcc->rel32, ep);
			patch_write_rel32(p->rel32, stub);
			jcc->rel32 = p->rel32;
		}
		else
		{
			patch_write_rel32(p->rel32, ep);
		}
		l->entries[i] = l->entries[--l->count];
		i = jcc ? 0 : i;
	}
}

#define is_gpr(x) ((x) >= il_oper_a && (x) <= il_oper_y)
#define is_gpr_or_sp(x) ((x) >= il_oper_a && (x) <= il_oper_sp)

#define rax 0
#define rcx 1
#define rdx 2
#define rbx 3
#define rsp 4
#define rbp 5
#define rsi 6
#define rdi 7

#define r8 8
#define r9 9
#define r10 10
#define r11 11
#define r12 12
#define r13 13
#define r14 14
#define r15 15

#define clobber0_reg rax
#define clobber1_reg rdx
#define memory_reg rcx
#define transfer_reg rdx

#ifdef PNES_WIN
	//
	// These must ALL be in non-volatile registers and synced with jit_exec_x64.asm
	//
	#define a_reg rbx 
	#define x_reg r12
	#define y_reg r13
	#define sp_reg r14
	#define pnes_reg rdi
	#define intclk_reg rbp

	#define arg0_reg rcx
	#define arg1_reg rdx
	#define arg2_reg r8
#else
	#define a_reg rbx
	#define x_reg r12
	#define y_reg r13
	#define sp_reg r14
	#define pnes_reg rbp
	#define intclk_reg r15

	#define arg0_reg rdi
	#define arg1_reg rsi
	#define arg2_reg rdx
#endif

#define pnes_off(f) ((u32)(pnes_offsetof(pnes_state_t, f) - PNES_REG_BIAS))

static pnes_inline u32 pnes_ptr_off(const void *ptr)
{
	return (u32)((sptr)((const u8 *)ptr - ((const u8 *)pnes + PNES_REG_BIAS)));
}

static u8 to_x64reg(il_oper_type_t r)
{
	switch(r)
	{
		case il_oper_a:		return a_reg; // eax
		case il_oper_x:		return x_reg; // ecx
		case il_oper_y:		return y_reg; // edx
		case il_oper_sp:	return sp_reg; // esi
		default:			break;
	}

	pnes_fatal("Impossible register\n");
}

typedef struct rm_operand
{
	u8 base;
	u8 index;
	u8 scale;
	u32 disp;
}
rm_operand_t;

typedef enum emit_flags
{
	EMIT_MEM = 0x01,
	EMIT_USE_GROUP = 0x02,
	EMIT_OP_EXT = 0x04,
	EMIT_OPERAND_64 = 0x08,
	EMIT_IMM8 = (1 << 4),
	EMIT_IMM16 = (2 << 4),
	EMIT_IMM32 = (4 << 4),
	EMIT_IMM64 = (8 << 4),
	EMIT_NO_EMIT = 0x100,
}
emit_flags_t;

#define emit_no_reg 0xFF

// valid_flags: the host carry holds the inverse of C, as cmp and sbb leave it.
#define VALID_NOT_C PNES_FLAG_B
#define VALID_ANY_C (PNES_FLAG_C | VALID_NOT_C)

static void emit_failed(void)
{
	pnes->emitter.error = 1;
	pnes_errorf("Failed to emit...");
	pnes_trap();
}

#define emit_op_u8(n) \
	if(0 == (EMIT_NO_EMIT & flags)) \
	{ \
		emit_u8(n); \
	} \
	++size

#define emit_op_u16(n) \
	if(0 == (EMIT_NO_EMIT & flags)) \
	{ \
		emit_u16(n); \
	} \
	size += 2

#define emit_op_u32(n) \
	if(0 == (EMIT_NO_EMIT & flags)) \
	{ \
		emit_u32(n); \
	} \
	size += 4

#define emit_op_u64(n) \
	if(0 == (EMIT_NO_EMIT & flags)) \
	{ \
		emit_u64(n); \
	} \
	size += 8

static u32 emit_enc_op(u8 op, u8 reg_or_grp, const rm_operand_t *rm, u64 imm, emit_flags_t flags)
{
	u8 rex = 0;
	u8 modrm = 0;
	u8 sib = 0;
	u8 base = rm->base;

	u32 size = 0;

	bool use_sib = false;
	bool force_disp = false;

	pnes_trap_assert(emit_no_reg != reg_or_grp, "Nah cant do that.");

	pnes->emitted_instructions += 1;

	if(flags & EMIT_OPERAND_64)
	{
		rex |= 0x48;
	}

	if(EMIT_MEM & flags)
	{
		if(emit_no_reg == rm->index
		&& (4 != (rm->base & 0x07)))
		{
			if(0 != rm->scale)
			{
				emit_failed();
				return 0;
			}

			if(emit_no_reg == rm->base)
			{
				emit_failed();
				return 0;
			}

			modrm |= rm->base & 0x07;
			if(rm->base >= 8)
			{
				rex |= 0x41;
			}
		}
		else
		{
			u8 index = rm->index;
			u8 scale = rm->scale;

			modrm = 0x04; // rm == 4 == use SIB

			if(emit_no_reg == rm->base)
			{
				base = 5; // index*scale + 32-bit displacemnet
				force_disp = true;
			}

			sib = base & 0x07;
			if(base >= 8)
			{
				rex |= 0x41;
			}

			if(4 == index)
			{
				emit_failed();
				return 0;
			}
			else if(emit_no_reg == index)
			{
				index = 4;
				scale = 0;
			}

			sib |= ((index & 0x07) << 3);
			if(index >= 8)
			{
				rex |= 0x42;
			}

			switch(scale)
			{
				case 0:
				case 1:
					break;
				case 2: sib |= 0x40; break;
				case 4: sib |= 0x80; break;
				case 8: sib |= 0xC0; break;
				default:
					emit_failed();
					return 0;
			}

			use_sib = true;
		}

		if(!force_disp)
		{
			// mod=00 with rbp/r13 as base means rip/disp32
			if((0 == rm->disp) && (5 != (rm->base & 0x07)))
			{
				modrm |= 0x00; // no displacement
			}
			else if(rm->disp <= 0x7F || rm->disp >= 0xFFFFFF80)
			{
				modrm |= 0x40; // u8 displacement
			}
			else
			{
				modrm |= 0x80; // u32 displacement
			}
		}
	}
	else
	{
		if(base >= 8)
		{
			rex |= 0x41;
		}
		modrm |= 0xC0 | (base & 0x07);
	}
	
	modrm |= ((reg_or_grp & 0x07) << 3);

	if(0 == (EMIT_USE_GROUP & flags))
	{
		if(reg_or_grp >= 8)
		{
			rex |= 0x44;
		}
	}

	if(rex)
	{
		emit_op_u8(rex);
	}

	if(EMIT_OP_EXT & flags)
	{
		emit_op_u8(0x0F);
	}

	emit_op_u8(op);
	emit_op_u8(modrm);

	if(use_sib)
	{
		emit_op_u8(sib);
	}

	if(force_disp)
	{
		emit_op_u32(rm->disp);
	}
	else
	{
		if(0x40 == (modrm & 0xC0))
		{
			emit_op_u8((u8)rm->disp);
		}
		else if(0x80 == (modrm & 0xC0))
		{
			emit_op_u32(rm->disp);
		}
	}

	switch((flags >> 4) & 0x0F)
	{
		case 0: break;
		case 1: emit_op_u8((u8)imm);	break;
		case 2: emit_op_u16((u16)imm);	break;
		case 4: emit_op_u32((u32)imm);	break;
		case 8: emit_op_u64((u64)imm);	break;
		default: emit_failed(); break;
	}

	return size;
}

#define create_rm_r(name, r) \
	rm_operand_t name; \
	name.base = r;

#define set_rm_bd(name, b, d) \
	name.base = b; \
	name.index = emit_no_reg; \
	name.scale = 0; \
	name.disp = d	

#define set_rm_bid(name, b, idx, d) \
	name.base = b; \
	name.index = idx; \
	name.scale = 1; \
	name.disp = d	

#define set_rm_b(name, b) set_rm_bd(name, b, 0)

#define create_rm_bid(name, b, idx, d) \
	rm_operand_t name; \
	set_rm_bid(name, b, idx, d)

#define create_rm_bd(name, b, d) \
	rm_operand_t name; \
	set_rm_bd(name, b, d)

#define create_rm_b(name, b) \
	rm_operand_t name; \
	set_rm_bd(name, b, 0)

#include "gen_emit_x64.h"

static void emit_inc_r32(u8 dst)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xFF, 0, &rm, 0, EMIT_USE_GROUP);
}

static void emit_dec_r32(u8 dst)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xFF, 1, &rm, 0, EMIT_USE_GROUP);
}

static void emit_shl_r32_i8(u8 dst, u8 imm)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xC1, 4, &rm, imm, EMIT_USE_GROUP | EMIT_IMM8);
}

static void emit_shl_r64_i8(u8 dst, u8 imm)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xC1, 4, &rm, imm, EMIT_OPERAND_64 | EMIT_USE_GROUP | EMIT_IMM8);
}

static void emit_shr_r32_i8(u8 dst, u8 imm)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xC1, 5, &rm, imm, EMIT_USE_GROUP | EMIT_IMM8);
}

static void emit_shr_r64_i8(u8 dst, u8 imm)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xC1, 5, &rm, imm, EMIT_OPERAND_64 | EMIT_USE_GROUP | EMIT_IMM8);
}

static void emit_or_r32_r32(u8 dst, u8 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x09, src, &rm, 0, 0);
}

static void emit_movzx_r64_r8(u8 dst, u8 src)
{
	create_rm_b(rm, src);
	emit_enc_op(0xB6, dst, &rm, 0, EMIT_OPERAND_64 | EMIT_OP_EXT);
}

static void emit_movzx_r32_r8(u8 dst, u8 src)
{
	create_rm_b(rm, src);
	emit_enc_op(0xB6, dst, &rm, 0, EMIT_OP_EXT);
}

static void emit_movzx_r32_r16(u8 dst, u8 src)
{
	create_rm_b(rm, src);
	emit_enc_op(0xB7, dst, &rm, 0, EMIT_OP_EXT);
}

static void emit_movzx_r64_m8(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0xB6, dst, rm, 0, EMIT_OPERAND_64 | EMIT_OP_EXT | EMIT_MEM);
}

static void emit_movzx_r32_m8(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0xB6, dst, rm, 0, EMIT_OP_EXT | EMIT_MEM);
}

static void emit_movzx_r32_m16(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0xB7, dst, rm, 0, EMIT_OP_EXT | EMIT_MEM);
}

static void emit_movzx_r64_m16(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0xB7, dst, rm, 0, EMIT_OPERAND_64 | EMIT_OP_EXT | EMIT_MEM);
}

static void emit_cmov_r32_r32(u8 cc, u8 dst, u8 src)
{
	create_rm_r(rm, src);
	emit_enc_op((u8)(0x40 | cc), dst, &rm, 0, EMIT_OP_EXT);
}

static void emit_add_r64_r64(u8 dst, u8 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x01, src, &rm, 0, EMIT_OPERAND_64);
}

static void emit_and_r32_i32(u8 dst, u32 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x81, 0x04, &rm, src, EMIT_USE_GROUP | EMIT_IMM32);
}

static void emit_sub_r32_i32(u8 dst, u32 src)
{
	create_rm_b(rm, dst);
	if(src <= 0x7F || src >= 0xFFFFFF80)
	{
		emit_enc_op(0x83, 0x05, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
	}
	else
	{
		emit_enc_op(0x81, 0x05, &rm, src, EMIT_USE_GROUP | EMIT_IMM32);
	}
}

// always imm32: fixed length
static void emit_add_r32_i32(u8 dst, u32 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x81, 0x00, &rm, src, EMIT_USE_GROUP | EMIT_IMM32);
}

static void emit_mov_r64_i64(u8 dst, u64 imm)
{
	pnes->emitted_instructions += 1;

	emit_u8(dst >= 0x08 ? 0x49 : 0x48);
	emit_u8(0xB8 + (dst & 0x07));
	emit_u64(imm);
}

static void emit_mov_r32_i32(u8 dst, u32 imm)
{
	pnes->emitted_instructions += 1;

	if(dst >= 0x08)
	{
		emit_u8(0x41);
	}
	emit_u8(0xB8 + (dst & 0x07));
	emit_u32(imm);
}

static void emit_mov_m16_i16(const rm_operand_t *rm, u16 imm)
{
	emit_u8(0x66);
	emit_enc_op(0xC7, 0, rm, imm, EMIT_IMM16 | EMIT_MEM);
}

static void emit_mov_m16_r16(const rm_operand_t *rm, u8 src)
{
	emit_u8(0x66);
	emit_enc_op(0x89, src, rm, 0, EMIT_MEM);
}

static void emit_xor_r32_r32(u8 dst, u8 src)
{
	create_rm_r(rm, dst);
	emit_enc_op(0x31, src, &rm, 0, 0);
}

static void emit_mov_r32_r32(u8 dst, u8 src)
{
	create_rm_r(rm, src);
	emit_enc_op(0x8B, dst, &rm, 0, 0);
}

static void emit_mov_r64_r64(u8 dst, u8 src)
{
	create_rm_r(rm, src);
	emit_enc_op(0x8B, dst, &rm, 0, EMIT_OPERAND_64);
}

static void emit_mov_r32_m32(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0x8B, dst, rm, 0, EMIT_MEM);
}

static void emit_mov_m64_r64(const rm_operand_t *rm, u8 dst)
{
	emit_enc_op(0x89, dst, rm, 0, EMIT_OPERAND_64 | EMIT_MEM);
}

static void emit_mov_m32_r32(const rm_operand_t *rm, u8 src)
{
	emit_enc_op(0x89, src, rm, 0, EMIT_MEM);
}

static void emit_mov_r64_m64(u8 src, const rm_operand_t *rm)
{
	emit_enc_op(0x8B, src, rm, 0, EMIT_OPERAND_64 | EMIT_MEM);
}

static void emit_lea_r64_m64(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0x8D, dst, rm, 0, EMIT_MEM | EMIT_OPERAND_64);
}

static void emit_lea_r32_m32(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0x8D, dst, rm, 0, EMIT_MEM);
}

static void emit_setz_m8(const rm_operand_t *rm)
{
	emit_enc_op(0x94, 0, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_OP_EXT);
}

static void emit_setnz_m8(const rm_operand_t *rm)
{
	emit_enc_op(0x95, 0, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_OP_EXT);
}

static void emit_sets_m8(const rm_operand_t *rm)
{
	emit_enc_op(0x98, 0, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_OP_EXT);
}

static void emit_setc_m8(const rm_operand_t *rm)
{
	emit_enc_op(0x92, 0, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_OP_EXT);
}

static void emit_setc_r8(u8 dst)
{
	create_rm_r(rm, dst);
	emit_enc_op(0x92, 0, &rm, 0, EMIT_USE_GROUP | EMIT_OP_EXT);
}

static void emit_movsxd_r64_m32(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0x63, dst, rm, 0, EMIT_MEM | EMIT_OPERAND_64);
}

static void emit_movsxd_r64_r32(u8 dst, u8 src)
{
	create_rm_r(rm, src);
	emit_enc_op(0x63, dst, &rm, 0, EMIT_OPERAND_64);
}

static void emit_sub_r64_r64(u8 dst, u8 src)
{
	create_rm_r(rm, dst);
	emit_enc_op(0x29, src, &rm, 0, EMIT_OPERAND_64);
}

static void emit_add_r64_m64(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0x03, dst, rm, 0, EMIT_MEM | EMIT_OPERAND_64);
}

static void emit_sub_r64_m64(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0x2B, dst, rm, 0, EMIT_MEM | EMIT_OPERAND_64);
}

static void emit_cmp_r64_i32(u8 dst, u32 imm)
{
	create_rm_r(rm, dst);
	emit_enc_op(0x81, 7, &rm, imm, EMIT_OPERAND_64 | EMIT_USE_GROUP | EMIT_IMM32);
}

static void emit_add_r32_r32(u8 dst, u8 src)
{
	create_rm_r(rm, dst);
	emit_enc_op(0x01, src, &rm, 0, 0);
}

static void emit_setnc_m8(const rm_operand_t *rm)
{
	emit_enc_op(0x93, 0, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_OP_EXT);
}

static void emit_seto_m8(const rm_operand_t *rm)
{
	emit_enc_op(0x90, 0, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_OP_EXT);
}


static void emit_stc(void)
{
	pnes->emitted_instructions += 1;
	emit_u8(0xF9);
}

static void emit_clc(void)
{
	pnes->emitted_instructions += 1;
	emit_u8(0xF8);
}

static void emit_cmc(void)
{
	pnes->emitted_instructions += 1;
	emit_u8(0xF5);
}

static void emit_jmp_m64(const rm_operand_t *rm)
{
	emit_enc_op(0xFF, 4, rm, 0, EMIT_MEM | EMIT_USE_GROUP);
}

static u32 len_jmp_m64(const rm_operand_t *rm)
{
	return emit_enc_op(0xFF, 4, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_NO_EMIT);
}

static void emit_cmp_r32_i32(u8 dst, u32 imm)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x81, 7, &rm, imm, EMIT_USE_GROUP | EMIT_IMM32);
}

// Through the entry table of the bank that is mapped. Without a bank to switch there is only the one in the console.
static void emit_dispatch_jmp(void)
{
	rm_operand_t rm;
	rm.base = pnes_reg;
	rm.index = transfer_reg;
	rm.scale = 8;
	rm.disp = pnes_off(jit_entry);

	if(pnes->prg_switch_page)
	{
		create_rm_bd(rm_table, pnes_reg, pnes_off(jit_entry_cur));
		emit_mov_r64_m64(clobber0_reg, &rm_table);
		rm.base = clobber0_reg;
		rm.disp = 0;
	}
	emit_jmp_m64(&rm);
}

static void emit_call_m64(const rm_operand_t *rm)
{
	emit_enc_op(0xFF, 2, rm, 0, EMIT_MEM | EMIT_USE_GROUP);
}

static void emit_call_r64(u8 reg)
{
	create_rm_b(rm, reg);
	emit_enc_op(0xFF, 2, &rm, 0, EMIT_USE_GROUP);
}

static void emit_short_jo(u8 dist)
{
	emit_u8(0x70); emit_u8(dist);
}

static void emit_short_jno(u8 dist)
{
	emit_u8(0x71); emit_u8(dist);
}

static void emit_short_jc(u8 dist)
{
	emit_u8(0x72); emit_u8(dist);
}

static void emit_short_jnc(u8 dist)
{
	emit_u8(0x73); emit_u8(dist);
}

static void emit_short_jz(u8 dist)
{
	emit_u8(0x74); emit_u8(dist);
}

static void emit_short_jnz(u8 dist)
{
	emit_u8(0x75); emit_u8(dist);
}

static void emit_short_js(u8 dist)
{
	emit_u8(0x78); emit_u8(dist);
}

static void emit_short_jns(u8 dist)
{
	emit_u8(0x79); emit_u8(dist);
}

static void emit_short_jle(u8 dist)
{
	emit_u8(0x7E); emit_u8(dist);
}

static void emit_long_jo(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x80); emit_u32(dist);
}

static void emit_long_jno(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x81); emit_u32(dist);
}

static void emit_long_jc(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x82); emit_u32(dist);
}

static void emit_long_jnc(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x83); emit_u32(dist);
}

static void emit_long_jz(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x84); emit_u32(dist);
}

static void emit_long_jnz(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x85); emit_u32(dist);
}

static void emit_long_js(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x88); emit_u32(dist);
}

static void emit_long_jns(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x89); emit_u32(dist);
}

static void emit_long_jle(u32 dist)
{
	emit_u8(0x0F); emit_u8(0x8E); emit_u32(dist);
}

#define make_emit_rel_jcc(cond) \
static pnes_inline void emit_rel_##cond(u64 from, u64 to) \
{ \
	u64 dist = (to - from) - 2; \
	if(dist <= 0x7F || dist >= 0xFFFFFFFFFFFFFF80) \
	{ \
		emit_short_##cond((u8)dist); \
		return; \
	} \
	dist = (to - from) - 6; \
	if(dist <= 0x7FFFFFFF || dist >= 0xFFFFFFFF80000000) \
	{ \
		emit_long_##cond((u32)dist); \
	} \
	else \
	{ \
		pnes_fatal("Branching too far for relative Jcc.\n"); \
	} \
}

make_emit_rel_jcc(jo);
make_emit_rel_jcc(jno);
make_emit_rel_jcc(jnc);
make_emit_rel_jcc(jc);
make_emit_rel_jcc(jz);
make_emit_rel_jcc(jnz);
make_emit_rel_jcc(js);
make_emit_rel_jcc(jns);
make_emit_rel_jcc(jle);

static void commit_nz(u8 flags)
{
	if(flags & PNES_FLAG_N)
	{
		pnes_trap_assert(0 != (PNES_FLAG_N & pnes->valid_flags), "N not defined???\n");
		create_rm_bd(rm, pnes_reg, pnes_off(N));
		emit_sets_m8(&rm);
	}

	if(flags & PNES_FLAG_Z)
	{
		pnes_trap_assert(0 != (PNES_FLAG_Z & pnes->valid_flags), "Z not defined???\n");
		create_rm_bd(rm, pnes_reg, pnes_off(Z));
		emit_setz_m8(&rm);
	}
}

static void commit_vc(u8 flags)
{
	if(flags & PNES_FLAG_C)
	{
		pnes_trap_assert(0 != (VALID_ANY_C & pnes->valid_flags), "Instruction must set C!\n");
		create_rm_bd(rm, pnes_reg, pnes_off(C));
		if(pnes->valid_flags & VALID_NOT_C)
		{
			emit_setnc_m8(&rm);
		}
		else
		{
			emit_setc_m8(&rm);
		}
	}

	if(flags & PNES_FLAG_V)
	{
		pnes_trap_assert(0 != (PNES_FLAG_V & pnes->valid_flags), "Instruction must set V!\n");
		create_rm_bd(rm, pnes_reg, pnes_off(V));
		emit_seto_m8(&rm);
	}
}

static void reg_commit_flags(u8 reg, u8 flags)
{
	if(!flags && !(pnes->host_flags & (PNES_FLAG_N | PNES_FLAG_Z)))
	{
		return;
	}

	commit_vc(flags);

	if((flags | pnes->host_flags) & (PNES_FLAG_N | PNES_FLAG_Z))
	{
		if((PNES_FLAG_N | PNES_FLAG_Z) != (pnes->valid_flags & (PNES_FLAG_N | PNES_FLAG_Z)))
		{
			emit_test_r8_r8(reg, reg);
			pnes->valid_flags = PNES_FLAG_N | PNES_FLAG_Z;
		}

		commit_nz(flags);
	}
}

static void mem_commit_flags(const rm_operand_t *rm, u8 flags)
{
	if(!flags && !(pnes->host_flags & (PNES_FLAG_N | PNES_FLAG_Z)))
	{
		return;
	}

	commit_vc(flags);

	if((flags | pnes->host_flags) & (PNES_FLAG_N | PNES_FLAG_Z))
	{
		if((PNES_FLAG_N | PNES_FLAG_Z) != (pnes->valid_flags & (PNES_FLAG_N | PNES_FLAG_Z)))
		{
			emit_test_m8_i8(rm, 0xFF);
			pnes->valid_flags = PNES_FLAG_N | PNES_FLAG_Z;
		}

		commit_nz(flags);
	}
}

static void load_flags(const instruction_t *p)
{
	u8 rflags = p->org_op->rflags;

	// sbb borrows: it wants the inverse of C in the host carry. A known C is not read at all.
	if((rflags & PNES_FLAG_C) && (pnes->known_c < 0))
	{
		const u8 want = (op_sbc == p->operation) ? VALID_NOT_C : PNES_FLAG_C;

		if(0 == (pnes->valid_flags & VALID_ANY_C))
		{
			create_rm_bd(rm, pnes_reg, pnes_off(C));
			if(VALID_NOT_C == want)
			{
				emit_cmp_m8_i8(&rm, 1);
			}
			else
			{
				emit_mov_r8_m8(clobber1_reg, &rm);
				emit_shr_r8_i8(clobber1_reg, 1);
			}
			pnes->valid_flags = 0;
		}
		else if(0 == (pnes->valid_flags & want))
		{
			emit_cmc();
			pnes->valid_flags ^= VALID_ANY_C;
		}
	}
	if(rflags & (PNES_FLAG_V | PNES_FLAG_N | PNES_FLAG_Z))
	{
		pnes_fatal("solve");
	}
}

typedef void (*enc_nomem)(u8, u8);
typedef void (*enc_dstmem)(const rm_operand_t *rm, u8);
typedef void (*enc_srcmem)(u8, const rm_operand_t *rm);
typedef void (*enc_iomem)(const instruction_t *inst, u8);
typedef void (*enc_ba)(void);

static bool io_read_memory(const instruction_t *p)
{
	switch(p->org_op->mnem)
	{
		case mnem_sta:
		case mnem_stx:
		case mnem_sty:
			return false;
		default:
			break;
	}
	return true;
}

static bool io_write_memory(const instruction_t *p)
{
	switch(p->org_op->mnem)
	{
		case mnem_inc:
		case mnem_dec:
		case mnem_asl:
		case mnem_lsr:
		case mnem_rol:
		case mnem_ror:
		case mnem_sta:
		case mnem_stx:
		case mnem_sty:
			return true;
		default:
			break;
	}
	return false;
}

static pnes_inline bool is_io(const instruction_t *p, const page_info_t *pg)
{
	if(pg->flags & PAGE_FLAG_IO_READ)
	{
		if(io_read_memory(p))
		{
			return true;
		}
	}
	if(pg->flags & PAGE_FLAG_IO_WRITE)
	{
		if(io_write_memory(p))
		{
			return true;
		}
	}
	return false;
}

static pnes_inline bool is_fixed_and_direct(const page_info_t *pg, int read_access)
{
	u64 flags = PAGE_FLAG_FIXED;
	flags |= read_access ? PAGE_FLAG_IO_READ : PAGE_FLAG_IO_WRITE;
	return (PAGE_FLAG_FIXED == (pg->flags & flags));
}

static pnes_inline bool emit_memory_inst(const instruction_t *p, const rm_operand_t *rm, enc_srcmem read, enc_dstmem write, u8 arg, enc_ba after)
{
	load_flags(p);

	if(read)
	{
		read(arg, rm);
		after();
		reg_commit_flags(arg, p->commit_flags);
	}
	else
	{
		write(rm, arg);
		after();
		mem_commit_flags(rm, p->commit_flags);
	}

	return (0 == pnes->emitter.error);
}

static u32 emit_jcc_rel32_fwd(u8 cc);
static u32 emit_jmp_rel32_fwd(void);
static void patch_rel32_here(u32 site);
static u32 emit_jcc_rel8_fwd(u8 cc);
static u32 emit_jmp_rel8_fwd(void);
static void patch_rel8_here(u32 site);

//
// Code that rarely runs (interrupt exits, slow paths) is emitted on the spot into a second emitter,
// so the host flags it leaves are known where the two paths meet. Blocks are never freed one by
// one: when a block is done its code is packed into chunks, the cold code apart from the rest.
// The less the code that runs every frame is spread out, the more of it the instruction cache holds.
//
#define CODE_CHUNK_SIZE (64 * 1024)

typedef struct cold_fixup
{
	u32 site;		// rel32 to patch
	u32 target;
	bool in_cold;	// the rel32 is in the cold code, its target in the block
}
cold_fixup_t;

static pnes_tls code_emitter_t cold_emitter;
static pnes_tls cold_fixup_t *cold_fixups;
static pnes_tls u32 num_cold_fixups;
static pnes_tls u32 max_cold_fixups;
static pnes_tls u32 cold_back;

static void cold_add_fixup(u32 site, u32 target, bool in_cold)
{
	if(num_cold_fixups == max_cold_fixups)
	{
		max_cold_fixups = max_cold_fixups ? (max_cold_fixups * 2) : 64;
		if(NULL == (cold_fixups = realloc(cold_fixups, max_cold_fixups * sizeof(*cold_fixups))))
		{
			pnes_fatal("Out of mem (cold fixups)\n");
		}
	}
	cold_fixups[num_cold_fixups].site = site;
	cold_fixups[num_cold_fixups].target = target;
	cold_fixups[num_cold_fixups].in_cold = in_cold;
	++num_cold_fixups;
}

static void cold_swap(void)
{
	const code_emitter_t other = cold_emitter;
	cold_emitter = pnes->emitter;
	pnes->emitter = other;
}

// site: the jump into the cold code. It returns to where the block is now.
static void cold_begin(u32 site)
{
	cold_back = emit_current_offset();
	cold_swap();
	cold_add_fixup(site, emit_current_offset(), false);
}

static void cold_jmp_back(void)
{
	cold_add_fixup(emit_jmp_rel32_fwd(), cold_back, true);
}

static void cold_end(void)
{
	cold_jmp_back();
	cold_swap();
}

// site: the rel32 of a jump to the block at addr.
static void chain_exit(jit_chain_ctx_t *ctx, u32 site, u16 addr)
{
	pnes_trap_assert(ctx->num_exits < pnes_countof(ctx->exits), "Too many block exits");
	ctx->exits[ctx->num_exits].site = site;
	ctx->exits[ctx->num_exits].addr = addr;
	ctx->exits[ctx->num_exits].target = get_block_entrypoint(addr);

	if(!ctx->exits[ctx->num_exits].target)
	{
		// The stub does not come back.
		cold_begin(site);
		emit_mov_r32_i32(transfer_reg, addr);
		create_rm_bd(rm, pnes_reg, pnes_off(jit_find_branch));
		emit_jmp_m64(&rm);
		cold_swap();
	}
	++ctx->num_exits;
}

static u8 *code_place(code_emitter_t *chunk, const code_emitter_t *from)
{
	if((chunk->allocated - chunk->offset) < from->offset)
	{
		chunk->allocated = (from->offset > CODE_CHUNK_SIZE) ? from->offset : CODE_CHUNK_SIZE;
		chunk->offset = 0;
		if(NULL == (chunk->code = pheap_alloc(pnes->exec, chunk->allocated)))
		{
			pnes_fatal("Out of mem (code)\n");
		}
	}

	u8 * const at = chunk->code + chunk->offset;
	memcpy(at, from->code, from->offset);
	chunk->offset += from->offset;
	pheap_free(pnes->exec, from->code);
	return at;
}

static u8 *finish_block(u64 *size)
{
	pnes_trap_assert((0 == pnes->emitter.error) && (0 == cold_emitter.error) && (0 != pnes->emitter.code), "Bad state.");

	*size = pnes->emitter.offset;
	u8 * const hot = code_place(&pnes->hot_code, &pnes->emitter);
	u8 * const cold = cold_emitter.code ? code_place(&pnes->cold_code, &cold_emitter) : NULL;

	for(u32 i = 0; i < num_cold_fixups; ++i)
	{
		const cold_fixup_t *f = cold_fixups + i;
		if(f->in_cold)
		{
			patch_write_rel32(cold + f->site, hot + f->target);
		}
		else
		{
			patch_write_rel32(hot + f->site, cold + f->target);
		}
	}
	num_cold_fixups = 0;

	memset(&pnes->emitter, 0, sizeof(pnes->emitter));
	memset(&cold_emitter, 0, sizeof(cold_emitter));
	return hot;
}

static void emit_mapper_write_check(const instruction_t *p, u16 next_pc, bool check_bank)
{
	const block_t *b = pnes->jit_block;
	u32 remaining = 0;
	u32 to_exit[2];
	u32 num_exits = 0;
	rm_operand_t rm;

	for(const instruction_t *q = p + 1; q < (b->instr + b->num_instr); ++q)
	{
		if((op_cycles == q->operation) || (op_ccycles == q->operation))
		{
			break;
		}
		if(q->org_op && !(q->flags & JIT_IFLAG_COMPOSITE))
		{
			remaining += q->org_op->cycles;
		}
	}

	set_rm_bd(rm, pnes_reg, pnes_off(jit_pending_reset));
	emit_cmp_m8_i8(&rm, 0);
	to_exit[num_exits++] = emit_jcc_rel32_fwd(0x5); // jne
	if(check_bank)
	{
		set_rm_bd(rm, pnes_reg, pnes_off(addr_to_bank_id) + pnes->prg_switch_page);
		emit_cmp_m8_i8(&rm, cur_domain());
		to_exit[num_exits++] = emit_jcc_rel32_fwd(0x5); // jne
	}
	const u32 to_done = emit_jmp_rel32_fwd();

	for(u32 i = 0; i < num_exits; ++i)
	{
		patch_rel32_here(to_exit[i]);
	}
	if(remaining)
	{
		emit_add_r32_i32(intclk_reg, PNES_CPU_TO_MASTER(remaining));
	}
	emit_mov_r32_i32(transfer_reg, next_pc);
	set_rm_bd(rm, pnes_reg, pnes_off(jit_find_branch));
	emit_jmp_m64(&rm);

	patch_rel32_here(to_done);
	pnes->valid_flags = 0;
}

// intclk lives in intclk_reg; handlers may read and change it.
static pnes_tls u32 exact_pending;
static pnes_tls u32 exact_pc;
static pnes_tls bool in_cold_slow;

static pnes_inline void emit_load_pnes_arg0(void)
{
	create_rm_bd(rm, pnes_reg, (u32)(0 - PNES_REG_BIAS));
	emit_lea_r64_m64(arg0_reg, &rm);
}

static pnes_inline void begin_call_ex(bool sync_clocks)
{
	if(sync_clocks)
	{
		if(exact_pc)
		{
			create_rm_bd(rm_pc, pnes_reg, pnes_off(pc));
			emit_mov_m16_i16(&rm_pc, (u16)exact_pc);
		}
		if(exact_pending)
		{
			create_rm_bd(rm_p, intclk_reg, exact_pending);
			emit_lea_r32_m32(intclk_reg, &rm_p); // keeps the host flags
		}
		create_rm_bd(rm, pnes_reg, pnes_off(intclk));
		emit_mov_m32_r32(&rm, intclk_reg);
	}
#ifdef PNES_WIN
	{
		// lea rsp, [rsp-0x20] ; shadow space
		create_rm_bd(rm, rsp, (0x20 ^ 0xFFFFFFFF) + 1);
		emit_lea_r64_m64(rsp, &rm);
	}
#endif
}

static pnes_inline void end_call_ex(bool sync_clocks)
{
	rm_operand_t rm;
#ifdef PNES_WIN
	set_rm_bd(rm, rsp, 0x20);
	emit_lea_r64_m64(rsp, &rm);
#endif
	if(sync_clocks)
	{
		set_rm_bd(rm, pnes_reg, pnes_off(intclk));
		emit_mov_r32_m32(intclk_reg, &rm);
		if(exact_pending)
		{
			set_rm_bd(rm, intclk_reg, 0 - exact_pending);
			emit_lea_r32_m32(intclk_reg, &rm);
		}
	}
}

static pnes_inline void begin_call(void)
{
	begin_call_ex(true);
}

static u16 next_pc(const instruction_t *p)
{
	u32 size = 2;
	switch(p->org_op->oper)
	{
		case oper_none: case oper_acc: size = 1; break;
		case oper_abs: case oper_abs_x: case oper_abs_y: case oper_ind: case oper_jmp: size = 3; break;
		default: break;
	}
	return (u16)(p->org_addr + size);
}

// The PPU tells a poll loop by the address of the instruction that reads $2002.
static pnes_inline void begin_read_call(const instruction_t *p, bool sync_clocks)
{
	const u32 saved = exact_pc;
	if(p->org_op)
	{
		exact_pc = 0x10000 | next_pc(p);
	}
	begin_call_ex(sync_clocks);
	exact_pc = saved;
}

static pnes_inline void end_call(void)
{
	end_call_ex(true);
}

#ifndef PNES_STATS
static bool try_inline_io_abs(const instruction_t *p, u16 addr, u8 offset_reg, enc_iomem io, u8 arg)
{
	if(in_cold_slow)
	{
		return false;
	}
	const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
	const bool does_read = io_read_memory(p);
	const bool does_write = io_write_memory(p);
	rm_operand_t rm;

	// Standard controller / APU reads ($4000-$5FFF): $4016/$4017 shift registers, rest return 0.
	if(does_read && !does_write && io_is_standard_read(pg))
	{
		if((emit_no_reg == offset_reg) && (0x4016 != addr) && (0x4017 != addr))
		{
			emit_xor_r32_r32(rax, rax);
			pnes->valid_flags = 0;
			load_flags(p);
			io(p, arg);
			return true;
		}
		if(((emit_no_reg == offset_reg) && ((0x4016 == addr) || (0x4017 == addr)))
		|| ((emit_no_reg != offset_reg) && (0x4016 == addr)))
		{
			u32 to_zero = 0;
			if(emit_no_reg != offset_reg)
			{
				emit_cmp_r8_i8(offset_reg, 2);
				to_zero = emit_jcc_rel32_fwd(0x3); // jae
			}
			set_rm_bd(rm, pnes_reg, pnes_off(pad_polled));
			emit_mov_m8_i8(&rm, 1);
			set_rm_bd(rm, pnes_reg, pnes_off(pad_strobe));
			emit_cmp_m8_i8(&rm, 0);
			const u32 to_strobe = emit_jcc_rel32_fwd(0x5); // jne

			const u32 shift_off = (0x4017 == addr) ? pnes_off(pad_shift_1) : pnes_off(pad_shift_0);
			const u32 input_off = (0x4017 == addr) ? pnes_off(pad_input_1) : pnes_off(pad_input_0);
			if(emit_no_reg == offset_reg)
			{
				set_rm_bd(rm, pnes_reg, shift_off);
			}
			else
			{
				set_rm_bid(rm, pnes_reg, offset_reg, shift_off);
			}
			emit_xor_r32_r32(rax, rax);
			emit_shr_m8_i8(&rm, 1);
			emit_setc_r8(rax);
			emit_or_r8_i8(rax, PNES_PAD_OPEN_BUS);

			cold_begin(to_strobe);
			if(emit_no_reg == offset_reg)
			{
				set_rm_bd(rm, pnes_reg, input_off);
			}
			else
			{
				set_rm_bid(rm, pnes_reg, offset_reg, input_off);
			}
			emit_movzx_r32_m8(rax, &rm);
			emit_and_r8_i8(rax, 1);
			emit_or_r8_i8(rax, PNES_PAD_OPEN_BUS);
			cold_end();

			if(emit_no_reg != offset_reg)
			{
				cold_begin(to_zero);
				emit_xor_r32_r32(rax, rax);
				cold_end();
			}

			pnes->valid_flags = 0;
			load_flags(p);
			io(p, arg);
			return true;
		}
	}

	// Standard IO/APU writes ($4000-$5FFF): $4016 strobe latch, everything except $4014 is a no-op.
	if(!does_read && does_write && (emit_no_reg == offset_reg) && io_is_standard_write(pg))
	{
		if(0x4014 == addr)
		{
			return false;
		}
		if(0x4016 != addr)
		{
			return true;
		}
		load_flags(p);
		io(p, arg);
		emit_and_r8_i8(rax, 1);
		set_rm_bd(rm, pnes_reg, pnes_off(pad_strobe));
		emit_cmp_m8_i8(&rm, 0);
		const u32 skip1 = emit_jcc_rel8_fwd(0x4); // je
		emit_test_r8_r8(rax, rax);
		const u32 skip2 = emit_jcc_rel8_fwd(0x5); // jnz
		set_rm_bd(rm, pnes_reg, pnes_off(pad_input_0));
		emit_movzx_r32_m16(rcx, &rm);
		set_rm_bd(rm, pnes_reg, pnes_off(pad_shift_0));
		emit_mov_m16_r16(&rm, rcx);
		patch_rel8_here(skip1);
		patch_rel8_here(skip2);
		set_rm_bd(rm, pnes_reg, pnes_off(pad_strobe));
		emit_mov_m8_r8(&rm, rax);
		pnes->valid_flags = 0;
		return true;
	}

	// PPU writes ($2000-$2003, $2005, $2006, $2007 fast-path).
	if(!does_read && does_write && (emit_no_reg == offset_reg) && (ppu_write_u8 == pg->io_write))
	{
		const u8 reg = (u8)(addr & 7);
		if((0 == reg) || (1 == reg) || (2 == reg) || (3 == reg) || (6 == reg)
		|| ((5 == reg) && !pnes->jit_exact_timing) || (7 == reg))
		{
			const u32 ppu_base = pnes_off(ppu);
			load_flags(p);
			io(p, arg);

			if(7 == reg)
			{
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, v));
				emit_movzx_r32_m16(rdx, &rm);
				emit_mov_r32_r32(rcx, rdx);
				emit_and_r32_i32(rcx, 0x3FFF);
				emit_sub_r32_i32(rcx, 0x2000);
				emit_cmp_r32_i32(rcx, 0x1F00);
				const u32 to_cold1 = emit_jcc_rel32_fwd(0x3); // jae (CHR-RAM or palette)

				set_rm_bd(rm, pnes_reg, pnes_off(mirroring));
				emit_cmp_m8_i8(&rm, mirroring_vertical);
				const u32 to_vert = emit_jcc_rel8_fwd(0x4); // je
				emit_cmp_m8_i8(&rm, mirroring_horizontal);
				const u32 to_cold2 = emit_jcc_rel32_fwd(0x5); // jne (1-screen)

				// Horizontal mirroring: ((addr >> 1) & 0x400) | (addr & 0x3FF)
				emit_mov_r32_r32(r11, rcx);
				emit_shr_r32_i8(r11, 1);
				emit_and_r32_i32(r11, 0x400);
				emit_and_r32_i32(rcx, 0x3FF);
				emit_or_r32_r32(rcx, r11);
				const u32 to_store = emit_jmp_rel8_fwd();

				patch_rel8_here(to_vert);
				emit_and_r32_i32(rcx, 0x7FF);

				patch_rel8_here(to_store);
				set_rm_bid(rm, pnes_reg, rcx, ppu_base + pnes_offsetof(ppu_t, ciram));
				emit_mov_m8_r8(&rm, rax);
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, last));
				emit_mov_m8_r8(&rm, rax);
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, flags));
				emit_and_m8_i8(&rm, (u8)~0x50);

				emit_mov_r32_i32(rcx, 1);
				emit_mov_r32_i32(r11, 32);
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, ctrl));
				emit_test_m8_i8(&rm, 4); // CTRL_INCR
				emit_cmov_r32_r32(0x5, rcx, r11); // cmovnz
				emit_add_r32_r32(rcx, rdx);
				emit_and_r32_i32(rcx, 0x3FFF);
				emit_and_r32_i32(rdx, 0xC000);
				emit_or_r32_r32(rcx, rdx);
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, v));
				emit_mov_m16_r16(&rm, rcx);

				cold_begin(to_cold1);
				cold_add_fixup(to_cold2, emit_current_offset(), false);
				begin_call_ex(false);
				emit_mov_r32_r32(arg1_reg, rax);
				emit_load_pnes_arg0();
				emit_mov_r64_i64(r11, (uptr)ppu_write_regs[7].fn);
				emit_call_r64(r11);
				end_call_ex(false);
				cold_end();

				pnes->valid_flags = 0;
				return true;
			}

			set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, last));
			emit_mov_m8_r8(&rm, rax);
			set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, flags));
			emit_and_m8_i8(&rm, (u8)~0x50); // ~(FLAG_IS_WAIT_PRE | FLAG_IS_WAIT_HIT)

			if(0 == reg)
			{
				// NMI switched on with the vblank flag up: the handler has the late NMI.
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, ctrl));
				emit_movzx_r32_m8(rcx, &rm);
				emit_xor_r8_i8(rcx, 0x80);
				emit_and_r8_r8(rcx, rax);
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, status));
				emit_and_r8_m8(rcx, &rm);
				const u32 to_late = emit_jcc_rel32_fwd(0x8); // js

				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, ctrl));
				emit_mov_m8_r8(&rm, rax);
				emit_and_r8_i8(rax, 3);
				emit_shl_r8_i8(rax, 2);
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, t) + 1);
				emit_movzx_r32_m8(rcx, &rm);
				emit_and_r8_i8(rcx, (u8)~0x0C);
				emit_or_r8_r8(rcx, rax);
				emit_mov_m8_r8(&rm, rcx);

				cold_begin(to_late);
				begin_call_ex(true);
				emit_mov_r32_r32(arg1_reg, rax);
				emit_load_pnes_arg0();
				emit_mov_r64_i64(r11, (uptr)ppu_write_regs[0].fn);
				emit_call_r64(r11);
				end_call_ex(true);
				cold_end();
			}
			else if(1 == reg)
			{
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, mask));
				emit_mov_m8_r8(&rm, rax);
			}
			else if(3 == reg)
			{
				set_rm_bd(rm, pnes_reg, ppu_base + pnes_offsetof(ppu_t, oam_addr));
				emit_mov_m8_r8(&rm, rax);
			}
			else if(5 == reg)
			{
				const u32 t_update_size = sizeof(t_update_t);
				pnes_trap_assert(16 == t_update_size, "t_update_t size mismatch");
				const u32 latch_off = ppu_base + pnes_offsetof(ppu_t, latch);
				const u32 t_off = ppu_base + pnes_offsetof(ppu_t, t);
				const u32 x_off = ppu_base + pnes_offsetof(ppu_t, x);
				const u32 num_off = ppu_base + pnes_offsetof(ppu_t, num_t_updates);
				const u32 tu_off = ppu_base + pnes_offsetof(ppu_t, t_updates);

				// push_t_update: clk = jit_base_cpuclk + (s64)jit_base_intclk - (s64)intclk_reg
				set_rm_bd(rm, pnes_reg, pnes_off(jit_base_intclk));
				emit_movsxd_r64_m32(rcx, &rm);
				emit_movsxd_r64_r32(rdx, intclk_reg);
				emit_sub_r64_r64(rcx, rdx);
				set_rm_bd(rm, pnes_reg, pnes_off(jit_base_cpuclk));
				emit_add_r64_m64(rcx, &rm);
				emit_mov_r64_r64(rdx, rcx);
				set_rm_bd(rm, pnes_reg, pnes_off(frame_start_clk));
				emit_sub_r64_m64(rdx, &rm);
				emit_cmp_r64_i32(rdx, (u32)(PNES_PPU_TO_MASTER(PPU_W) * 240));
				const u32 skip_tu = emit_jcc_rel8_fwd(0x3); // jae (outside visible scanlines)

				set_rm_bd(rm, pnes_reg, num_off);
				emit_mov_r32_m32(r11, &rm);
				emit_cmp_r32_i32(r11, pnes_countof(pnes->ppu.t_updates));
				const u32 ok_tu = emit_jcc_rel8_fwd(0x2); // jb
				emit_mov_r32_i32(r11, pnes_countof(pnes->ppu.t_updates) - 1);
				patch_rel8_here(ok_tu);
				set_rm_bd(rm, r11, 1);
				emit_lea_r32_m32(rdx, &rm);
				set_rm_bd(rm, pnes_reg, num_off);
				emit_mov_m32_r32(&rm, rdx);
				emit_shl_r32_i8(r11, 4);
				set_rm_bid(rm, pnes_reg, r11, tu_off + pnes_offsetof(t_update_t, clk));
				emit_mov_m64_r64(&rm, rcx);
				set_rm_bd(rm, pnes_reg, t_off);
				emit_movzx_r32_m16(rdx, &rm);
				set_rm_bid(rm, pnes_reg, r11, tu_off + pnes_offsetof(t_update_t, t));
				emit_mov_m16_r16(&rm, rdx);
				set_rm_bd(rm, pnes_reg, x_off);
				emit_movzx_r32_m8(rdx, &rm);
				set_rm_bid(rm, pnes_reg, r11, tu_off + pnes_offsetof(t_update_t, x));
				emit_mov_m8_r8(&rm, rdx);
				patch_rel8_here(skip_tu);

				set_rm_bd(rm, pnes_reg, t_off);
				emit_movzx_r32_m16(rdx, &rm);
				emit_movzx_r32_r8(rcx, rax);
				emit_shr_r32_i8(rcx, 3);
				set_rm_bd(rm, pnes_reg, latch_off);
				emit_cmp_m8_i8(&rm, 0);
				const u32 second = emit_jcc_rel8_fwd(0x5); // jne

				emit_mov_r32_r32(r11, rax);
				emit_and_r8_i8(r11, 7);
				set_rm_bd(rm, pnes_reg, x_off);
				emit_mov_m8_r8(&rm, r11);
				emit_and_r32_i32(rdx, 0xFFE0);
				emit_or_r32_r32(rdx, rcx);
				set_rm_bd(rm, pnes_reg, t_off);
				emit_mov_m16_r16(&rm, rdx);
				set_rm_bd(rm, pnes_reg, latch_off);
				emit_mov_m8_i8(&rm, 1);
				const u32 done = emit_jmp_rel8_fwd();

				patch_rel8_here(second);
				emit_and_r32_i32(rax, 7);
				emit_shl_r32_i8(rax, 12);
				emit_shl_r32_i8(rcx, 5);
				emit_and_r32_i32(rdx, 0x8C1F);
				emit_or_r32_r32(rdx, rax);
				emit_or_r32_r32(rdx, rcx);
				set_rm_bd(rm, pnes_reg, t_off);
				emit_mov_m16_r16(&rm, rdx);
				set_rm_bd(rm, pnes_reg, latch_off);
				emit_mov_m8_i8(&rm, 0);
				patch_rel8_here(done);
			}
			else if(6 == reg)
			{
				const u32 latch_off = ppu_base + pnes_offsetof(ppu_t, latch);
				const u32 t_off = ppu_base + pnes_offsetof(ppu_t, t);
				const u32 v_off = ppu_base + pnes_offsetof(ppu_t, v);
				set_rm_bd(rm, pnes_reg, latch_off);
				emit_cmp_m8_i8(&rm, 0);
				const u32 second = emit_jcc_rel8_fwd(0x5); // jne

				emit_and_r8_i8(rax, 0x3F);
				set_rm_bd(rm, pnes_reg, t_off + 1);
				emit_movzx_r32_m8(rcx, &rm);
				emit_and_r8_i8(rcx, 0x80);
				emit_or_r8_r8(rcx, rax);
				emit_mov_m8_r8(&rm, rcx);
				set_rm_bd(rm, pnes_reg, latch_off);
				emit_mov_m8_i8(&rm, 1);
				const u32 done = emit_jmp_rel8_fwd();

				patch_rel8_here(second);
				set_rm_bd(rm, pnes_reg, t_off);
				emit_mov_m8_r8(&rm, rax);
				set_rm_bd(rm, pnes_reg, v_off);
				emit_mov_m8_r8(&rm, rax);
				set_rm_bd(rm, pnes_reg, t_off + 1);
				emit_mov_r8_m8(rcx, &rm);
				set_rm_bd(rm, pnes_reg, v_off + 1);
				emit_mov_m8_r8(&rm, rcx);
				set_rm_bd(rm, pnes_reg, latch_off);
				emit_mov_m8_i8(&rm, 0);
				patch_rel8_here(done);
			}

			pnes->valid_flags = 0;
			return true;
		}
	}

	return false;
}
#endif

static bool emit_io_inst_abs(const instruction_t *p, u16 addr, u8 offset_reg, enc_iomem io, u8 arg)
{
	//
	// TODO XXX Lots of work.
	// Technically you could do 0x1FFF,x where X is 1 to go into the IO page.
	// Cant be bother to fix this now as it will probably never happen. but yeah, should be fixed.
	//
	rm_operand_t rm;

#ifndef PNES_STATS
	if(try_inline_io_abs(p, addr, offset_reg, io, arg))
	{
		return (0 == pnes->emitter.error);
	}
#endif

	u32 page_off = pnes_off(page_table)
		+ (sizeof(page_info_t) * pnes_page_idx(addr));
	u32 read_off = page_off + pnes_offsetof(page_info_t, io_read);
	u32 write_off = page_off + pnes_offsetof(page_info_t, io_write);

	pnes_logf("IO functions (%08X) %p, %p\n",
		addr, pnes->page_table[pnes_page_idx(addr)].io_read,
		pnes->page_table[pnes_page_idx(addr)].io_write);

	io_handler_t direct_read = { NULL, io_arg_open };
	io_handler_t direct_write = { NULL, io_arg_open };
	bool sync_clocks = true;
	if(emit_no_reg == offset_reg)
	{
		const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
		if(ppu_read_u8 == pg->io_read)
		{
			direct_read = ppu_read_regs[addr & 7];
		}
		else
		{
			direct_read = io_direct_read(pg, addr);
		}
		if(ppu_write_u8 == pg->io_write)
		{
			direct_write = ppu_write_regs[addr & 7];
		}
		else if(addr >= ROM_BASE)
		{
			direct_write = mapper_direct_write(pg, addr);
		}
		else
		{
			direct_write = io_direct_write(pg, addr);
		}

		// Only $2002 read, $2005 write, and $4014 DMA touch intclk/cpuclk/pc.
		const bool read_clocks = io_read_memory(p) && !((ppu_read_u8 == pg->io_read) && (2 != (addr & 7)))
			&& !io_is_standard_read(pg);
		const bool write_clocks = io_write_memory(p) && !((ppu_write_u8 == pg->io_write) && (5 != (addr & 7)) && (0 != (addr & 7)))
			&& !(io_is_standard_write(pg) && (0x4014 != addr));
		sync_clocks = read_clocks || write_clocks;
	}

	if(io_read_memory(p) && (ppu_read_u8 == pnes->page_table[pnes_page_idx(addr)].io_read))
	{
		begin_read_call(p, sync_clocks);
	}
	else
	{
		begin_call_ex(sync_clocks);
	}

	if(io_read_memory(p) && !(pnes->page_table[pnes_page_idx(addr)].flags & PAGE_FLAG_IO_READ))
	{
		const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
		pnes_trap_assert(pg->data, "RMW on a page without data at $%04X\n", addr);
		u32 off = pnes_ptr_off(pg->data) + pnes_page_off(addr);
		if(emit_no_reg == offset_reg)
		{
			set_rm_bd(rm, pnes_reg, off);
		}
		else
		{
			set_rm_bid(rm, pnes_reg, offset_reg, off);
		}
		emit_movzx_r32_m8(rax, &rm);
		pnes->valid_flags = 0;
	}
	else if(io_read_memory(p))
	{
		if(io_arg_open == direct_read.arg)
		{
			emit_mov_r32_i32(arg1_reg, addr);
			if(emit_no_reg != offset_reg)
			{
				emit_add_r64_r64(arg1_reg, offset_reg);
			}
		}
		emit_load_pnes_arg0();
		if(direct_read.fn)
		{
			emit_mov_r64_i64(r11, (u64)(uptr)direct_read.fn);
			emit_call_r64(r11);
		}
		else
		{
			set_rm_bd(rm, pnes_reg, read_off);
			emit_call_m64(&rm);
		}

		pnes->valid_flags = 0;
	}

	load_flags(p);	// must not use rax
	io(p, arg);

	if(io_write_memory(p))
	{
		//
		// TODO - Maybe save host flags here too keep the valid?
		//
		if(io_arg_open == direct_write.arg)
		{
			emit_mov_r32_r32(arg2_reg, rax);
			emit_mov_r32_i32(arg1_reg, addr);
			if(emit_no_reg != offset_reg)
			{
				emit_add_r64_r64(arg1_reg, offset_reg);
			}
		}
		else
		{
			emit_mov_r32_r32(arg1_reg, rax);
		}
		emit_load_pnes_arg0();
		if(direct_write.fn)
		{
			emit_mov_r64_i64(r11, (u64)(uptr)direct_write.fn);
			emit_call_r64(r11);
		}
		else
		{
			set_rm_bd(rm, pnes_reg, write_off);
			emit_call_m64(&rm);
		}
		pnes->valid_flags = 0;
	}

	end_call_ex(sync_clocks);

	if(io_write_memory(p) && (addr >= ROM_BASE) && (JIT_FIXED_BANK == cur_domain()))
	{
		emit_mapper_write_check(p, (u16)(p->org_addr + 3), false);
	}

#if 0
	//
	// if(pnes->io_quick_exit) { jmp [pnes->exit] }
	//
	// Never tested, but might work. Doesnt preserve flags correctly though so that needs fixing.
	//
	set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, io_quick_exit));
	emit_mov_r32_m32(rax, &rm);
	emit_or_r32_r32(rax, rax);
	set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_func_exit));
	emit_short_jz(len_jmp_m64(&rm) + 2);
	emit_mov_r32_i32(transfer_reg, p->org_addr);
	emit_jmp_m64(&rm);
#endif

	return true;
}

// A 16-bit load is not forwarded from two byte stores still on their way to memory: it waits
// for both. A pointer that was written a moment ago is read as two bytes instead.
static bool stored_recently(const instruction_t *p, u16 addr)
{
	const block_t *b = pnes->jit_block;

	for(u32 n = 0; (p > b->instr) && (n < 24); ++n)
	{
		--p;
		if((il_oper_mem != p->operand[0].type) || !p->org_op
		|| ((oper_zpg != p->org_op->oper) && (oper_abs != p->org_op->oper)))
		{
			continue;
		}
		switch(p->operation)
		{
			case op_store: case op_add: case op_asl: case op_lsr: case op_rol: case op_ror: break;
			case op_or: case op_xor: case op_adc: case op_sbc: break;
			case op_and:
				if(p->opt_flags & JIT_OFLAG_TEST_MEM) continue;
				break;
			default: continue;
		}
		if((p->operand[0].addr == addr) || (p->operand[0].addr == (u16)(addr + 1)))
		{
			return true;
		}
	}
	return false;
}

// dst = the 16-bit value whose bytes are at lo and hi.
static void emit_load_bytes(u8 dst, const rm_operand_t *lo, const rm_operand_t *hi)
{
	emit_movzx_r32_m8(dst, hi);
	emit_shl_r32_i8(dst, 8);
	emit_mov_r8_m8(dst, lo);
	pnes->valid_flags = 0;
}

// ecx = guest address: below 0x800 RAM, from 0x8000 fixed ROM (reads). The page walk and IO are behind the block.
static bool emit_pointer_access(const instruction_t *p, enc_srcmem read, enc_dstmem write, enc_iomem io, u8 arg, enc_ba after)
{
	const int read_access = (0 == write);
	const page_info_t *ram_pg = pnes->page_table + pnes_page_idx(0);
	const u64 io_flag = read_access ? PAGE_FLAG_IO_READ : PAGE_FLAG_IO_WRITE;
	rm_operand_t rm;
	const u32 page_info_size = (u32)sizeof(page_info_t);
	u8 page_shift = 0;

	while((1u << page_shift) < page_info_size)
	{
		++page_shift;
	}
	pnes_trap_assert((1u << page_shift) == page_info_size, "sizeof(page_info_t) is not a power of 2");

	const page_info_t *rom_pg = pnes->page_table + pnes_page_idx(ROM_BASE);
	bool rom_direct = read_access;
	for(u32 a = ROM_BASE; rom_direct && (a <= 0xFFFF); a += PAGE_SIZE)
	{
		const page_info_t *pg = pnes->page_table + pnes_page_idx(a);
		rom_direct = is_fixed_and_direct(pg, 1) && !(pg->flags & PAGE_FLAG_VOLATILE)
			&& (pg->data == (rom_pg->data + (a - ROM_BASE)));
	}

	// The ROM is part of the console: reached from pnes_reg like the RAM.
	const s64 rom_off = rom_direct ? (s64)((rom_pg->data - ROM_BASE) - ((u8 *)pnes + PNES_REG_BIAS)) : 0;
	rom_direct = rom_direct && (rom_off >= INT32_MIN) && (rom_off <= INT32_MAX);

	u32 to_rom = 0;
	if(rom_direct)
	{
		emit_cmp_r32_i32(memory_reg, ROM_BASE);
		to_rom = emit_jcc_rel8_fwd(0x3); // jae
	}
	emit_cmp_r32_i32(memory_reg, 0x800);
	const u32 to_cold = emit_jcc_rel32_fwd(0x3); // jae

	pnes->valid_flags = 0;
	set_rm_bid(rm, pnes_reg, memory_reg, pnes_ptr_off(ram_pg->data));
	if(!emit_memory_inst(p, &rm, read, write, arg, after))
	{
		return false;
	}
	u8 valid = pnes->valid_flags;

	if(rom_direct)
	{
		const u32 to_done = emit_jmp_rel8_fwd();
		patch_rel8_here(to_rom);
		pnes->valid_flags = 0;
		set_rm_bid(rm, pnes_reg, memory_reg, (u32)rom_off);
		if(!emit_memory_inst(p, &rm, read, write, arg, after))
		{
			return false;
		}
		valid &= pnes->valid_flags;
		patch_rel8_here(to_done);
	}

	// r11 = page index * sizeof(page_info_t)
	cold_begin(to_cold);
	pnes->valid_flags = 0;
	emit_mov_r32_r32(r11, memory_reg);
	emit_shr_r32_i8(r11, PAGE_SHIFT);
	emit_shl_r32_i8(r11, page_shift);
	set_rm_bid(rm, pnes_reg, r11, pnes_off(page_table) + pnes_offsetof(page_info_t, flags));
	emit_test_m8_i8(&rm, (u8)io_flag);
	const u32 to_io = emit_jcc_rel32_fwd(0x5); // jnz
	set_rm_bid(rm, pnes_reg, r11, pnes_off(page_table) + pnes_offsetof(page_info_t, data));
	emit_mov_r64_m64(r11, &rm);
	emit_and_r32_i32(memory_reg, PAGE_SIZE - 1);
	set_rm_bid(rm, r11, memory_reg, 0);
	if(!emit_memory_inst(p, &rm, read, write, arg, after))
	{
		return false;
	}
	valid &= pnes->valid_flags;
	cold_jmp_back();

	patch_rel32_here(to_io);
	pnes->valid_flags = 0;
	if(io_read_memory(p))
	{
		begin_read_call(p, true);
	}
	else
	{
		begin_call();
	}
	if(io_read_memory(p))
	{
		emit_mov_r32_r32(arg1_reg, memory_reg); // before arg0: memory_reg is arg0 on Windows
		emit_load_pnes_arg0();
		set_rm_bid(rm, pnes_reg, r11, pnes_off(page_table) + pnes_offsetof(page_info_t, io_read));
		emit_call_m64(&rm);
		pnes->valid_flags = 0;
	}
	load_flags(p);	// must not use rax
	io(p, arg);
	if(io_write_memory(p))
	{
		emit_mov_r32_r32(arg2_reg, rax);
		emit_mov_r32_r32(arg1_reg, memory_reg); // before arg0: memory_reg is arg0 on Windows
		emit_load_pnes_arg0();
		set_rm_bid(rm, pnes_reg, r11, pnes_off(page_table) + pnes_offsetof(page_info_t, io_write));
		emit_call_m64(&rm);
		pnes->valid_flags = 0;
	}
	end_call();
	if(io_write_memory(p))
	{
		emit_mapper_write_check(p, (u16)(p->org_addr + 2), JIT_FIXED_BANK != cur_domain());
	}
	valid &= pnes->valid_flags;
	cold_end();

	pnes->valid_flags = valid;
	return (0 == pnes->emitter.error);
}

static pnes_inline bool emit_memory_operation(const instruction_t *p, const il_operand_t *opr, enc_srcmem read, enc_dstmem write, enc_iomem io, u8 arg, enc_ba after)
{
	oper_t type = p->org_op->oper;
	rm_operand_t rm;

	pnes_trap_assert(0 != read || 0 != write, "must either read or write...");

	if(oper_zpg == type || oper_abs == type)
	{
		const page_info_t *pg = pnes->page_table + pnes_page_idx(opr->addr);
		//
		// Always true for zpg. Or at least I should hope so hehe.
		//
		if(is_io(p, pg))
		{
			return emit_io_inst_abs(p, opr->addr, emit_no_reg, io, arg);
		}
		pnes_trap_assert(pg->data, "Access to a page without data at $%04X\n", opr->addr);
		u32 base_off = pnes_ptr_off(pg->data);
		set_rm_bd(rm, pnes_reg, (base_off + pnes_page_off(opr->addr)));
		return emit_memory_inst(p, &rm, read, write, arg, after);
	}
	if((oper_zpg_x == type) || (oper_zpg_y == type))
	{
		if(p->opt_flags & JIT_OFLAG_CONST_IDX)
		{
			const u16 eff = (u16)((opr->addr + p->const_idx) & 0xFF);
			set_rm_bd(rm, pnes_reg, pnes_off(ram) + eff);
			return emit_memory_inst(p, &rm, read, write, arg, after);
		}
		u8 index_reg = (oper_zpg_x == type) ? x_reg : y_reg;

		if(0 == (opr->addr & 0xFF))
		{
			set_rm_bid(rm, pnes_reg, index_reg,
				pnes_off(ram) + opr->addr);
		}
		else
		{
			//
			// Zero-page indexing is WITHOUT carry
			//
			set_rm_bd(rm, index_reg, (opr->addr & 0xFF));
			emit_lea_r32_m32(memory_reg, &rm);
			emit_movzx_r32_r8(memory_reg, memory_reg);

			set_rm_bid(rm, pnes_reg, memory_reg,
				pnes_off(ram) + (opr->addr & ~0xFF));
		}

		return emit_memory_inst(p, &rm, read, write, arg, after);
	}
	else if((oper_abs_x == type) || (oper_abs_y == type))
	{
		if(p->opt_flags & JIT_OFLAG_CONST_IDX)
		{
			const u16 eff = (u16)(opr->addr + p->const_idx);
			const page_info_t *pg = pnes->page_table + pnes_page_idx(eff);
			if(is_io(p, pg))
			{
				return emit_io_inst_abs(p, eff, emit_no_reg, io, arg);
			}
			pnes_trap_assert(pg->data, "Access to a page without data at $%04X\n", eff);
			u32 base_off = pnes_ptr_off(pg->data);
			set_rm_bd(rm, pnes_reg, (base_off + pnes_page_off(eff)));
			return emit_memory_inst(p, &rm, read, write, arg, after);
		}
		u8 index_reg = (oper_abs_x == type) ? x_reg : y_reg;
		const page_info_t *pg = pnes->page_table + pnes_page_idx(opr->addr);

		if(is_io(p, pg) && (pnes_page_idx((u32)opr->addr) != pnes_page_idx((u32)opr->addr + 0xFF)))
		{
			// The index can take it out of the page, whose handler knows no other.
			set_rm_bd(rm, index_reg, opr->addr);
			emit_lea_r32_m32(memory_reg, &rm);
			emit_movzx_r32_r16(memory_reg, memory_reg);
			return emit_pointer_access(p, read, write, io, arg, after);
		}
		if(is_io(p, pg))
		{
			return emit_io_inst_abs(p, opr->addr, index_reg, io, arg);
		}
		else
		{
			pnes_trap_assert(pg->data, "Indexed access to a page without data at $%04X\n", opr->addr);
			u32 base_off = pnes_ptr_off(pg->data);

			if(opr->addr < 0x2000)
			{
				// RAM mirrors every 0x800: bases in the last 0xFF bytes wrap at runtime unless proven bounded.
				u32 off = (opr->addr & 0x7FF);
				if(!(p->opt_flags & JIT_OFLAG_NO_RAM_WRAP) && ((off + 0xFF) > 0x7FF))
				{
					set_rm_bd(rm, index_reg, off);
					emit_lea_r32_m32(memory_reg, &rm);
					emit_and_r32_i32(memory_reg, 0x7FF);
					pnes->valid_flags = 0;
					set_rm_bid(rm, pnes_reg, memory_reg, base_off);
				}
				else
				{
					set_rm_bid(rm, pnes_reg, index_reg, (base_off + off));
				}
				return emit_memory_inst(p, &rm, read, write, arg, after);
			}

			// base+index may cross into a page that does not continue this memory.
			u32 last = (u32)opr->addr + 0xFF;
			bool direct = (pnes_page_idx((u32)opr->addr) == pnes_page_idx(last));
			if(!direct && (last <= 0xFFFF))
			{
				const page_info_t *pg2 = pnes->page_table + pnes_page_idx(last);
				direct = pg2->data && !is_io(p, pg2) && (pg2->data == (pg->data + PAGE_SIZE));
			}

			if(direct)
			{
				set_rm_bid(rm, pnes_reg, index_reg, (base_off + pnes_page_off(opr->addr)));
			}
			else
			{
				set_rm_bd(rm, index_reg, opr->addr);
				emit_lea_r32_m32(memory_reg, &rm);
				emit_movzx_r32_r16(memory_reg, memory_reg);
				return emit_pointer_access(p, read, write, io, arg, after);
			}
			return emit_memory_inst(p, &rm, read, write, arg, after);
		}
	}
	else if(oper_ind_x == type)
	{
		pnes_trap_assert(opr->addr < 0x100, "kek x?");

		emit_movzx_r32_r8(clobber0_reg, x_reg);
		emit_add_r8_i8(clobber0_reg, (u8)opr->addr);
		// Two byte reads: the pointer at $FF has its high byte at $00.
		set_rm_bid(rm, pnes_reg, clobber0_reg, pnes_off(ram));
		emit_movzx_r32_m8(memory_reg, &rm);
		emit_inc_r8(clobber0_reg);
		emit_movzx_r32_m8(clobber0_reg, &rm);
		emit_shl_r32_i8(clobber0_reg, 8);
		emit_or_r32_r32(memory_reg, clobber0_reg);

		return emit_pointer_access(p, read, write, io, arg, after);
	}
	else if(oper_ind_y == type)
	{
		pnes_trap_assert(opr->addr < 0x100, "kek y?");

		set_rm_bd(rm, pnes_reg, pnes_off(ram) + opr->addr);
		if((0xFF == opr->addr) || stored_recently(p, (u16)opr->addr))
		{
			// The pointer at $FF has its high byte at $00.
			create_rm_bd(rm_hi, pnes_reg, pnes_off(ram) + ((opr->addr + 1) & 0xFF));
			emit_load_bytes(memory_reg, &rm, &rm_hi);
		}
		else
		{
			emit_movzx_r32_m16(memory_reg, &rm);
		}
		emit_add_r64_r64(memory_reg, y_reg);
		emit_movzx_r32_r16(memory_reg, memory_reg);

		return emit_pointer_access(p, read, write, io, arg, after);
	}

	return false;
}

static bool encode_many(const instruction_t *p, enc_nomem enc_r_i, enc_nomem enc_r_r, enc_srcmem enc_r_m, enc_dstmem enc_m_r, enc_dstmem enc_m_i, enc_iomem enc_io, enc_ba after)
{
	const il_operand_t * const dst = p->operand + 0;
	const il_operand_t * const src = p->operand + 1;

	if(il_oper_mem == dst->type)
	{
		if(is_gpr(src->type))
		{
			return emit_memory_operation(p, dst, 0, enc_m_r, enc_io, to_x64reg(src->type), after);
		}
		else if(il_oper_imm == src->type)
		{
			return emit_memory_operation(p, dst, 0, enc_m_i, enc_io, src->immidiate, after);
		}
		pnes_fatal("Unsupported memory src?");
	}
	else
	{
		pnes_trap_assert(is_gpr_or_sp(dst->type), "What is this dest opr...?\n");

		if(is_gpr_or_sp(src->type))
		{
			pnes_trap_assert(NULL != enc_r_r, "Missing encoder (r <- r)...\n");
			load_flags(p);
			enc_r_r(to_x64reg(dst->type), to_x64reg(src->type));
			after();
			reg_commit_flags(to_x64reg(dst->type), p->commit_flags);

			return true;
		}
		else if(il_oper_imm == src->type)
		{
			pnes_trap_assert(NULL != enc_r_i, "Missing encoder (r <- i)\n");
			load_flags(p);
			enc_r_i(to_x64reg(dst->type), src->immidiate);
			after();
			reg_commit_flags(to_x64reg(dst->type), p->commit_flags);

			return true;
		}
		else if(il_oper_mem == src->type)
		{
			if(is_gpr(dst->type))
			{
				return emit_memory_operation(p, src, enc_r_m, 0, enc_io, to_x64reg(dst->type), after);
			}
			else
			{
				return false;
			}
		}
	}

	return false;
}

static bool write_op_set_flag(const instruction_t *p, u8 set)
{
	il_oper_type_t flag = p->operand[0].type;

	if(il_oper_flag_d == flag)
	{
		create_rm_bd(rm, pnes_reg, pnes_off(D));
		emit_mov_m8_i8(&rm, set);
	}
	else if(il_oper_flag_i == flag)
	{
		create_rm_bd(rm, pnes_reg, pnes_off(I));
		emit_mov_m8_i8(&rm, set);
	}
	else if(il_oper_flag_c == flag)
	{
		if(set)
		{
			emit_stc();
		}
		else
		{
			emit_clc();
		}

		if(p->commit_flags & PNES_FLAG_C)
		{
			create_rm_bd(rm, pnes_reg, pnes_off(C));
			emit_setc_m8(&rm);
		}
		pnes->valid_flags = (u8)((pnes->valid_flags & ~VALID_NOT_C) | PNES_FLAG_C);
	}
	else if(il_oper_flag_v == flag)
	{
		pnes_trap_assert(0 == set, "No instruction to set v?");
		//
		// Dont commit any x64 code here to clear native V.
		// If it is a BVc jump, then V is loaded at exit.
		// If used for BIT, then BIT internally handles V-loads.
		//
		create_rm_bd(rm, pnes_reg, pnes_off(V));
		emit_mov_m8_i8(&rm, 0);
		pnes->valid_flags &= (u8)~PNES_FLAG_V;
	}
	else
	{
		pnes_fatal("What flag is that...?");
	}

	return true;
}

static void no_flag_update(void)
{
}

static void set_nz_valid(void)
{
	pnes->valid_flags = (PNES_FLAG_N | PNES_FLAG_Z);	
}

static void set_cnz_valid(void)
{
	pnes->valid_flags = (PNES_FLAG_C | PNES_FLAG_N | PNES_FLAG_Z);
}

// rcl / rcr set CF and nothing else that is of use.
static void only_c_valid(void)
{
	pnes->valid_flags = PNES_FLAG_C;
}

static void set_nzv_valid(void)
{
	pnes->valid_flags = (PNES_FLAG_V | PNES_FLAG_N | PNES_FLAG_Z);
}

static void set_all_valid(void)
{
	pnes->valid_flags = PNES_FLAG_V | PNES_FLAG_C | PNES_FLAG_N | PNES_FLAG_Z;
}

static void clear_nz_valid(void)
{
	pnes->valid_flags &= ~(PNES_FLAG_N | PNES_FLAG_Z);
}

static void mov_io(const instruction_t *p, u8 arg)
{
	switch(p->org_op->mnem)
	{
		case mnem_sta:
		case mnem_stx:
		case mnem_sty:
			emit_mov_r32_r32(rax, arg);
			clear_nz_valid();
			reg_commit_flags(rax, p->commit_flags);
			break;
		case mnem_lda:
		case mnem_ldx:
		case mnem_ldy:
			emit_movzx_r32_r8(arg, rax);
			clear_nz_valid();
			reg_commit_flags(arg, p->commit_flags);
			break;
		default:
			pnes_fatal("Please rewrite this entire IO-garbage soup...\n");
			break;
	}
}

static void emit_mov_gpr_i8(u8 dst, u8 imm)
{
	if((0 == imm) && (0 == pnes->valid_flags) && (0 == (pnes->host_flags & PNES_FLAG_C)) && (sp_reg != dst))
	{
		emit_xor_r32_r32(dst, dst);
		return;
	}
	if((x_reg == dst) || (y_reg == dst))
	{
		emit_mov_r32_i32(dst, imm);
	}
	else
	{
		emit_mov_r8_i8(dst, imm);
	}
}

static bool write_op_load(const instruction_t *p)
{
	if(p->opt_flags & JIT_OFLAG_CMP0_MEM)
	{
		return emit_memory_operation(p, p->operand + 1, 0, emit_cmp_m8_i8, mov_io, 0, set_nz_valid);
	}
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_USE) && !in_cold_slow)
	{
		const u8 dst_r = to_x64reg(p->operand[0].type);
		emit_mov_r32_r32(dst_r, r9);
		clear_nz_valid();
		reg_commit_flags(dst_r, p->commit_flags);
		return true;
	}
	return encode_many(p, emit_mov_gpr_i8, emit_mov_r32_r32, emit_movzx_r32_m8,
		emit_mov_m8_r8, emit_mov_m8_i8, mov_io, clear_nz_valid);
}

static bool write_op_store(const instruction_t *p)
{
	enc_ba valid = ((il_oper_mem == p->operand[0].type) || (mnem_txs == p->org_op->mnem))
		? no_flag_update
		: clear_nz_valid;
	if(p->opt_flags & JIT_OFLAG_CONST_SRC)
	{
		const il_operand_t *dst = p->operand + 0;
		if((il_oper_mem == dst->type) && p->org_op
		&& (oper_ind_x != p->org_op->oper) && (oper_ind_y != p->org_op->oper)
		&& (dst->addr < 0x2000))
		{
			if(!emit_memory_operation(p, dst, 0, emit_mov_m8_i8, mov_io, p->const_src, no_flag_update))
			{
				return false;
			}
			if((p->opt_flags & JIT_OFLAG_FWD_ZP_SAVE) && !in_cold_slow)
			{
				emit_mov_r32_i32(r9, p->const_src);
			}
			return true;
		}
		if(is_gpr_or_sp(dst->type))
		{
			const u8 reg = to_x64reg(dst->type);
			emit_mov_gpr_i8(reg, p->const_src);
			valid();
			reg_commit_flags(reg, p->commit_flags);
			return true;
		}
	}
	if(is_gpr(p->operand[0].type) && is_gpr(p->operand[1].type))
	{
		const u8 dst_r = to_x64reg(p->operand[0].type);
		emit_mov_r32_r32(dst_r, to_x64reg(p->operand[1].type));
		valid();
		reg_commit_flags(dst_r, p->commit_flags);
		return true;
	}
	if(is_gpr(p->operand[0].type) && (il_oper_sp == p->operand[1].type))
	{
		const u8 dst_r = to_x64reg(p->operand[0].type);
		emit_movzx_r32_r8(dst_r, sp_reg);
		valid();
		reg_commit_flags(dst_r, p->commit_flags);
		return true;
	}
	if(!encode_many(p, emit_mov_r8_i8, emit_mov_r8_r8, emit_mov_r8_m8,
		emit_mov_m8_r8, emit_mov_m8_i8, mov_io, valid))
	{
		return false;
	}
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_SAVE) && !in_cold_slow)
	{
		emit_mov_r32_r32(r9, to_x64reg(p->operand[1].type));
	}
	return true;
}

static void add_io(const instruction_t *p, u8 arg)
{
	if(il_oper_imm != p->operand[1].type)
	{
		pnes_fatal("Ok...?\n");
	}
	emit_add_r8_i8(rax, arg);
	set_nz_valid();
	reg_commit_flags(rax, p->commit_flags);
}

static void emit_inc_r8_i8(u8 dst, u8 v)
{
	(void)v;
	emit_inc_r8(dst);
}

static void emit_dec_r8_i8(u8 dst, u8 v)
{
	(void)v;
	emit_dec_r8(dst);
}

static void emit_inc_m8_i8(const rm_operand_t *rm, u8 v)
{
	(void)v;
	emit_inc_m8(rm);
}

static void emit_dec_m8_i8(const rm_operand_t *rm, u8 v)
{
	(void)v;
	emit_dec_m8(rm);
}

static void set_nz_valid_keep_c(void)
{
	// x64 inc/dec set SF/ZF, keep CF, clobber OF.
	pnes->valid_flags = (pnes->valid_flags & VALID_ANY_C) | PNES_FLAG_N | PNES_FLAG_Z;
}

static bool write_op_add(const instruction_t *p)
{
	const il_operand_t * const src = p->operand + 1;

	if((il_oper_imm == src->type) && ((1 == src->immidiate) || (0xFF == src->immidiate)))
	{
		if((p->opt_flags & (JIT_OFLAG_INCDEC32 | JIT_OFLAG_DEC32_BPL)) && is_gpr(p->operand[0].type))
		{
			const u8 reg = to_x64reg(p->operand[0].type);
			if(1 == src->immidiate)
			{
				emit_inc_r32(reg);
			}
			else
			{
				emit_dec_r32(reg);
			}
			set_nz_valid_keep_c();
			reg_commit_flags(reg, p->commit_flags);
			return true;
		}
		if(1 == src->immidiate)
		{
			return encode_many(p, emit_inc_r8_i8, emit_add_r8_r8, emit_add_r8_m8,
				emit_add_m8_r8, emit_inc_m8_i8, add_io, set_nz_valid_keep_c);
		}
		return encode_many(p, emit_dec_r8_i8, emit_add_r8_r8, emit_add_r8_m8,
			emit_add_m8_r8, emit_dec_m8_i8, add_io, set_nz_valid_keep_c);
	}

	return encode_many(p, emit_add_r8_i8, emit_add_r8_r8, emit_add_r8_m8,
		emit_add_m8_r8, emit_add_m8_i8, add_io, set_nz_valid);
}

static void after_cmp(void)
{
	pnes->valid_flags = VALID_NOT_C | PNES_FLAG_N | PNES_FLAG_Z;
}

static void cmp_io(const instruction_t *p, u8 arg)
{
	emit_cmp_r8_r8(arg, rax);
	after_cmp();
	reg_commit_flags(arg, p->commit_flags);
}

static bool write_op_cmp(const instruction_t *p)
{
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_USE) && !in_cold_slow)
	{
		const u8 reg = to_x64reg(p->operand[0].type);
		emit_cmp_r8_r8(reg, r9);
		after_cmp();
		reg_commit_flags(reg, p->commit_flags);
		return true;
	}
	if((il_oper_imm == p->operand[1].type) && (0 == p->operand[1].immidiate)
	&& is_gpr(p->operand[0].type)
	&& !(p->commit_flags & PNES_FLAG_C) && !(p->host_flags & PNES_FLAG_C))
	{
		const u8 reg = to_x64reg(p->operand[0].type);
		emit_test_r8_r8(reg, reg);
		set_nz_valid();
		reg_commit_flags(reg, p->commit_flags);
		return true;
	}
	return encode_many(p, emit_cmp_r8_i8, emit_cmp_r8_r8, emit_cmp_r8_m8,
		emit_cmp_m8_r8, emit_cmp_m8_i8, cmp_io, after_cmp);
}

static bool write_op_nop(const instruction_t *p)
{
	(void)p;
	return true;
}

static void emit_sub_r8_r8(u8 dst, u8 src)
{
	rm_operand_t rm;
	rm.base = dst;
	emit_enc_op(0x28, src, &rm, 0, 0);
}

static void adc_io(const instruction_t *p, u8 arg)
{
	(void)arg;
	pnes_trap_assert(arg == a_reg, "Must be A?");

	if(0 == pnes->known_c)
	{
		emit_add_r8_r8(a_reg, rax);
	}
	else
	{
		emit_adc_r8_r8(a_reg, rax);
	}
	set_all_valid();
	reg_commit_flags(a_reg, p->commit_flags);
}

static bool write_op_adc(const instruction_t *p)
{
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_USE) && !in_cold_slow)
	{
		load_flags(p);
		if(0 == pnes->known_c)
		{
			emit_add_r8_r8(a_reg, r9);
		}
		else
		{
			emit_adc_r8_r8(a_reg, r9);
		}
		set_all_valid();
		reg_commit_flags(a_reg, p->commit_flags);
		return true;
	}
	if(0 == pnes->known_c)
	{
		return encode_many(p, emit_add_r8_i8, emit_add_r8_r8, emit_add_r8_m8,
			emit_add_m8_r8, emit_add_m8_i8, adc_io, set_all_valid);
	}

	// ADC #$00 with carry in memory: add bl, [pnes + C] sets C/V/N/Z identically in 1 instruction.
	if((pnes->known_c < 0) && (0 == (pnes->valid_flags & VALID_ANY_C))
	&& (il_oper_a == p->operand[0].type) && (il_oper_imm == p->operand[1].type)
	&& (0 == p->operand[1].immidiate))
	{
		create_rm_bd(rm, pnes_reg, pnes_off(C));
		emit_add_r8_m8(a_reg, &rm);
		set_all_valid();
		reg_commit_flags(a_reg, p->commit_flags);
		return true;
	}

	return encode_many(p, emit_adc_r8_i8, emit_adc_r8_r8, emit_adc_r8_m8,
		emit_adc_m8_r8, emit_adc_m8_i8, adc_io, set_all_valid);
}

static void emit_sub_r8_m8(u8 dst, const rm_operand_t *src)
{
	emit_enc_op(0x2A, dst, src, 0, EMIT_MEM);
}

static void after_sbc(void)
{
	pnes->valid_flags = VALID_NOT_C | PNES_FLAG_V | PNES_FLAG_N | PNES_FLAG_Z;
}

static void sbc_io(const instruction_t *p, u8 arg)
{
	(void)arg;
	pnes_trap_assert(arg == a_reg, "Must be A?");

	if(1 == pnes->known_c)
	{
		emit_sub_r8_r8(a_reg, rax);
	}
	else
	{
		emit_sbb_r8_r8(a_reg, rax);
	}
	after_sbc();
	reg_commit_flags(a_reg, p->commit_flags);
}

static bool write_op_sbc(const instruction_t *p)
{
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_USE) && !in_cold_slow)
	{
		load_flags(p);
		if(1 == pnes->known_c)
		{
			emit_sub_r8_r8(a_reg, r9);
		}
		else
		{
			emit_sbb_r8_r8(a_reg, r9);
		}
		after_sbc();
		reg_commit_flags(a_reg, p->commit_flags);
		return true;
	}
	if(1 == pnes->known_c)
	{
		return encode_many(p, emit_sub_r8_i8, emit_sub_r8_r8, emit_sub_r8_m8,
			emit_sbb_m8_r8, emit_sub_m8_i8, sbc_io, after_sbc);
	}
	return encode_many(p, emit_sbb_r8_i8, emit_sbb_r8_r8, emit_sbb_r8_m8,
		emit_sbb_m8_r8, emit_sbb_m8_i8, sbc_io, after_sbc);
}

static void and_io(const instruction_t *p, u8 arg)
{
	(void)arg;
	pnes_trap_assert(arg == a_reg, "Must be A?");
	emit_and_r8_r8(a_reg, rax);
	set_nz_valid();
	reg_commit_flags(a_reg, p->commit_flags);
}

static bool write_op_and(const instruction_t *p)
{
	if(p->opt_flags & JIT_OFLAG_TEST_MEM)
	{
		return emit_memory_operation(p, p->operand + 0, 0, emit_test_m8_i8, and_io, p->operand[1].immidiate, set_nz_valid);
	}
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_USE) && !in_cold_slow)
	{
		emit_and_r8_r8(a_reg, r9);
		set_nz_valid();
		reg_commit_flags(a_reg, p->commit_flags);
		return true;
	}
	return encode_many(p, emit_and_r8_i8, emit_and_r8_r8, emit_and_r8_m8,
		emit_and_m8_r8, emit_and_m8_i8, and_io, set_nz_valid);
}

static void xor_io(const instruction_t *p, u8 arg)
{
	(void)arg;
	pnes_trap_assert(arg == a_reg, "Must be A?");
	emit_xor_r8_r8(a_reg, rax);
	set_nz_valid();
	reg_commit_flags(a_reg, p->commit_flags);
}

static bool write_op_xor(const instruction_t *p)
{
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_USE) && !in_cold_slow)
	{
		emit_xor_r8_r8(a_reg, r9);
		set_nz_valid();
		reg_commit_flags(a_reg, p->commit_flags);
		return true;
	}
	return encode_many(p, emit_xor_r8_i8, emit_xor_r8_r8, emit_xor_r8_m8,
		emit_xor_m8_r8, emit_xor_m8_i8, xor_io, set_nz_valid);
}

static void asl_io(const instruction_t *p, u8 arg)
{
	emit_shl_r8_i8(rax, arg);
	set_cnz_valid();
	reg_commit_flags(rax, p->commit_flags);
}

static bool write_op_asl(const instruction_t *p)
{
	return encode_many(p, emit_shl_r8_i8, 0, 0, 0, emit_shl_m8_i8, asl_io, set_cnz_valid);
}

static void shr_io(const instruction_t *p, u8 arg)
{
	emit_shr_r8_i8(rax, arg);
	set_cnz_valid();
	reg_commit_flags(rax, p->commit_flags);
}

static bool write_op_lsr(const instruction_t *p)
{
	return encode_many(p, emit_shr_r8_i8, 0, 0, 0, emit_shr_m8_i8, shr_io, set_cnz_valid);
}

static void rcl_io(const instruction_t *p, u8 arg)
{
	(void)p;
	emit_rcl_r8_i8(rax, arg);
	only_c_valid();
	reg_commit_flags(rax, p->commit_flags);	
}

static bool write_op_rol(instruction_t *p)
{
	return encode_many(p, emit_rcl_r8_i8, 0, 0, 0, emit_rcl_m8_i8, rcl_io, only_c_valid);
}

static void rcr_io(const instruction_t *p, u8 arg)
{
	(void)p;
	emit_rcr_r8_i8(rax, arg);
	only_c_valid();
	reg_commit_flags(rax, p->commit_flags);	
}

static bool write_op_ror(instruction_t *p)
{
	return encode_many(p, emit_rcr_r8_i8, 0, 0, 0, emit_rcr_m8_i8, rcr_io, only_c_valid);
}

static void or_io(const instruction_t *p, u8 arg)
{
	(void)arg;
	(void)p;
	pnes_trap_assert(a_reg == arg, "must be a??");
	emit_or_r8_r8(a_reg, rax);
	set_nz_valid();
	reg_commit_flags(rax, p->commit_flags);
}

static bool write_op_or(const instruction_t *p)
{
	if((p->opt_flags & JIT_OFLAG_FWD_ZP_USE) && !in_cold_slow)
	{
		emit_or_r8_r8(a_reg, r9);
		set_nz_valid();
		reg_commit_flags(a_reg, p->commit_flags);
		return true;
	}
	return encode_many(p, emit_or_r8_i8, emit_or_r8_r8, emit_or_r8_m8,
		emit_or_m8_r8, emit_or_m8_i8, or_io, set_nz_valid);
}

static pnes_tls bool exact_trust_consts;

// Exact timing: a read that crosses a page takes a cycle more. Which it rarely does: the cycle is taken behind the block.
static void write_page_cross_penalty(const instruction_t *p)
{
	if(!jit_page_cross_site(p))
	{
		return;
	}

	const oper_t oper = p->org_op->oper;
	const il_oper_type_t index = (oper_abs_x == oper) ? il_oper_x : il_oper_y;
	static const il_regcontent_t unknown = { il_regstate_dirty, 0 };
	const il_regcontent_t *known = exact_trust_consts ? &p->state.reg[index] : &unknown;
	// Assembled with the index as a constant: the register may never have been loaded with it.
	const il_regcontent_t folded = { il_regstate_const, p->const_idx };
	if((oper_ind_y != oper) && (p->opt_flags & JIT_OFLAG_CONST_IDX))
	{
		known = &folded;
	}
	const u8 operand = pnes_read_u8((u16)(p->org_addr + 1));
	create_rm_bd(rm_penalty, intclk_reg, (u32)(0 - (s32)PNES_CPU_TO_MASTER(1)));
	u8 cc = 0x3; // jae

	if(oper_ind_y != oper)
	{
		if(il_regstate_const == known->state)
		{
			if(((u32)operand + known->value) > 0xFF)
			{
				emit_lea_r32_m32(intclk_reg, &rm_penalty);
			}
			return;
		}
		if(0 == operand)
		{
			return;
		}
		emit_cmp_r8_i8(to_x64reg(index), (u8)(0x100 - operand));
	}
	else
	{
		create_rm_bd(rm, pnes_reg, pnes_off(ram) + operand);
		if(il_regstate_const == known->state)
		{
			if(0 == (known->value & 0xFF))
			{
				return;
			}
			emit_cmp_m8_i8(&rm, (u8)(0x100 - (known->value & 0xFF)));
		}
		else
		{
			emit_mov_r8_m8(rax, &rm);
			emit_add_r8_r8(rax, to_x64reg(index));
			cc = 0x2; // jb
		}
	}

	// The flags an instruction reads from memory are there: only the host's copy is lost.
	cold_begin(emit_jcc_rel32_fwd(cc));
	emit_lea_r32_m32(intclk_reg, &rm_penalty);
	cold_end();
	pnes->valid_flags = 0;
}

static bool write_cc_end(const instruction_t *p, jit_chain_ctx_t *ctx)
{
	u8 rflags = p->org_op->rflags;
	mnem_t mnem = p->org_op->mnem;
	bool in_host = (0 != (pnes->valid_flags & rflags));
	u8 cc;

	if((rflags & PNES_FLAG_C) && (pnes->valid_flags & VALID_NOT_C))
	{
		mnem = (mnem_bcc == mnem) ? mnem_bcs : mnem_bcc;
		in_host = true;
	}

	if(!in_host)
	{
		// cmp byte [flag], 0: taken on a clear flag is je
		rm_operand_t rm;
		bool on_clear;

		if(rflags & PNES_FLAG_C)
		{
			set_rm_bd(rm, pnes_reg, pnes_off(C));
			on_clear = (mnem_bcc == mnem);
		}
		else if(rflags & PNES_FLAG_Z)
		{
			set_rm_bd(rm, pnes_reg, pnes_off(Z));
			on_clear = (mnem_bne == mnem);
		}
		else if(rflags & PNES_FLAG_V)
		{
			set_rm_bd(rm, pnes_reg, pnes_off(V));
			on_clear = (mnem_bvc == mnem);
		}
		else if(rflags & PNES_FLAG_N)
		{
			set_rm_bd(rm, pnes_reg, pnes_off(N));
			on_clear = (mnem_bpl == mnem);
		}
		else
		{
			pnes_fatal("what flag?");
		}
		emit_cmp_m8_i8(&rm, 0);
		cc = on_clear ? 0x4 : 0x5;
	}
	else
	{
		switch(mnem)
		{
			case mnem_bne: cc = 0x5; break;
			case mnem_beq: cc = 0x4; break;
			case mnem_bcc: cc = 0x3; break;
			case mnem_bcs: cc = 0x2; break;
			case mnem_bpl: cc = 0x9; break;
			case mnem_bmi: cc = 0x8; break;
			case mnem_bvc: cc = 0x1; break;
			case mnem_bvs: cc = 0x0; break;
			default: return false;
		}
	}

	// lea ecx, [intclk_reg + clocks] / cmov!cc intclk_reg, ecx: neither touches the flags
	{
		const u32 penalty = jit_branch_penalty(p);
		if(penalty)
		{
			create_rm_bd(rm_refund, intclk_reg, PNES_CPU_TO_MASTER(penalty));
			emit_lea_r32_m32(rcx, &rm_refund);
			emit_cmov_r32_r32((u8)(cc ^ 1), intclk_reg, rcx);
		}
	}

	const bool wait_loop = jit_is_wait_loop((u16)p->operand->addr, p->org_addr);
	if((p->operand->addr == p->org_addr) || wait_loop)
	{
		//
		// Conditional branch to self, or back to the head of a wait loop: taken, it leaves the JIT.
		//
		create_rm_bd(rm_fb, pnes_reg, pnes_off(jit_find_branch));
		u8 skip = 5 + (u8)len_jmp_m64(&rm_fb);

		emit_u8(0x70 + cc);
		emit_u8(skip);

		emit_mov_r32_i32(transfer_reg, p->org_addr + 2);
		emit_jmp_m64(&rm_fb);

		emit_mov_r32_i32(rax, wait_loop ? (JIT_EXIT_WAIT_LOOP | (((u32)p->org_addr) << 8)) : JIT_EXIT_INFINITE_LOOP);
		emit_mov_r32_i32(transfer_reg, p->operand->addr);
		create_rm_bd(rm_exit, pnes_reg, pnes_off(jit_exit));
		emit_jmp_m64(&rm_exit);

		return true;
	}

	const u16 taken = p->operand->addr;
	const u16 fallthrough = (u16)(p->org_addr + 2);

	if(!get_block_entrypoint(taken) && get_block_entrypoint(fallthrough))
	{
		// The fallthrough has run and the branch has not: it gets the jump that is one and not two.
		chain_exit(ctx, emit_jcc_rel32_fwd(cc ^ 1), fallthrough);
		chain_exit(ctx, emit_jmp_rel32_fwd(), taken);
	}
	else
	{
		chain_exit(ctx, emit_jcc_rel32_fwd(cc), taken);
		chain_exit(ctx, emit_jmp_rel32_fwd(), fallthrough);
		ctx->cond = true;
	}
	return true;
}

static bool write_op_push(const instruction_t *p)
{
	rm_operand_t rm_sp;
	rm_sp.base = pnes_reg;
	rm_sp.disp = pnes_off(ram); // sp_reg holds 0x100 | sp
	rm_sp.index = sp_reg;
	rm_sp.scale = 1;

	if(pnes->push_fused)
	{
		pnes->push_fused = 0;
		return true;
	}

	// One 16-bit store. From SP 0 or 1 the pushes wrap around the stack page: byte stores, behind the block.
	const instruction_t *n = p + 1;
	if((il_oper_imm == p->operand[1].type) && (op_push == n->operation) && (il_oper_imm == n->operand[1].type)
		&& p->org_op && (mnem_jsr == p->org_op->mnem) && (n->org_addr == p->org_addr)
		&& !(n->flags & (JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_BRANCH_TARGET)))
	{
		const u32 ram = pnes_off(ram);
		emit_sub_r8_i8(sp_reg, 2);
		const u32 wrap = emit_jcc_rel32_fwd(0x2); // jc

		rm_sp.disp = ram + 1;
		emit_mov_m16_i16(&rm_sp, (u16)((p->operand[1].immidiate << 8) | n->operand[1].immidiate));

		cold_begin(wrap);
		create_rm_bd(rm, sp_reg, 2);
		emit_lea_r32_m32(memory_reg, &rm);
		emit_movzx_r32_r8(memory_reg, memory_reg);
		create_rm_bid(rm_w, pnes_reg, memory_reg, ram + 0x100);
		emit_mov_m8_i8(&rm_w, p->operand[1].immidiate);
		set_rm_bd(rm, sp_reg, 1);
		emit_lea_r32_m32(memory_reg, &rm);
		emit_movzx_r32_r8(memory_reg, memory_reg);
		emit_mov_m8_i8(&rm_w, n->operand[1].immidiate);
		cold_end();

		pnes->valid_flags = 0;
		pnes->push_fused = 1;
		return true;
	}

	if(il_oper_a == p->operand[1].type)
	{
		emit_mov_m8_r8(&rm_sp, a_reg);
		if((p->opt_flags & JIT_OFLAG_FWD_PHA) && !in_cold_slow)
		{
			emit_mov_r32_r32(r10, a_reg);
			return true;
		}
	}
	else if(il_oper_imm == p->operand[1].type)
	{
		emit_mov_m8_i8(&rm_sp, p->operand[1].immidiate);
	}
	else if(il_oper_p == p->operand[1].type)
	{
		create_rm_bd(rm, pnes_reg, pnes_off(N));
		emit_mov_r8_m8(clobber0_reg, &rm);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov bit up if set
		set_rm_bd(rm, pnes_reg, pnes_off(V));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_shl_r8_i8(clobber0_reg, 3);
		set_rm_bd(rm, pnes_reg, pnes_off(D));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_or_r8_i8(clobber0_reg, 0x06);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov all bit up if set
		set_rm_bd(rm, pnes_reg, pnes_off(I));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov all bit up if set
		set_rm_bd(rm, pnes_reg, pnes_off(Z));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov all bit up if set
		set_rm_bd(rm, pnes_reg, pnes_off(C));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_mov_m8_r8(&rm_sp, clobber0_reg);

		pnes->valid_flags = 0;
	}
	else
	{
		pnes_fatal("Implement?");
	}

	emit_dec_r8(sp_reg);
	pnes->valid_flags &= VALID_ANY_C; // All but CF invalidated by the x64 dec
	return true;
}

static bool write_op_pop(const instruction_t *p)
{
	rm_operand_t rm_sp;
	rm_sp.base = pnes_reg;
	rm_sp.disp = pnes_off(ram); // sp_reg holds 0x100 | sp
	rm_sp.index = sp_reg;
	rm_sp.scale = 1;

	if((p->opt_flags & JIT_OFLAG_FWD_PLA) && !in_cold_slow && (il_oper_a == p->operand[0].type))
	{
		emit_mov_r32_r32(a_reg, r10);
		pnes->valid_flags &= VALID_ANY_C;
		reg_commit_flags(a_reg, p->commit_flags);
		return true;
	}

	emit_inc_r8(sp_reg);
	pnes->valid_flags &= VALID_ANY_C; // All but CF invalidated by the x64 inc

	if(il_oper_a == p->operand[0].type)
	{
		emit_movzx_r32_m8(a_reg, &rm_sp);
		reg_commit_flags(a_reg, p->commit_flags);
	}
	else if(il_oper_p == p->operand[0].type)
	{
		rm_operand_t rm;
		rm.base = clobber0_reg;
		rm.index = clobber1_reg;
		rm.scale = 8;
		rm.disp = 0;

		emit_mov_r64_i64(clobber0_reg, (uintptr_t)plp_to_pnes);
		emit_movzx_r32_m8(clobber1_reg, &rm_sp);
		emit_mov_r64_m64(clobber0_reg, &rm);
		set_rm_bd(rm, pnes_reg, pnes_off(C)); // C is first flag
		emit_mov_m64_r64(&rm, clobber0_reg);

		pnes->valid_flags = 0; // nah
	}
	else
	{
		pnes_fatal("Implement more pops");
	}

	return true;
}

static bool write_op_jmp(const instruction_t *p, jit_chain_ctx_t *ctx)
{
	const il_operand_t * const dst = p->operand;

	if(il_oper_jmp_ind == dst->type)
	{
		u16 addr = dst->addr;
		const page_info_t * const pg = pnes->page_table + pnes_page_idx(addr);

		if(pg->flags & PAGE_FLAG_IO_READ)
		{
			pnes_fatal("Solve this!");
		}

		if(!pg->data)
		{
			pnes_fatal("JMP (ind) through a page without data");
		}

		emit_mov_r64_i64(memory_reg, (uptr)(pg->data + pnes_page_off(addr)));
		create_rm_b(rm, memory_reg);

		const bool wraps = (((addr + 1) & 0xFF00) != (addr & 0xFF00));
		if(wraps || stored_recently(p, addr))
		{
			// JMP (ind): the pointer at $xxFF takes its high byte from $xx00.
			create_rm_bd(rm_hi, memory_reg, wraps ? (u32)-0xFF : 1);
			emit_load_bytes(transfer_reg, &rm, &rm_hi);
		}
		else
		{
			emit_movzx_r32_m16(transfer_reg, &rm);
		}

		emit_dispatch_jmp();
	}
	else if(il_oper_jmp == dst->type)
	{
		if(p->flags & JIT_IFLAG_NO_CHAIN)
		{
			emit_mov_r32_i32(transfer_reg, dst->addr);
			create_rm_bd(rm, pnes_reg, pnes_off(jit_find_branch));
			emit_jmp_m64(&rm);
		}
		else
		{
			chain_exit(ctx, emit_jmp_rel32_fwd(), dst->addr);
		}
	}
	else
	{
		pnes_fatal("What is this jump doing here...?");
	}

	return true;
}

static bool write_op_drop(const instruction_t *p)
{
	if(p->host_flags)
	{
		// The branch behind it reads the host flags: lea / mov keep them and preserve sp_reg's 0x100 bit.
		create_rm_bd(rm, sp_reg, p->operand[1].immidiate);
		emit_lea_r32_m32(memory_reg, &rm);
		emit_mov_r8_r8(sp_reg, memory_reg);
	}
	else
	{
		emit_add_r8_i8(sp_reg, p->operand[1].immidiate);
		pnes->valid_flags = 0;
	}
	return true;
}

static bool write_op_ret(const block_t *b, const instruction_t *p, jit_chain_ctx_t *ctx)
{
	const il_operand_t * const dst = p->operand;

	// One 16-bit read. From SP $FE or $FF the pulls wrap around the stack page: byte reads, behind the block.
	const u32 ram = pnes_off(ram);
	emit_add_r8_i8(sp_reg, 2);
	const u32 wrap = emit_jcc_rel32_fwd(0x2); // jc

	create_rm_bid(rm, pnes_reg, sp_reg, ram - 1);
	emit_movzx_r32_m16(transfer_reg, &rm);

	cold_begin(wrap);
	set_rm_bd(rm, sp_reg, (u32)-1);
	emit_lea_r32_m32(memory_reg, &rm);
	emit_movzx_r32_r8(memory_reg, memory_reg);
	set_rm_bid(rm, pnes_reg, memory_reg, ram + 0x100);
	emit_movzx_r32_m8(transfer_reg, &rm);
	set_rm_bid(rm, pnes_reg, sp_reg, ram);
	emit_movzx_r32_m8(clobber0_reg, &rm);
	emit_shl_r32_i8(clobber0_reg, 8);
	emit_or_r32_r32(transfer_reg, clobber0_reg);
	cold_end();

	pnes->valid_flags = 0;

	pnes_trap_assert(il_oper_imm == dst->type, "Must include ret-displacement.");
	pnes_trap_assert(dst->immidiate <= 1, "Why?");

	// RTS returns to the address after the one it pulls: 0x10000 has a slot in the entry table.
	// cmp edx, expected - 1; je <expected block>
	//
	if(1 == dst->immidiate)
	{
		const instruction_t *jsr = NULL;
		u32 closed = 0;
		for(const instruction_t *it = p - 1; it >= b->instr; --it)
		{
			if(op_drop == it->operation)
			{
				++closed;
			}
			else if(it->org_op && (mnem_jsr == it->org_op->mnem) && !(it->flags & JIT_IFLAG_COMPOSITE))
			{
				if(!closed)
				{
					jsr = it;
					break;
				}
				--closed;
			}
		}

		if(jsr)
		{
			emit_cmp_r32_i32(transfer_reg, (u32)(jsr->org_addr + 2));
			chain_exit(ctx, emit_jcc_rel32_fwd(0x4), (u16)(jsr->org_addr + 3)); // je
		}

		emit_inc_r32(transfer_reg);
	}

	emit_dispatch_jmp();
	return true;
}

// V = bit 6, N = bit 7, Z = (A & operand) == 0. The flag the next branch reads from host comes last.
static void emit_bit_flags_from_al(void)
{
	rm_operand_t rm_flag;
	u8 store = pnes->hack_commit_flags;
	u8 host = pnes->bit_host_flags & (PNES_FLAG_N | PNES_FLAG_Z);
	bool n_last = (0 != (host & PNES_FLAG_N));

	pnes->valid_flags = 0;

	if(store & PNES_FLAG_V)
	{
		emit_test_r8_i8(rax, 0x40);
		set_rm_bd(rm_flag, pnes_reg, pnes_off(V));
		emit_setnz_m8(&rm_flag);
	}

	if(!n_last && ((store | host) & PNES_FLAG_N))
	{
		emit_test_r8_r8(rax, rax);
		if(store & PNES_FLAG_N)
		{
			set_rm_bd(rm_flag, pnes_reg, pnes_off(N));
			emit_sets_m8(&rm_flag);
		}
	}

	if((store | host) & PNES_FLAG_Z)
	{
		emit_test_r8_r8(rax, a_reg);
		if(store & PNES_FLAG_Z)
		{
			set_rm_bd(rm_flag, pnes_reg, pnes_off(Z));
			emit_setz_m8(&rm_flag);
		}
		pnes->valid_flags = PNES_FLAG_Z; // SF is bit 7 of A & operand, not N
	}

	if(n_last)
	{
		emit_test_r8_r8(rax, rax);
		if(store & PNES_FLAG_N)
		{
			set_rm_bd(rm_flag, pnes_reg, pnes_off(N));
			emit_sets_m8(&rm_flag);
		}
		pnes->valid_flags = PNES_FLAG_N; // ZF is operand == 0, not Z
	}
}

static void do_bit_io(const instruction_t *inst, u8 arg)
{
	(void)arg;
	(void)inst;

	emit_bit_flags_from_al();
}

static void do_bit(u8 reg, const rm_operand_t *rm)
{
	pnes_trap_assert(a_reg == reg, "must be a??");

	if((pnes->hack_commit_flags | pnes->bit_host_flags) & (PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z))
	{
		emit_mov_r8_m8(rax, rm);
	}
	emit_bit_flags_from_al();
}

static bool write_op_bit(instruction_t *p)
{
	pnes->hack_commit_flags = p->commit_flags;
	p->commit_flags = 0;

	pnes->bit_host_flags = pnes->host_flags;
	pnes->host_flags = 0;
	bool rc = emit_memory_operation(p, p->operand + 1, do_bit, 0, do_bit_io, a_reg, no_flag_update);
	pnes->host_flags = pnes->bit_host_flags;
	pnes->bit_host_flags = 0;
	return rc;
}

static bool write_op_inf(const instruction_t *p)
{
	pnes_trap_assert(p->operand[0].type == il_oper_jmp, "Next exit method???");

	// JMP to itself, or back to the head of a wait loop.
	const bool wait_loop = (p->operand[0].addr != p->org_addr);
	emit_mov_r32_i32(rax, wait_loop ? (JIT_EXIT_WAIT_LOOP | (((u32)p->org_addr) << 8)) : JIT_EXIT_INFINITE_LOOP);
	emit_mov_r32_i32(transfer_reg, p->operand[0].addr);
	create_rm_bd(rm, pnes_reg, pnes_off(jit_exit));
	emit_jmp_m64(&rm);

	return true;
}

static bool write_op_cycles(const instruction_t *p)
{
	const il_operand_t *operand = (p->operand + 0);
	
	if(il_oper_clocks != operand->type)
	{
		pnes_fatal("Broken operand type clocks\n");
	}

	u32 clocks = PNES_CPU_TO_MASTER(operand->value);

	if((op_ccycles == p->operation) && (p->opt_flags & JIT_OFLAG_HOIST_LOOP) && !in_cold_slow)
	{
		create_rm_bd(rm, intclk_reg, (clocks ^ 0xFFFFFFFF) + 1);
		emit_lea_r32_m32(intclk_reg, &rm);
		return true;
	}

	if(op_ccycles == p->operation)
	{
		emit_sub_r32_i32(intclk_reg, clocks);
		pnes->valid_flags = 0;
		if(operand[1].value)
		{
			emit_cmp_r32_i32(intclk_reg, PNES_CPU_TO_MASTER(operand[1].value));
		}

		if(in_cold_slow)
		{
			const u32 ok_site = emit_jcc_rel8_fwd(0xF); // jg
			emit_add_r32_i32(intclk_reg, clocks);
			emit_mov_r32_i32(transfer_reg, p->org_addr);
			create_rm_bd(rm, pnes_reg, pnes_off(jit_exit_int_reason));
			emit_jmp_m64(&rm);
			patch_rel8_here(ok_site);
			return true;
		}

		// The exit does not come back.
		cold_begin(emit_jcc_rel32_fwd(0xE)); // jle
		emit_add_r32_i32(intclk_reg, clocks);
		emit_mov_r32_i32(transfer_reg, p->org_addr);
		create_rm_bd(rm, pnes_reg, pnes_off(jit_exit_int_reason));
		emit_jmp_m64(&rm);
		cold_swap();
	}
	else
	{
		create_rm_bd(rm, intclk_reg, (clocks ^ 0xFFFFFFFF) + 1);
		emit_lea_r32_m32(intclk_reg, &rm);
	}

	return true;
}

#ifdef PNES_STATS
static u32 stats_segment_instructions(const block_t *b, u32 i)
{
	u32 n = 0;
	for(u32 k = i + 1; k < b->num_instr; ++k)
	{
		const instruction_t *q = b->instr + k;
		if((op_cycles == q->operation) || (op_ccycles == q->operation))
		{
			break;
		}
		if(q->org_op && !(q->flags & JIT_IFLAG_COMPOSITE))
		{
			++n;
		}
	}
	return n;
}

static void emit_stats_counter(u64 *counter)
{
	rm_operand_t rm;

	if(!counter)
	{
		return;
	}

	emit_mov_r64_i64(rax, (u64)(uptr)counter);
	set_rm_b(rm, rax);
	emit_mov_r64_m64(rcx, &rm);
	set_rm_bd(rm, rcx, 1);
	emit_lea_r64_m64(rcx, &rm);
	set_rm_b(rm, rax);
	emit_mov_m64_r64(&rm, rcx);
}

static void emit_stats_segment(const block_t *b, u32 i)
{
	const instruction_t *p = b->instr + i;

	if(!pnes_stats || !pnes_stats->emit_counters)
	{
		return;
	}
	u8 kind = (0 == i)
		? PNES_STATS_SITE_BLOCK
		: ((op_ccycles == p->operation) ? PNES_STATS_SITE_LOOP : PNES_STATS_SITE_TAIL);

	emit_stats_counter(pnes_stats_new_site(p->org_addr, kind, stats_segment_instructions(b, i)));
}
#endif

const instruction_t *get_target_instruction(const block_t *b, u16 addr, u16 ctx)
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

typedef struct jit_fwd_ctx
{
	struct { u32 site; const instruction_t *to; bool is_short; } sites[JIT_MAX_FWD_BRANCHES];
	u32 num_sites;
}
jit_fwd_ctx_t;

static u32 emit_jcc_rel32_fwd(u8 cc);
static void patch_rel32_here(u32 site);

static bool fwd_fits_rel8(const instruction_t *p, const instruction_t *to)
{
#ifdef PNES_STATS
	(void)p;
	(void)to;
	return false;
#else
	if(pnes->jit_exact_timing)
	{
		return false;
	}
	u32 est = 0;
	for(const instruction_t *q = p + 1; q < to; ++q)
	{
		if(q->flags & JIT_IFLAG_DONT_ASSEMBLE)
		{
			continue;
		}
		switch(q->operation)
		{
			case op_nop:
				break;
			case op_cycles:
				est += 7;
				break;
			case op_ccycles:
				return false;
			case op_drop:
			case op_cflag:
			case op_sflag:
			case op_jcc:
				est += 12;
				break;
			case op_push:
			case op_pop:
				if((il_oper_p == q->operand[0].type) || (il_oper_p == q->operand[1].type))
				{
					return false;
				}
				est += 22;
				break;
			default:
				if(q->org_op)
				{
					const oper_t oper = q->org_op->oper;
					if((oper_ind_x == oper) || (oper_ind_y == oper))
					{
						return false;
					}
					if((il_oper_mem == q->operand[0].type) || (il_oper_mem == q->operand[1].type))
					{
						const u16 addr = (il_oper_mem == q->operand[0].type) ? q->operand[0].addr : q->operand[1].addr;
						if((addr >= 0x2000) && (addr < 0x6000))
						{
							return false;
						}
					}
				}
				est += 28;
				break;
		}
		if(est > 112)
		{
			return false;
		}
	}
	return true;
#endif
}

static bool resolve_fwd_branches(jit_fwd_ctx_t *fwd, const instruction_t *p)
{
	bool any = false;
	for(u32 f = 0; f < fwd->num_sites;)
	{
		if(fwd->sites[f].to != p)
		{
			++f;
			continue;
		}
		if(fwd->sites[f].is_short)
		{
			patch_rel8_here(fwd->sites[f].site);
		}
		else
		{
			patch_rel32_here(fwd->sites[f].site);
		}
		fwd->sites[f] = fwd->sites[--fwd->num_sites];
		any = true;
	}
	return any;
}

static bool write_op_jcc(const block_t *b, const instruction_t *p, jit_fwd_ctx_t *fwd)
{
	const instruction_t *to = get_target_instruction(b, p->operand[0].addr, p->ctx);
	if(!to)
	{
		pnes_fatal("Branch target is not in the block!?\n");
	}

	u8 rflags = p->org_op->rflags & (PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C);
	mnem_t mnem = p->org_op->mnem;
	bool in_host = (rflags == (pnes->valid_flags & rflags));

	if((rflags & PNES_FLAG_C) && (pnes->valid_flags & VALID_NOT_C))
	{
		mnem = (mnem_bcc == mnem) ? mnem_bcs : mnem_bcc;
		in_host = true;
	}

	if(to > p)
	{
		u8 cc;
		if(in_host)
		{
			switch(mnem)
			{
				case mnem_bne: cc = 0x5; break; // jnz
				case mnem_beq: cc = 0x4; break; // jz
				case mnem_bcc: cc = 0x3; break; // jnc
				case mnem_bcs: cc = 0x2; break; // jc
				case mnem_bpl: cc = 0x9; break; // jns
				case mnem_bmi: cc = 0x8; break; // js
				case mnem_bvc: cc = 0x1; break; // jno
				case mnem_bvs: cc = 0x0; break; // jo
				default:
					pnes_fatal("What kind of jump is this...?\n");
			}
		}
		else
		{
			u32 flag_off;
			switch(mnem)
			{
				case mnem_bne: flag_off = pnes_off(Z); cc = 0x4; break;
				case mnem_beq: flag_off = pnes_off(Z); cc = 0x5; break;
				case mnem_bcc: flag_off = pnes_off(C); cc = 0x4; break;
				case mnem_bcs: flag_off = pnes_off(C); cc = 0x5; break;
				case mnem_bpl: flag_off = pnes_off(N); cc = 0x4; break;
				case mnem_bmi: flag_off = pnes_off(N); cc = 0x5; break;
				case mnem_bvc: flag_off = pnes_off(V); cc = 0x4; break;
				case mnem_bvs: flag_off = pnes_off(V); cc = 0x5; break;
				default:
					pnes_fatal("What kind of jump is this...?\n");
			}
			create_rm_bd(rm, pnes_reg, flag_off);
			emit_cmp_m8_i8(&rm, 0);
			pnes->valid_flags = 0;
		}

		pnes_trap_assert(fwd->num_sites < JIT_MAX_FWD_BRANCHES, "Too many forward branches\n");
		const bool use_short = fwd_fits_rel8(p, to);
		fwd->sites[fwd->num_sites].site = use_short ? emit_jcc_rel8_fwd(cc) : emit_jcc_rel32_fwd(cc);
		fwd->sites[fwd->num_sites].to = to;
		fwd->sites[fwd->num_sites].is_short = use_short;
		++fwd->num_sites;
		return true;
	}

	if(in_host)
	{
		switch(mnem)
		{
			case mnem_bne: emit_rel_jnz(p->emit_offset, to->emit_offset);	break;
			case mnem_beq: emit_rel_jz(p->emit_offset, to->emit_offset);	break;
			case mnem_bcc: emit_rel_jnc(p->emit_offset, to->emit_offset);	break;
			case mnem_bcs: emit_rel_jc(p->emit_offset, to->emit_offset);	break;
			case mnem_bpl: emit_rel_jns(p->emit_offset, to->emit_offset);	break;
			case mnem_bmi: emit_rel_js(p->emit_offset, to->emit_offset);	break;
			case mnem_bvc: emit_rel_jno(p->emit_offset, to->emit_offset);	break;
			case mnem_bvs: emit_rel_jo(p->emit_offset, to->emit_offset);	break;
			default:
				pnes_fatal("What kind of jump is this...?\n");
		}
		if((p > b->instr) && ((p - 1)->opt_flags & JIT_OFLAG_DEC32_BPL))
		{
			const u8 reg = to_x64reg((p - 1)->operand[0].type);
			emit_movzx_r32_r8(reg, reg);
		}
		return true;
	}

	// Host flags are stale: test the flag byte in memory.
	u32 flag_off;
	bool taken_if_set;
	switch(mnem)
	{
		case mnem_bne: flag_off = pnes_off(Z); taken_if_set = false; break;
		case mnem_beq: flag_off = pnes_off(Z); taken_if_set = true;  break;
		case mnem_bcc: flag_off = pnes_off(C); taken_if_set = false; break;
		case mnem_bcs: flag_off = pnes_off(C); taken_if_set = true;  break;
		case mnem_bpl: flag_off = pnes_off(N); taken_if_set = false; break;
		case mnem_bmi: flag_off = pnes_off(N); taken_if_set = true;  break;
		case mnem_bvc: flag_off = pnes_off(V); taken_if_set = false; break;
		case mnem_bvs: flag_off = pnes_off(V); taken_if_set = true;  break;
		default:
			pnes_fatal("What kind of jump is this...?\n");
	}

	create_rm_bd(rm, pnes_reg, flag_off);
	emit_cmp_m8_i8(&rm, 0);
	if(taken_if_set)
	{
		emit_rel_jnz(emit_current_offset(), to->emit_offset);
	}
	else
	{
		emit_rel_jz(emit_current_offset(), to->emit_offset);
	}
	if((p > b->instr) && ((p - 1)->opt_flags & JIT_OFLAG_DEC32_BPL))
	{
		const u8 reg = to_x64reg((p - 1)->operand[0].type);
		emit_movzx_r32_r8(reg, reg);
	}
	pnes->valid_flags = 0;
	return true;
}

// Store loop: L: STA $0200,Y / INY x4 / BNE L gets a lean version in front of the normal loop:
//     L: mov [base + idx], v / add idx, k / [cmp idx, m] / jcc L
// TODO: rep stosb / SSE for longer stride 1 loops, copy loops.
//
#define MEMSET_MAX_STORES 4

typedef struct memset_loop
{
	u32 head;
	u32 jcc;
	const instruction_t *writer;
	il_oper_type_t index;
	u8 step;
	u8 cmp_imm;
	bool has_cmp;
	u8 cc_continue;
	u32 seg_clocks;
	u32 num_stores;
	const instruction_t *stores[MEMSET_MAX_STORES];
}
memset_loop_t;

static bool memset_window(u32 addr, u32 *pnes_off)
{
	const u64 bad = PAGE_FLAG_IO_READ | PAGE_FLAG_IO_WRITE;
	const u32 last = addr + 0xFF;

	if(last > 0xFFFF)
	{
		return false;
	}

	const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
	const page_info_t *pg2 = pnes->page_table + pnes_page_idx(last);

	if(!(pg->flags & PAGE_FLAG_FIXED) || (pg->flags & bad) || !pg->data)
	{
		return false;
	}
	if((pg2 != pg)
	&& (!(pg2->flags & PAGE_FLAG_FIXED) || (pg2->flags & bad) || (pg2->data != (pg->data + PAGE_SIZE))))
	{
		return false;
	}

	if(pnes_off)
	{
		*pnes_off = pnes_ptr_off(pg->data + pnes_page_off(addr));
	}
	return true;
}

static bool find_memset_loop(const block_t *b, u32 j, memset_loop_t *m)
{
	const instruction_t *jcc = b->instr + j;
	const instruction_t *add = NULL;
	const instruction_t *cmp = NULL;
	bool has_ind_y = false;
	bool touches_zp = false;
	u32 t;

	for(t = 0; t < j; ++t)
	{
		if((b->instr[t].org_addr == jcc->operand[0].addr) && (b->instr[t].ctx == jcc->ctx))
		{
			break;
		}
	}
	if((t >= j) || (op_ccycles != b->instr[t].operation))
	{
		return false;
	}

	memset(m, 0, sizeof(*m));
	m->head = t;
	m->jcc = j;
	m->index = il_oper_none;
	m->seg_clocks = PNES_CPU_TO_MASTER(b->instr[t].operand[0].value);

	for(u32 k = t + 1; k < j; ++k)
	{
		const instruction_t *q = b->instr + k;

		if(q->flags & JIT_IFLAG_DONT_ASSEMBLE)
		{
			continue;
		}
		if((k > (t + 1)) && (q->flags & JIT_IFLAG_BRANCH_TARGET))
		{
			return false;
		}

		switch(q->operation)
		{
			case op_store:
			{
				il_oper_type_t si;

				if(add || (il_oper_mem != q->operand[0].type) || !is_gpr(q->operand[1].type)
				|| (m->num_stores >= MEMSET_MAX_STORES))
				{
					return false;
				}

				switch(q->org_op->oper)
				{
					case oper_abs_x:
					case oper_zpg_x:
						si = il_oper_x;
						break;
					case oper_abs_y:
					case oper_zpg_y:
					case oper_ind_y:
						si = il_oper_y;
						break;
					default:
						return false;
				}

				if(((il_oper_none != m->index) && (si != m->index)) || (q->operand[1].type == si))
				{
					return false;
				}
				m->index = si;

				if(oper_ind_y == q->org_op->oper)
				{
					if(has_ind_y || (0xFF == (q->operand[0].addr & 0xFF)))
					{
						return false;
					}
					has_ind_y = true;
				}
				else if((oper_zpg_x == q->org_op->oper) || (oper_zpg_y == q->org_op->oper))
				{
					touches_zp = true;
				}
				else
				{
					if(!memset_window(q->operand[0].addr, NULL))
					{
						return false;
					}
					if(q->operand[0].addr < 0x100)
					{
						touches_zp = true;
					}
				}

				m->stores[m->num_stores++] = q;
			}
			break;

			case op_add:
				if(add || !m->num_stores || (q->operand[0].type != m->index)
				|| (il_oper_imm != q->operand[1].type) || (0 == q->operand[1].immidiate))
				{
					return false;
				}
				add = q;
				break;

			case op_cmp:
				if(!add || cmp || (q->operand[0].type != m->index) || (il_oper_imm != q->operand[1].type))
				{
					return false;
				}
				cmp = q;
				break;

			default:
				return false;
		}
	}

	// A store into zero page could change the (zp),Y pointer.
	if(!add || (has_ind_y && touches_zp))
	{
		return false;
	}

	switch(jcc->org_op->mnem)
	{
		case mnem_bne: m->cc_continue = 0x5; break; // jne
		case mnem_beq: m->cc_continue = 0x4; break; // je
		case mnem_bpl: m->cc_continue = 0x9; break; // jns
		case mnem_bmi: m->cc_continue = 0x8; break; // js
		case mnem_bcc: if(!cmp) return false; m->cc_continue = 0x2; break; // jb:  idx < imm (C = 0)
		case mnem_bcs: if(!cmp) return false; m->cc_continue = 0x3; break; // jae: idx >= imm (C = 1)
		default:
			return false;
	}

	m->writer = cmp ? cmp : add;
	m->step = add->operand[1].immidiate;
	m->has_cmp = (NULL != cmp);
	m->cmp_imm = cmp ? cmp->operand[1].immidiate : 0;
	return true;
}

static u32 emit_jcc_rel32_fwd(u8 cc)
{
	emit_u8(0x0F);
	emit_u8(0x80 | cc);
	u32 site = emit_current_offset();
	emit_u32(0);
	return site;
}

static u32 emit_jmp_rel32_fwd(void)
{
	emit_u8(0xE9);
	u32 site = emit_current_offset();
	emit_u32(0);
	return site;
}

static void patch_rel32_here(u32 site)
{
	s32 rel = (s32)(emit_current_offset() - (site + 4));
	memcpy(pnes->emitter.code + site, &rel, 4);
}

static u32 emit_jcc_rel8_fwd(u8 cc)
{
	emit_u8((u8)(0x70 | cc));
	u32 site = emit_current_offset();
	emit_u8(0);
	return site;
}

static u32 emit_jmp_rel8_fwd(void)
{
	emit_u8(0xEB);
	u32 site = emit_current_offset();
	emit_u8(0);
	return site;
}

static void patch_rel8_here(u32 site)
{
	s32 rel = (s32)(emit_current_offset() - (site + 1));
	pnes_trap_assert((rel >= -128) && (rel <= 127), "rel8 branch out of range (%d)\n", rel);
	pnes->emitter.code[site] = (u8)(s8)rel;
}

static void emit_sub_r32_r32(u8 dst, u8 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x29, src, &rm, 0, 0);
}

static void emit_cmp_r32_r32(u8 dst, u8 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x39, src, &rm, 0, 0);
}

static void emit_neg_r64(u8 dst)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xF7, 3, &rm, 0, EMIT_OPERAND_64 | EMIT_USE_GROUP);
}

static void emit_add_r64_i8(u8 dst, u8 imm)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x83, 0, &rm, imm, EMIT_OPERAND_64 | EMIT_USE_GROUP | EMIT_IMM8);
}

static void emit_cmp_r64_i8(u8 dst, u8 imm)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x83, 7, &rm, imm, EMIT_OPERAND_64 | EMIT_USE_GROUP | EMIT_IMM8);
}

static void emit_test_r64_r64(u8 dst, u8 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x85, src, &rm, 0, EMIT_OPERAND_64);
}

static void emit_imul_r64_r64(u8 dst, u8 src)
{
	create_rm_b(rm, src);
	emit_enc_op(0xAF, dst, &rm, 0, EMIT_OPERAND_64 | EMIT_OP_EXT);
}

static void emit_imul_r32_r32_i32(u8 dst, u8 src, u32 imm)
{
	create_rm_b(rm, src);
	emit_enc_op(0x69, dst, &rm, imm, EMIT_IMM32);
}

static bool emit_memset_fast(const memset_loop_t *m, u32 *normal_sites, u32 *num_normal, u32 *after_site)
{
	if((1 != m->num_stores) || m->has_cmp || (0x5 != m->cc_continue)
	|| ((1 != m->step) && (4 != m->step)))
	{
		return false;
	}
	const instruction_t *q = m->stores[0];
	const oper_t oper = q->org_op->oper;
	if((oper_zpg_x == oper) || (oper_zpg_y == oper))
	{
		return false;
	}

	rm_operand_t rm;
	const u8 idx = to_x64reg(m->index);
	const u8 val = to_x64reg(q->operand[1].type);

	if(4 == m->step)
	{
		emit_test_r8_i8(idx, 3);
		normal_sites[(*num_normal)++] = emit_jcc_rel32_fwd(0x5); // jnz -> misaligned
	}

	// eax = 256 - idx (4..256 or 1..256), ecx = iters * seg_clocks
	emit_mov_r32_i32(rax, 256);
	emit_sub_r32_r32(rax, idx);
	emit_mov_r32_r32(rcx, rax);
	if(4 == m->step)
	{
		emit_shr_r32_i8(rcx, 2);
	}
	emit_imul_r32_r32_i32(rcx, rcx, m->seg_clocks);
	emit_cmp_r32_r32(intclk_reg, rcx);
	normal_sites[(*num_normal)++] = emit_jcc_rel32_fwd(0xE); // jle -> interrupt during loop
	emit_sub_r32_r32(intclk_reg, rcx);

	// rdx = base + 0x100, rax = idx - 0x100 (negative: -256 .. -step)
	if(oper_ind_y == oper)
	{
		set_rm_bd(rm, transfer_reg, 0x100);
		emit_lea_r64_m64(transfer_reg, &rm);
	}
	else
	{
		u32 off = 0;
		memset_window(q->operand[0].addr, &off);
		set_rm_bd(rm, pnes_reg, off + 0x100);
		emit_lea_r64_m64(transfer_reg, &rm);
	}
	emit_neg_r64(rax);

	if(4 == m->step)
	{
		// 4x unrolled stride-4 fill (e.g. OAM Y clear)
		emit_cmp_r64_i8(rax, (u8)(s8)-16);
		const u32 to_tail = emit_jcc_rel8_fwd(0xF); // jg
		const u32 loop4 = emit_current_offset();
		set_rm_bid(rm, transfer_reg, rax, 0);
		emit_mov_m8_r8(&rm, val);
		set_rm_bid(rm, transfer_reg, rax, 4);
		emit_mov_m8_r8(&rm, val);
		set_rm_bid(rm, transfer_reg, rax, 8);
		emit_mov_m8_r8(&rm, val);
		set_rm_bid(rm, transfer_reg, rax, 12);
		emit_mov_m8_r8(&rm, val);
		emit_add_r64_i8(rax, 16);
		emit_cmp_r64_i8(rax, (u8)(s8)-16);
		emit_rel_jle(emit_current_offset(), loop4);

		patch_rel8_here(to_tail);
		emit_test_r64_r64(rax, rax);
		const u32 to_done = emit_jcc_rel8_fwd(0x4); // jz
		const u32 loop1 = emit_current_offset();
		set_rm_bid(rm, transfer_reg, rax, 0);
		emit_mov_m8_r8(&rm, val);
		emit_add_r64_i8(rax, 4);
		emit_rel_jnz(emit_current_offset(), loop1);
		patch_rel8_here(to_done);
	}
	else
	{
		// 8-byte wide stride-1 fill + byte tail
		emit_movzx_r32_r8(rcx, val);
		emit_mov_r64_i64(r11, 0x0101010101010101ULL);
		emit_imul_r64_r64(rcx, r11);
		emit_cmp_r64_i8(rax, (u8)(s8)-8);
		const u32 to_tail = emit_jcc_rel8_fwd(0xF); // jg
		const u32 loop8 = emit_current_offset();
		set_rm_bid(rm, transfer_reg, rax, 0);
		emit_mov_m64_r64(&rm, rcx);
		emit_add_r64_i8(rax, 8);
		emit_cmp_r64_i8(rax, (u8)(s8)-8);
		emit_rel_jle(emit_current_offset(), loop8);

		patch_rel8_here(to_tail);
		emit_test_r64_r64(rax, rax);
		const u32 to_done = emit_jcc_rel8_fwd(0x4); // jz
		const u32 loop1 = emit_current_offset();
		set_rm_bid(rm, transfer_reg, rax, 0);
		emit_mov_m8_r8(&rm, val);
		emit_add_r64_i8(rax, 1);
		emit_rel_jnz(emit_current_offset(), loop1);
		patch_rel8_here(to_done);
	}

	emit_xor_r32_r32(idx, idx);
	const u8 f = m->writer->commit_flags;
	if(f & PNES_FLAG_Z)
	{
		set_rm_bd(rm, pnes_reg, pnes_off(Z));
		emit_mov_m8_i8(&rm, 1);
	}
	if(f & PNES_FLAG_N)
	{
		set_rm_bd(rm, pnes_reg, pnes_off(N));
		emit_mov_m8_i8(&rm, 0);
	}
	*after_site = emit_jmp_rel32_fwd();
	return true;
}

static u32 emit_memset_loop(const memset_loop_t *m)
{
	rm_operand_t rm;
	u32 normal_sites[6];
	u32 num_normal = 0;
	const u8 idx = to_x64reg(m->index);
	const u32 ram_off = pnes_off(ram);

	pnes_logf("Memset loop at $%04X: %u stores, step %d\n",
		m->stores[0]->org_addr, m->num_stores, (s8)m->step);

	for(u32 s = 0; s < m->num_stores; ++s)
	{
		const instruction_t *q = m->stores[s];
		if(oper_ind_y == q->org_op->oper)
		{
			set_rm_bd(rm, pnes_reg, ram_off + (q->operand[0].addr & 0xFF));
			emit_movzx_r32_m16(transfer_reg, &rm);
			emit_cmp_r32_i32(transfer_reg, 0x100);
			normal_sites[num_normal++] = emit_jcc_rel32_fwd(0x2); // jb
			emit_cmp_r32_i32(transfer_reg, 0x700);
			normal_sites[num_normal++] = emit_jcc_rel32_fwd(0x7); // ja
			set_rm_bid(rm, pnes_reg, transfer_reg, ram_off);
			emit_lea_r64_m64(transfer_reg, &rm);
		}
	}

	u32 after_site = 0;
	if(emit_memset_fast(m, normal_sites, &num_normal, &after_site))
	{
		for(u32 s = 0; s < num_normal; ++s)
		{
			patch_rel32_here(normal_sites[s]);
		}
		pnes->valid_flags = 0;
		return after_site;
	}

	emit_mov_r32_i32(rcx, 256);
	u32 loop_off = emit_current_offset();

	for(u32 s = 0; s < m->num_stores; ++s)
	{
		const instruction_t *q = m->stores[s];
		const u8 val = to_x64reg(q->operand[1].type);

		switch(q->org_op->oper)
		{
			case oper_ind_y:
				set_rm_bid(rm, transfer_reg, idx, 0);
				break;
			case oper_zpg_x:
			case oper_zpg_y:
				set_rm_bd(rm, idx, (q->operand[0].addr & 0xFF));
				emit_lea_r32_m32(rax, &rm);
				emit_movzx_r32_r8(rax, rax);
				set_rm_bid(rm, pnes_reg, rax, ram_off);
				break;
			default:
			{
				u32 off = 0;
				memset_window(q->operand[0].addr, &off);
				set_rm_bid(rm, pnes_reg, idx, off);
			}
			break;
		}
		emit_mov_m8_r8(&rm, val);
	}

	emit_add_r8_i8(idx, m->step);
	if(m->has_cmp)
	{
		emit_cmp_r8_i8(idx, m->cmp_imm);
	}
	u32 exit_site = emit_jcc_rel32_fwd(m->cc_continue ^ 1);
	emit_dec_r32(rcx);
	emit_rel_jnz(emit_current_offset(), loop_off);

	// 256 iterations and still looping: hand over to the normal loop.
	create_rm_bd(rm_cap, intclk_reg, ((m->seg_clocks * 256) ^ 0xFFFFFFFF) + 1);
	emit_lea_r32_m32(intclk_reg, &rm_cap);
	normal_sites[num_normal++] = emit_jmp_rel32_fwd();

	patch_rel32_here(exit_site);
	{
		u8 f = m->writer->commit_flags;
		if(f & PNES_FLAG_Z)
		{
			set_rm_bd(rm, pnes_reg, pnes_off(Z));
			emit_setz_m8(&rm);
		}
		if(f & PNES_FLAG_N)
		{
			set_rm_bd(rm, pnes_reg, pnes_off(N));
			emit_sets_m8(&rm);
		}
		if(f & PNES_FLAG_C)
		{
			// x64 cmp borrow is the inverse of the 6502 carry
			set_rm_bd(rm, pnes_reg, pnes_off(C));
			emit_setnc_m8(&rm);
		}
	}
	emit_mov_r32_i32(rax, 257);
	emit_sub_r32_r32(rax, rcx);
	emit_imul_r32_r32_i32(rax, rax, m->seg_clocks);
	emit_sub_r32_r32(intclk_reg, rax);
	after_site = emit_jmp_rel32_fwd();

	for(u32 s = 0; s < num_normal; ++s)
	{
		patch_rel32_here(normal_sites[s]);
	}

	pnes->valid_flags = 0;
	return after_site;
}

// Pure register delay loop: L: DEX/DEY/INX/INY [NOP*]; BNE/BPL L -> O(1) clock deduction.
typedef struct delay_loop
{
	u32 head;
	u32 jcc;
	const instruction_t *writer;
	il_oper_type_t reg;
	u8 step;
	mnem_t branch;
	u32 seg_clocks;
}
delay_loop_t;

static bool find_delay_loop(const block_t *b, u32 j, delay_loop_t *d)
{
	const instruction_t *jcc = b->instr + j;
	if(!jcc->org_op || ((mnem_bne != jcc->org_op->mnem) && (mnem_bpl != jcc->org_op->mnem)))
	{
		return false;
	}
	u32 t;
	for(t = 0; t < j; ++t)
	{
		if((b->instr[t].org_addr == jcc->operand[0].addr) && (b->instr[t].ctx == jcc->ctx))
		{
			break;
		}
	}
	if((t >= j) || (op_ccycles != b->instr[t].operation))
	{
		return false;
	}

	const instruction_t *add = NULL;
	for(u32 k = t + 1; k < j; ++k)
	{
		const instruction_t *q = b->instr + k;
		if((q->flags & JIT_IFLAG_DONT_ASSEMBLE) || (op_nop == q->operation))
		{
			continue;
		}
		if((k > (t + 1)) && (q->flags & JIT_IFLAG_BRANCH_TARGET))
		{
			return false;
		}
		if((op_add == q->operation) && !add
		&& ((il_oper_x == q->operand[0].type) || (il_oper_y == q->operand[0].type))
		&& (il_oper_imm == q->operand[1].type)
		&& ((1 == q->operand[1].immidiate) || (0xFF == q->operand[1].immidiate)))
		{
			add = q;
			continue;
		}
		return false;
	}
	if(!add)
	{
		return false;
	}
	if((mnem_bpl == jcc->org_op->mnem) && (0xFF != add->operand[1].immidiate))
	{
		return false;
	}

	d->head = t;
	d->jcc = j;
	d->writer = add;
	d->reg = add->operand[0].type;
	d->step = add->operand[1].immidiate;
	d->branch = jcc->org_op->mnem;
	d->seg_clocks = PNES_CPU_TO_MASTER(b->instr[t].operand[0].value);
	return true;
}

static u32 emit_delay_loop(const delay_loop_t *d)
{
	rm_operand_t rm;
	u32 normal_sites[2];
	u32 num_normal = 0;
	const u8 reg = to_x64reg(d->reg);

	if(mnem_bpl == d->branch)
	{
		emit_cmp_r8_i8(reg, 0x80);
		normal_sites[num_normal++] = emit_jcc_rel32_fwd(0x3); // jae
		set_rm_bd(rm, reg, 1);
		emit_lea_r32_m32(rax, &rm);
	}
	else if(0xFF == d->step)
	{
		emit_mov_r32_r32(rax, reg);
		emit_mov_r32_i32(rcx, 256);
		emit_test_r8_r8(rax, rax);
		emit_cmov_r32_r32(0x4, rax, rcx); // cmovz
	}
	else
	{
		emit_mov_r32_i32(rax, 256);
		emit_sub_r32_r32(rax, reg);
	}

	emit_imul_r32_r32_i32(rax, rax, d->seg_clocks);
	emit_cmp_r32_r32(intclk_reg, rax);
	normal_sites[num_normal++] = emit_jcc_rel32_fwd(0xE); // jle
	emit_sub_r32_r32(intclk_reg, rax);

	const u8 f = d->writer->commit_flags;
	if(mnem_bpl == d->branch)
	{
		emit_mov_r32_i32(reg, 0xFF);
		if(f & PNES_FLAG_Z) { set_rm_bd(rm, pnes_reg, pnes_off(Z)); emit_mov_m8_i8(&rm, 0); }
		if(f & PNES_FLAG_N) { set_rm_bd(rm, pnes_reg, pnes_off(N)); emit_mov_m8_i8(&rm, 1); }
	}
	else
	{
		emit_xor_r32_r32(reg, reg);
		if(f & PNES_FLAG_Z) { set_rm_bd(rm, pnes_reg, pnes_off(Z)); emit_mov_m8_i8(&rm, 1); }
		if(f & PNES_FLAG_N) { set_rm_bd(rm, pnes_reg, pnes_off(N)); emit_mov_m8_i8(&rm, 0); }
	}
	const u32 after_site = emit_jmp_rel32_fwd();

	for(u32 s = 0; s < num_normal; ++s)
	{
		patch_rel32_here(normal_sites[s]);
	}
	pnes->valid_flags = 0;
	return after_site;
}

static jit_page_t *insert_jit_block(const block_t *b, u8 *alloc, u8 *ep)
{
	jit_page_t *page = jit_slot(b->bank_id, b->addr);

	pnes_trap_assert(0 == page->allocation, "JIT page already translated.");

	page->allocation = alloc;
	page->entrypoint = ep;

	if(JIT_FIXED_BANK != b->bank_id)
	{
		pnes_trap_assert(b->bank_id == pnes->jit_entry_bank, "Variant for a bank that is not mapped\n");
	}
	jit_set_entry(b->bank_id, b->addr, ep);

	return page;
}

static bool emit_single_instr(block_t *b, instruction_t *p, u32 i, jit_chain_ctx_t *chain_ctx, jit_fwd_ctx_t *fwd_ctx)
{
	bool rc = true;
	(void)i;
	switch(p->operation)
	{
		case op_ccycles:
		case op_cycles:
#ifdef PNES_STATS
			if(!in_cold_slow)
			{
				emit_stats_segment(b, i);
			}
#endif
			rc = write_op_cycles(p);
			break;
		case op_jcc:
			rc = write_op_jcc(b, p, fwd_ctx);
			break;
		case op_cflag:
			rc = write_op_set_flag(p, 0);
			break;
		case op_sflag:
			rc = write_op_set_flag(p, 1);
			break;
		case op_add:
			rc = write_op_add(p);
			break;
		case op_load:
			rc = write_op_load(p);
			break;
		case op_store:
			rc = write_op_store(p);
			break;
		case op_cmp:
			rc = write_op_cmp(p);
			break;
		case op_adc:
			rc = write_op_adc(p);
			break;
		case op_sbc:
			rc = write_op_sbc(p);
			break;
		case op_and:
			rc = write_op_and(p);
			break;
		case op_xor:
			rc = write_op_xor(p);
			break;
		case op_or:
			rc = write_op_or(p);
			break;
		case op_nop:
			rc = write_op_nop(p);
			break;
		case op_push:
			rc = write_op_push(p);
			break;
		case op_pop:
			rc = write_op_pop(p);
			break;
		case op_bit:
			rc = write_op_bit(p);
			break;
		case op_asl:
			rc = write_op_asl(p);
			break;
		case op_lsr:
			rc = write_op_lsr(p);
			break;
		case op_rol:
			rc = write_op_rol(p);
			break;
		case op_ror:
			rc = write_op_ror(p);
			break;
		case op_ret:
			rc = write_op_ret(b, p, chain_ctx);
			break;
		case op_drop:
			rc = write_op_drop(p);
			break;
		case op_jmpend:
			rc = write_op_jmp(p, chain_ctx);
			break;
		case op_ccend:
			rc = write_cc_end(p, chain_ctx);
			break;
		case op_inf:
			rc = write_op_inf(p);
			break;
		default:
			pnes_fatal("Unsupported operation: 0x%02X\n", p->operation);
	}
	return rc;
}

static void emit_hoisted_loop_cold(block_t *b, u32 head, u32 back, u32 to_slow)
{
	jit_chain_ctx_t dummy_chain = {0};
	jit_fwd_ctx_t cold_fwd = {0};
	const u32 len = (back - head) + 1;
	u32 *saved_offs = malloc(len * sizeof(*saved_offs));
	if(!saved_offs)
	{
		pnes_fatal("Out of mem (cold loop)\n");
	}
	for(u32 k = 0; k < len; ++k)
	{
		saved_offs[k] = b->instr[head + k].emit_offset;
	}

	const bool loop_host_c = (0 != (b->instr[head].opt_flags & JIT_OFLAG_LOOP_HOST_C));
	cold_begin(to_slow);
	in_cold_slow = true;
	pnes->valid_flags = 0;

	for(u32 k = head; k <= back; ++k)
	{
		instruction_t *q = b->instr + k;
		if(q->flags & JIT_IFLAG_DONT_ASSEMBLE)
		{
			continue;
		}
		if(resolve_fwd_branches(&cold_fwd, q))
		{
			pnes->valid_flags = 0;
		}
		q->emit_offset = emit_current_offset();

		const u8 orig_commit = q->commit_flags;
		const u8 orig_host = q->host_flags;
		if(loop_host_c)
		{
			q->host_flags &= (u8)~PNES_FLAG_C;
			if((op_adc == q->operation) || (op_sbc == q->operation)
			|| (op_rol == q->operation) || (op_ror == q->operation))
			{
				q->commit_flags |= PNES_FLAG_C;
			}
		}
		pnes->host_flags = q->host_flags;
		pnes->known_c = (q->flags & JIT_IFLAG_KNOWN_C0) ? 0 : ((q->flags & JIT_IFLAG_KNOWN_C1) ? 1 : -1);

		if(!emit_single_instr(b, q, k, &dummy_chain, &cold_fwd))
		{
			pnes_fatal("Unsupported operand in cold loop: 0x%02X\n", q->operation);
		}
		q->commit_flags = orig_commit;
		q->host_flags = orig_host;
		pnes->host_flags = 0;
		pnes->known_c = -1;
	}

	pnes_trap_assert(0 == cold_fwd.num_sites, "Cold loop forward branch without target\n");
	in_cold_slow = false;
	cold_end();

	for(u32 k = 0; k < len; ++k)
	{
		b->instr[head + k].emit_offset = saved_offs[k];
	}
	free(saved_offs);
}

jit_page_t *jit_assemble_block(block_t *b)
{
	u32 i;
	instruction_t *p = b->instr;

	jit_chain_ctx_t chain_ctx = {0};
	jit_fwd_ctx_t fwd_ctx = {0};

	pnes_trap_assert(0 != b->num_instr, "Nah?? Or?? Wat???");

	pnes->jit_block = b;
	emit_new_block();

	memset_loop_t memset_loops[4];
	u32 num_memset_loops = 0;
	u32 memset_after_site[4] = { 0 };
	delay_loop_t delay_loops[4];
	u32 num_delay_loops = 0;
	u32 delay_after_site[4] = { 0 };
	for(i = 0; !pnes->jit_exact_timing && (i < b->num_instr); ++i)
	{
		if(op_jcc == b->instr[i].operation)
		{
			if((num_memset_loops < pnes_countof(memset_loops)) && find_memset_loop(b, i, memset_loops + num_memset_loops))
			{
				b->instr[memset_loops[num_memset_loops].head].opt_flags &= (u8)~(JIT_OFLAG_HOIST_LOOP | JIT_OFLAG_LOOP_HOST_C | JIT_OFLAG_LOOP_NOT_C | JIT_OFLAG_LOOP_COMMIT_C);
				++num_memset_loops;
			}
			else if((num_delay_loops < pnes_countof(delay_loops)) && find_delay_loop(b, i, delay_loops + num_delay_loops))
			{
				b->instr[delay_loops[num_delay_loops].head].opt_flags &= (u8)~(JIT_OFLAG_HOIST_LOOP | JIT_OFLAG_LOOP_HOST_C | JIT_OFLAG_LOOP_NOT_C | JIT_OFLAG_LOOP_COMMIT_C);
				++num_delay_loops;
			}
		}
	}

	s32 active_hoist_head = -1;
	u32 active_hoist_to_slow = 0;

	for(i = 0; i < b->num_instr; ++i)
	{
		bool rc = true;

		exact_pending = PNES_CPU_TO_MASTER((u32)p->pending);
		exact_trust_consts = (0 == i) || (exact_trust_consts && !(p->flags & JIT_IFLAG_BRANCH_TARGET));
		exact_pc = 0;
		if(pnes->jit_exact_timing && p->org_op)
		{
			exact_pc = 0x10000 | next_pc(p);
		}

		if(p->flags & JIT_IFLAG_DONT_ASSEMBLE)
		{
			write_page_cross_penalty(p); // optimized away, but it still took its time
			++p;
			continue;
		}

		pnes->interpreted_instructions += 1;

		if(pnes->emitter.error)
		{
			pnes_fatal("Errored :((\n");
		}

		pnes->host_flags = p->host_flags;

		pnes->known_c = (p->flags & JIT_IFLAG_KNOWN_C0) ? 0 : ((p->flags & JIT_IFLAG_KNOWN_C1) ? 1 : -1);

		for(u32 l = 0; l < num_memset_loops; ++l)
		{
			if(memset_loops[l].head == i)
			{
				// Before the head's emit_offset: the back edge must not jump into the lean loop.
				memset_after_site[l] = emit_memset_loop(memset_loops + l);
			}
			else if((memset_loops[l].jcc + 1) == i)
			{
				patch_rel32_here(memset_after_site[l]);
				pnes->valid_flags = 0;
			}
		}

		for(u32 l = 0; l < num_delay_loops; ++l)
		{
			if(delay_loops[l].head == i)
			{
				delay_after_site[l] = emit_delay_loop(delay_loops + l);
			}
			else if((delay_loops[l].jcc + 1) == i)
			{
				patch_rel32_here(delay_after_site[l]);
				pnes->valid_flags = 0;
			}
		}

		if(resolve_fwd_branches(&fwd_ctx, p))
		{
			pnes->valid_flags = 0;
		}

		// Hoisted counted loop: check intclk once before loop entry (forward jumps land here).
		if((p->opt_flags & JIT_OFLAG_HOIST_LOOP) && (active_hoist_head < 0))
		{
			emit_cmp_r32_i32(intclk_reg, p->loop_max_clocks);
			active_hoist_to_slow = emit_jcc_rel32_fwd(0xE); // jle -> cold slow loop
			active_hoist_head = (s32)i;
			pnes->valid_flags = 0;
			if(p->opt_flags & JIT_OFLAG_LOOP_HOST_C)
			{
				create_rm_bd(rm_c, pnes_reg, pnes_off(C));
				if(p->opt_flags & JIT_OFLAG_LOOP_NOT_C)
				{
					emit_cmp_m8_i8(&rm_c, 1);
					pnes->valid_flags = VALID_NOT_C;
				}
				else
				{
					emit_mov_r8_m8(clobber1_reg, &rm_c);
					emit_shr_r8_i8(clobber1_reg, 1);
					pnes->valid_flags = PNES_FLAG_C;
				}
			}
		}

		p->emit_offset = emit_current_offset();
		write_page_cross_penalty(p);

		rc = emit_single_instr(b, p, i, &chain_ctx, &fwd_ctx);
		if(!rc)
		{
			pnes_fatal("Unsupported operand: 0x%02X\n", p->operation);
		}

		const u8 in_host = (u8)(pnes->valid_flags | ((pnes->valid_flags & VALID_NOT_C) ? PNES_FLAG_C : 0));
		pnes_trap_assert(p->host_flags == (in_host & p->host_flags),
			"Host flags %02X not valid after op %d at $%04X\n", p->host_flags, p->operation, p->org_addr);
		pnes->host_flags = 0;
		pnes->known_c = -1;

		// End of hoisted loop: commit C once (if live after loop), then emit cold fallback.
		if((active_hoist_head >= 0) && (b->instr[active_hoist_head].loop_back == i))
		{
			const instruction_t *hd = b->instr + active_hoist_head;
			if(hd->opt_flags & JIT_OFLAG_LOOP_COMMIT_C)
			{
				commit_vc(PNES_FLAG_C);
			}
			emit_hoisted_loop_cold(b, (u32)active_hoist_head, i, active_hoist_to_slow);
			pnes->valid_flags = 0;
			active_hoist_head = -1;
		}

		++p;
	}

	if(pnes->emitter.error)
	{
		pnes_fatal("Errored 2 :((\n");
	}
	pnes_trap_assert(0 == fwd_ctx.num_sites, "Forward branch without target\n");

	u64 code_size = 0;
	u8 *allocation = finish_block(&code_size);
	(void)code_size;

	for(u32 e = 0; e < chain_ctx.num_exits; ++e)
	{
		if(chain_ctx.exits[e].target)
		{
			pnes_logf("Chain: $%04X -> $%04X\n", b->addr, chain_ctx.exits[e].addr);
			patch_write_rel32(allocation + chain_ctx.exits[e].site, chain_ctx.exits[e].target);
		}
		else
		{
			jit_patch_site_t site;
			site.rel32 = allocation + chain_ctx.exits[e].site;
			site.addr = chain_ctx.exits[e].addr;
			site.domain = b->bank_id;
			site.after_jcc = chain_ctx.cond && (1 == e);
			add_pending_patch(&site);
		}
	}

	jit_page_t *page = insert_jit_block(b, allocation, allocation);

#ifdef PNES_STATS
	pnes_stats_note_block(b->addr, allocation, code_size, 0);

	if(pnes_stats && pnes_stats->block_il)
	{
		fprintf(pnes_stats->block_il, "%016llX %02X", (unsigned long long)(uptr)allocation, b->bank_id);
		for(u32 n = 0; n < b->num_instr; ++n)
		{
			const instruction_t *q = b->instr + n;
			if(!(q->flags & JIT_IFLAG_DONT_ASSEMBLE))
			{
				fprintf(pnes_stats->block_il, " %X:%04X:%X:%d", q->emit_offset, q->org_addr, q->ctx, q->operation);
			}
		}
		fprintf(pnes_stats->block_il, "\n");
		fflush(pnes_stats->block_il);
	}
#endif

	resolve_pending_patches(b->addr);

	return page;
}


