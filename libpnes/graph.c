#include "graph.h"
#include "decode.h"

//
// Region graph discovery. See graph.h.
//

static const graph_limits_t default_limits = { 256, 4, 1024 };

static void *grow(void *p, u32 *alloc, u32 needed, size_t elem)
{
	if(needed <= *alloc)
	{
		return p;
	}
	u32 n = *alloc ? *alloc : 64;
	while(n < needed)
	{
		n *= 2;
	}
	void *q = realloc(p, n * elem);
	if(!q)
	{
		pnes_fatal("Out of mem (graph)\n");
	}
	*alloc = n;
	return q;
}

//
// Node lookup: open addressing on (bank, address, context).
//
static u32 key_hash(u8 bank, u16 addr, u16 ctx)
{
	u32 h = ((u32)addr * 2654435761u) ^ ((u32)ctx * 40503u) ^ ((u32)bank * 97u);
	return h ^ (h >> 15);
}

static u32 find_node(const graph_t *g, u8 bank, u16 addr, u16 ctx)
{
	u32 mask = g->hash_size - 1;
	for(u32 i = key_hash(bank, addr, ctx) & mask; ; i = (i + 1) & mask)
	{
		u32 n = g->hash[i];
		if(GRAPH_NO_NODE == n)
		{
			return GRAPH_NO_NODE;
		}
		const gnode_t *node = g->nodes + n;
		if((node->addr == addr) && (node->ctx == ctx) && (node->bank == bank))
		{
			return n;
		}
	}
}

static void hash_insert(graph_t *g, u32 n)
{
	const gnode_t *node = g->nodes + n;
	u32 mask = g->hash_size - 1;
	u32 i = key_hash(node->bank, node->addr, node->ctx) & mask;
	while(GRAPH_NO_NODE != g->hash[i])
	{
		i = (i + 1) & mask;
	}
	g->hash[i] = n;
}

static void hash_rebuild(graph_t *g, u32 size)
{
	free(g->hash);
	g->hash_size = size;
	g->hash = malloc(size * sizeof(*g->hash));
	if(!g->hash)
	{
		pnes_fatal("Out of mem (graph hash)\n");
	}
	memset(g->hash, 0xFF, size * sizeof(*g->hash));
	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		hash_insert(g, n);
	}
}

static u32 add_node(graph_t *g, u8 bank, u16 addr, u16 ctx)
{
	g->nodes = grow(g->nodes, &g->alloc_nodes, g->num_nodes + 1, sizeof(*g->nodes));
	u32 n = g->num_nodes++;
	gnode_t *node = g->nodes + n;
	memset(node, 0, sizeof(*node));
	node->addr = addr;
	node->ctx = ctx;
	node->bank = bank;
	node->sp_in = GRAPH_SP_UNKNOWN;
	node->succ[0] = node->succ[1] = GRAPH_NO_NODE;

	if((g->num_nodes * 2) > g->hash_size)
	{
		hash_rebuild(g, g->hash_size * 2);
	}
	else
	{
		hash_insert(g, n);
	}
	return n;
}

static u16 intern_ctx(graph_t *g, u16 parent, u16 ret)
{
	for(u32 c = 1; c < g->num_ctx; ++c)
	{
		if((g->ctx[c].parent == parent) && (g->ctx[c].ret == ret))
		{
			return (u16)c;
		}
	}
	g->ctx = grow(g->ctx, &g->alloc_ctx, g->num_ctx + 1, sizeof(*g->ctx));
	gctx_t *c = g->ctx + g->num_ctx;
	c->parent = parent;
	c->ret = ret;
	c->depth = (u8)(g->ctx[parent].depth + 1);
	return (u16)(g->num_ctx++);
}

typedef struct discover
{
	graph_t *g;
	u32 *work;
	u32 num_work;
	u32 alloc_work;
	u32 decoding;			// node being decoded
	bool redecode;			// it was split by one of its own branches
}
discover_t;

static void push_work(discover_t *ds, u32 n)
{
	ds->work = grow(ds->work, &ds->alloc_work, ds->num_work + 1, sizeof(*ds->work));
	ds->work[ds->num_work++] = n;
}

static u8 bank_of(u16 addr)
{
	return pnes->addr_to_bank_id[addr >> PAGE_SHIFT];
}

