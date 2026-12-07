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
// Block chaining — direct jcc/jmp between compiled blocks instead of
// going through jit_find_branch dispatcher each time.
//

//
// Build-time context for block chaining. Lives on the stack of
// jit_assemble_block — one block can have at most one exit, which
// produces at most 2 rel32 fixups (jcc + jmp) or 1 deferred patch.
//
typedef struct jit_chain_ctx
{
	// rel32 fixups applied after emit_finish_block
	struct { u32 offset; u8 *target; } fixups[2];
	u32 num_fixups;

	// deferred backpatch (unlinked epilogue that needs patching later)
	u32 deferred_epilogue_offset;
	u16 deferred_taken;
	u16 deferred_fallthrough;
	u8 deferred_cc;
	u8 deferred_epilogue_size;
	u8 deferred_is_conditional;
	u8 has_deferred;
}
jit_chain_ctx_t;

static void chain_add_fixup(jit_chain_ctx_t *ctx, u32 offset, u8 *target)
{
	pnes_trap_assert(ctx->num_fixups < 2, "Too many chain fixups");
	ctx->fixups[ctx->num_fixups].offset = offset;
	ctx->fixups[ctx->num_fixups].target = target;
	++ctx->num_fixups;
}

// Domain of the block being assembled.
static pnes_inline u8 cur_domain(void)
{
	return ((const block_t *)pnes->jit_block)->bank_id;
}

//
// Block at addr that a block of domain may jump into directly. Pure code chains only to pure
// code (a bank variant is wrong once the bank changes under it). A bank variant chains to
// the same bank's variant, or to pure code when the target is in a fixed slot. Anything else
// goes through jit_entry, which follows the mapping.
//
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
		pnes->jit_patch_table = calloc(1, sizeof(jit_patch_list_t));
	}

	return (jit_patch_list_t *)pnes->jit_patch_table;
}

static void add_pending_patch(jit_patch_site_t *site)
{
	jit_patch_list_t *l = get_patch_list();

	if(l->count == l->capacity)
	{
		l->capacity = l->capacity ? l->capacity * 2 : 64;
		l->entries = realloc(l->entries, l->capacity * sizeof(jit_patch_site_t));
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

static void apply_patch(jit_patch_site_t *p, u8 *taken_ep, u8 *fallthrough_ep)
{
	u8 *ep = p->epilogue_addr;

	if(p->is_conditional)
	{
		ep[0] = 0x0F;
		ep[1] = 0x80 | p->cc;
		patch_write_rel32(ep + 2, taken_ep);

		ep[6] = 0xE9;
		patch_write_rel32(ep + 7, fallthrough_ep);

		memset(ep + 11, 0x90, p->epilogue_size - 11);
	}
	else
	{
		ep[0] = 0xE9;
		patch_write_rel32(ep + 1, taken_ep);

		memset(ep + 5, 0x90, p->epilogue_size - 5);
	}
}

//
// Only one side of a conditional epilogue is compiled. The bcc template is
//   mov ecx, taken; mov edx, fallthrough; cmovcc edx, ecx; jmp [pnes + jit_find_branch]
// (the jmp starts at offset 13). Rewrite it to
//   jcc known; mov edx, other; jmp [pnes + jit_find_branch]
// and turn the site into a plain JMP site for the other side (at offset 6).
//
static void apply_patch_one_side(jit_patch_site_t *p, u8 *known_ep, bool taken_known)
{
	u8 *ep = p->epilogue_addr;
	u8 tail[8];
	u32 tail_size = p->epilogue_size - 13;
	u32 other = taken_known ? p->fallthrough_addr : p->taken_addr;

	pnes_trap_assert(p->is_conditional && tail_size <= sizeof(tail), "Bad bcc epilogue for one sided patch");
	if(tail_size > sizeof(tail))
	{
		tail_size = sizeof(tail); // unreachable (asserted above); keeps the copy bounded in release builds
	}
	memcpy(tail, ep + 13, tail_size);

	ep[0] = 0x0F;
	ep[1] = 0x80 | (taken_known ? p->cc : (p->cc ^ 1)); // cc ^ 1 is the inverse condition
	patch_write_rel32(ep + 2, known_ep);

	ep[6] = 0xBA; // mov edx, imm32
	memcpy(ep + 7, &other, 4);
	memcpy(ep + 11, tail, tail_size);
	memset(ep + 11 + tail_size, 0x90, p->epilogue_size - 11 - tail_size);

	p->epilogue_addr = ep + 6;
	p->epilogue_size = (u8)(p->epilogue_size - 6);
	p->taken_addr = (u16)other;
	p->fallthrough_addr = 0;
	p->is_conditional = 0;
}

static void resolve_pending_patches(u16 nes_addr)
{
	jit_patch_list_t *l = get_patch_list();

	for(u32 i = 0; i < l->count; )
	{
		jit_patch_site_t *p = &l->entries[i];

		if(p->taken_addr != nes_addr && p->fallthrough_addr != nes_addr)
		{
			++i;
			continue;
		}

		u8 *taken_ep = chain_target(p->domain, p->taken_addr);
		u8 *fallthrough_ep = p->is_conditional
			? chain_target(p->domain, p->fallthrough_addr)
			: NULL;

		bool resolved = false;

		if(!p->is_conditional && taken_ep)
		{
			pnes_logf("Backpatch JMP: -> $%04X\n", p->taken_addr);
			apply_patch(p, taken_ep, NULL);
			resolved = true;
		}
		else if(p->is_conditional && taken_ep && fallthrough_ep)
		{
			pnes_logf("Backpatch BCC: -> $%04X / $%04X\n",
				p->taken_addr, p->fallthrough_addr);
			apply_patch(p, taken_ep, fallthrough_ep);
			resolved = true;
		}
		else if(p->is_conditional && (taken_ep || fallthrough_ep))
		{
			pnes_logf("Backpatch BCC (one side): -> $%04X / $%04X\n",
				p->taken_addr, p->fallthrough_addr);
			apply_patch_one_side(p, taken_ep ? taken_ep : fallthrough_ep, NULL != taken_ep);
			// Still pending, now as a JMP site for the other side.
		}

		if(resolved)
		{
			// Swap-remove
			l->entries[i] = l->entries[--l->count];
		}
		else
		{
			++i;
		}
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

	#define arg0_reg rcx
	#define arg1_reg rdx
	#define arg2_reg r8
#else
	#define a_reg rbx
	#define x_reg r12
	#define y_reg r13
	#define sp_reg r14
	#define pnes_reg r15

	#define arg0_reg rdi
	#define arg1_reg rsi
	#define arg2_reg rdx
#endif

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
			else if(5 == (rm->base & 0x07)) // rbp/r13
			{
				modrm |= 0x80; // force non-zero displacement encoding or base is removed.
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
			// mod=00 with rbp/r13 as base means rip/disp32, so those always need a displacement.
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

static void emit_inc_r64(u8 dst)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xFF, 0, &rm, 0, EMIT_OPERAND_64 | EMIT_USE_GROUP);
}

static void emit_dec_r32(u8 dst)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xFF, 1, &rm, 0, EMIT_USE_GROUP);
}

static void emit_dec_r64(u8 dst)
{
	create_rm_b(rm, dst);
	emit_enc_op(0xFF, 1, &rm, 0, EMIT_OPERAND_64 | EMIT_USE_GROUP);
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

static void emit_movzx_r64_m8(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0xB6, dst, rm, 0, EMIT_OPERAND_64 | EMIT_OP_EXT | EMIT_MEM);
}

static void emit_movzx_r32_m8(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0xB6, dst, rm, 0, EMIT_OP_EXT | EMIT_MEM);
}

static void emit_movzx_r64_m16(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0xB7, dst, rm, 0, EMIT_OPERAND_64 | EMIT_OP_EXT | EMIT_MEM);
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
		emit_enc_op(0x83, 0x05, &rm, src, EMIT_USE_GROUP | EMIT_IMM8); // sign-extended imm8
	}
	else
	{
		emit_enc_op(0x81, 0x05, &rm, src, EMIT_IMM32);
	}
}

// add r32, imm32 — always imm32 so the length is fixed (used by the fixed-stride exit stub).
static void emit_add_r32_i32(u8 dst, u32 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x81, 0x00, &rm, src, EMIT_USE_GROUP | EMIT_IMM32);
}

static u32 len_add_r32_i32(u8 dst)
{
	return (dst >= 0x08) ? 7 : 6; // REX? + opcode + modrm + imm32
}

static void emit_sub_m32_i32(const rm_operand_t *rm, u32 src)
{
	emit_enc_op(0x81, 0x05, rm, src, EMIT_IMM32 | EMIT_MEM);
}

static void emit_sub_r64_i32(u8 dst, u32 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x81, 0x05, &rm, src, EMIT_OPERAND_64 | EMIT_IMM32);
}

static void emit_pop_r64(u8 reg)
{
	if(reg >= 8)
	{
		pnes_fatal("emit some rex prefix.");
	}
	emit_u8(0x58 + reg);
}

static void emit_add_r64_i32(u8 dst, u32 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x81, 0x00, &rm, src, EMIT_OPERAND_64 | EMIT_IMM32);
}

