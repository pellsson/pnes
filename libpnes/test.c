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

static u16 addr_to_offset(u16 addr)
{
	u16 off = addr - 0x8000;

	if(addr < 0x8000)
	{
		pnes_errorf("Cart address less than expected (%04X)\n", addr);
		exit(1);
	}

	if(off > (test_size - 0x400))
	{
		pnes_errorf("Reading outside of cart image (%04X)\n", addr);
		exit(2);
	}

	return off;
}

static u8 test_read_u8(u16 addr)
{
	if(addr >= 0xFFFA && addr < test_size)
	{
		return test_image[addr];
	}

	u16 off = addr_to_offset(addr);
	return test_image[0x400 + off];
}

static void test_write_u8(u16 addr, u8 v)
{
	// pnes_logf("WROTE TO CART: %04X = %02X\n", addr, v);
	u16 off = addr_to_offset(addr);
	test_image[0x400 + off] = v;
}

static u64 tested_instructions = 0;

static int run_test()
{
	decode_t d;
	u16 pc_old = pnes.pc;
	for(;;)
	{
#if 0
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
		emu_step();
		++tested_instructions;

		if(pnes.pc == pc_old)
		{
			if(0xAF6D == pnes.pc)
			{
				pnes_logf("All tests passed successfully (%ld instructions)!\n", tested_instructions);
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
	for(int i = 0; i < 16; ++i)
	{
		test_image = read_file("test_data/6502_functional_test.bin", &test_size);

		if(!test_image)
		{
			pnes_errorf("Test failed.\n");
			return 123;
		}

		pnes.mapper_read_u8 = test_read_u8;
		pnes.mapper_write_u8 = test_write_u8;
		emu_init();

		memcpy(pnes.ram, test_image, 0x400);
		pnes.pc = 0x8000;

		rc = run_test();
		if(0 != rc)
		{
			break;
		}

		free(test_image);
	}
	
	return rc;
}