// gend_none when code at addr can be followed, else why not.
static u8 classify_target(graph_t *g, u16 addr)
{
	if(!pnes_addr_is_jit_rom(addr))
	{
		return gend_not_rom;
	}
	if(pnes_addr_is_banked(addr))
	{
		if(!g->follow_banked)
		{
			return gend_bank_dynamic;
		}
		g->bank_dep = true;
	}
	return gend_none;
}

static void reset_node(graph_t *g, u32 n)
{
	gnode_t *node = g->nodes + n;
	g->total_instrs -= node->num_instrs;
	node->term = gterm_none;
	node->flags = 0;
	node->num_instrs = 0;
	node->last = node->addr;
	node->sp_delta = node->sp_min = 0;
	node->flags_use = node->flags_def = 0;
	node->num_succ = 0;
	node->succ[0] = node->succ[1] = GRAPH_NO_NODE;
	node->succ_end[0] = node->succ_end[1] = gend_none;
}

//
// Node for code at addr in context ctx: existing, a split of a decoded node that contains
// addr as an instruction boundary, or new. GRAPH_NO_NODE with *end set when there is none.
//
static u32 resolve_target(discover_t *ds, u16 addr, u16 ctx, u8 *end)
{
	graph_t *g = ds->g;
	const u8 bank = bank_of(addr);

	*end = classify_target(g, addr);
	if(gend_none != *end)
	{
		return GRAPH_NO_NODE;
	}

	u32 n = find_node(g, bank, addr, ctx);
	if(GRAPH_NO_NODE != n)
	{
		return n;
	}

	if(g->num_nodes >= g->limits.max_nodes)
	{
		*end = gend_limit_nodes;
		return GRAPH_NO_NODE;
	}

	// Inside a decoded node at an instruction boundary: split it there.
	for(u32 m = 0; m < g->num_nodes; ++m)
	{
		const gnode_t *node = g->nodes + m;
		if((node->ctx != ctx) || (node->bank != bank) || !node->num_instrs
		|| (addr <= node->addr) || (addr > node->last))
		{
			continue;
		}

		u16 a = node->addr;
		while(a < addr)
		{
			decode_t d;
			if(!decode_at(&d, a))
			{
				break;
			}
			a = (u16)(a + d.size);
		}
		if(a != addr)
		{
			continue; // jumps into the middle of an instruction (BIT skip trick): own node
		}

		u32 b = add_node(g, bank, addr, ctx);
		if(m == ds->decoding)
		{
			ds->redecode = true;
		}
		else
		{
			reset_node(g, m);
			push_work(ds, m);
		}
		push_work(ds, b);
		return b;
	}

	n = add_node(g, bank, addr, ctx);
	push_work(ds, n);
	return n;
}

static void graph_link(discover_t *ds, u32 n, u32 slot, u8 kind, u16 target, u16 ctx)
{
	u8 end;
	u32 t = resolve_target(ds, target, ctx, &end);
	gnode_t *node = ds->g->nodes + n; // after resolve_target, nodes may have moved
	node->succ[slot] = t;
	node->succ_kind[slot] = kind;
	node->succ_end[slot] = end;
	if(node->num_succ < (slot + 1))
	{
		node->num_succ = (u8)(slot + 1);
	}
}

static void end_node(graph_t *g, u32 n, u8 term, u8 kind, u8 end)
{
	gnode_t *node = g->nodes + n;
	node->term = term;
	node->succ[0] = GRAPH_NO_NODE;
	node->succ_kind[0] = kind;
	node->succ_end[0] = end;
	node->num_succ = 1;
}

static bool writes_operand(mnem_t m)
{
	switch(m)
	{
		case mnem_sta:
		case mnem_stx:
		case mnem_sty:
		case mnem_inc:
		case mnem_dec:
		case mnem_asl:
		case mnem_lsr:
		case mnem_rol:
		case mnem_ror:
			return true;
		default:
			return false;
	}
}

static void note_call(graph_t *g, u16 jsr, u16 ret, u16 caller_ctx, u16 callee_ctx, u32 callee)
{
	for(u32 i = 0; i < g->num_calls; ++i)
	{
		if(g->calls[i].callee_ctx == callee_ctx)
		{
			g->calls[i].callee = callee; // re-decode after a split
			return;
		}
	}
	g->calls = grow(g->calls, &g->alloc_calls, g->num_calls + 1, sizeof(*g->calls));
	gcall_t *c = g->calls + g->num_calls++;
	memset(c, 0, sizeof(*c));
	c->jsr_addr = jsr;
	c->ret_addr = ret;
	c->caller_ctx = caller_ctx;
	c->callee_ctx = callee_ctx;
	c->callee = callee;
}

