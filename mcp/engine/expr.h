#ifndef __PNES_TAS_EXPR_H_DEF__
#define __PNES_TAS_EXPR_H_DEF__

#include <pnes.h>

//
//   ram[$86] > 5 && ram16[$71C] != prev(ram16[$71C])
//
// Operators, loosest first: || && | ^ & (== !=) (< <= > >=) (<< >>) (+ -) (* / %)
// expr_eval() interprets, expr_compile() makes x64: both must agree bit for bit.

#define EXPR_MAX_OPS	256
#define EXPR_MAX_STACK	32

typedef struct expr_ctx
{
	const pnes_state_t *state;
	const u8 *prev;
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

bool expr_parse(expr_t *e, const char *text, char *err, size_t err_size);
s64 expr_eval(const expr_t *e, const expr_ctx_t *ctx);
bool expr_compile(expr_t *e);
void expr_free(expr_t *e);

static pnes_inline s64 expr_run(const expr_t *e, const expr_ctx_t *ctx)
{
	return e->native ? e->native(ctx->state, ctx) : expr_eval(e, ctx);
}

#endif