static void emit_add_m64_i32(const rm_operand_t *rm, u32 src)
{
	emit_enc_op(0x81, 0x00, rm, src, EMIT_OPERAND_64 | EMIT_IMM32 | EMIT_MEM);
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

static u32 len_mov_r32_i32(u8 dst, u32 imm)
{
	(void)imm;
	return (dst >= 0x08) ? 6 : 5;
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

static void emit_seto_m8(const rm_operand_t *rm)
{
	emit_enc_op(0x90, 0, rm, 0, EMIT_MEM | EMIT_USE_GROUP | EMIT_OP_EXT);
}

static void emit_seto_r8(const rm_operand_t *rm)
{
	emit_enc_op(0x90, 0, rm, 0, EMIT_USE_GROUP | EMIT_OP_EXT);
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

static void emit_sahf(void)
{
	++pnes->emitted_instructions;
	emit_u8(0x9E);
}

static void emit_lahf(void)
{
	++pnes->emitted_instructions;
	emit_u8(0x9F);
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

//
// [pnes + rdx*8 + jit_entry]: host entry for the guest PC in edx (<= 0x10000).
//
static void set_rm_dispatch(rm_operand_t *rm)
{
	rm->base = pnes_reg;
	rm->index = transfer_reg;
	rm->scale = 8;
	rm->disp = pnes_offsetof(pnes_state_t, jit_entry);
}

// Indirect jump straight through the entry table, untranslated PCs exit to C.
static void emit_dispatch_jmp(void)
{
	rm_operand_t rm;
	set_rm_dispatch(&rm);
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
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, N));
		emit_sets_m8(&rm);
	}

	if(flags & PNES_FLAG_Z)
	{
		pnes_trap_assert(0 != (PNES_FLAG_Z & pnes->valid_flags), "Z not defined???\n");
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, Z));
		emit_setz_m8(&rm);
	}
}

static void commit_vc(u8 flags)
{
	if(flags & PNES_FLAG_C)
	{
		pnes_trap_assert(0 != (PNES_FLAG_C & pnes->valid_flags), "Instruction must set C!\n");
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C));
		emit_setc_m8(&rm);
	}

	if(flags & PNES_FLAG_V)
	{
		pnes_trap_assert(0 != (PNES_FLAG_V & pnes->valid_flags), "Instruction must set V!\n");
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, V));
		emit_seto_m8(&rm);
	}
}

//
// pnes->host_flags: flags the in-block branch right after the current instruction reads
// from host EFLAGS (instruction_t.host_flags). They must be valid in host after the
// instruction, but are only stored to memory if also in commit_flags.
//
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

	if((rflags & PNES_FLAG_C) && !(pnes->valid_flags & PNES_FLAG_C))
	{
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C));
		emit_mov_r8_m8(clobber1_reg, &rm);
		emit_shl_r8_i8(clobber1_reg, 8);
	}
	if(rflags & (PNES_FLAG_V | PNES_FLAG_N | PNES_FLAG_Z))
	{
		pnes_fatal("solve");
	}
}

typedef void (*enc_nomem)(u8, u8);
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

//
// After a write that may have hit a mapper register, on the IO path: leave the block if the
// translations were dropped (a PRG mode change), or, in a bank variant, if its bank is no
// longer mapped. The exit gives the segment's un-run cycles back and dispatches to the next
// instruction through jit_entry, which follows the mapping. A bank variant ends after a
// write with a known address anyway (translate_at), so only pointer stores check the bank.
//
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

	set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_pending_reset));
	emit_cmp_m8_i8(&rm, 0);
	to_exit[num_exits++] = emit_jcc_rel32_fwd(0x5); // jne
	if(check_bank)
	{
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, addr_to_bank_id) + pnes->prg_switch_page);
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
		emit_add_r32_i32(rbp, PNES_CPU_TO_MASTER(remaining));
	}
	emit_mov_r32_i32(transfer_reg, next_pc);
	set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_find_branch));
	emit_jmp_m64(&rm);

	patch_rel32_here(to_done);
	pnes->valid_flags = 0;
}

extern void jit_read_page_table(void);
extern void jit_read_page_table_end(void);
extern void jit_write_page_table(void);
extern void jit_write_page_table_end(void);

static void quick_save_flags_rax(void)
{
	emit_lahf();
	create_rm_b(rm, rax);
	emit_seto_r8(&rm);
}

static void quick_load_flags_rax(void)
{
	emit_ror_r8_i8(rax, 1); // sets overflow
	emit_sahf();
}

//
// Around an IO handler call. intclk lives in rbp while JIT code runs; handlers may read it
// (to know the current time, see pnes_sync_clocks) and change it (sprite 0 fast-forward,
// OAM DMA stall), so it is spilled before the call and reloaded after.
//
// Exact timing: the segment was charged up front, also for the calling instruction and what
// follows it (exact_pending, master clocks). The handler must not see that.
//
static pnes_tls u32 exact_pending;
// Exact timing: the pc an interpreter handler would see (past the instruction), or 0.
// $2002 tells a poll loop by it.
static pnes_tls u32 exact_pc;

static pnes_inline void begin_call(void)
{
	if(exact_pc)
	{
		create_rm_bd(rm_pc, pnes_reg, pnes_offsetof(pnes_state_t, pc));
		emit_mov_m16_i16(&rm_pc, (u16)exact_pc);
	}
	if(exact_pending)
	{
		create_rm_bd(rm_p, rbp, exact_pending);
		emit_lea_r32_m32(rbp, &rm_p); // keeps the host flags
	}
	create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, intclk));
	emit_mov_m32_r32(&rm, rbp);
	//
	// lea rsp, [rsp-0x20] ; shadow space
	//
	set_rm_bd(rm, rsp, (0x20 ^ 0xFFFFFFFF) + 1); // -1
	emit_lea_r64_m64(rsp, &rm);
}

static pnes_inline void end_call(void)
{
	create_rm_bd(rm, rsp, 0x20);
	emit_lea_r64_m64(rsp, &rm);
	set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, intclk));
	emit_mov_r32_m32(rbp, &rm);
	if(exact_pending)
	{
		set_rm_bd(rm, rbp, 0 - exact_pending);
		emit_lea_r32_m32(rbp, &rm);
	}
}

static bool emit_io_inst_abs(const instruction_t *p, u16 addr, u8 offset_reg, enc_iomem io, u8 arg)
{
	//
	// TODO XXX Lots of work.
	// Technically you could do 0x1FFF,x where X is 1 to go into the IO page.
	// Cant be bother to fix this now as it will probably never happen. but yeah, should be fixed.
	//
	rm_operand_t rm;

	u32 page_off = pnes_offsetof(pnes_state_t, page_table)
		+ (sizeof(page_info_t) * pnes_page_idx(addr));
	u32 read_off = page_off + pnes_offsetof(page_info_t, io_read);
	u32 write_off = page_off + pnes_offsetof(page_info_t, io_write);

	pnes_logf("IO functions (%08X) %p, %p\n",
		addr, pnes->page_table[pnes_page_idx(addr)].io_read,
		pnes->page_table[pnes_page_idx(addr)].io_write);

	//
	// Address known at translation time (not indexed): call the handler directly, for the
	// PPU the handler of that register. Every handler gets the instance (pnes_reg) first, a
	// fixed handler takes no address. r11 is free in both ABIs.
	//
	io_handler_t direct_read = { NULL, io_arg_open };
	io_handler_t direct_write = { NULL, io_arg_open };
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
	}

	begin_call();

	if(io_read_memory(p) && !(pnes->page_table[pnes_page_idx(addr)].flags & PAGE_FLAG_IO_READ))
	{
		// RMW on a mapper register (INC $8000): the read is plain ROM.
		const page_info_t *pg = pnes->page_table + pnes_page_idx(addr);
		pnes_trap_assert(pg->data, "RMW on a page without data at $%04X\n", addr);
		u32 off = (u32)(uptr)(pg->data - (u8 *)pnes) + pnes_page_off(addr);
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
		emit_mov_r64_r64(arg0_reg, pnes_reg);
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
			emit_mov_r32_r32(arg1_reg, rax); // fixed: the value is the only argument after pnes
		}
		emit_mov_r64_r64(arg0_reg, pnes_reg);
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

	end_call();

	// Pure code goes on after a mapper write; it must not run stale code after a reset.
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