static void decode_node(discover_t *ds, u32 n)
{
	graph_t *g = ds->g;
	const u16 start = g->nodes[n].addr;
	const u16 ctx = g->nodes[n].ctx;
	s16 run = 0;
	s16 run_min = 0;
	u16 addr = start;

	// Flags with a value known from instructions in this node (LDA #imm, CLC, ...): a branch
	// with a known outcome is only followed one way.
	u8 known = 0;
	u8 known_val = 0;

	ds->decoding = n;
	ds->redecode = false;

	for(;;)
	{
		// Falling into a known node: end here, that node is the fall-through.
		if((addr != start) && (GRAPH_NO_NODE != find_node(g, bank_of(addr), addr, ctx)))
		{
			g->nodes[n].term = gterm_split;
			graph_link(ds, n, 0, gedge_fallthrough, addr, ctx);
			break;
		}

		u8 why = classify_target(g, addr);
		if((gend_none == why) && (g->total_instrs >= g->limits.max_instrs))
		{
			why = gend_limit_instrs;
		}
		decode_t d;
		memset(&d, 0, sizeof(d));
		if((gend_none == why) && !decode_at(&d, addr))
		{
			why = gend_decode;
		}
		if(gend_none != why)
		{
			end_node(g, n, gterm_stop, gedge_fallthrough, why);
			break;
		}

		gnode_t *node = g->nodes + n;
		node->num_instrs++;
		node->last = addr;
		g->total_instrs++;

		const mnem_t m = d.op->mnem;
		const oper_t o = d.op->oper;
		const u16 ea = d.operand.as_u16;
		const u16 next = (u16)(addr + d.size);

		if(mnem_invalid == m)
		{
			// Data, not code: whatever it "did" does not count.
			node->flags = 0;
			node->flags_use = GRAPH_FLAGS_NVZC;
			node->flags_def = 0;
			end_node(g, n, gterm_stop, gedge_fallthrough, gend_invalid_opcode);
			break;
		}

		node->flags_use |= (u8)(d.op->rflags & GRAPH_FLAGS_NVZC & ~node->flags_def);
		node->flags_def |= (u8)(d.op->wflags & GRAPH_FLAGS_NVZC);

		// Known flag values.
		const u8 br_flags = d.op->rflags & (PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C);
		known = (u8)(known & ~d.op->wflags);
		if((oper_imm == o) && ((mnem_lda == m) || (mnem_ldx == m) || (mnem_ldy == m)))
		{
			const u8 v = d.operand.as_u8;
			known |= PNES_FLAG_N | PNES_FLAG_Z;
			known_val = (u8)((known_val & ~(PNES_FLAG_N | PNES_FLAG_Z))
				| ((v & 0x80) ? PNES_FLAG_N : 0) | ((0 == v) ? PNES_FLAG_Z : 0));
		}
		else if((mnem_clc == m) || (mnem_sec == m))
		{
			known |= PNES_FLAG_C;
			known_val = (u8)((known_val & ~PNES_FLAG_C) | ((mnem_sec == m) ? PNES_FLAG_C : 0));
		}
		else if(mnem_clv == m)
		{
			known |= PNES_FLAG_V;
			known_val &= ~PNES_FLAG_V;
		}

		// Stack and return address effects.
		switch(m)
		{
			case mnem_pha:
			case mnem_php:
				++run;
				break;
			case mnem_pla:
			case mnem_plp:
				--run;
				break;
			case mnem_txs:
				node->flags |= GNODE_TXS;
				break;
			default:
				break;
		}
		if(run < run_min)
		{
			run_min = run;
		}
		if(writes_operand(m))
		{
			if((oper_abs == o) && (ea >= 0x0100) && (ea <= 0x01FF))
			{
				node->flags |= GNODE_PAGE1_WRITE;
			}
			if(((oper_abs_x == o) || (oper_abs_y == o)) && (ea <= 0x01FF) && ((ea + 0xFF) >= 0x0100))
			{
				node->flags |= GNODE_PAGE1_WRITE;
			}
			if((oper_ind_x == o) || (oper_ind_y == o))
			{
				node->flags |= GNODE_POINTER_STORE;
			}
		}
		node->sp_delta = run;
		node->sp_min = run_min;

		switch(m)
		{
			case mnem_bcc:
			case mnem_bcs:
			case mnem_beq:
			case mnem_bmi:
			case mnem_bne:
			case mnem_bpl:
			case mnem_bvc:
			case mnem_bvs:
				node->term = gterm_branch;
				if(known & br_flags)
				{
					// Outcome known: taken when the flag has the value the branch wants.
					const bool want_set = (mnem_bcs == m) || (mnem_beq == m) || (mnem_bmi == m) || (mnem_bvs == m);
					const bool is_set = (0 != (known_val & br_flags));
					if(want_set == is_set)
					{
						graph_link(ds, n, 0, gedge_taken, ea, ctx);
					}
					else
					{
						graph_link(ds, n, 0, gedge_fallthrough, next, ctx);
					}
				}
				else
				{
					graph_link(ds, n, 0, gedge_taken, ea, ctx);
					graph_link(ds, n, 1, gedge_fallthrough, next, ctx);
				}
				break;

			case mnem_jmp:
				if(oper_jmp != o)
				{
					end_node(g, n, gterm_jump_ind, gedge_jump, gend_jmp_ind);
				}
				else if(ea == addr)
				{
					end_node(g, n, gterm_jump, gedge_jump, gend_jmp_self);
				}
				else
				{
					node->term = gterm_jump;
					graph_link(ds, n, 0, gedge_jump, ea, ctx);
				}
				break;

			case mnem_jsr:
				if(g->ctx[ctx].depth >= g->limits.max_depth)
				{
					end_node(g, n, gterm_call, gedge_call, gend_limit_depth);
				}
				else
				{
					u16 callee_ctx = intern_ctx(g, ctx, next);
					g->nodes[n].term = gterm_call;
					graph_link(ds, n, 0, gedge_call, ea, callee_ctx);
					if(GRAPH_NO_NODE != g->nodes[n].succ[0])
					{
						note_call(g, addr, next, ctx, callee_ctx, g->nodes[n].succ[0]);
					}
				}
				break;

			case mnem_rts:
				if(GRAPH_ROOT_CTX == ctx)
				{
					end_node(g, n, gterm_return, gedge_return, gend_rts_unknown);
				}
				else
				{
					node->term = gterm_return;
					graph_link(ds, n, 0, gedge_return, g->ctx[ctx].ret, g->ctx[ctx].parent);
				}
				break;

			case mnem_rti:
				end_node(g, n, gterm_rti, gedge_return, gend_rti);
				break;

			case mnem_brk:
				end_node(g, n, gterm_brk, gedge_jump, gend_brk);
				break;

			default:
				addr = next;
				continue;
		}
		break;
	}

	if(ds->redecode)
	{
		// One of its own branches targets an earlier instruction of this node: it was
		// split there, decode it again so it ends at the split.
		reset_node(g, n);
		push_work(ds, n);
	}
}

