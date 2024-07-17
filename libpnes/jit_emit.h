#ifndef __PNES_JIT_EMIT_H_DEF__
#define __PNES_JIT_EMIT_H_DEF__

#include "pnes.h"

static void emit_new_block(void)
{
	code_emitter_t *ce = &pnes->emitter;

	pnes_trap_assert(0 == ce->error && 0 == ce->code, "Bad emit state.\n");
	pnes->valid_flags = 0;
}

static u8 *emit_finish_block(u64 *size)
{
	u8 *code;
	code_emitter_t *ce = &pnes->emitter;

	pnes_trap_assert(0 == ce->error && 0 != ce->code, "Bad state.");
	//
	// Shrink to minimum size.
	//
	if(ce->code != pheap_realloc(pnes->exec, ce->code, ce->offset))
	{
		pnes_fatal("pheap borked itself :(\n");
	}

	code = ce->code;

	if(NULL != size)
	{
		*size = ce->offset;
	}

	memset(&pnes->emitter, 0, sizeof(pnes->emitter));
	return code;
}

#define EMIT_GROW_BY 32

static bool realloc_emitter(u64 n)
{
	u8 *new_code;
	code_emitter_t *ce = &pnes->emitter;
	u64 new_size;
	u64 bytes_left = (ce->allocated - ce->offset);

	if(ce->error)
	{
		return false;
	}

	if(bytes_left >= n)
	{
		return true;
	}
	
	if((n - bytes_left) > EMIT_GROW_BY)
	{
		new_size = (ce->allocated + (n - bytes_left)) + EMIT_GROW_BY;
	}
	else
	{
		new_size = ce->allocated + EMIT_GROW_BY;
	}

	if(NULL == (new_code = pheap_realloc(pnes->exec, ce->code, new_size)))
	{
		ce->error = 1;
		return false;
	}

	ce->code = new_code;
	ce->allocated = new_size;

	return true;
}

static u32 emit_current_offset(void)
{
	return (u32)pnes->emitter.offset;
}

static void emit_bytes(const void *p, u64 n)
{
	code_emitter_t *ce = &pnes->emitter;

	if(!realloc_emitter(n))
	{
		return;
	}

	memcpy(ce->code + ce->offset, p, n);
	ce->offset += n;
}

static void emit_u8(u8 v)
{
	emit_bytes(&v, sizeof(v));
}

static void emit_u16(u16 v)
{
	emit_bytes(&v, sizeof(v));
}

static void emit_u32(u32 v)
{
	emit_bytes(&v, sizeof(v));
}

static void emit_u64(u64 v)
{
	emit_bytes(&v, sizeof(v));
}

#endif

