#include "pnes.h"

#include <stdio.h>

int main()
{
	for(u32 i = 0; i < 0x100; ++i)
	{
		pnes.ram[i] = (u8)i;
	}
	
	disasm_t d;

	for(u16 i = 0; i < 0x100; ++i)
	{
		printf("%04X: %s\n", i, disasm_at_with_asm(&d, i));
	}
	return 0;
}

