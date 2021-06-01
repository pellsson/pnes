#include "pnes.h"

#ifdef PNES_WIN
	#define WIN32_LEAN_AND_MEAN
	#include <windows.h>
#else
	#include <sys/mman.h>
#endif

#define JIT_MAX_DATA	(1ULL * 1024ULL * 1024ULL * 1024ULL)

static uint8_t virtual_segment[JIT_MAX_DATA];

//
// This steaming hot garbage should be rewritten using a heap, but thats for another day...
//
#define JIT_BLOCK_ALLOC (64 * 1024 * 1024)

static u32 jit_bytes_left = 0;
static u8 *jit_block = NULL;

static bool jit_alloc_new_block(void)
{
#ifdef PNES_WIN
	if(NULL == (jit_block = VirtualAlloc(NULL, JIT_BLOCK_ALLOC, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)))
	{
		pnes_errorf("Unable to allocate executable memory :(\n");
		return false;
	}
#else
	if(MAP_FAILED == (jit_block = mmap(NULL, JIT_BLOCK_ALLOC,
		(PROT_READ | PROT_WRITE | PROT_EXEC), (MAP_PRIVATE | MAP_ANON), -1, 0)))
	{
		pnes_errorf("Unable to allocate executable memory :(\n");
		return false;		
	}
#endif
	jit_bytes_left = JIT_BLOCK_ALLOC;
	return false;
}

void *jit_alloc(u32 n)
{
	u8 *ptr;
	n += 2;
	if(jit_bytes_left < n)
	{
		pnes_trap_assert(n < JIT_BLOCK_ALLOC, "Too big...");
		pnes_trap_assert(jit_alloc_new_block(), "Need more rams.");
	}

	ptr = jit_block;

	jit_block += n;
	jit_bytes_left -= n;

	*ptr = 0xCC; // int3
	*(ptr + n - 1) = 0xCC; // int3
	return (ptr + 1);
}