//
// Access through a pointer, the guest address is in memory_reg (ecx, $0000-$FFFF). Picks the
// region by comparing the address:
//     cmp ecx, 0x800  / jb ram          ; [pnes + ram + rcx]
//     cmp ecx, 0x8000 / jb slow         ; reads only, when $8000-$FFFF is one fixed buffer
//     mov rax, rom - 0x8000 / add rcx, rax / jmp access
//   slow: page walk (RAM mirrors, SRAM, ROM writes), IO pages call their handler
//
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

	// The address math above clobbered host flags.
	pnes->valid_flags = 0;

	// ROM fast path: reads, with $8000-$FFFF fixed, direct and contiguous.
	const page_info_t *rom_pg = pnes->page_table + pnes_page_idx(ROM_BASE);
	bool rom_direct = read_access;
	for(u32 a = ROM_BASE; rom_direct && (a <= 0xFFFF); a += PAGE_SIZE)
	{
		const page_info_t *pg = pnes->page_table + pnes_page_idx(a);
		rom_direct = is_fixed_and_direct(pg, 1) && !(pg->flags & PAGE_FLAG_VOLATILE)
			&& (pg->data == (rom_pg->data + (a - ROM_BASE)));
	}

	emit_cmp_r32_i32(memory_reg, 0x800);
	const u32 to_ram = emit_jcc_rel32_fwd(0x2); // jb
	u32 rom_to_access = 0;
	if(rom_direct)
	{
		emit_cmp_r32_i32(memory_reg, ROM_BASE);
		const u32 to_slow = emit_jcc_rel32_fwd(0x2); // jb
		emit_mov_r64_i64(rax, (u64)(uptr)rom_pg->data - ROM_BASE);
		emit_add_r64_r64(memory_reg, rax);
		rom_to_access = emit_jmp_rel32_fwd();
		patch_rel32_here(to_slow);
	}

	// slow: r11 = page index * sizeof(page_info_t)
	emit_mov_r64_r64(r11, memory_reg);
	emit_shr_r64_i8(r11, PAGE_SHIFT);
	emit_shl_r64_i8(r11, page_shift);
	set_rm_bid(rm, pnes_reg, r11, pnes_offsetof(pnes_state_t, page_table) + pnes_offsetof(page_info_t, flags));
	emit_test_m8_i8(&rm, (u8)io_flag);
	const u32 to_io = emit_jcc_rel32_fwd(0x5); // jnz
	set_rm_bid(rm, pnes_reg, r11, pnes_offsetof(pnes_state_t, page_table) + pnes_offsetof(page_info_t, data));
	emit_mov_r64_m64(r11, &rm);
	emit_and_r32_i32(memory_reg, PAGE_SIZE - 1);
	emit_add_r64_r64(memory_reg, r11);
	const u32 slow_to_access = emit_jmp_rel32_fwd();

	// ram: [pnes + ram + rcx]
	patch_rel32_here(to_ram);
	set_rm_bid(rm, pnes_reg, memory_reg, (u32)(uptr)(ram_pg->data - (u8 *)pnes));
	emit_lea_r64_m64(memory_reg, &rm);

	if(rom_direct)
	{
		patch_rel32_here(rom_to_access);
	}
	patch_rel32_here(slow_to_access);
	set_rm_b(rm, memory_reg);
	if(!emit_memory_inst(p, &rm, read, write, arg, after))
	{
		return false;
	}
	const u8 valid_after_access = pnes->valid_flags;
	const u32 access_to_done = emit_jmp_rel32_fwd();

	//
	// IO page: call its handler (r11 = page offset, ecx = address), like emit_io_inst_abs.
	//
	patch_rel32_here(to_io);
	pnes->valid_flags = 0;
	begin_call();
	if(io_read_memory(p))
	{
		emit_mov_r32_r32(arg1_reg, memory_reg); // before arg0, memory_reg is arg0 on Windows
		emit_mov_r64_r64(arg0_reg, pnes_reg);
		set_rm_bid(rm, pnes_reg, r11, pnes_offsetof(pnes_state_t, page_table) + pnes_offsetof(page_info_t, io_read));
		emit_call_m64(&rm);
		pnes->valid_flags = 0;
	}
	load_flags(p);	// must not use rax
	io(p, arg);
	if(io_write_memory(p))
	{
		// io() above only touches rax: the address and page offset are still in ecx / r11.
		emit_mov_r32_r32(arg2_reg, rax);
		emit_mov_r32_r32(arg1_reg, memory_reg); // before arg0, memory_reg is arg0 on Windows
		emit_mov_r64_r64(arg0_reg, pnes_reg);
		set_rm_bid(rm, pnes_reg, r11, pnes_offsetof(pnes_state_t, page_table) + pnes_offsetof(page_info_t, io_write));
		emit_call_m64(&rm);
		pnes->valid_flags = 0;
	}
	end_call();
	if(io_write_memory(p))
	{
		// May have been a mapper register.
		emit_mapper_write_check(p, (u16)(p->org_addr + 2), JIT_FIXED_BANK != cur_domain());
	}

	patch_rel32_here(access_to_done);
	pnes->valid_flags &= valid_after_access;
	return (0 == pnes->emitter.error);
}

static pnes_inline bool emit_memory_operation(const instruction_t *p, const il_operand_t *opr, enc_srcmem read, enc_dstmem write, enc_iomem io, u8 arg, enc_ba after)
{
	int read_access = (0 == write);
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
		// Baked, also for a switchable page: translate_at made this block that bank's variant.
		pnes_trap_assert(pg->data, "Access to a page without data at $%04X\n", opr->addr);
		u32 base_off = (u32)(uptr)(pg->data - (u8 *)pnes);
		set_rm_bd(rm, pnes_reg, (base_off + pnes_page_off(opr->addr)));
		return emit_memory_inst(p, &rm, read, write, arg, after);
	}
	if((oper_zpg_x == type) || (oper_zpg_y == type))
	{
		u8 index_reg = (oper_zpg_x == type) ? x_reg : y_reg;

		if(0 == (opr->addr & 0xFF))
		{
			set_rm_bid(rm, pnes_reg, index_reg,
				pnes_offsetof(pnes_state_t, ram) + opr->addr);
		}
		else
		{
			//
			// Zero-page indexing is WITHOUT carry
			//
			set_rm_bd(rm, index_reg, (opr->addr & 0xFF));
			emit_lea_r64_m64(memory_reg, &rm);
			emit_movzx_r64_r8(memory_reg, memory_reg);

			set_rm_bid(rm, pnes_reg, memory_reg,
				pnes_offsetof(pnes_state_t, ram) + (opr->addr & ~0xFF));
		}

		return emit_memory_inst(p, &rm, read, write, arg, after);
	}
	else if((oper_abs_x == type) || (oper_abs_y == type))
	{
		u8 index_reg = (oper_abs_x == type) ? x_reg : y_reg;
		const page_info_t *pg = pnes->page_table + pnes_page_idx(opr->addr);

		if(is_io(p, pg))
		{
			// The handler gets the full address, IO regions mirror internally.
			return emit_io_inst_abs(p, opr->addr, index_reg, io, arg);
		}
		else
		{
			pnes_trap_assert(pg->data, "Indexed access to a page without data at $%04X\n", opr->addr);
			u32 base_off = (u32)(uptr)(pg->data - (u8 *)pnes);

			if(opr->addr < 0x2000)
			{
				//
				// RAM is mirrored every 0x800. Only bases in the last 0xFF bytes can cross
				// the mirror boundary, those wrap at runtime: lea ecx, [idx+off]; and ecx, 0x7FF
				//
				u32 off = (opr->addr & 0x7FF);
				if((off + 0xFF) > 0x7FF)
				{
					set_rm_bd(rm, index_reg, off);
					emit_lea_r64_m64(memory_reg, &rm);
					emit_and_r32_i32(memory_reg, 0x7FF);
					pnes->valid_flags = 0; // and clobbers host flags
					set_rm_bid(rm, pnes_reg, memory_reg, base_off);
				}
				else
				{
					set_rm_bid(rm, pnes_reg, index_reg, (base_off + off));
				}
				return emit_memory_inst(p, &rm, read, write, arg, after);
			}

			//
			// base+index may cross into the next page. Direct access is only valid if that
			// page continues the same memory (ROM within a bank, ex_ram), and not past $FFFF.
			//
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
				//
				// Rare: resolve the page at runtime. lea ecx, [idx+addr]; and ecx, 0xFFFF; page walk
				//
				set_rm_bd(rm, index_reg, opr->addr);
				emit_lea_r64_m64(memory_reg, &rm);
				emit_and_r32_i32(memory_reg, 0xFFFF);

				const u8 *const start = (const u8 *)(read_access ? jit_read_page_table : jit_write_page_table);
				const u8 *const end = (const u8 *)(read_access ? jit_read_page_table_end : jit_write_page_table_end);
				emit_bytes(start, (u64)(end - start));
				pnes->valid_flags = 0;

				set_rm_b(rm, memory_reg);
			}
			return emit_memory_inst(p, &rm, read, write, arg, after);
		}
	}
	else if(oper_ind_x == type)
	{
		pnes_trap_assert(opr->addr < 0x100, "kek x?");

		emit_movzx_r64_r8(clobber0_reg, x_reg);
		emit_add_r8_i8(clobber0_reg, (u8)opr->addr);
		//
		// TODO XXX This operation should be WITHOUT carry. But I am sooo tired of this fucking jit garbage at this point :)
		//
		set_rm_bid(rm, pnes_reg, clobber0_reg, pnes_offsetof(pnes_state_t, ram));
		emit_movzx_r64_m16(memory_reg, &rm);

		return emit_pointer_access(p, read, write, io, arg, after);
	}
	else if(oper_ind_y == type)
	{
		pnes_trap_assert(opr->addr < 0x100, "kek y?");

		if(0xFF == opr->addr)
		{
			// The pointer's high byte wraps around to $00.
			set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, ram) + 0xFF);
			emit_movzx_r32_m8(memory_reg, &rm);
			set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, ram));
			emit_movzx_r32_m8(rax, &rm);
			emit_shl_r32_i8(rax, 8);
			emit_or_r32_r32(memory_reg, rax);
		}
		else
		{
			set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, ram) + opr->addr);
			// mov mr, word [zpg_addr]
			emit_movzx_r64_m16(memory_reg, &rm);
		}
		// add mr, y ; with carry, wraps at $FFFF
		emit_add_r64_r64(memory_reg, y_reg);
		emit_and_r32_i32(memory_reg, 0xFFFF);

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
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, D));
		emit_mov_m8_i8(&rm, set);
	}
	else if(il_oper_flag_i == flag)
	{
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, I));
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
			create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C));
			emit_setc_m8(&rm);
		}
		pnes->valid_flags |= PNES_FLAG_C;
	}
	else if(il_oper_flag_v == flag)
	{
		pnes_trap_assert(0 == set, "No instruction to set v?");
		//
		// Dont commit any x64 code here to clear native V.
		// If it is a BVc jump, then V is loaded at exit.
		// If used for BIT, then BIT internally handles V-loads.
		//
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, V));
		emit_mov_m8_i8(&rm, 0);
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

