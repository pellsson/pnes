#include "graph.h"

#ifdef PNES_STATS

//
// Region graph dump (stats=yes builds): JSON per graph for tools/graphview.py, and a summary.
//

#include "decode.h"

#if defined(PNES_WIN)
	#include <direct.h>
	#define make_dir(p) _mkdir(p)
#else
	#include <sys/stat.h>
	#define make_dir(p) mkdir((p), 0777)
#endif

static void json_str(FILE *fp, const char *s)
{
	fputc('"', fp);
	for(; *s; ++s)
	{
		if(('"' == *s) || ('\\' == *s))
		{
			fputc('\\', fp);
		}
		fputc(*s, fp);
	}
	fputc('"', fp);
}

static void write_json(FILE *fp, const graph_t *g, const char *name)
{
	fprintf(fp, "{\n  \"name\": \"%s\", \"entry\": \"%04X\", \"bank\": %u, \"total_instrs\": %u,\n",
		name, g->entry, g->bank, g->total_instrs);
	fprintf(fp, "  \"limits\": { \"max_nodes\": %u, \"max_depth\": %u, \"max_instrs\": %u },\n",
		g->limits.max_nodes, g->limits.max_depth, g->limits.max_instrs);

	fprintf(fp, "  \"contexts\": [");
	for(u32 c = 0; c < g->num_ctx; ++c)
	{
		fprintf(fp, "%s\n    { \"id\": %u, \"parent\": %u, \"ret\": \"%04X\", \"depth\": %u }",
			c ? "," : "", c, g->ctx[c].parent, g->ctx[c].ret, g->ctx[c].depth);
	}
	fprintf(fp, "\n  ],\n");

	fprintf(fp, "  \"nodes\": [");
	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		const gnode_t *node = g->nodes + n;
		fprintf(fp, "%s\n    { \"id\": %u, \"addr\": \"%04X\", \"last\": \"%04X\", \"bank\": %u, \"ctx\": %u, \"depth\": %u, "
			"\"instrs\": %u, \"term\": \"%s\", \"sp_in\": %d, \"live_in\": \"%s%s%s%s\", \"txs\": %s, \"page1_write\": %s, \"pointer_store\": %s, \"disasm\": [",
			n ? "," : "", n, node->addr, node->last, node->bank, node->ctx, g->ctx[node->ctx].depth,
			node->num_instrs, graph_term_name(node->term),
			(GRAPH_SP_UNKNOWN == node->sp_in) ? -9999 : node->sp_in,
			(node->live_in & PNES_FLAG_N) ? "N" : "", (node->live_in & PNES_FLAG_V) ? "V" : "",
			(node->live_in & PNES_FLAG_Z) ? "Z" : "", (node->live_in & PNES_FLAG_C) ? "C" : "",
			(node->flags & GNODE_TXS) ? "true" : "false",
			(node->flags & GNODE_PAGE1_WRITE) ? "true" : "false",
			(node->flags & GNODE_POINTER_STORE) ? "true" : "false");

		u16 a = node->addr;
		for(u32 i = 0; i < node->num_instrs; ++i)
		{
			decode_t d;
			char line[96];
			if(!decode_at(&d, a))
			{
				break;
			}
			snprintf(line, sizeof(line), "%04X  %s", a, decode_get_disasm(&d));
			if(i)
			{
				fputs(", ", fp);
			}
			json_str(fp, line);
			a = (u16)(a + d.size);
		}
		fprintf(fp, "] }");
	}
	fprintf(fp, "\n  ],\n");

	fprintf(fp, "  \"edges\": [");
	bool first = true;
	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		const gnode_t *node = g->nodes + n;
		for(u32 s = 0; s < node->num_succ; ++s)
		{
			if(GRAPH_NO_NODE == node->succ[s])
			{
				continue;
			}
			fprintf(fp, "%s\n    { \"from\": %u, \"to\": %u, \"kind\": \"%s\" }",
				first ? "" : ",", n, node->succ[s], graph_edge_name(node->succ_kind[s]));
			first = false;
		}
	}
	fprintf(fp, "\n  ],\n");

	fprintf(fp, "  \"ends\": [");
	first = true;
	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		const gnode_t *node = g->nodes + n;
		for(u32 s = 0; s < node->num_succ; ++s)
		{
			if(GRAPH_NO_NODE != node->succ[s])
			{
				continue;
			}
			fprintf(fp, "%s\n    { \"from\": %u, \"kind\": \"%s\", \"reason\": \"%s\" }",
				first ? "" : ",", n, graph_edge_name(node->succ_kind[s]), graph_end_name(node->succ_end[s]));
			first = false;
		}
	}
	fprintf(fp, "\n  ],\n");

	fprintf(fp, "  \"calls\": [");
	for(u32 i = 0; i < g->num_calls; ++i)
	{
		const gcall_t *c = g->calls + i;
		fprintf(fp, "%s\n    { \"jsr\": \"%04X\", \"ret\": \"%04X\", \"caller_ctx\": %u, \"callee_ctx\": %u, \"callee\": %u, "
			"\"verdict\": \"%s\", \"why\": \"%s\", \"has_exits\": %s }",
			i ? "," : "", c->jsr_addr, c->ret_addr, c->caller_ctx, c->callee_ctx, c->callee,
			graph_verdict_name(c->verdict), graph_why_name(c->why), c->has_exits ? "true" : "false");
	}
	fprintf(fp, "\n  ]\n}\n");
}