//
// Stack proof per call.
//
static void prove_calls(graph_t *g)
{
	// Deepest calls first: a call's verdict depends on the calls inside its callee.
	u32 *order = malloc((g->num_calls ? g->num_calls : 1) * sizeof(*order));
	u32 *call_of_ctx = malloc(g->num_ctx * sizeof(*call_of_ctx));
	u32 *work = malloc((g->num_nodes ? g->num_nodes : 1) * 4 * sizeof(*work));
	if(!order || !call_of_ctx || !work)
	{
		pnes_fatal("Out of mem (graph proof)\n");
	}

	for(u32 c = 0; c < g->num_ctx; ++c)
	{
		call_of_ctx[c] = GRAPH_NO_NODE;
	}
	for(u32 i = 0; i < g->num_calls; ++i)
	{
		order[i] = i;
		call_of_ctx[g->calls[i].callee_ctx] = i;
	}
	// Insertion sort by callee depth, descending.
	for(u32 i = 1; i < g->num_calls; ++i)
	{
		u32 v = order[i];
		u32 dv = g->ctx[g->calls[v].callee_ctx].depth;
		u32 j = i;
		while((j > 0) && (g->ctx[g->calls[order[j - 1]].callee_ctx].depth < dv))
		{
			order[j] = order[j - 1];
			--j;
		}
		order[j] = v;
	}

	for(u32 oi = 0; oi < g->num_calls; ++oi)
	{
		gcall_t *call = g->calls + order[oi];
		const u16 c = call->callee_ctx;
		u8 verdict = gverdict_collapsible;
		u8 why = gwhy_none;
		bool has_return = false;
		u32 num_work = 0;

		for(u32 n = 0; n < g->num_nodes; ++n)
		{
			if(g->nodes[n].ctx == c)
			{
				g->nodes[n].sp_in = GRAPH_SP_UNKNOWN;
			}
		}

#define NOT_COLLAPSIBLE(w) do { if(gverdict_no != verdict) { verdict = gverdict_no; why = (w); } } while(0)

		g->nodes[call->callee].sp_in = 0;
		work[num_work++] = call->callee;

		while(num_work)
		{
			const u32 n = work[--num_work];
			const gnode_t *node = g->nodes + n;
			const s16 out = (s16)(node->sp_in + node->sp_delta);

			if(node->flags & GNODE_TXS)
			{
				NOT_COLLAPSIBLE(gwhy_txs);
			}
			if(node->flags & GNODE_PAGE1_WRITE)
			{
				NOT_COLLAPSIBLE(gwhy_page1_write);
			}
			if((node->flags & GNODE_POINTER_STORE) && (gverdict_collapsible == verdict))
			{
				verdict = gverdict_guard;
				why = gwhy_pointer_store;
			}
			if((node->sp_in + node->sp_min) < 0)
			{
				NOT_COLLAPSIBLE(gwhy_stack_underflow);
			}

			for(u32 s = 0; s < node->num_succ; ++s)
			{
				u32 t = node->succ[s];
				u16 continue_ctx = c;
				u16 continue_addr = 0;
				bool propagate = false;

				if(GRAPH_NO_NODE == t)
				{
					call->has_exits = true;
					// Cut by a limit: the code past it is not proven and can still be reached.
					if((gend_limit_nodes == node->succ_end[s]) || (gend_limit_instrs == node->succ_end[s]))
					{
						NOT_COLLAPSIBLE(gwhy_limit);
					}
					continue;
				}

				switch(node->succ_kind[s])
				{
					case gedge_return:
						has_return = true;
						if(0 != out)
						{
							NOT_COLLAPSIBLE(gwhy_stack_unbalanced);
						}
						continue;

					case gedge_call:
					{
						// Nested call: balanced if collapsible, then continue at its return site.
						u32 nested = call_of_ctx[g->nodes[t].ctx];
						u8 nv = (GRAPH_NO_NODE == nested) ? gverdict_unknown : g->calls[nested].verdict;
						if(gverdict_no_return == nv)
						{
							continue;
						}
						if((gverdict_collapsible != nv) && (gverdict_guard != nv))
						{
							NOT_COLLAPSIBLE(gwhy_nested);
							continue;
						}
						if((gverdict_guard == nv) && (gverdict_collapsible == verdict))
						{
							verdict = gverdict_guard;
							why = gwhy_nested;
						}
						continue_addr = g->calls[nested].ret_addr;
						t = find_node(g, bank_of(continue_addr), continue_addr, continue_ctx);
						if(GRAPH_NO_NODE == t)
						{
							continue;
						}
						propagate = true;
					}
					break;

					default:
						propagate = true;
						break;
				}

				if(!propagate)
				{
					continue;
				}

				gnode_t *succ = g->nodes + t;
				if(GRAPH_SP_UNKNOWN == succ->sp_in)
				{
					succ->sp_in = out;
					work[num_work++] = t;
				}
				else if(succ->sp_in != out)
				{
					NOT_COLLAPSIBLE(gwhy_stack_mismatch);
				}
			}
		}
#undef NOT_COLLAPSIBLE

		if((gverdict_no != verdict) && !has_return)
		{
			verdict = gverdict_no_return;
			why = gwhy_none;
		}
		call->verdict = verdict;
		call->why = why;
	}

	free(order);
	free(call_of_ctx);
	free(work);
}

