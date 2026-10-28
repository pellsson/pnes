// Single threaded frame bench: fresh power on per rep, 300 warm-up frames, then times N frames.
//   fbench [frames] [reps]
#include "pnes.h"
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static int cmp_d(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
	int frames = argc > 1 ? atoi(argv[1]) : 1000000;
	int reps = argc > 2 ? atoi(argv[2]) : 7;
	int cpu = argc > 3 ? atoi(argv[3]) : 2;
	GROUP_AFFINITY ga = { 0 };
	ga.Group = (WORD)(cpu / 64);
	ga.Mask = (KAFFINITY)1 << (cpu % 64);
	SetThreadGroupAffinity(GetCurrentThread(), &ga, NULL);
	SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	LARGE_INTEGER f, a, b;
	QueryPerformanceFrequency(&f);
	double t[64];
	if(!pnes_initialize(NULL, NULL)) return 1;
	for(int r = 0; r < reps; ++r)
	{
		if(!pnes_load_rom("smb.nes")) { printf("load failed\n"); return 1; }
		for(int i = 0; i < 300; ++i) pnes_jit_run_frame();
		QueryPerformanceCounter(&a);
		for(int i = 0; i < frames; ++i) pnes_jit_run_frame();
		QueryPerformanceCounter(&b);
		t[r] = (double)(b.QuadPart - a.QuadPart) * 1e9 / (double)f.QuadPart / frames;
	}
	qsort(t, reps, sizeof(double), cmp_d);
	printf("ns/frame  min %7.1f  median %7.1f  max %7.1f   (%.0f fps median)\n", t[0], t[reps / 2], t[reps - 1], 1e9 / t[reps / 2]);
	return 0;
}
