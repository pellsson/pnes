//
// Benchmark harness (Windows), run via bench-windows.bat. Pinned to core 0 at high priority,
// every run timed with QueryPerformanceCounter.
//
#include "pnes.h"
#include "emulator.h"
#include "mapper.h"

#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static u8 *img;
static size_t img_size;
static LARGE_INTEGER freq;

static double now_ms(void)
{
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static void load_rom(void)
{
	memcpy(pnes->rom, img + 0x8000, img_size - 0x8000);
}

static void setup(void)
{
	memcpy(pnes->ram, img, 0x400);
	pnes->pc = 0x8000;
}

static int is_success_pc(u16 pc)
{
	return (0xAF6D == pc) || (0xAE30 == pc);
}

// Returns instruction count, 0 on failure. *consumed = intclk units consumed.
static u64 run_emu(s64 *consumed)
{
	u16 pc_old = pnes->pc;
	u64 n = 0;
	s64 start = pnes->intclk;

	for(;;)
	{
		emu_step();
		++n;
		if(pnes->pc == pc_old)
		{
			*consumed = start - (s64)pnes->intclk;
			return is_success_pc(pnes->pc) ? n : 0;
		}
		pc_old = pnes->pc;
	}
}

// Returns 1 on success. *consumed = intclk units consumed, *ints = interrupt exits.
static int run_jit(s64 *consumed, u32 *ints)
{
	s64 used = 0;
	s64 start = pnes->intclk;

	*ints = 0;
	for(;;)
	{
		u32 rc = jit_exec();
		used += start - (s64)pnes->intclk;
		if(JIT_EXIT_INFINITE_LOOP == rc)
		{
			*consumed = used;
			return is_success_pc(pnes->pc);
		}
		if(JIT_EXIT_INTERRUPT != rc)
		{
			return 0;
		}
		++*ints;
		pnes->intclk = 0x7FFFFFFF;
		start = pnes->intclk;
	}
}

static int cmp_d(const void *a, const void *b)
{
	double x = *(const double *)a;
	double y = *(const double *)b;
	return (x > y) - (x < y);
}

static void report(const char *name, double *t, int n, u64 instr)
{
	double sum = 0;
	double med;

	qsort(t, n, sizeof(*t), cmp_d);
	for(int i = 0; i < n; ++i)
	{
		sum += t[i];
	}
	med = t[n / 2];

	printf("%-12s runs=%4d  min=%8.3f  median=%8.3f  mean=%8.3f  max=%8.3f ms   %.1f M instr/s (median)\n",
		name, n, t[0], med, sum / n, t[n - 1], (double)instr / med / 1000.0);
}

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

	*size = filesize;
	fclose(fp);
	return p;

error_exit:
	free(p);
	fclose(fp);
	return NULL;
}

int main(int argc, char **argv)
{
	int rc = 1;
	int emu_runs = (argc > 1) ? atoi(argv[1]) : 30;	// ~0.3 s each
	int jit_runs = (argc > 2) ? atoi(argv[2]) : 600;	// ~0.03 s each, ~30 s total
	double *t = NULL;

	SetThreadAffinityMask(GetCurrentThread(), 1);
	SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	QueryPerformanceFrequency(&freq);

	if(NULL == (img = read_file("test\\test_data\\test_no_selfmod.bin", &img_size)))
	{
		return 1;
	}

	if(!pnes_initialize(NULL, NULL))
	{
		printf("Unable to initialize libpnes...\n");
		goto cleanup;
	}
	mapper_initialize(0, 0);

	//
	// Cycle accounting, one run each.
	//
	s64 emu_used;
	s64 jit_used;
	u32 ints;

	emu_power();
	load_rom();
	setup();
	u64 c0 = pnes->cpuclk;
	u64 instr = run_emu(&emu_used);
	if(!instr)
	{
		printf("emu failed\n");
		goto cleanup;
	}
	printf("emu: instr=%llu  cpuclk delta=%llu  intclk consumed=%lld  (%.3f per instr)\n",
		instr, pnes->cpuclk - c0, emu_used, (double)emu_used / (double)instr);

	emu_power();
	load_rom();
	setup();
	c0 = pnes->cpuclk;
	double tcold = now_ms();
	if(!run_jit(&jit_used, &ints))
	{
		printf("jit failed\n");
		goto cleanup;
	}
	tcold = now_ms() - tcold;
	printf("jit: cpuclk delta=%llu  intclk consumed=%lld  (%.3f per instr)  interrupt exits=%u\n",
		pnes->cpuclk - c0, jit_used, (double)jit_used / (double)instr, ints);
	printf("emu/jit intclk ratio: %.3f\n\n", (double)emu_used / (double)jit_used);

	//
	// Benchmark.
	//
	if(NULL == (t = malloc(sizeof(double) * ((emu_runs > jit_runs) ? emu_runs : jit_runs))))
	{
		printf("Unable to allocate bytes.\n");
		goto cleanup;
	}

	emu_power();
	load_rom();
	setup();
	run_emu(&emu_used); // warmup
	for(int i = 0; i < emu_runs; ++i)
	{
		emu_power();
		load_rom();
		setup();
		double s = now_ms();
		if(!run_emu(&emu_used))
		{
			printf("emu failed run %d\n", i);
			goto cleanup;
		}
		t[i] = now_ms() - s;
	}
	report("interpreter", t, emu_runs, instr);
	double emu_med = t[emu_runs / 2];

	// JIT: translate once (cold run timed above), then warm runs.
	emu_power();
	load_rom();
	setup();
	run_jit(&jit_used, &ints);
	for(int i = 0; i < jit_runs; ++i)
	{
		setup();
		double s = now_ms();
		if(!run_jit(&jit_used, &ints))
		{
			printf("jit failed run %d\n", i);
			goto cleanup;
		}
		t[i] = now_ms() - s;
	}
	report("jit (warm)", t, jit_runs, instr);
	printf("jit cold run incl. translation: %.3f ms\n", tcold);
	printf("speedup (median interp / median jit): %.1fx\n", emu_med / t[jit_runs / 2]);
	rc = 0;

cleanup:
	free(t);
	free(img);
	return rc;
}
