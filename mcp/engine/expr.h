#ifndef __PNES_TAS_EXPR_H_DEF__
#define __PNES_TAS_EXPR_H_DEF__

#include <pnes.h>

//
// Expressions over emulator state, evaluated at frame boundaries.
//
//   ram[$86] > 5 && ram16[$71C] != prev(ram16[$71C])
//
// Numbers: decimal, $hex, 0xhex, %binary. Values are signed 64 bit.
// Memory:  ram[addr] (8 bit), ram16[addr] (little endian). $0000-$1FFF is the 2K of RAM
//          (mirrored), $6000-$7FFF the cartridge RAM. Anything else reads as 0.
//          prev(...) evaluates its argument against the reference state instead (the state
//          a search started from, or the previous frame).
// State:   a x y sp pc, frame (movie frame number), lag (lag frames so far),
//          input / input2 (what controller 1 / 2 held on the frame just run).
// Operators, loosest first: || && | ^ & (== !=) (< <= > >=) (<< >>) (+ -) (* / %)
//          unary - ! ~. Division by zero gives 0. >> is arithmetic.
// Functions: s8(x) s16(x) (sign extend), abs(x), min(a,b), max(a,b).
//
// An expression is parsed once into a small postfix program. expr_eval() interprets it;
// expr_compile() turns it into x64 for the search loop. Both must agree bit for bit.
//

#define EXPR_MAX_OPS	256
#define EXPR_MAX_STACK	32

typedef struct expr_ctx
{
	const pnes_state_t *state;
	const u8 *prev;		// a snapshot's data (the saved prefix of a pnes_state_t)
	s64 frame;
	s64 lag;
	s64 input[2];
}
expr_ctx_t;

typedef struct expr_op
{
	u8 op;
	s64 imm;
}
expr_op_t;

typedef s64 (*expr_fn_t)(const pnes_state_t *state, const expr_ctx_t *ctx);

typedef struct expr
{
	u32 num_ops;
	expr_op_t ops[EXPR_MAX_OPS];
	expr_fn_t native;	// NULL until expr_compile()
	void *code;
	size_t code_size;
}
expr_t;

// Returns false and fills err (if not NULL) on a syntax error.
bool expr_parse(expr_t *e, const char *text, char *err, size_t err_size);
s64 expr_eval(const expr_t *e, const expr_ctx_t *ctx);
bool expr_compile(expr_t *e);
void expr_free(expr_t *e);

static pnes_inline s64 expr_run(const expr_t *e, const expr_ctx_t *ctx)
{
	return e->native ? e->native(ctx->state, ctx) : expr_eval(e, ctx);
}

#endif // __PNES_TAS_EXPR_H_DEF__