static void write_summary(FILE *fp, const graph_t *g, const char *name)
{
	u32 ends[gend_count] = { 0 };
	u32 verdicts[8] = { 0 };
	u32 whys[gwhy_count] = { 0 };
	u32 exits_in_callees = 0;

	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		const gnode_t *node = g->nodes + n;
		for(u32 s = 0; s < node->num_succ; ++s)
		{
			if((GRAPH_NO_NODE == node->succ[s]) && (node->succ_end[s] < gend_count))
			{
				ends[node->succ_end[s]]++;
			}
		}
	}
	for(u32 i = 0; i < g->num_calls; ++i)
	{
		verdicts[g->calls[i].verdict & 7]++;
		if(g->calls[i].why < gwhy_count)
		{
			whys[g->calls[i].why]++;
		}
		if(g->calls[i].has_exits)
		{
			exits_in_callees++;
		}
	}

	fprintf(fp, "=== %s: entry $%04X (bank %u) ===\n", name, g->entry, g->bank);
	fprintf(fp, "  nodes %u, guest instructions %u, contexts %u, calls %u\n",
		g->num_nodes, g->total_instrs, g->num_ctx, g->num_calls);
	fprintf(fp, "  calls: collapsible %u, guard %u, no %u, no_return %u, unknown %u (callees with exits: %u)\n",
		verdicts[gverdict_collapsible], verdicts[gverdict_guard], verdicts[gverdict_no],
		verdicts[gverdict_no_return], verdicts[gverdict_unknown], exits_in_callees);
	fprintf(fp, "  call reasons:");
	for(u32 w = 1; w < gwhy_count; ++w)
	{
		if(whys[w])
		{
			fprintf(fp, " %s=%u", graph_why_name((u8)w), whys[w]);
		}
	}
	fprintf(fp, "\n  path ends:");
	for(u32 e = 1; e < gend_count; ++e)
	{
		if(ends[e])
		{
			fprintf(fp, " %s=%u", graph_end_name((u8)e), ends[e]);
		}
	}
	fprintf(fp, "\n\n");
}

//
// Which (bank, ROM address) are already inside a dumped graph, as a bit set over the bank
// linear ROM index (the same space as JIT_INDEX).
//
typedef struct covered
{
	u8 *bits;
}
covered_t;

static u32 covered_index(u8 bank, u16 addr)
{
	return ((u32)bank * ROM_SIZE) + (u32)(addr - ROM_BASE);
}

static bool is_covered(const covered_t *c, u8 bank, u16 addr)
{
	if(addr < ROM_BASE)
	{
		return false;
	}
	u32 i = covered_index(bank, addr);
	return 0 != (c->bits[i >> 3] & (1 << (i & 7)));
}

static void cover_graph(covered_t *c, const graph_t *g)
{
	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		const gnode_t *node = g->nodes + n;
		if(node->addr >= ROM_BASE)
		{
			u32 i = covered_index(node->bank, node->addr);
			c->bits[i >> 3] |= (u8)(1 << (i & 7));
		}
	}
}

typedef struct hot_entry
{
	u64 count;
	u16 addr;
}
hot_entry_t;

static int cmp_hot(const void *a, const void *b)
{
	const hot_entry_t *x = a;
	const hot_entry_t *y = b;
	return (x->count < y->count) - (x->count > y->count);
}

typedef struct overall
{
	u32 graphs;
	u32 nodes;
	u32 instrs;
	u32 calls;
	u32 verdicts[8];
	u32 ends[gend_count];
	u32 node_counts[1024];
}
overall_t;

static void add_overall(overall_t *o, const graph_t *g)
{
	if(o->graphs < pnes_countof(o->node_counts))
	{
		o->node_counts[o->graphs] = g->num_nodes;
	}
	o->graphs++;
	o->nodes += g->num_nodes;
	o->instrs += g->total_instrs;
	o->calls += g->num_calls;
	for(u32 i = 0; i < g->num_calls; ++i)
	{
		o->verdicts[g->calls[i].verdict & 7]++;
	}
	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		const gnode_t *node = g->nodes + n;
		for(u32 s = 0; s < node->num_succ; ++s)
		{
			if((GRAPH_NO_NODE == node->succ[s]) && (node->succ_end[s] < gend_count))
			{
				o->ends[node->succ_end[s]]++;
			}
		}
	}
}

