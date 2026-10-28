#include "pnes.h"
#include "stats.h"

#ifdef PNES_STATS

#include "decode.h"

pnes_tls pnes_stats_t *pnes_stats = NULL;

bool pnes_stats_init(void)
{
	if(!pnes_stats)
	{
		pnes_stats = calloc(1, sizeof(*pnes_stats));
		if(pnes_stats)
		{
			pnes_stats->emit_counters = true;
		}
	}
	return NULL != pnes_stats;
}

bool pnes_stats_block_map(const char *path)
{
	if(!pnes_stats || !(pnes_stats->block_map = fopen(path, "w")))
	{
		return false;
	}
	pnes_stats->emit_counters = false;

	//
	// <block map>.il: the image base, the pnes_state_t fields (name, offset, size) and then one
	// line per block with the host offset of every IL instruction (jit_assemble_block).
	//
	char il_path[1024];
	snprintf(il_path, sizeof(il_path), "%s.il", path);
	if((pnes_stats->block_il = fopen(il_path, "w")))
	{
#ifdef PNES_WIN
		extern char __ImageBase;
		fprintf(pnes_stats->block_il, "IMAGEBASE %016llX\n", (unsigned long long)(uptr)&__ImageBase);
#endif
#define IL_FIELD(f) \
		fprintf(pnes_stats->block_il, "FIELD %s %X %X\n", #f, pnes_offsetof(pnes_state_t, f), (u32)sizeof(((pnes_state_t *)0)->f))

		IL_FIELD(C);
		IL_FIELD(Z);
		IL_FIELD(V);
		IL_FIELD(N);
		IL_FIELD(I);
		IL_FIELD(D);
		IL_FIELD(B);
		IL_FIELD(F1);
		IL_FIELD(jit_find_branch);
		IL_FIELD(jit_exit);
		IL_FIELD(jit_exit_int_reason);
		IL_FIELD(addr_to_bank_id);
		IL_FIELD(ram);
		IL_FIELD(cpuclk);
		IL_FIELD(intclk);
		IL_FIELD(emuclk);
		IL_FIELD(frame_start_clk);
		IL_FIELD(pc);
		IL_FIELD(status);
		IL_FIELD(a);
		IL_FIELD(x);
		IL_FIELD(y);
		IL_FIELD(sp);
		IL_FIELD(valid_flags);
		IL_FIELD(exit_status);
		IL_FIELD(hack_commit_flags);
		IL_FIELD(pad_input_0);
		IL_FIELD(pad_shift_0);
		IL_FIELD(pad_shift_1);
		IL_FIELD(pad_strobe);
		IL_FIELD(page_table);
		IL_FIELD(chr_table);
		IL_FIELD(ppu);
		IL_FIELD(ex_ram);
		IL_FIELD(rom);
		IL_FIELD(jit_pages);
		IL_FIELD(jit_entry);
#undef IL_FIELD
	}
	return true;
}

//
// <host start> <host end> <host entry> <guest addr> <code bytes as hex>
//
void pnes_stats_note_block(u16 addr, const u8 *code, u64 size, u64 entry_offset)
{
	FILE *fp = pnes_stats ? pnes_stats->block_map : NULL;
	if(!fp)
	{
		return;
	}

	fprintf(fp, "%016llX %016llX %016llX %04X ",
		(unsigned long long)(uptr)code, (unsigned long long)((uptr)code + size),
		(unsigned long long)((uptr)code + entry_offset), addr);
	for(u64 i = 0; i < size; ++i)
	{
		fprintf(fp, "%02X", code[i]);
	}
	fprintf(fp, "\n");
	fflush(fp);
}

//
// Zero all counters, keep the sites (the generated code points at them).
//
void pnes_stats_reset(void)
{
	pnes_stats_t *s = pnes_stats;
	if(!s)
	{
		return;
	}

	s->frames = 0;
	memset(s->exits, 0, sizeof(s->exits));
	s->translations = 0;
	s->interp_steps = 0;
	memset(s->io_read, 0, sizeof(s->io_read));
	memset(s->io_write, 0, sizeof(s->io_write));

	for(u32 i = 0; i < s->num_sites; ++i)
	{
		s->sites[i].count = 0;
	}
}

u64 *pnes_stats_new_site(u16 addr, u8 kind, u32 instrs)
{
	pnes_stats_t *s = pnes_stats;
	if(!s || (s->num_sites >= PNES_STATS_MAX_SITES))
	{
		return NULL;
	}

	pnes_stats_site_t *site = s->sites + s->num_sites++;
	site->count = 0;
	site->instrs = instrs;
	site->addr = addr;
	site->kind = kind;
	return &site->count;
}

typedef struct addr_total
{
	u64 instrs;		// 6502 instructions executed in segments starting here
	u64 entries;	// segment entries
	u32 seg_instrs;	// instructions per entry (of the largest site)
	u16 addr;
	u8 kind;
}
addr_total_t;

static int cmp_addr_total(const void *a, const void *b)
{
	const addr_total_t *x = a;
	const addr_total_t *y = b;
	return (x->instrs < y->instrs) - (x->instrs > y->instrs); // descending
}

typedef struct io_total
{
	u64 reads;
	u64 writes;
	u16 addr;
}
io_total_t;

static int cmp_io_total(const void *a, const void *b)
{
	const io_total_t *x = a;
	const io_total_t *y = b;
	u64 tx = x->reads + x->writes;
	u64 ty = y->reads + y->writes;
	return (tx < ty) - (tx > ty); // descending
}

static const char *kind_str(u8 kind)
{
	static pnes_tls char buf[16];
	buf[0] = 0;
	if(kind & PNES_STATS_SITE_BLOCK)
	{
		strcat(buf, "B");
	}
	if(kind & PNES_STATS_SITE_LOOP)
	{
		strcat(buf, "L");
	}
	if(kind & PNES_STATS_SITE_TAIL)
	{
		strcat(buf, "T");
	}
	return buf;
}

void pnes_stats_dump(FILE *fp)
{
	pnes_stats_t *s = pnes_stats;
	if(!s)
	{
		fprintf(fp, "No stats.\n");
		return;
	}

	double frames = s->frames ? (double)s->frames : 1.0;

	//
	// Aggregate sites per guest address. The same address can start segments in
	// several blocks (inlined code), and be both a block entry and a loop head.
	//
	addr_total_t *at = calloc(0x10000, sizeof(*at));
	if(!at)
	{
		return;
	}

	u64 total_instrs = 0;
	u64 entries_by_kind[3] = { 0 };

	for(u32 i = 0; i < s->num_sites; ++i)
	{
		const pnes_stats_site_t *site = s->sites + i;
		addr_total_t *t = at + site->addr;
		t->addr = site->addr;
		t->kind |= site->kind;
		t->entries += site->count;
		t->instrs += site->count * site->instrs;
		if(site->instrs > t->seg_instrs)
		{
			t->seg_instrs = site->instrs;
		}
		total_instrs += site->count * site->instrs;

		if(site->kind & PNES_STATS_SITE_BLOCK)
		{
			entries_by_kind[0] += site->count;
		}
		if(site->kind & PNES_STATS_SITE_LOOP)
		{
			entries_by_kind[1] += site->count;
		}
		if(site->kind & PNES_STATS_SITE_TAIL)
		{
			entries_by_kind[2] += site->count;
		}
	}

	qsort(at, 0x10000, sizeof(*at), cmp_addr_total);

	u64 io_reads = 0;
	u64 io_writes = 0;
	for(u32 a = 0; a < 0x10000; ++a)
	{
		io_reads += s->io_read[a];
		io_writes += s->io_write[a];
	}

	fprintf(fp, "=== pnes stats: %llu frames ===\n", (unsigned long long)s->frames);
	fprintf(fp, "per frame:\n");
	fprintf(fp, "  6502 instructions      %12.1f\n", (double)total_instrs / frames);
	fprintf(fp, "  block entries          %12.1f\n", (double)entries_by_kind[0] / frames);
	fprintf(fp, "  loop iterations        %12.1f\n", (double)entries_by_kind[1] / frames);
	fprintf(fp, "  after-loop segments    %12.1f\n", (double)entries_by_kind[2] / frames);
	fprintf(fp, "  exits: interrupt       %12.1f\n", (double)s->exits[JIT_EXIT_INTERRUPT] / frames);
	fprintf(fp, "  exits: infinite loop   %12.1f\n", (double)s->exits[JIT_EXIT_INFINITE_LOOP] / frames);
	fprintf(fp, "  exits: not translated  %12.1f\n", (double)s->exits[JIT_EXIT_NOT_TRANSLATED] / frames);
	fprintf(fp, "  exits: other           %12.1f\n", (double)(s->exits[JIT_EXIT_NONE] + s->exits[JIT_EXIT_REQUESTED] + s->exits[JIT_EXIT_FATAL]) / frames);
	fprintf(fp, "  interpreter steps      %12.1f\n", (double)s->interp_steps / frames);
	fprintf(fp, "  IO reads / writes      %12.1f / %.1f\n", (double)io_reads / frames, (double)io_writes / frames);
	fprintf(fp, "total: %llu blocks translated, %u counter sites\n",
		(unsigned long long)s->translations, s->num_sites);

	fprintf(fp, "\nhot addresses (B block entry, L loop head, T after a loop), by 6502 instructions:\n");
	fprintf(fp, "  addr  kind  instr/seg  entries/frame  instr/frame      %%    cum%%  first instruction\n");

	u64 cum = 0;
	for(u32 i = 0; i < 40 && at[i].instrs; ++i)
	{
		decode_t d;
		const addr_total_t *t = at + i;
		cum += t->instrs;
		fprintf(fp, "  %04X  %-4s  %9u  %13.1f  %11.1f  %5.1f  %6.1f  %s\n",
			t->addr, kind_str(t->kind), t->seg_instrs,
			(double)t->entries / frames, (double)t->instrs / frames,
			total_instrs ? 100.0 * (double)t->instrs / (double)total_instrs : 0.0,
			total_instrs ? 100.0 * (double)cum / (double)total_instrs : 0.0,
			decode_at_get_disasm(&d, t->addr));
	}

	free(at);

	io_total_t *io = calloc(0x10000, sizeof(*io));
	if(!io)
	{
		return;
	}
	for(u32 a = 0; a < 0x10000; ++a)
	{
		io[a].addr = (u16)a;
		io[a].reads = s->io_read[a];
		io[a].writes = s->io_write[a];
	}
	qsort(io, 0x10000, sizeof(*io), cmp_io_total);

	fprintf(fp, "\nIO registers per frame:\n");
	fprintf(fp, "  addr      reads     writes\n");
	for(u32 i = 0; i < 0x10000 && (io[i].reads || io[i].writes); ++i)
	{
		fprintf(fp, "  %04X  %9.1f  %9.1f\n", io[i].addr,
			(double)io[i].reads / frames, (double)io[i].writes / frames);
	}
	free(io);
	fflush(fp);
}

#endif // PNES_STATS
