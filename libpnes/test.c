#include "pnes.h"

#include <stdio.h>
#include <stdlib.h>

static u8 *read_file(const char *filename, size_t *size)
{
	u8 *p = NULL;
	size_t filesize;
	FILE *fp = fopen(filename, "rb");
	if(!fp)
	{
		pnes_errorf("Unable to open file %s\n", filename);
		return NULL;
	}

	fseek(fp, 0, SEEK_END);
	filesize = ftell(fp);
	fseek(fp, 0, SEEK_SET);

	if(0 == filesize)
	{
		pnes_errorf("File %s is empty.\n", filename);
		goto error_exit;
	}

	if(NULL == (p = malloc(filesize)))
	{
		pnes_errorf("Unable to allocate bytes.\n");
		goto error_exit;
	}

	if(filesize != fread(p, 1, filesize, fp))
	{
		pnes_errorf("Unable to read file\n");
		goto error_exit;
	}

	if(size)
	{
		*size = filesize;
	}

	fclose(fp);
	return p;

error_exit:
	if(p)
	{
		free(p);
	}
	fclose(fp);
	return NULL;
}

static u8 *test_image;
static size_t test_size;
static u64 tested_instructions = 0;

static int run_test()
{
	u16 pc_old = pnes.pc;
	for(;;)
	{
#if 0
		decode_t d;
		emu_dump();
		if(!decode_at(&d, pnes.pc))
		{
			pnes_errorf("Unable to decode at %04X\n", pnes.pc);
			return 99;
		}
#endif
		/*
		if(d.operand.as_u16 == d.addr &&
			(oper_jmp == d.op->oper || oper_rel == d.op->oper))
		{
			printf("%04X %04X %04X\n", pnes.pc, d.operand.as_u16, d.addr);
			pnes_errorf("TEST FAILED: Trapped at 0x%04X\n", pnes.pc);
			return 100;
		}
		*/

		jit_translate_at(pnes.pc);
		exit(0);
		// if(!jit_exec(pnes.pc))
		{
			emu_step();
			++tested_instructions;
		}

		if(pnes.pc == pc_old)
		{
			if(0xAF6D == pnes.pc)
			{
				pnes_logf("Test successful. Stats: %lld instructions, %lld cycles, %lld frames!\n", (long long)tested_instructions, (long long)pnes.cpu_cycles, (long long)pnes.cpu_cycles/29780);
				break;
			}

			pnes_errorf("TEST FAILED: Trapped at 0x%04X\n", pnes.pc);
			return 100;
		}
		pc_old = pnes.pc;
	}
	return 0;
}

int main()
{
	int rc;
		
	test_image = read_file("test_data/6502_functional_test.bin", &test_size);

	if(!test_image)
	{
		pnes_errorf("Test failed.\n");
		return 123;
	}

	pnes.prg_bank = 0;
	pnes.num_prg_banks = 1;

	pnes.jit_pages = calloc(1, sizeof(*pnes.jit_pages) * ((u32)pnes.num_prg_banks) * 0x8000);

	emu_init();

	for(int i = 0; i < 16; ++i)
	{
		for(int x = 0; x < (0x8000 / PNES_PAGE_SIZE); ++x)
		{
			pnes.page_table[PT_IDX(0x8000) + x] = 
				calloc(1, sizeof(page_entry_t));
			memcpy(pnes.page_table[PT_IDX(0x8000) + x]->data, 
				test_image + 0x400 + (0x400 * x), 0x400);
		}

		memcpy(pnes.page_table[PT_IDX(0xFFFA)]->data, (test_image + test_size) - 0x400, 0x400);
		memcpy(pnes.page_table[0]->data, test_image, 0x400);
		
		emu_power();
		pnes.pc = 0x8000;

		rc = run_test();
		if(0 != rc)
		{
			break;
		}
	}
	
	free(test_image);
	return rc;
}




