#include "pnes.h"
#include "emulator.h"
#include "mapper.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <time.h>

static u32 GetTickCount(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (ts.tv_nsec / 1000000) + (ts.tv_sec * 1000);
}
#endif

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

static int test_emulator()
{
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
		emu_step();
		++tested_instructions;

		if(pnes->pc == pc_old)
		{
			if(0xAF6D == pnes->pc  || 0xAE30 == pnes->pc)
			{
				printf("Test successful. Stats: %lld instructions, %lld cycles, %lld frames!\n",
					(long long)tested_instructions, (long long)(pnes->emuclk / 12), (long long)(pnes->emuclk/12)/29780);
				break;
			}

			pnes_errorf("TEST FAILED: Trapped at 0x%04X\n", pnes->pc);
			return 100;
		}
		pc_old = pnes->pc;
	}
	return 0;
}

static int test_dt()
{
	for(;;)
	{
		u32 ret = jit_exec();
		if(JIT_EXIT_INFINITE_LOOP == ret)
		{
			printf("Infinite loop at: 0x%04X\n", pnes->pc);
			break;
		}
		else if(JIT_EXIT_INTERRUPT == ret)
		{
			pnes->intclk = 0x7FFFFFFF;			
		}
		else
		{
			printf("Tests failed: %d\n", ret);
			exit(123);
		}
	}
	return 0;
}

int run_tests()
{
	int rc;
#ifdef PNES_WIN
	// test_image = read_file("test_data\\test_no_selfmod.bin", &test_size);
	test_image = read_file("test\\test_data\\test_no_selfmod.bin", &test_size);
#else
	test_image = read_file("test/test_data/test_no_selfmod.bin", &test_size);
#endif

	if(!test_image)
	{
		pnes_errorf("Test failed.\n");
		return 123;
	}

	if(!pnes_initialize(NULL, NULL))
	{
		pnes_errorf("No emu :(\n");
		return 666;
	}

	//if(!pnes_load_rom("C:\\Users\\pelle\\Downloads\\Ice Climber (USA, Europe, Korea) (En)\\Ice Climber (USA, Europe, Korea) (En).nes"))
	//{
	//	return 777;
	//}

	//emu_power();
	//jit_exec();

	mapper_initialize(0, 0);
	emu_power();
	memcpy(pnes->rom, test_image + 0x8000, test_size - 0x8000);

	// printf("Press for fisk...\n");
	// getchar();

	printf("Starting emulator tests...\n");

	u32 start = GetTickCount();
#if 0
	for(int i = 0; i < 16; ++i)
	{
		memcpy(pnes->ram, test_image, 0x400);
		pnes->pc = 0x8000;
		if(0 != test_emulator())
		{
			printf("*** TEST FAILED ***\n");
			break;
		}
	}
	printf("Took: %d ms\n", GetTickCount() - start);
#endif

	start = GetTickCount();
	printf("Running pass to translate everything...\n");
	memcpy(pnes->ram, test_image, 0x400);
	pnes->pc = 0x8000;
	rc = test_dt();
	if(0 != rc)
	{
		printf("BORK\n");
		return 123;
	}
	printf("Dynamic translation took: %d ms\n", GetTickCount() - start);
	printf("Starting DT tests...\n");
	start = GetTickCount();
	for(int i = 0; i < 16; ++i)
	{
		memcpy(pnes->ram, test_image, 0x400);
		pnes->pc = 0x8000;
		if(0 != test_dt())
		{
			printf("*** TEST FAILED ***\n");
			break;
		}
	}
	u32 dt_ms = GetTickCount() - start;
	printf("Took: %d ms\n", dt_ms);
	printf("DT ran %lld instruction; %lld instructions per ms.\n",
		(long long)tested_instructions, (long long)(tested_instructions / dt_ms));
	printf("JIT emitted %lld instructions from %lld instructions.\n",
		(long long)pnes->emitted_instructions, (long long)pnes->interpreted_instructions);
	free(test_image);
	return rc;
}

int main()
{
	return run_tests();
}