static void add_c_valid(void)
{
	pnes->valid_flags |= PNES_FLAG_C;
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

static void clear_valid(void)
{
	pnes->valid_flags = 0; // 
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
			emit_mov_r32_r32(arg, rax);
			clear_nz_valid();
			reg_commit_flags(arg, p->commit_flags);
			break;
		default:
			pnes_fatal("Please rewrite this entire IO-garbage soup...\n");
			break;
	}
}

static bool write_op_load(const instruction_t *p)
{
	return encode_many(p, emit_mov_r8_i8, emit_mov_r8_r8, emit_mov_r8_m8,
		emit_mov_m8_r8, emit_mov_m8_i8, mov_io, clear_nz_valid);
}

static bool write_op_store(const instruction_t *p)
{
	// Memory stores and TXS leave flags alone, register transfers (TAX etc) set N/Z.
	enc_ba valid = ((il_oper_mem == p->operand[0].type) || (mnem_txs == p->org_op->mnem))
		? no_flag_update
		: clear_nz_valid;
	return encode_many(p, emit_mov_r8_i8, emit_mov_r8_r8, emit_mov_r8_m8,
		emit_mov_m8_r8, emit_mov_m8_i8, mov_io, valid);
}

static void add_io(const instruction_t *p, u8 arg)
{
	if(il_oper_imm != p->operand[1].type)
	{
		pnes_fatal("Ok...?\n");
	}
	emit_add_r8_i8(a_reg, arg);
	set_nz_valid();
	reg_commit_flags(a_reg, p->commit_flags);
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
	pnes->valid_flags = (pnes->valid_flags & PNES_FLAG_C) | PNES_FLAG_N | PNES_FLAG_Z;
}

static bool write_op_add(const instruction_t *p)
{
	const il_operand_t * const src = p->operand + 1;

	//
	// Add by one: inc/dec keep host CF.
	//
	if((il_oper_imm == src->type) && ((1 == src->immidiate) || (0xFF == src->immidiate)))
	{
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
	if(pnes->hack_commit_flags & PNES_FLAG_C)
	{
		emit_cmc();
		set_cnz_valid();
	}
	else
	{
		set_nz_valid();
	}
}

static void cmp_io(const instruction_t *p, u8 arg)
{
	emit_cmp_r8_r8(arg, rax);
	after_cmp();
	reg_commit_flags(arg, p->commit_flags);
}

static bool write_op_cmp(const instruction_t *p)
{
	pnes->hack_commit_flags = p->commit_flags;
	return encode_many(p, emit_cmp_r8_i8, emit_cmp_r8_r8, emit_cmp_r8_m8,
		emit_cmp_m8_r8, emit_cmp_m8_i8, cmp_io, after_cmp);
}

static bool write_op_nop(const instruction_t *p)
{
	(void)p;
	return true;
}

static void adc_io(const instruction_t *p, u8 arg)
{
	(void)arg;
	pnes_trap_assert(arg == a_reg, "Must be A?");

	emit_adc_r8_r8(a_reg, rax);
	set_all_valid();
	reg_commit_flags(a_reg, p->commit_flags);
}

static bool write_op_adc(const instruction_t *p)
{
	if(0 == pnes->known_c)
	{
		// C known clear: add.
		return encode_many(p, emit_add_r8_i8, emit_add_r8_r8, emit_add_r8_m8,
			emit_add_m8_r8, emit_add_m8_i8, adc_io, set_all_valid);
	}

	return encode_many(p, emit_adc_r8_i8, emit_adc_r8_r8, emit_adc_r8_m8,
		emit_adc_m8_r8, emit_adc_m8_i8, adc_io, set_all_valid);
}

#define _create_sbc(f, t0, t1) static void do_##f(t0 a, t1 b) { emit_cmc(); f(a, b); }
#define create_sbc_a_a(f)  _create_sbc(f, u8, u8)
#define create_sbc_a_rm(f)  _create_sbc(f, u8, const rm_operand_t *)
#define create_sbc_rm_a(f)  _create_sbc(f, const rm_operand_t *, u8)

create_sbc_a_a(emit_sbb_r8_i8);
create_sbc_a_a(emit_sbb_r8_r8);
create_sbc_a_rm(emit_sbb_r8_m8);
create_sbc_rm_a(emit_sbb_m8_r8);
create_sbc_rm_a(emit_sbb_m8_i8);

static void after_sbc(void)
{
	if(pnes->hack_commit_flags & PNES_FLAG_C)
	{
		emit_cmc();
		set_all_valid();
	}
	else
	{
		set_nzv_valid();
	}
}

static void sbc_io(const instruction_t *p, u8 arg)
{
	(void)arg;
	pnes_trap_assert(arg == a_reg, "Must be A?");

	emit_cmc();
	emit_sbb_r8_r8(a_reg, rax);
	after_sbc();
	reg_commit_flags(a_reg, p->commit_flags);
}

static bool write_op_sbc(const instruction_t *p)
{
	pnes->hack_commit_flags = p->commit_flags;
	if(1 == pnes->known_c)
	{
		// C known set: sub.
		return encode_many(p, emit_sub_r8_i8, do_emit_sbb_r8_r8, do_emit_sbb_r8_m8,
			do_emit_sbb_m8_r8, do_emit_sbb_m8_i8, sbc_io, after_sbc);
	}
	return encode_many(p, do_emit_sbb_r8_i8, do_emit_sbb_r8_r8, do_emit_sbb_r8_m8,
		do_emit_sbb_m8_r8, do_emit_sbb_m8_i8, sbc_io, after_sbc);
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
	add_c_valid();
	reg_commit_flags(rax, p->commit_flags);	
}

static bool write_op_rol(instruction_t *p)
{
	return encode_many(p, emit_rcl_r8_i8, 0, 0, 0, emit_rcl_m8_i8, rcl_io, add_c_valid);
}

static void rcr_io(const instruction_t *p, u8 arg)
{
	(void)p;
	emit_rcr_r8_i8(rax, arg);
	add_c_valid();
	reg_commit_flags(rax, p->commit_flags);	
}

static bool write_op_ror(instruction_t *p)
{
	return encode_many(p, emit_rcr_r8_i8, 0, 0, 0, emit_rcr_m8_i8, rcr_io, add_c_valid);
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
	return encode_many(p, emit_or_r8_i8, emit_or_r8_r8, emit_or_r8_m8,
		emit_or_m8_r8, emit_or_m8_i8, or_io, set_nz_valid);
}

extern void bcc_epilogue_bne(void);
extern void bcc_epilogue_beq(void);
extern void bcc_epilogue_bcc(void);
extern void bcc_epilogue_bcs(void);
extern void bcc_epilogue_bpl(void);
extern void bcc_epilogue_bmi(void);
extern void bcc_epilogue_bvc(void);
extern void bcc_epilogue_bvs(void);

extern const u32 bcc_epilogue_size;

//
// Exact timing: an indexed read that crosses a page costs one more cycle. Flag free (the host
// flags may be live), in rax / rdx:
//   movzx eax, index8 / lea eax, [rax + lo] / movzx eax, ah      -> 1 if it crosses
//   lea eax, [rax + rax * 2] / lea eax, [rax * 4] / not eax / lea ebp, [rbp + rax + 1]
//
// A register value known at translation time only holds on the straight path from the block
// entry: past the first branch target the code can be reached with another value (a loop's
// LDY #0 ... INY).
static pnes_tls bool exact_trust_consts;

static void write_page_cross_penalty(const instruction_t *p)
{
	if(!jit_page_cross_site(p))
	{
		return;
	}

	const oper_t oper = p->org_op->oper;

	static_assert(12 == PNES_CPU_CLK_MULT, "the penalty code multiplies by 12");

	const il_oper_type_t index = (oper_abs_x == oper) ? il_oper_x : il_oper_y;
	static const il_regcontent_t unknown = { il_regstate_dirty, 0 };
	const il_regcontent_t *known = exact_trust_consts ? &p->state.reg[index] : &unknown;
	const u8 operand = pnes_read_u8((u16)(p->org_addr + 1));

	if(oper_ind_y != oper)
	{
		if(il_regstate_const == known->state)
		{
			if(((u32)operand + known->value) > 0xFF)
			{
				create_rm_bd(rm, rbp, (u32)(0 - (s32)PNES_CPU_TO_MASTER(1)));
				emit_lea_r32_m32(rbp, &rm);
			}
			return;
		}
		if(0 == operand)
		{
			return; // a page aligned base never crosses
		}
		emit_movzx_r64_r8(rax, to_x64reg(index));
		create_rm_bd(rm, rax, operand);
		emit_lea_r32_m32(rax, &rm);
	}
	else
	{
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, ram) + operand);
		emit_movzx_r32_m8(rax, &rm);
		if(il_regstate_const == known->state)
		{
			if(0 == known->value)
			{
				return;
			}
			set_rm_bd(rm, rax, known->value);
			emit_lea_r32_m32(rax, &rm);
		}
		else
		{
			emit_movzx_r64_r8(rdx, to_x64reg(index));
			emit_u8(0x8D); emit_u8(0x04); emit_u8(0x10);	// lea eax, [rax + rdx]
		}
	}

	emit_u8(0x0F); emit_u8(0xB6); emit_u8(0xC4);				// movzx eax, ah
	emit_u8(0x8D); emit_u8(0x04); emit_u8(0x40);				// lea eax, [rax + rax * 2]
	emit_u8(0x8D); emit_u8(0x04); emit_u8(0x85); emit_u32(0);	// lea eax, [rax * 4]
	emit_u8(0xF7); emit_u8(0xD0);								// not eax
	emit_u8(0x8D); emit_u8(0x6C); emit_u8(0x05); emit_u8(0x01);	// lea ebp, [rbp + rax + 1]
}