//
// Flag liveness: backward fixpoint over the nodes. Call edges go into the callee and its RTS
// has a return edge to the return site, so calls are followed exactly. Every path the graph
// cannot follow (unknown caller, RTI, JMP (ind), not ROM, limits, ...) reads all flags.
//
static void graph_liveness(graph_t *g)
{
	for(u32 n = 0; n < g->num_nodes; ++n)
	{
		g->nodes[n].live_in = g->nodes[n].flags_use;
	}

	bool changed;
	do
	{
		changed = false;
		for(s32 n = (s32)g->num_nodes - 1; n >= 0; --n)
		{
			gnode_t *node = g->nodes + n;
			u8 out = 0;
			for(u32 s = 0; s < node->num_succ; ++s)
			{
				out |= (GRAPH_NO_NODE == node->succ[s]) ? GRAPH_FLAGS_NVZC : g->nodes[node->succ[s]].live_in;
			}
			if(gterm_none == node->term)
			{
				out = GRAPH_FLAGS_NVZC; // never decoded
			}
			const u8 in = (u8)(node->flags_use | (out & ~node->flags_def));
			if(in != node->live_in)
			{
				node->live_in = in;
				changed = true;
			}
		}
	}
	while(changed);
}

graph_t *graph_build(u16 entry, const graph_limits_t *limits)
{
	return graph_build_ex(entry, limits, true);
}

