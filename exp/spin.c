// spin <cpu> <kind>: kind 0 = dependent ALU chain, 1 = independent ALU, 2 = branchy loads over 16 KB
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
static volatile unsigned char buf[16384];
int main(int argc, char **argv)
{
	int cpu = atoi(argv[1]), kind = atoi(argv[2]);
	GROUP_AFFINITY ga = { 0 }; ga.Group = (WORD)(cpu / 64); ga.Mask = (KAFFINITY)1 << (cpu % 64);
	SetThreadGroupAffinity(GetCurrentThread(), &ga, NULL);
	unsigned long long a = 1, b = 2, c = 3, d = 4, i = 0;
	DWORD end = GetTickCount() + 30000;
	for(;;)
	{
		for(int k = 0; k < 1000000; ++k)
		{
			if(kind == 0) { a = a * 3 + 1; }
			else if(kind == 1) { a += k; b ^= k; c += a; d ^= b; }
			else { i = (i * 1103515245 + 12345); if(buf[i & 16383] & 1) a++; else b++; }
		}
		if(GetTickCount() > end) break;
	}
	printf("%llu\n", a + b + c + d);
	return 0;
}