static bool write_cc_end(const instruction_t *p, jit_chain_ctx_t *ctx)
{
	const u8 *code;
	u8 buf[0x200];

	u8 rflags = p->org_op->rflags;
	mnem_t mnem = p->org_op->mnem;

	pnes_trap_assert(bcc_epilogue_size < sizeof(buf), "Increase buf...");

	if(0 == (pnes->valid_flags & rflags))
	{
		if(rflags & PNES_FLAG_C)
		{
			create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C));
			emit_cmp_m8_i8(&rm, 0);
			code = (u8 *)((mnem == mnem_bcc) ? bcc_epilogue_beq : bcc_epilogue_bne);
		}
		else if(rflags & PNES_FLAG_Z)
		{
			create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, Z));
			emit_cmp_m8_i8(&rm, 0);
			code = (u8 *)((mnem == mnem_bne) ? bcc_epilogue_beq : bcc_epilogue_bne);
		}
		else if(rflags & PNES_FLAG_V)
		{
			create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, V));
			emit_cmp_m8_i8(&rm, 0);
			code = (u8 *)((mnem == mnem_bvc) ? bcc_epilogue_beq : bcc_epilogue_bne);
		}
		else if(rflags & PNES_FLAG_N)
		{
			create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, N));
			emit_cmp_m8_i8(&rm, 0);
			code = (u8 *)((mnem == mnem_bpl) ? bcc_epilogue_beq : bcc_epilogue_bne);
		}
		else
		{
			pnes_fatal("what flag?");
		}
	}
	else
	{
		switch(mnem)
		{
			case mnem_bne: code = (void *)bcc_epilogue_bne; break;
			case mnem_beq: code = (void *)bcc_epilogue_beq; break;
			case mnem_bcc: code = (void *)bcc_epilogue_bcc; break;
			case mnem_bcs: code = (void *)bcc_epilogue_bcs; break;
			case mnem_bpl: code = (void *)bcc_epilogue_bpl; break;
			case mnem_bmi: code = (void *)bcc_epilogue_bmi; break;
			case mnem_bvc: code = (void *)bcc_epilogue_bvc; break;
			case mnem_bvs: code = (void *)bcc_epilogue_bvs; break;
			default: return false;
		}
	}

	// Extract the x86 cc nibble from the cmov template (0x0F 0x4X -> X).
	u8 cc = code[11] & 0x0F;

	//
	// Exact timing: the segment was charged for a taken branch; give it back if it is not.
	//   lea ecx, [rbp + clocks] / cmov!cc ebp, ecx      (neither touches the flags)
	//
	{
		const u32 penalty = jit_branch_penalty(p);
		if(penalty)
		{
			create_rm_bd(rm_refund, rbp, PNES_CPU_TO_MASTER(penalty));
			emit_lea_r32_m32(rcx, &rm_refund);
			emit_u8(0x0F);
			emit_u8(0x40 | (cc ^ 1));
			emit_u8(0xE9); // ebp, ecx
		}
	}

	if(p->operand->addr == p->org_addr)
	{
		//
		// Conditional branch to self — emit a conditional infinite loop exit.
		//
		create_rm_bd(rm_fb, pnes_reg, pnes_offsetof(pnes_state_t, jit_find_branch));
		u8 skip = 5 + (u8)len_jmp_m64(&rm_fb);

		emit_u8(0x70 + cc);
		emit_u8(skip);

		emit_mov_r32_i32(transfer_reg, p->org_addr + 2);
		emit_jmp_m64(&rm_fb);

		emit_mov_r32_i32(rax, JIT_EXIT_INFINITE_LOOP);
		emit_mov_r32_i32(transfer_reg, p->org_addr);
		create_rm_bd(rm_exit, pnes_reg, pnes_offsetof(pnes_state_t, jit_exit));
		emit_jmp_m64(&rm_exit);

		return true;
	}

	u16 taken_addr = p->operand->addr;
	u16 fallthrough_addr = p->org_addr + 2;

	//
	// Block chaining: if both targets are already compiled, emit direct
	// jcc rel32 + jmp rel32 instead of going through the dispatcher.
	//
	{
		u8 *taken_ep = get_block_entrypoint(taken_addr);
		u8 *fallthrough_ep = get_block_entrypoint(fallthrough_addr);

		if(taken_ep && fallthrough_ep)
		{
			pnes_logf("Chain BCC: $%04X -> $%04X / $%04X\n",
				p->org_addr, taken_addr, fallthrough_addr);

			u32 jcc_off = emit_current_offset();
			emit_u8(0x0F);
			emit_u8(0x80 | cc);
			emit_u32(0);
			chain_add_fixup(ctx, jcc_off + 2, taken_ep);

			u32 jmp_off = emit_current_offset();
			emit_u8(0xE9);
			emit_u32(0);
			chain_add_fixup(ctx, jmp_off + 1, fallthrough_ep);

			return true;
		}
	}

	//
	// Unlinked epilogue — record as deferred backpatch.
	//
	u32 epilogue_off = emit_current_offset();

	memcpy(buf, code, bcc_epilogue_size);

	u32 *branch_taken = (u32 *)(buf + 1);
	u32 *branch_skipped = (u32 *)(buf + 5 + 1);

	pnes_trap_assert(*branch_taken == 0xB00BFACE, "bcc template - first marker missing");
	pnes_trap_assert(*branch_skipped == 0xB00BFACE, "bcc template - second marker missing");

	*branch_taken = taken_addr;
	*branch_skipped = fallthrough_addr;

	emit_bytes(buf, bcc_epilogue_size);

	ctx->has_deferred = 1;
	ctx->deferred_epilogue_offset = epilogue_off;
	ctx->deferred_taken = taken_addr;
	ctx->deferred_fallthrough = fallthrough_addr;
	ctx->deferred_cc = cc;
	ctx->deferred_epilogue_size = (u8)bcc_epilogue_size;
	ctx->deferred_is_conditional = 1;

	return true;
}

static bool write_op_push(const instruction_t *p)
{
	rm_operand_t rm_sp;
	rm_sp.base = pnes_reg;
	rm_sp.disp = (pnes_offsetof(pnes_state_t, ram) + 0x100);
	rm_sp.index = sp_reg;
	rm_sp.scale = 1;

	// The previous push stored this one as well.
	if(pnes->push_fused)
	{
		pnes->push_fused = 0;
		return true;
	}

	//
	// JSR return address: one 16-bit store. SP == 0 wraps ($0100, $01FF), byte stores then:
	//     mov ecx, r14d / jrcxz wrap / mov word [ram + 0xFF + sp], ret / jmp done
	//     wrap: mov byte [ram + 0x100], hi / mov byte [ram + 0x1FF], lo
	//     done: lea r14d, [r14 - 2] / movzx r14, r14b
	// jrcxz / lea / movzx leave host flags alone.
	//
	const instruction_t *n = p + 1;
	if((il_oper_imm == p->operand[1].type) && (op_push == n->operation) && (il_oper_imm == n->operand[1].type)
		&& p->org_op && (mnem_jsr == p->org_op->mnem) && (n->org_addr == p->org_addr)
		&& !(n->flags & (JIT_IFLAG_DONT_ASSEMBLE | JIT_IFLAG_BRANCH_TARGET)))
	{
		const u32 ram = pnes_offsetof(pnes_state_t, ram);
		emit_mov_r32_r32(memory_reg, sp_reg); // rcx
		emit_u8(0xE3); // jrcxz wrap
		u32 jrcxz_site = emit_current_offset();
		emit_u8(0);

		rm_sp.disp = ram + 0xFF;
		emit_mov_m16_i16(&rm_sp, (u16)((p->operand[1].immidiate << 8) | n->operand[1].immidiate));
		emit_u8(0xEB); // jmp done
		u32 jmp_site = emit_current_offset();
		emit_u8(0);

		pnes->emitter.code[jrcxz_site] = (u8)(emit_current_offset() - (jrcxz_site + 1));
		create_rm_bd(rm_w, pnes_reg, ram + 0x100);
		emit_mov_m8_i8(&rm_w, p->operand[1].immidiate);
		set_rm_bd(rm_w, pnes_reg, ram + 0x1FF);
		emit_mov_m8_i8(&rm_w, n->operand[1].immidiate);
		pnes->emitter.code[jmp_site] = (u8)(emit_current_offset() - (jmp_site + 1));

		create_rm_bd(rm, sp_reg, (u32)-2);
		emit_lea_r32_m32(sp_reg, &rm);
		emit_movzx_r64_r8(sp_reg, sp_reg);
		pnes->push_fused = 1;
		return true;
	}

	if(il_oper_a == p->operand[1].type)
	{
		emit_mov_m8_r8(&rm_sp, a_reg);
	}
	else if(il_oper_imm == p->operand[1].type)
	{
		emit_mov_m8_i8(&rm_sp, p->operand[1].immidiate);
	}
	else if(il_oper_p == p->operand[1].type)
	{
		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, N));
		emit_mov_r8_m8(clobber0_reg, &rm);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov bit up if set
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, V));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_shl_r8_i8(clobber0_reg, 3);
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, D));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_or_r8_i8(clobber0_reg, 0x06);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov all bit up if set
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, I));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov all bit up if set
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, Z));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_add_r8_r8(clobber0_reg, clobber0_reg); // mov all bit up if set
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C));
		emit_or_r8_m8(clobber0_reg, &rm);
		emit_mov_m8_r8(&rm_sp, clobber0_reg);

		pnes->valid_flags = 0;
	}
	else
	{
		pnes_fatal("Implement?");
	}

	emit_dec_r8(sp_reg);
	pnes->valid_flags &= PNES_FLAG_C; // All but CF invalidated by the x64 dec
	return true;
}

