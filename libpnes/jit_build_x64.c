#include "jit_private.h"
#include "pnes.h"
#include "gen_lookups.h"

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

static u8 *get_block_entrypoint(u16 addr)
{
	if(addr < ROM_BASE)
	{
		return NULL;
	}

	jit_page_t *page = pnes->jit_pages + JIT_INDEX(addr);
	return page->entrypoint;
}

//
// Backpatch registry — simple growable array. Scanned linearly when a new
// block is compiled. Only runs at translation time, never in the hot path.
//

typedef struct jit_patch_site
{
	u8 *epilogue_addr;
	u16 taken_addr;
	u16 fallthrough_addr;
	u8 cc;
	u8 epilogue_size;
	u8 is_conditional;
}
jit_patch_site_t;

typedef struct jit_patch_list
{
	jit_patch_site_t *entries;
	u32 count;
	u32 capacity;
}
jit_patch_list_t;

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

		u8 *taken_ep = get_block_entrypoint(p->taken_addr);
		u8 *fallthrough_ep = p->is_conditional
			? get_block_entrypoint(p->fallthrough_addr)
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
#else
	#define a_reg rbx
	#define x_reg r12
	#define y_reg r13
	#define sp_reg r14
	#define pnes_reg r15

	#define arg0_reg rdi
	#define arg1_reg rsi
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
			else if(5 == rm->base || 15 == rm->base)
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
			if(0 == rm->disp)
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

