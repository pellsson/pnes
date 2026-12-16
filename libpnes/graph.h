#ifndef __PNES_GRAPH_H_DEF__
#define __PNES_GRAPH_H_DEF__

// Everything statically reachable from an entry: 6502 basic blocks keyed by (bank, address, call context).

#include "pnes.h"

#define GRAPH_NO_NODE		0xFFFFFFFF
#define GRAPH_SP_UNKNOWN	0x7FFF
#define GRAPH_ROOT_CTX		0
#define GRAPH_FLAGS_NVZC	(PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C)

typedef enum gterm
{
	gterm_none,
	gterm_branch,
	gterm_jump,
	gterm_jump_ind,		// JMP (ind)
	gterm_call,
	gterm_return,
	gterm_rti,
	gterm_brk,
	gterm_split,
	gterm_stop,			// decoding stopped (limit, not ROM, decode failure)
}
gterm_t;

typedef enum gedge_kind
{
	gedge_fallthrough,
	gedge_taken,
	gedge_jump,
	gedge_call,
	gedge_return,
}
gedge_kind_t;

typedef enum gend
{
	gend_none,
	gend_jmp_ind,
	gend_rts_unknown,
	gend_rti,
	gend_brk,
	gend_jmp_self,		// JMP * (idle loop)
	gend_not_rom,
	gend_bank_dynamic,
	gend_limit_nodes,
	gend_limit_depth,
	gend_limit_instrs,
	gend_decode,
	gend_invalid_opcode,
	gend_count
}
gend_t;

typedef enum gverdict
{
	gverdict_unknown,
	gverdict_collapsible,
	gverdict_guard,
	gverdict_no,
	gverdict_no_return,
}
gverdict_t;

typedef enum gwhy
{
	gwhy_none,
	gwhy_txs,
	gwhy_page1_write,
	gwhy_pointer_store,
	gwhy_stack_underflow,
	gwhy_stack_unbalanced,
	gwhy_stack_mismatch,
	gwhy_nested,
	gwhy_limit,
	gwhy_count
}
gwhy_t;

#define GNODE_TXS			0x01
#define GNODE_PAGE1_WRITE	0x02
#define GNODE_POINTER_STORE	0x04

typedef struct gnode
{
	u16 addr;
	u16 ctx;
	u8 bank;
	u8 term;
	u8 flags;
	u16 last;
	u16 num_instrs;
	s16 sp_delta;
	s16 sp_min;
	s16 sp_in;
	u8 flags_use;
	u8 flags_def;
	u8 live_in;
	u32 succ[2];		// successor nodes (GRAPH_NO_NODE)
	u8 succ_kind[2];
	u8 succ_end[2];
	u8 num_succ;
}
gnode_t;

typedef struct gctx
{
	u16 parent;
	u16 ret;
	u8 depth;
}
gctx_t;

typedef struct gcall
{
	u16 jsr_addr;
	u16 ret_addr;
	u16 caller_ctx;
	u16 callee_ctx;
	u32 callee;
	u8 verdict;
	u8 why;
	bool has_exits;
}
gcall_t;

typedef struct graph_limits
{
	u32 max_nodes;
	u32 max_depth;
	u32 max_instrs;
}
graph_limits_t;

typedef struct graph
{
	u16 entry;
	u8 bank;
	graph_limits_t limits;

	gnode_t *nodes;
	u32 num_nodes;
	u32 alloc_nodes;

	gctx_t *ctx;
	u32 num_ctx;
	u32 alloc_ctx;

	gcall_t *calls;
	u32 num_calls;
	u32 alloc_calls;

	u32 *hash;
	u32 hash_size;

	u32 total_instrs;

	bool follow_banked;
	bool bank_dep;
}
graph_t;

graph_t *graph_build(u16 entry, const graph_limits_t *limits);
graph_t *graph_build_ex(u16 entry, const graph_limits_t *limits, bool follow_banked);
void graph_free(graph_t *g);

u8 graph_live_in_at(const graph_t *g, u16 addr, u16 ctx);

const char *graph_end_name(u8 end);
const char *graph_verdict_name(u8 verdict);
const char *graph_why_name(u8 why);
const char *graph_term_name(u8 term);
const char *graph_edge_name(u8 kind);

#ifdef PNES_STATS
bool pnes_graph_dump(const char *outdir, const graph_limits_t *limits, u32 max_hot);
#endif

#endif