static bool write_op_pop(const instruction_t *p)
{
	rm_operand_t rm_sp;
	rm_sp.base = pnes_reg;
	rm_sp.disp = (pnes_offsetof(pnes_state_t, ram) + 0x100);
	rm_sp.index = sp_reg;
	rm_sp.scale = 1;

	emit_inc_r8(sp_reg);
	pnes->valid_flags &= PNES_FLAG_C; // All but CF invalidated by the x64 inc

	if(il_oper_a == p->operand[0].type)
	{
		emit_mov_r8_m8(a_reg, &rm_sp);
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
		emit_movzx_r64_m8(clobber1_reg, &rm_sp);
		emit_mov_r64_m64(clobber0_reg, &rm);
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C)); // C is first flag
		emit_mov_m64_r64(&rm, clobber0_reg);

		pnes->valid_flags = 0; // nah
	}
	else
	{
		pnes_fatal("Implement more pops");
	}

	return true;
}

void jmp_epilogue(void);
extern uint32_t jmp_epilogue_size;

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

		if(((addr + 1) & 0xFF00) != (addr & 0xFF00))
		{
			// IND is add without carry: the pointer at $xxFF takes its high byte from $xx00.
			emit_movzx_r32_m8(transfer_reg, &rm);
			set_rm_bd(rm, memory_reg, (u32)-0xFF);
			emit_movzx_r32_m8(clobber0_reg, &rm);
			emit_shl_r32_i8(clobber0_reg, 8);
			emit_or_r32_r32(transfer_reg, clobber0_reg);
			pnes->valid_flags = 0;
		}
		else
		{
			emit_movzx_r64_m16(transfer_reg, &rm);
		}

		emit_dispatch_jmp();
	}
	else if(il_oper_jmp == dst->type)
	{
		const bool no_chain = 0 != (p->flags & JIT_IFLAG_NO_CHAIN);
		u8 *target_ep = no_chain ? NULL : get_block_entrypoint(dst->addr);

		if(target_ep)
		{
			pnes_logf("Chain JMP: $%04X -> $%04X\n",
				p->org_addr, dst->addr);

			u32 jmp_off = emit_current_offset();
			emit_u8(0xE9);
			emit_u32(0);
			chain_add_fixup(ctx, jmp_off + 1, target_ep);
		}
		else
		{
			// Unlinked — register for backpatching.
			u32 epilogue_off = emit_current_offset();

			emit_mov_r64_i64(transfer_reg, dst->addr);
			emit_bytes((const void *)jmp_epilogue, jmp_epilogue_size);

			if(no_chain)
			{
				return true;
			}
			ctx->has_deferred = 1;
			ctx->deferred_epilogue_offset = epilogue_off;
			ctx->deferred_taken = dst->addr;
			ctx->deferred_fallthrough = 0;
			ctx->deferred_cc = 0;
			ctx->deferred_epilogue_size = (u8)(emit_current_offset() - epilogue_off);
			ctx->deferred_is_conditional = 0;
		}
	}
	else
	{
		pnes_fatal("What is this jump doing here...?");
	}

	return true;
}

//
// Collapsed RTS: the return address stays on the stack (the JSR pushed it), SP moves past it.
// lea / movzx leave host flags alone.
//
static bool write_op_drop(const instruction_t *p)
{
	create_rm_bd(rm, sp_reg, p->operand[1].immidiate);
	emit_lea_r32_m32(sp_reg, &rm);
	emit_movzx_r64_r8(sp_reg, sp_reg);
	return true;
}

static bool write_op_ret(const block_t *b, const instruction_t *p, jit_chain_ctx_t *ctx)
{
	const il_operand_t * const dst = p->operand;

	//
	// One 16-bit read of the return address, unless it wraps around the stack page
	// (SP >= $FE: the bytes are at $01FF/$0100 or $0100/$0101), then two byte reads:
	//     cmp r14b, 0xFE / jae wrap / movzx edx, word [ram + 0x101 + sp] / jmp done
	//     wrap: lea ecx, [r14 + 1] / movzx ecx, cl / movzx edx, byte [ram + 0x100 + rcx]
	//           inc cl / movzx eax, byte [ram + 0x100 + rcx] / shl eax, 8 / or edx, eax
	//     done: add r14b, 2
	//
	const u32 ram = pnes_offsetof(pnes_state_t, ram);
	emit_cmp_r8_i8(sp_reg, 0xFE);
	emit_u8(0x73); // jae wrap
	u32 jae_site = emit_current_offset();
	emit_u8(0);

	create_rm_bid(rm, pnes_reg, sp_reg, ram + 0x101);
	emit_movzx_r64_m16(transfer_reg, &rm);
	emit_u8(0xEB); // jmp done
	u32 jmp_site = emit_current_offset();
	emit_u8(0);

	pnes->emitter.code[jae_site] = (u8)(emit_current_offset() - (jae_site + 1));
	set_rm_bd(rm, sp_reg, 1);
	emit_lea_r32_m32(memory_reg, &rm);
	emit_movzx_r64_r8(memory_reg, memory_reg);
	set_rm_bid(rm, pnes_reg, memory_reg, ram + 0x100);
	emit_movzx_r32_m8(transfer_reg, &rm);
	emit_inc_r8(memory_reg); // wraps within the page
	emit_movzx_r32_m8(clobber0_reg, &rm);
	emit_shl_r32_i8(clobber0_reg, 8);
	emit_or_r32_r32(transfer_reg, clobber0_reg);
	pnes->emitter.code[jmp_site] = (u8)(emit_current_offset() - (jmp_site + 1));

	emit_add_r8_i8(sp_reg, 2);
	pnes->valid_flags = 0;

	pnes_trap_assert(il_oper_imm == dst->type, "Must include ret-displacement.");

	if(0 != dst->immidiate)
	{
		if(1 == dst->immidiate)
		{
			emit_inc_r32(transfer_reg); // may be 0x10000, the entry table has a slot for it
		}
		else
		{
			pnes_fatal("Why?");
		}
	}

	//
	// RTS in a block with an inlined JSR: the expected return address is known.
	// cmp edx, expected; jne generic; jmp <expected block> (chained or patched later)
	//
	if(1 == dst->immidiate)
	{
		// The innermost inlined JSR still open: skip the ones a collapsed RTS (op_drop) closed.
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
			u16 expected = (u16)(jsr->org_addr + 3);
			u8 *target_ep = get_block_entrypoint(expected);
			rm_operand_t rm_d;
			set_rm_dispatch(&rm_d);
			u32 site_len = target_ep ? 5 : len_jmp_m64(&rm_d);

			emit_cmp_r32_i32(transfer_reg, expected);
			emit_short_jnz((u8)site_len);

			u32 site_off = emit_current_offset();
			if(target_ep)
			{
				pnes_logf("Chain RTS: $%04X -> $%04X\n", p->org_addr, expected);
				emit_u8(0xE9);
				emit_u32(0);
				chain_add_fixup(ctx, site_off + 1, target_ep);
			}
			else
			{
				// Until patched this is just the generic dispatch, edx == expected.
				pnes_logf("Deferred RTS: $%04X -> $%04X\n", p->org_addr, expected);
				emit_jmp_m64(&rm_d);

				ctx->has_deferred = 1;
				ctx->deferred_epilogue_offset = site_off;
				ctx->deferred_taken = expected;
				ctx->deferred_fallthrough = 0;
				ctx->deferred_cc = 0;
				ctx->deferred_epilogue_size = (u8)site_len;
				ctx->deferred_is_conditional = 0;
			}
		}
	}

	emit_dispatch_jmp();
	return true;
}

//
// BIT with the operand already in al:
//   V = bit 6, N = bit 7, Z = (A & operand) == 0
// Only flags that must be stored are computed, and the one the following branch reads
// from host (N or Z, pnes->bit_host_flags) is computed last so it stays valid in EFLAGS.
//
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
		set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, V));
		emit_setnz_m8(&rm_flag);
	}

	if(!n_last && ((store | host) & PNES_FLAG_N))
	{
		emit_test_r8_r8(rax, rax);
		if(store & PNES_FLAG_N)
		{
			set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, N));
			emit_sets_m8(&rm_flag);
		}
	}

	if((store | host) & PNES_FLAG_Z)
	{
		emit_test_r8_r8(rax, a_reg);
		if(store & PNES_FLAG_Z)
		{
			set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, Z));
			emit_setz_m8(&rm_flag);
		}
		pnes->valid_flags = PNES_FLAG_Z; // SF is bit 7 of A & operand, not N
	}

	if(n_last)
	{
		emit_test_r8_r8(rax, rax);
		if(store & PNES_FLAG_N)
		{
			set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, N));
			emit_sets_m8(&rm_flag);
		}
		pnes->valid_flags = PNES_FLAG_N; // ZF is operand == 0, not Z
	}
}