static void emit_sub_r32_i32(u8 dst, u32 src)
{
	create_rm_b(rm, dst);
	emit_enc_op(0x81, 0x05, &rm, src, EMIT_IMM32);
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

static void emit_mov_r64_m64(u8 src, const rm_operand_t *rm)
{
	emit_enc_op(0x8B, src, rm, 0, EMIT_OPERAND_64 | EMIT_MEM);
}

static void emit_lea_r64_m64(u8 dst, const rm_operand_t *rm)
{
	emit_enc_op(0x8D, dst, rm, 0, EMIT_MEM | EMIT_OPERAND_64);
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

static void emit_call_m64(const rm_operand_t *rm)
{
	emit_enc_op(0xFF, 2, rm, 0, EMIT_MEM | EMIT_USE_GROUP);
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

static void reg_commit_flags(u8 reg, u8 flags)
{
	if(!flags)
	{
		return;
	}

	commit_vc(flags);
	
	if(flags & (PNES_FLAG_N | PNES_FLAG_Z))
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
	if(!flags)
	{
		return;
	}
	
	commit_vc(flags);

	if(flags & (PNES_FLAG_N | PNES_FLAG_Z))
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

static pnes_inline bool is_fixed(const page_info_t *pg)
{
	return 0 != (PAGE_FLAG_FIXED & pg->flags);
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

static pnes_inline void begin_call(void)
{
	//
	// lea rsp, [rsp-0x28]
	//
	create_rm_bd(rm, rsp, (0x28 ^ 0xFFFFFFFF) + 1); // -1
	emit_lea_r64_m64(rsp, &rm);
}

static pnes_inline void end_call(void)
{
	create_rm_bd(rm, rsp, 0x28);
	emit_lea_r64_m64(rsp, &rm);
	/*
	emit_pop_r64(rax);

	*/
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

	begin_call();

	if(io_read_memory(p))
	{
		emit_mov_r32_i32(arg0_reg, addr);
		if(emit_no_reg != offset_reg)
		{
			emit_add_r64_r64(arg0_reg, offset_reg);
		}
		set_rm_bd(rm, pnes_reg, read_off);
		emit_call_m64(&rm);

		pnes->valid_flags = 0;
	}

	load_flags(p);	// must not use rax
	io(p, arg);

	if(io_write_memory(p))
	{
		//
		// TODO - Maybe save host flags here too keep the valid?
		//
		emit_mov_r32_r32(arg1_reg, rax);
		emit_mov_r32_i32(arg0_reg, addr);
		if(emit_no_reg != offset_reg)
		{
			emit_add_r64_r64(arg0_reg, offset_reg);
		}
		set_rm_bd(rm, pnes_reg, write_off);
		emit_call_m64(&rm);
		pnes->valid_flags = 0;
	}

	end_call();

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
		else if(is_fixed(pg))
		{
			u32 base_off = (u32)(uptr)(pg->data - (u8 *)pnes);
			u32 off = (opr->addr < PAGE_SIZE) ? (opr->addr & 0x7FF) : pnes_page_off(opr->addr);
			set_rm_bd(rm, pnes_reg, (base_off + off));
			return emit_memory_inst(p, &rm, read, write, arg, after);
		}
		pnes_fatal("Fix switchable bank access. PC: %08X\n", p->org_addr);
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

		if(pnes_page_idx(opr->addr) != pnes_page_idx(opr->addr + 0xFF))
		{
			const page_info_t *pg2 = pnes->page_table + pnes_page_idx(opr->addr);
			if(is_io(p, pg2) || !is_fixed(pg2))
			{
				pnes_fatal("Fix this strange page overlap hackery.");
			}
		}

		if(is_io(p, pg))
		{
			return emit_io_inst_abs(p, opr->addr, index_reg, io, arg);
		}
		else if(is_fixed(pg))
		{
			u32 base_off = (u32)(uptr)(pg->data - (u8 *)pnes);
			set_rm_bid(rm, pnes_reg, index_reg, (base_off + pnes_page_off(opr->addr)));
			return emit_memory_inst(p, &rm, read, write, arg, after);
		}
		else
		{
			pnes_fatal("Solve !fixed abs+n");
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

		const u8 *const start = (const u8 *)(read_access ? jit_read_page_table : jit_write_page_table);
		const u8 *const end = (const u8 *)(read_access ? jit_read_page_table_end : jit_write_page_table_end);
		emit_bytes(start, (u64)(end - start));
		pnes->valid_flags = 0;

		set_rm_b(rm, memory_reg);
		return emit_memory_inst(p, &rm, read, write, arg, after);
	}
	else if(oper_ind_y == type)
	{
		pnes_trap_assert(opr->addr < 0x100, "kek y?");

		if(0xFF == opr->addr)
		{
			pnes_fatal("Implement this :(");
		}
		set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, ram) + opr->addr);
		// mov mr, word [zpg_addr]
		emit_movzx_r64_m16(memory_reg, &rm);
		// add mr, y ; with carry
		emit_add_r64_r64(memory_reg, y_reg);
		const u8 *const start = (const u8 *)(read_access ? jit_read_page_table : jit_write_page_table);
		const u8 *const end = (const u8 *)(read_access ? jit_read_page_table_end : jit_write_page_table_end);
		emit_bytes(start, (u64)(end - start));
		pnes->valid_flags = 0;

		set_rm_b(rm, memory_reg);
		return emit_memory_inst(p, &rm, read, write, arg, after);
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

		create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, C));
		emit_setc_m8(&rm);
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
	enc_ba valid = (mnem_txs == p->org_op->mnem) ? no_flag_update : clear_nz_valid;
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

static bool write_op_add(const instruction_t *p)
{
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
	pnes->valid_flags &= ~PNES_FLAG_C; // All but CF invalidated by the x64 dec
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
	pnes->valid_flags &= ~PNES_FLAG_C; // All but CF invalidated by the x64 inc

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

		if(((addr + 1) & 0xFF00) != (addr & 0xFF00))
		{
			// IND is add without carry, if it intersects page boundaries we must honor that.
			// For now just die. For later, force emulation. For later later, fix.
			pnes_fatal("Force emulation...");
		}

		if(pg->flags & PAGE_FLAG_IO_READ)
		{
			pnes_fatal("Solve this!");
		}

		if(!(pg->flags & PAGE_FLAG_FIXED))
		{
			pnes_fatal("Solve this too :(");
		}

		emit_mov_r64_i64(memory_reg, (uptr)(pg->data + (addr & PAGE_OFFSET_MASK)));
		create_rm_b(rm, memory_reg);
		emit_movzx_r64_m16(transfer_reg, &rm);

		emit_bytes((const void *)jmp_epilogue, jmp_epilogue_size);
	}
	else if(il_oper_jmp == dst->type)
	{
		u8 *target_ep = get_block_entrypoint(dst->addr);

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

static bool write_op_ret(const instruction_t *p)
{
	const il_operand_t * const dst = p->operand;

	create_rm_bid(rm, pnes_reg, sp_reg, pnes_offsetof(pnes_state_t, ram) + 0x100);

	emit_inc_r8(sp_reg);
	emit_movzx_r32_m8(transfer_reg, &rm);
	emit_inc_r8(sp_reg);
	emit_movzx_r32_m8(clobber0_reg, &rm);
	emit_shl_r32_i8(clobber0_reg, 8);
	emit_or_r32_r32(transfer_reg, clobber0_reg);
	
	pnes_trap_assert(il_oper_imm == dst->type, "Must include ret-displacement.");
	
	if(0 != dst->immidiate)
	{
		if(1 == dst->immidiate)
		{
			emit_inc_r32(transfer_reg);
		}
		else
		{
			pnes_fatal("Why?");
		}
	}

	emit_bytes((const void *)jmp_epilogue, jmp_epilogue_size);
	return true;
}

static void do_bit_io(const instruction_t *inst, u8 arg)
{
	rm_operand_t rm_flag;

	(void)arg;
	(void)inst;

	if(pnes->hack_commit_flags & PNES_FLAG_Z)
	{
		emit_test_r8_r8(a_reg, rax);
		set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, Z));
		emit_setz_m8(&rm_flag);
	}
	if(pnes->hack_commit_flags & PNES_FLAG_N)
	{
		emit_test_r8_i8(a_reg, 0x80);
		set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, N));
		emit_setnz_m8(&rm_flag);
	}
	if(pnes->hack_commit_flags & PNES_FLAG_V)
	{
		emit_test_r8_i8(a_reg, 0x40);
		set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, V));
		emit_setnz_m8(&rm_flag);
	}
	pnes->valid_flags = 0;
}

