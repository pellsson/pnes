#ifndef __PNES_GRAPH_H_DEF__
#define __PNES_GRAPH_H_DEF__

//
// Region graphs: everything reachable from an entry point, found by decoding (nothing is
// compiled). Nodes are 6502 basic blocks keyed by (bank, address, call context): a callee
// is cloned per call site, so its RTS knows where it returns. Paths that cannot be followed
// statically end in a gend_t reason. Each JSR gets a verdict on whether its JSR/RTS pair can
// be collapsed (the callee provably never touches its return address).
//

#include "pnes.h"

#define GRAPH_NO_NODE		0xFFFFFFFF
#define GRAPH_SP_UNKNOWN	0x7FFF
#define GRAPH_ROOT_CTX		0
#define GRAPH_FLAGS_NVZC	(PNES_FLAG_N | PNES_FLAG_V | PNES_FLAG_Z | PNES_FLAG_C)

typedef enum gterm
{
	gterm_none,			// not decoded yet
	gterm_branch,		// Bcc: taken + fall-through
	gterm_jump,			// JMP abs
	gterm_jump_ind,		// JMP (ind)
	gterm_call,			// JSR
	gterm_return,		// RTS
	gterm_rti,
	gterm_brk,
	gterm_split,		// falls into the next node (a branch target)
	gterm_stop,			// decoding stopped (limit, not ROM, decode failure)
}
gterm_t;

typedef enum gedge_kind
{
	gedge_fallthrough,
	gedge_taken,
	gedge_jump,
	gedge_call,			// into the callee (new context)
	gedge_return,		// back to the return site (context popped)
}
gedge_kind_t;

typedef enum gend
{
	gend_none,
	gend_jmp_ind,
	gend_rts_unknown,	// RTS in the entry context: caller unknown
	gend_rti,
	gend_brk,
	gend_jmp_self,		// JMP * (idle loop)
	gend_not_rom,		// RAM / IO, interpreted
	gend_bank_dynamic,	// target in a switchable bank
	gend_limit_nodes,
	gend_limit_depth,
	gend_limit_instrs,
	gend_decode,
	gend_invalid_opcode,	// ran into data
	gend_count
}
gend_t;

typedef enum gverdict
{
	gverdict_unknown,
	gverdict_collapsible,	// stack provably untouched: JSR/RTS can be collapsed
	gverdict_guard,			// only pointer stores in the way, needs a runtime guard
	gverdict_no,
	gverdict_no_return,		// the callee never returns within the graph
}
gverdict_t;

typedef enum gwhy
{
	gwhy_none,
	gwhy_txs,
	gwhy_page1_write,
	gwhy_pointer_store,
	gwhy_stack_underflow,	// pulls the caller's return address
	gwhy_stack_unbalanced,	// SP offset not 0 at the RTS
	gwhy_stack_mismatch,	// paths merge with different SP offsets
	gwhy_nested,			// a call inside the callee is not collapsible
	gwhy_limit,				// a path in the callee was cut by a graph limit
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
	u8 term;			// gterm_t
	u8 flags;			// GNODE_*
	u16 last;			// address of the last instruction
	u16 num_instrs;
	s16 sp_delta;		// pushes - pulls of the node's own PHA/PHP/PLA/PLP
	s16 sp_min;			// lowest running offset inside the node (relative to its entry)
	s16 sp_in;			// offset at entry relative to the call frame (GRAPH_SP_UNKNOWN)
	u8 flags_use;		// N V Z C read before written in the node
	u8 flags_def;		// N V Z C written in the node
	u8 live_in;			// N V Z C read before written from the node's entry on
	u32 succ[2];		// successor nodes (GRAPH_NO_NODE)
	u8 succ_kind[2];	// gedge_kind_t
	u8 succ_end[2];		// gend_t when there is no successor node
	u8 num_succ;
}
gnode_t;

typedef struct gctx
{
	u16 parent;
	u16 ret;			// return address of the JSR that entered this context
	u8 depth;
}
gctx_t;

typedef struct gcall
{
	u16 jsr_addr;
	u16 ret_addr;
	u16 caller_ctx;
	u16 callee_ctx;
	u32 callee;			// callee entry node
	u8 verdict;			// gverdict_t
	u8 why;				// gwhy_t
	bool has_exits;		// the callee has paths leaving the graph
}
gcall_t;

typedef struct graph_limits
{
	u32 max_nodes;
	u32 max_depth;		// call depth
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

	u32 *hash;			// node lookup by (bank, address, context)
	u32 hash_size;

	u32 total_instrs;

	bool follow_banked;	// code in a switchable PRG slot is followed (under the current bank)
	bool bank_dep;		// it was: verdicts and liveness hold for the current bank only
}
graph_t;

graph_t *graph_build(u16 entry, const graph_limits_t *limits);
// follow_banked false: switchable code ends a path (gend_bank_dynamic), the graph holds under any bank.
graph_t *graph_build_ex(u16 entry, const graph_limits_t *limits, bool follow_banked);
void graph_free(graph_t *g);

// Flags live where code at addr starts in context ctx, N V Z C when no node starts there.
u8 graph_live_in_at(const graph_t *g, u16 addr, u16 ctx);

const char *graph_end_name(u8 end);
const char *graph_verdict_name(u8 verdict);
const char *graph_why_name(u8 why);
const char *graph_term_name(u8 term);
const char *graph_edge_name(u8 kind);

#ifdef PNES_STATS
//
// Writes graphs to <outdir> (JSON + summary.txt): the RESET / NMI / IRQ vectors, then up to
// max_hot graphs for the hottest block entries (from pnes_stats) not already inside an
// earlier graph, e.g. jump table targets.
//
bool pnes_graph_dump(const char *outdir, const graph_limits_t *limits, u32 max_hot);
#endif

#endif // __PNES_GRAPH_H_DEF__