static void do_bit_io(const instruction_t *inst, u8 arg)
{
	(void)arg;
	(void)inst;

	// The IO read left the operand in al.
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

	// BIT handles both itself, the generic commit after the read must not touch the flags.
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

	emit_mov_r32_i32(rax, JIT_EXIT_INFINITE_LOOP);
	emit_mov_r32_i32(transfer_reg, p->operand[0].addr);
	create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_exit));
	emit_jmp_m64(&rm);

	return true;
}

static bool write_op_cycles(const instruction_t *p, u32 exit_to)
{
	const il_operand_t *operand = (p->operand + 0);
	
	if(il_oper_clocks != operand->type)
	{
		pnes_fatal("Broken operand type clocks\n");
	}

	u32 clocks = PNES_CPU_TO_MASTER(operand->value); // intclk is in master clocks

	if(op_ccycles == p->operation)
	{
		//
		// Hot path: one sub. If the budget is exhausted the exit stub (write_prologue) adds
		// the segment's clocks back, since this segment is re-entered next frame — so intclk
		// stays exact without an over-decrement.
		//
		emit_sub_r32_i32(rbp, clocks);
		pnes->valid_flags = 0;
		if(operand[1].value)
		{
			// Exact timing: leave unless the segment fits whatever its page crossings add.
			emit_cmp_r32_i32(rbp, PNES_CPU_TO_MASTER(operand[1].value));
		}
		emit_rel_jle(emit_current_offset(), exit_to);
	}
	else
	{
		// lea keeps the host flags.
		create_rm_bd(rm, rbp, (clocks ^ 0xFFFFFFFF) + 1); // -clocks
		emit_lea_r32_m32(rbp, &rm);
	}

	return true;
}

#ifdef PNES_STATS
//
// 6502 instructions in the segment that starts with the cycle op at index i
// (up to the next cycle op). Merged ops count as the instructions they were.
//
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

//
// ++*counter without touching flags (plain cycle ops keep host flags valid):
// mov rax, counter; mov rcx, [rax]; lea rcx, [rcx+1]; mov [rax], rcx
//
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

//
// Forward in-block branches: rel32 sites patched when their target gets emitted.
//
typedef struct jit_fwd_ctx
{
	struct { u32 site; const instruction_t *to; } sites[JIT_MAX_FWD_BRANCHES];
	u32 num_sites;
}
jit_fwd_ctx_t;

static u32 emit_jcc_rel32_fwd(u8 cc);
static void patch_rel32_here(u32 site);

// Emit position is at the start of p: link the forward branches to it.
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
		patch_rel32_here(fwd->sites[f].site);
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

	if(to > p)
	{
		u8 cc;
		if(rflags == (pnes->valid_flags & rflags))
		{
			switch(p->org_op->mnem)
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
			switch(p->org_op->mnem)
			{
				case mnem_bne: flag_off = pnes_offsetof(pnes_state_t, Z); cc = 0x4; break;
				case mnem_beq: flag_off = pnes_offsetof(pnes_state_t, Z); cc = 0x5; break;
				case mnem_bcc: flag_off = pnes_offsetof(pnes_state_t, C); cc = 0x4; break;
				case mnem_bcs: flag_off = pnes_offsetof(pnes_state_t, C); cc = 0x5; break;
				case mnem_bpl: flag_off = pnes_offsetof(pnes_state_t, N); cc = 0x4; break;
				case mnem_bmi: flag_off = pnes_offsetof(pnes_state_t, N); cc = 0x5; break;
				case mnem_bvc: flag_off = pnes_offsetof(pnes_state_t, V); cc = 0x4; break;
				case mnem_bvs: flag_off = pnes_offsetof(pnes_state_t, V); cc = 0x5; break;
				default:
					pnes_fatal("What kind of jump is this...?\n");
			}
			create_rm_bd(rm, pnes_reg, flag_off);
			emit_cmp_m8_i8(&rm, 0);
			pnes->valid_flags = 0;
		}

		pnes_trap_assert(fwd->num_sites < JIT_MAX_FWD_BRANCHES, "Too many forward branches\n");
		fwd->sites[fwd->num_sites].site = emit_jcc_rel32_fwd(cc);
		fwd->sites[fwd->num_sites].to = to;
		++fwd->num_sites;
		return true;
	}

	if(rflags == (pnes->valid_flags & rflags))
	{
		switch(p->org_op->mnem)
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
		return true;
	}

	//
	// Host flags are stale (IO call, BIT, ...): test the flag byte in memory instead.
	// cmp [flag], 0 sets ZF when the flag is clear.
	//
	u32 flag_off;
	bool taken_if_set;
	switch(p->org_op->mnem)
	{
		case mnem_bne: flag_off = pnes_offsetof(pnes_state_t, Z); taken_if_set = false; break;
		case mnem_beq: flag_off = pnes_offsetof(pnes_state_t, Z); taken_if_set = true;  break;
		case mnem_bcc: flag_off = pnes_offsetof(pnes_state_t, C); taken_if_set = false; break;
		case mnem_bcs: flag_off = pnes_offsetof(pnes_state_t, C); taken_if_set = true;  break;
		case mnem_bpl: flag_off = pnes_offsetof(pnes_state_t, N); taken_if_set = false; break;
		case mnem_bmi: flag_off = pnes_offsetof(pnes_state_t, N); taken_if_set = true;  break;
		case mnem_bvc: flag_off = pnes_offsetof(pnes_state_t, V); taken_if_set = false; break;
		case mnem_bvs: flag_off = pnes_offsetof(pnes_state_t, V); taken_if_set = true;  break;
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
	pnes->valid_flags = 0;
	return true;
}

static u32 len_cond_cycle_exit(void)
{
	create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_exit_int_reason));
	return len_add_r32_i32(rbp) + len_mov_r32_i32(transfer_reg, 1234) + len_jmp_m64(&rm);
}

static u32 write_prologue(const block_t *b)
{
	u32 entrypoint = 0;

	for(u32 i = 0; i < b->num_instr; ++i)
	{
		const instruction_t *p = b->instr + i;
		if(op_ccycles == p->operation)
		{
			// The op_ccycles sub over-decremented intclk by this (un-run) segment on exit;
			// add it back so intclk reflects only executed clocks. Fixed size (imm32) so the
			// stubs stay uniform for the exit_to = curr_ccycle * cycle_exit_len indexing.
			emit_add_r32_i32(rbp, PNES_CPU_TO_MASTER(p->operand[0].value));
			emit_mov_r32_i32(transfer_reg, p->org_addr);
			create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_exit_int_reason));
			emit_jmp_m64(&rm);

			entrypoint += len_add_r32_i32(rbp)
				+ len_mov_r32_i32(transfer_reg, p->org_addr) + len_jmp_m64(&rm);
		}
	}

	return entrypoint;
}

//
// Store loops: an in-block loop whose body only stores loop-invariant registers to
// base + index, steps the index by a constant, optionally compares it with an immediate
// and branches back:
//     L: STA $0200,Y / INY x4 / BNE L
// gets a lean version in front of the normal loop:
//     L: mov [base + idx], v / add idx, k / [cmp idx, m] / jcc L
// Cycles and flags are settled once at the exit. The normal loop follows as the fallback
// for a failed guard, or 256 iterations without exiting.
// TODO: rep stosb / SSE for longer stride 1 loops, copy loops.
//
#define MEMSET_MAX_STORES 4

typedef struct memset_loop
{
	u32 head;					// index of the loop head cycle op
	u32 jcc;					// index of the back edge
	const instruction_t *writer;	// add or cmp, the flags the loop leaves behind
	il_oper_type_t index;
	u8 step;
	u8 cmp_imm;
	bool has_cmp;
	u8 cc_continue;				// condition code for "branch back"
	u32 seg_clocks;				// master clocks per iteration
	u32 num_stores;
	const instruction_t *stores[MEMSET_MAX_STORES];
}
memset_loop_t;

//
// Is [addr, addr + 0xFF] one run of plain writable memory (RAM within one mirror, ex_ram)?
// Optionally returns the offset of addr from pnes.
//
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
		*pnes_off = (u32)(uptr)((pg->data + pnes_page_off(addr)) - (u8 *)pnes);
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

				// One index register, and the stored value must not change in the loop.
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

// Point the rel32 at site to the current emit position.
static void patch_rel32_here(u32 site)
{
	s32 rel = (s32)(emit_current_offset() - (site + 4));
	memcpy(pnes->emitter.code + site, &rel, 4);
}

static void emit_sub_r32_r32(u8 dst, u8 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x29, src, &rm, 0, 0);
}

static void emit_imul_r32_r32_i32(u8 dst, u8 src, u32 imm)
{
	create_rm_b(rm, src);
	emit_enc_op(0x69, dst, &rm, imm, EMIT_IMM32);
}

