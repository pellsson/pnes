#include "pnes.h"
#include "emulator.h"

#include <stdio.h>
#include <stdlib.h>

#include <windows.h>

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

extern bool jit_translate_at(u16 addr);

static int run_test()
{
#if 1
	u32 ret = jit_exec();
	if(ret != JIT_EXIT_INFINITE_LOOP)
	{
		printf("Tests failed :(\n");
		exit(123);
	}
#else
	u16 pc_old = pnes->pc;
	for(;;)
	{
#if 0
		decode_t d;
		emu_dump();
		if(!decode_at(&d, pnes->pc))
		{
			pnes_errorf("Unable to decode at %04X\n", pnes->pc);
			return 99;
		}
#endif
		/*
		if(d.operand.as_u16 == d.addr &&
			(oper_jmp == d.op->oper || oper_rel == d.op->oper))
		{
			printf("%04X %04X %04X\n", pnes->pc, d.operand.as_u16, d.addr);
			pnes_errorf("TEST FAILED: Trapped at 0x%04X\n", pnes->pc);
			return 100;
		}
		*/
		emu_step();
		++tested_instructions;

		if(pnes->pc == pc_old)
		{
			if(0xAF6D == pnes->pc  || 0xAE30 == pnes->pc)
			{
				pnes_logf("Test successful. Stats: %lld instructions, %lld cycles, %lld frames!\n", (long long)tested_instructions, (long long)pnes->cpu_cycles, (long long)pnes->cpu_cycles/29780);
				break;
			}

			pnes_errorf("TEST FAILED: Trapped at 0x%04X\n", pnes->pc);
			return 100;
		}
		pc_old = pnes->pc;
	}
#endif
	return 0;
}

int main()
{
	int rc;

#ifdef PNES_WIN
	// test_image = read_file("test_data\\test_no_selfmod.bin", &test_size);
	test_image = read_file("A:\\code\\pnes\\libpnes\\test_data\\test_no_selfmod.bin", &test_size);
#else
	test_image = read_file("test_data/test_no_selfmod.bin", &test_size);
#endif

	if(!test_image)
	{
		pnes_errorf("Test failed.\n");
		return 123;
	}

	if(!pnes_initialize())
	{
		pnes_errorf("No emu :(\n");
		return 666;
	}

	memcpy(pnes->rom, test_image + 0x8000, test_size - 0x8000);

	memcpy(pnes->ram, test_image, 0x400);
	pnes->pc = 0x8000;
	rc = run_test();

	DWORD start = GetTickCount();

	for(int i = 0; i < 16; ++i)
	{
		memcpy(pnes->ram, test_image, 0x400);
		
		pnes->pc = 0x8000;

		rc = run_test();
		if(0 != rc)
		{
			break;
		}
	}

	printf("Took: %d ms\n", GetTickCount() - start);

	free(test_image);
	return rc;
}