graph_t *graph_build_ex(u16 entry, const graph_limits_t *limits, bool follow_banked)
{
	graph_t *g = calloc(1, sizeof(*g));
	discover_t ds;
	memset(&ds, 0, sizeof(ds));

	if(!g)
	{
		pnes_fatal("Out of mem (graph)\n");
	}

	g->limits = limits ? *limits : default_limits;
	g->follow_banked = follow_banked;
	g->entry = entry;
	g->bank = bank_of(entry);

	g->ctx = grow(NULL, &g->alloc_ctx, 1, sizeof(*g->ctx));
	g->num_ctx = 1;
	memset(g->ctx, 0, sizeof(*g->ctx));

	hash_rebuild(g, 512);
	ds.g = g;

	u8 end;
	if(GRAPH_NO_NODE == resolve_target(&ds, entry, GRAPH_ROOT_CTX, &end))
	{
		free(ds.work);
		return g; // entry not in ROM: empty graph
	}

	while(ds.num_work)
	{
		u32 n = ds.work[--ds.num_work];
		if(gterm_none == g->nodes[n].term)
		{
			decode_node(&ds, n);
		}
	}

	free(ds.work);
	prove_calls(g);
	graph_liveness(g);
	return g;
}

u8 graph_live_in_at(const graph_t *g, u16 addr, u16 ctx)
{
	u32 n = find_node(g, bank_of(addr), addr, ctx);
	return (GRAPH_NO_NODE == n) ? GRAPH_FLAGS_NVZC : g->nodes[n].live_in;
}

void graph_free(graph_t *g)
{
	if(g)
	{
		free(g->nodes);
		free(g->ctx);
		free(g->calls);
		free(g->hash);
		free(g);
	}
}

const char *graph_end_name(u8 end)
{
	static const char *names[gend_count] =
	{
		"none", "jmp_ind", "rts_unknown", "rti", "brk", "jmp_self", "not_rom",
		"bank_dynamic", "limit_nodes", "limit_depth", "limit_instrs", "decode", "invalid_opcode"
	};
	return (end < gend_count) ? names[end] : "?";
}

const char *graph_verdict_name(u8 verdict)
{
	switch(verdict)
	{
		case gverdict_collapsible:	return "collapsible";
		case gverdict_guard:		return "guard";
		case gverdict_no:			return "no";
		case gverdict_no_return:	return "no_return";
		default:					return "unknown";
	}
}

const char *graph_why_name(u8 why)
{
	static const char *names[gwhy_count] =
	{
		"none", "txs", "page1_write", "pointer_store", "stack_underflow",
		"stack_unbalanced", "stack_mismatch", "nested", "limit"
	};
	return (why < gwhy_count) ? names[why] : "?";
}

const char *graph_term_name(u8 term)
{
	static const char *names[] =
	{
		"none", "branch", "jump", "jump_ind", "call", "return", "rti", "brk", "split", "stop"
	};
	return (term < pnes_countof(names)) ? names[term] : "?";
}

const char *graph_edge_name(u8 kind)
{
	static const char *names[] = { "fallthrough", "taken", "jump", "call", "return" };
	return (kind < pnes_countof(names)) ? names[kind] : "?";
}