//
// Emits the lean loop. Returns the rel32 site of its jump to the code after the loop,
// patched when that is emitted.
//
static u32 emit_memset_loop(const memset_loop_t *m)
{
	rm_operand_t rm;
	u32 normal_sites[4];
	u32 num_normal = 0;
	const u8 idx = to_x64reg(m->index);
	const u32 ram_off = pnes_offsetof(pnes_state_t, ram);

	pnes_logf("Memset loop at $%04X: %u stores, step %d\n",
		m->stores[0]->org_addr, m->num_stores, (s8)m->step);

	//
	// (zp),Y: read the pointer once. It must point into RAM pages 1-7 so the whole
	// window is RAM and cannot contain the pointer itself, otherwise use the normal loop.
	//
	for(u32 s = 0; s < m->num_stores; ++s)
	{
		const instruction_t *q = m->stores[s];
		if(oper_ind_y == q->org_op->oper)
		{
			set_rm_bd(rm, pnes_reg, ram_off + (q->operand[0].addr & 0xFF));
			emit_movzx_r64_m16(transfer_reg, &rm);
			emit_cmp_r32_i32(transfer_reg, 0x100);
			normal_sites[num_normal++] = emit_jcc_rel32_fwd(0x2); // jb
			emit_cmp_r32_i32(transfer_reg, 0x700);
			normal_sites[num_normal++] = emit_jcc_rel32_fwd(0x7); // ja
			set_rm_bid(rm, pnes_reg, transfer_reg, ram_off);
			emit_lea_r64_m64(transfer_reg, &rm); // rdx = host address of the pointer target
		}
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
				// Zero page indexing wraps within the page.
				set_rm_bd(rm, idx, (q->operand[0].addr & 0xFF));
				emit_lea_r64_m64(rax, &rm);
				emit_movzx_r64_r8(rax, rax);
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

	// 256 iterations and still looping: it never ends. Hand over to the normal loop.
	create_rm_bd(rm_cap, rbp, ((m->seg_clocks * 256) ^ 0xFFFFFFFF) + 1);
	emit_lea_r32_m32(rbp, &rm_cap);
	normal_sites[num_normal++] = emit_jmp_rel32_fwd();

	//
	// Exit: the add/cmp flags are still in host EFLAGS. Store what is needed, then
	// charge the cycles of the n = 257 - ecx iterations.
	//
	patch_rel32_here(exit_site);
	{
		u8 f = m->writer->commit_flags;
		if(f & PNES_FLAG_Z)
		{
			set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, Z));
			emit_setz_m8(&rm);
		}
		if(f & PNES_FLAG_N)
		{
			set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, N));
			emit_sets_m8(&rm);
		}
		if(f & PNES_FLAG_C)
		{
			emit_cmc(); // x64 cmp borrow is the inverse of the 6502 carry
			set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C));
			emit_setc_m8(&rm);
		}
	}
	emit_mov_r32_i32(rax, 257);
	emit_sub_r32_r32(rax, rcx);
	emit_imul_r32_r32_i32(rax, rax, m->seg_clocks);
	emit_sub_r32_r32(rbp, rax);
	u32 after_site = emit_jmp_rel32_fwd();

	for(u32 s = 0; s < num_normal; ++s)
	{
		patch_rel32_here(normal_sites[s]);
	}

	// The normal loop follows. Its head cycle op resets the flag state anyway.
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
		// A variant of the mapped bank: it is the entry until the bank changes (jit_sync_entries).
		pnes_trap_assert(b->bank_id == pnes->jit_entry_bank, "Variant for a bank that is not mapped\n");
		jit_note_bank_block(b->bank_id, b->addr);
		pnes->jit_entry[b->addr] = ep;
	}
	else
	{
		// Pure: the entry, unless the mapped bank has its own variant here.
		const u8 cur = jit_cur_bank();
		if((JIT_FIXED_BANK == cur) || !jit_slot(cur, b->addr)->allocation)
		{
			pnes->jit_entry[b->addr] = ep;
		}
	}

	return page;
}

jit_page_t *jit_assemble_block(block_t *b)
{
	u32 i;
	instruction_t *p = b->instr;
	u32 ep_offset;
	u32 cycle_exit_len = len_cond_cycle_exit();

	jit_chain_ctx_t chain_ctx = {0};
	jit_fwd_ctx_t fwd_ctx = {0};

	pnes_trap_assert(0 != b->num_instr, "Nah?? Or?? Wat???");

	pnes->jit_block = b;
	emit_new_block();

	ep_offset = write_prologue(b);

	u32 curr_ccycle = 0;

	memset_loop_t memset_loops[4];
	u32 num_memset_loops = 0;
	u32 memset_after_site[4] = { 0 };
	// Not with exact timing: the lean loop runs without looking at the budget.
	for(i = 0; !pnes->jit_exact_timing && (i < b->num_instr) && (num_memset_loops < pnes_countof(memset_loops)); ++i)
	{
		if((op_jcc == b->instr[i].operation) && find_memset_loop(b, i, memset_loops + num_memset_loops))
		{
			++num_memset_loops;
		}
	}

	for(i = 0; i < b->num_instr; ++i)
	{
		bool rc = true;
		u32 cycle_exit = 0;

		exact_pending = PNES_CPU_TO_MASTER((u32)p->pending);
		exact_trust_consts = (0 == i) || (exact_trust_consts && !(p->flags & JIT_IFLAG_BRANCH_TARGET));
		exact_pc = 0;
		if(pnes->jit_exact_timing && p->org_op)
		{
			u32 size = 2;
			switch(p->org_op->oper)
			{
				case oper_none: case oper_acc: size = 1; break;
				case oper_abs: case oper_abs_x: case oper_abs_y: case oper_ind: case oper_jmp: size = 3; break;
				default: break;
			}
			exact_pc = 0x10000 | (u16)(p->org_addr + size);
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

		// Carry known at translation time (optimize_block).
		pnes->known_c = (p->flags & JIT_IFLAG_KNOWN_C0) ? 0 : ((p->flags & JIT_IFLAG_KNOWN_C1) ? 1 : -1);

		for(u32 l = 0; l < num_memset_loops; ++l)
		{
			if(memset_loops[l].head == i)
			{
				// Before the head's emit_offset, the back edge must not jump into the lean loop.
				memset_after_site[l] = emit_memset_loop(memset_loops + l);
			}
			else if((memset_loops[l].jcc + 1) == i)
			{
				// Lean loop exit lands here, with flags only in memory.
				patch_rel32_here(memset_after_site[l]);
				pnes->valid_flags = 0;
			}
		}

		// Merge point.
		if(resolve_fwd_branches(&fwd_ctx, p))
		{
			pnes->valid_flags = 0;
		}

		p->emit_offset = emit_current_offset();
		write_page_cross_penalty(p);
		//if(p->org_addr == 0x8000)
		//{
		//	emit_u8(0xcc);
		//}

		switch(p->operation)
		{
			case op_ccycles:
				cycle_exit = curr_ccycle * cycle_exit_len;
				++curr_ccycle;
				// fall-through
			case op_cycles:
#ifdef PNES_STATS
				emit_stats_segment(b, i);
#endif
				rc = write_op_cycles(p, cycle_exit);
				break;
			case op_jcc:
				rc = write_op_jcc(b, p, &fwd_ctx);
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
				rc = write_op_ret(b, p, &chain_ctx);
				break;
			case op_drop:
				rc = write_op_drop(p);
				break;
			case op_jmpend:
				rc = write_op_jmp(p, &chain_ctx);
				break;
			case op_ccend:
				rc = write_cc_end(p, &chain_ctx);
				break;
			case op_inf:
				rc = write_op_inf(p);
				break;
			default:
				pnes_fatal("Unsupported operation: 0x%02X\n", p->operation);
		}
		if(!rc)
		{
			pnes_fatal("Unsupported operand: 0x%02X\n", p->operation);
		}

		// Flags the following branch reads from host must be valid.
		pnes_trap_assert(p->host_flags == (pnes->valid_flags & p->host_flags),
			"Host flags %02X not valid after op %d at $%04X\n", p->host_flags, p->operation, p->org_addr);
		pnes->host_flags = 0;
		pnes->known_c = -1;

		++p;
	}

	if(pnes->emitter.error)
	{
		pnes_fatal("Errored 2 :((\n");
	}
	pnes_trap_assert(0 == fwd_ctx.num_sites, "Forward branch without target\n");

	u64 code_size = 0;
	u8 *allocation = emit_finish_block(&code_size);
	(void)code_size;

	// Apply compile-time chain fixups now that the final address is known.
	for(u32 f = 0; f < chain_ctx.num_fixups; ++f)
	{
		patch_write_rel32(allocation + chain_ctx.fixups[f].offset,
			chain_ctx.fixups[f].target);
	}

	// Register deferred backpatch if we emitted an unlinked epilogue.
	if(chain_ctx.has_deferred)
	{
		jit_patch_site_t site;
		site.epilogue_addr = allocation + chain_ctx.deferred_epilogue_offset;
		site.taken_addr = chain_ctx.deferred_taken;
		site.fallthrough_addr = chain_ctx.deferred_fallthrough;
		site.cc = chain_ctx.deferred_cc;
		site.epilogue_size = chain_ctx.deferred_epilogue_size;
		site.is_conditional = chain_ctx.deferred_is_conditional;
		site.domain = b->bank_id;
		add_pending_patch(&site);
	}

	jit_page_t *page = insert_jit_block(b, allocation, allocation + ep_offset);

#ifdef PNES_STATS
	pnes_stats_note_block(b->addr, allocation, code_size, ep_offset);

	// <host start> <bank> then <host offset>:<guest addr>:<ctx>:<il op> per IL instruction.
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

	// A conditional exit with one side already compiled can be linked right away.
	if(chain_ctx.has_deferred && chain_ctx.deferred_is_conditional)
	{
		resolve_pending_patches(chain_ctx.deferred_taken);
		resolve_pending_patches(chain_ctx.deferred_fallthrough);
	}

	return page;
}