static int cmp_u32(const void *a, const void *b)
{
	u32 x = *(const u32 *)a;
	u32 y = *(const u32 *)b;
	return (x > y) - (x < y);
}

static void write_overall(FILE *fp, overall_t *o)
{
	u32 n = (o->graphs < pnes_countof(o->node_counts)) ? o->graphs : pnes_countof(o->node_counts);
	qsort(o->node_counts, n, sizeof(o->node_counts[0]), cmp_u32);

	fprintf(fp, "=== overall: %u graphs ===\n", o->graphs);
	fprintf(fp, "  nodes per graph: min %u, median %u, max %u (total %u), guest instructions %u\n",
		n ? o->node_counts[0] : 0, n ? o->node_counts[n / 2] : 0, n ? o->node_counts[n - 1] : 0,
		o->nodes, o->instrs);
	fprintf(fp, "  calls %u: collapsible %u, guard %u, no %u, no_return %u\n", o->calls,
		o->verdicts[gverdict_collapsible], o->verdicts[gverdict_guard], o->verdicts[gverdict_no],
		o->verdicts[gverdict_no_return]);
	fprintf(fp, "  path ends:");
	for(u32 e = 1; e < gend_count; ++e)
	{
		if(o->ends[e])
		{
			fprintf(fp, " %s=%u", graph_end_name((u8)e), o->ends[e]);
		}
	}
	fprintf(fp, "\n\n");
}

static bool dump_one(const char *outdir, FILE *summary, overall_t *o, covered_t *cov,
	const graph_t *g, const char *name, const char *file_tag)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s/graph_%s_%u_%04X.json", outdir, file_tag, g->bank, g->entry);
	FILE *fp = fopen(path, "w");
	if(!fp)
	{
		pnes_errorf("Unable to write %s\n", path);
		return false;
	}
	write_json(fp, g, name);
	fclose(fp);

	write_summary(summary, g, name);
	add_overall(o, g);
	cover_graph(cov, g);
	return true;
}

bool pnes_graph_dump(const char *outdir, const graph_limits_t *limits, u32 max_hot)
{
	static const struct { const char *name; u16 vector; } vectors[] =
	{
		{ "nmi", 0xFFFA }, { "reset", 0xFFFC }, { "irq", 0xFFFE }
	};
	char path[1024];
	bool ok = true;
	overall_t *o = calloc(1, sizeof(*o));
	covered_t cov;
	cov.bits = calloc(((u32)MAX_BANKS * ROM_SIZE) / 8, 1);

	if(!o || !cov.bits)
	{
		pnes_errorf("Out of mem (graph dump)\n");
		free(o);
		free(cov.bits);
		return false;
	}

	make_dir(outdir);

	snprintf(path, sizeof(path), "%s/summary.txt", outdir);
	FILE *summary = fopen(path, "w");
	if(!summary)
	{
		pnes_errorf("Unable to write %s\n", path);
		free(o);
		free(cov.bits);
		return false;
	}

	for(u32 v = 0; ok && (v < pnes_countof(vectors)); ++v)
	{
		graph_t *g = graph_build(pnes_read_u16(vectors[v].vector), limits);
		ok = dump_one(outdir, summary, o, &cov, g, vectors[v].name, vectors[v].name);
		graph_free(g);
	}

	//
	// Hottest block entries (by stats count) not inside a graph dumped so far.
	//
	if(ok && pnes_stats && max_hot)
	{
		hot_entry_t *hot = calloc(0x10000, sizeof(*hot));
		if(hot)
		{
			for(u32 a = 0; a < 0x10000; ++a)
			{
				hot[a].addr = (u16)a;
			}
			for(u32 i = 0; i < pnes_stats->num_sites; ++i)
			{
				const pnes_stats_site_t *s = pnes_stats->sites + i;
				if(s->kind & PNES_STATS_SITE_BLOCK)
				{
					hot[s->addr].count += s->count;
				}
			}
			qsort(hot, 0x10000, sizeof(*hot), cmp_hot);

			u32 dumped = 0;
			for(u32 i = 0; ok && (i < 0x10000) && hot[i].count && (dumped < max_hot); ++i)
			{
				const u16 addr = hot[i].addr;
				if(!pnes_addr_is_jit_rom(addr) || is_covered(&cov, pnes->addr_to_bank_id[addr >> PAGE_SHIFT], addr))
				{
					continue;
				}

				char name[64];
				snprintf(name, sizeof(name), "hot%02u ($%04X, %llu entries)", dumped, addr, (unsigned long long)hot[i].count);
				graph_t *g = graph_build(addr, limits);
				ok = dump_one(outdir, summary, o, &cov, g, name, "hot");
				graph_free(g);
				++dumped;
			}
			free(hot);
		}
	}

	write_overall(summary, o);
	write_overall(stdout, o);

	fclose(summary);
	free(o);
	free(cov.bits);
	return ok;
}

#endif // PNES_STATS
