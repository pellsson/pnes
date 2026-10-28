// Poor man's sampling profiler: launches a command, samples the RIP of its main thread
// (SuspendThread / GetThreadContext) for N seconds, then symbolizes (dbghelp) or maps
// samples onto a pnes --blockmap file.
//   sampler <seconds> <blockmap> <out> <cmdline...>
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned long long rip; unsigned count; } bucket_t;

#define HSIZE (1u << 20)
static bucket_t table[HSIZE];

static void add(unsigned long long rip)
{
	unsigned h = (unsigned)((rip * 0x9E3779B97F4A7C15ull) >> 44) & (HSIZE - 1);
	while(table[h].rip && table[h].rip != rip) h = (h + 1) & (HSIZE - 1);
	table[h].rip = rip;
	table[h].count++;
}

typedef struct { unsigned long long start, end, entry; unsigned addr; unsigned long long samples; } block_t;
static block_t *blocks;
static int nblocks;

static void load_blockmap(const char *path)
{
	FILE *fp = fopen(path, "r");
	if(!fp) return;
	static char line[1 << 20];
	int cap = 0;
	while(fgets(line, sizeof(line), fp))
	{
		block_t b = {0};
		if(4 != sscanf(line, "%llx %llx %llx %x", &b.start, &b.end, &b.entry, &b.addr)) continue;
		if(nblocks == cap) { cap = cap ? cap * 2 : 256; blocks = realloc(blocks, cap * sizeof(*blocks)); }
		blocks[nblocks++] = b;
	}
	fclose(fp);
}

static block_t *find_block(unsigned long long rip)
{
	for(int i = 0; i < nblocks; ++i)
		if(rip >= blocks[i].start && rip < blocks[i].end) return blocks + i;
	return NULL;
}

static int cmp_bucket(const void *a, const void *b)
{
	const bucket_t *x = a, *y = b;
	return (x->count < y->count) - (x->count > y->count);
}

typedef struct { char name[256]; unsigned long long samples; } sym_t;
static sym_t syms[4096];
static int nsyms;

static void add_sym(const char *name, unsigned count)
{
	for(int i = 0; i < nsyms; ++i)
		if(!strcmp(syms[i].name, name)) { syms[i].samples += count; return; }
	if(nsyms < 4096) { strncpy(syms[nsyms].name, name, 255); syms[nsyms++].samples = count; }
}

static int cmp_sym(const void *a, const void *b)
{
	const sym_t *x = a, *y = b;
	return (x->samples < y->samples) - (x->samples > y->samples);
}

static int cmp_block(const void *a, const void *b)
{
	const block_t *x = a, *y = b;
	return (x->samples < y->samples) - (x->samples > y->samples);
}

int main(int argc, char **argv)
{
	if(argc < 5) { printf("sampler <seconds> <blockmap> <out> <cmdline...>\n"); return 1; }
	double seconds = atof(argv[1]);
	const char *blockmap = argv[2];
	FILE *out = fopen(argv[3], "w");

	char cmd[4096] = "";
	for(int i = 4; i < argc; ++i) { strcat(cmd, "\""); strcat(cmd, argv[i]); strcat(cmd, "\" "); }

	STARTUPINFOA si = { sizeof(si) };
	PROCESS_INFORMATION pi;
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	si.hStdError = si.hStdOutput;
	si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	if(!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) { printf("CreateProcess failed %lu\n", GetLastError()); return 1; }
	SetThreadAffinityMask(pi.hThread, 2);
	SetThreadAffinityMask(GetCurrentThread(), 8);
	Sleep(1500); // warm up, translation done

	LARGE_INTEGER f, t0, t;
	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&t0);
	unsigned long long n = 0;
	CONTEXT ctx;
	for(;;)
	{
		QueryPerformanceCounter(&t);
		if((double)(t.QuadPart - t0.QuadPart) / f.QuadPart > seconds) break;
		if(SuspendThread(pi.hThread) == (DWORD)-1) break;
		ctx.ContextFlags = CONTEXT_CONTROL;
		if(GetThreadContext(pi.hThread, &ctx)) { add(ctx.Rip); ++n; }
		ResumeThread(pi.hThread);
		// ~20 kHz
		LARGE_INTEGER w;
		do { QueryPerformanceCounter(&w); } while((w.QuadPart - t.QuadPart) * 20000 < f.QuadPart);
	}

	load_blockmap(blockmap);
	SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
	SymInitialize(pi.hProcess, NULL, TRUE);

	// Compact and sort the samples.
	int m = 0;
	for(unsigned i = 0; i < HSIZE; ++i) if(table[i].rip) table[m++] = table[i];
	qsort(table, m, sizeof(bucket_t), cmp_bucket);

	unsigned long long jit = 0;
	char buf[sizeof(SYMBOL_INFO) + 256];
	for(int i = 0; i < m; ++i)
	{
		block_t *b = find_block(table[i].rip);
		if(b) { b->samples += table[i].count; jit += table[i].count; continue; }
		SYMBOL_INFO *s = (SYMBOL_INFO *)buf;
		memset(buf, 0, sizeof(buf));
		s->SizeOfStruct = sizeof(SYMBOL_INFO);
		s->MaxNameLen = 255;
		DWORD64 disp = 0;
		char name[300];
		if(SymFromAddr(pi.hProcess, table[i].rip, &disp, s)) snprintf(name, sizeof(name), "%s", s->Name);
		else snprintf(name, sizeof(name), "?? %llx", table[i].rip);
		add_sym(name, table[i].count);
		if(i < 400 && out) fprintf(out, "S %s+0x%llx %u\n", name, (unsigned long long)disp, table[i].count);
	}
	TerminateProcess(pi.hProcess, 0);

	fprintf(out, "samples: %llu, in JIT blocks: %llu (%.1f%%)\n\n", n, jit, 100.0 * jit / n);
	qsort(syms, nsyms, sizeof(sym_t), cmp_sym);
	fprintf(out, "outside JIT code:\n");
	for(int i = 0; i < nsyms && i < 40; ++i) fprintf(out, "  %6.2f%%  %s\n", 100.0 * syms[i].samples / n, syms[i].name);

	// Per block, then per host RIP (offset in block) for the hottest blocks.
	block_t *sorted = malloc(nblocks * sizeof(block_t));
	memcpy(sorted, blocks, nblocks * sizeof(block_t));
	qsort(sorted, nblocks, sizeof(block_t), cmp_block);
	fprintf(out, "\nJIT blocks:\n");
	for(int i = 0; i < nblocks && sorted[i].samples; ++i)
		fprintf(out, "  %6.2f%%  %04X  size %llu\n", 100.0 * sorted[i].samples / n, sorted[i].addr, sorted[i].end - sorted[i].start);

	fprintf(out, "\nRIPS (block addr, offset, count):\n");
	for(int i = 0; i < m; ++i)
	{
		block_t *b = find_block(table[i].rip);
		if(b) fprintf(out, "R %04X %llu %u\n", b->addr, table[i].rip - b->start, table[i].count);
	}
	fclose(out);
	printf("done: %llu samples\n", n);
	return 0;
}