static void do_bit(u8 reg, const rm_operand_t *rm)
{
	rm_operand_t rm_flag;

	pnes_trap_assert(a_reg == reg, "must be a??");

	if(pnes->hack_commit_flags & PNES_FLAG_Z)
	{
		set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, Z));
		emit_test_m8_r8(rm, reg);
		emit_setz_m8(&rm_flag);
	}
	if(pnes->hack_commit_flags & PNES_FLAG_N)
	{
		set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, N));
		emit_test_m8_i8(rm, 0x80);
		emit_setnz_m8(&rm_flag);
	}
	if(pnes->hack_commit_flags & PNES_FLAG_V)
	{
		set_rm_bd(rm_flag, pnes_reg, pnes_offsetof(pnes_state_t, V));
		emit_test_m8_i8(rm, 0x40);
		emit_setnz_m8(&rm_flag);
	}
	pnes->valid_flags = 0;
}

static bool write_op_bit(instruction_t *p)
{
	pnes->hack_commit_flags = p->commit_flags;
	p->commit_flags = 0;
	return emit_memory_operation(p, p->operand + 1, do_bit, 0, do_bit_io, a_reg, no_flag_update);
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

	rm_operand_t rm;

	// set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, cpuclk));
	// emit_add_m64_i32(&rm, operand->value);
	set_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, intclk));
	emit_sub_m32_i32(&rm, operand->value);

	pnes->valid_flags = 0;

	if(op_ccycles == p->operation)
	{
		emit_rel_jle(emit_current_offset(), exit_to);
	}

	return true;
}

const instruction_t *get_target_instruction(const block_t *b, u16 addr)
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

static bool write_op_jcc(const block_t *b, const instruction_t *p)
{
	const instruction_t *to = get_target_instruction(b, p->operand[0].addr);
	if(!to)
	{
		pnes_fatal("Branch target is not in the block!?\n");
	}
	
	if(to->emit_offset >= p->emit_offset)
	{
		pnes_fatal("We support this!?");
	}

	// load_flags(p);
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

static u32 len_cond_cycle_exit(void)
{
	create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_exit_int_reason));
	return len_mov_r32_i32(transfer_reg, 1234) + len_jmp_m64(&rm);
}

static u32 write_prologue(const block_t *b)
{
	u32 entrypoint = 0;

	for(u32 i = 0; i < b->num_instr; ++i)
	{
		const instruction_t *p = b->instr + i;
		if(op_ccycles == p->operation)
		{
			emit_mov_r32_i32(transfer_reg, p->org_addr);
			create_rm_bd(rm, pnes_reg, pnes_offsetof(pnes_state_t, jit_exit_int_reason));
			emit_jmp_m64(&rm);

			entrypoint += len_mov_r32_i32(transfer_reg, p->org_addr) + len_jmp_m64(&rm);
		}
	}

	return entrypoint;
}

static jit_page_t *insert_jit_block(const block_t *b, u8 *alloc, u8 *ep)
{
	pnes_trap_assert(b->addr >= 0x8000, "out of bounds...");
	
	jit_page_t *page = pnes->jit_pages + JIT_INDEX(b->addr);

	pnes_trap_assert(0 == page->allocation, "JIT page already translated.");

	page->allocation = alloc;
	page->entrypoint = ep;

	return page;
}

jit_page_t *jit_assemble_block(block_t *b)
{
	u32 i;
	instruction_t *p = b->instr;
	u32 ep_offset;
	u32 cycle_exit_len = len_cond_cycle_exit();

	jit_chain_ctx_t chain_ctx = {0};

	pnes_trap_assert(0 != b->num_instr, "Nah?? Or?? Wat???");

	emit_new_block();

	ep_offset = write_prologue(b);

	u32 curr_ccycle = 0;

	for(i = 0; i < b->num_instr; ++i)
	{
		bool rc = true;
		u32 cycle_exit = 0;

		if(p->flags & JIT_IFLAG_DONT_ASSEMBLE)
		{
			++p;
			continue;
		}

		pnes->interpreted_instructions += 1;

		if(pnes->emitter.error)
		{
			pnes_fatal("Errored :((\n");
		}

		p->emit_offset = emit_current_offset();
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
				rc = write_op_cycles(p, cycle_exit);
				break;
			case op_jcc:
				rc = write_op_jcc(b, p);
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
				rc = write_op_ret(p);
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
		++p;
	}

	if(pnes->emitter.error)
	{
		pnes_fatal("Errored 2 :((\n");
	}

	u8 *allocation = emit_finish_block(NULL);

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
		add_pending_patch(&site);
	}

	jit_page_t *page = insert_jit_block(b, allocation, allocation + ep_offset);

	resolve_pending_patches(b->addr);

	return page;
}


