#include "expr.h"
#include "plat.h"

#include <stddef.h>
#include <stdarg.h>

enum
{
	// operands
	x_const,		// imm
	x_ram8,			// imm = offset into the state
	x_ram16,		// imm = offset into the state (never the last byte of a region)
	x_prev8,
	x_prev16,
	x_dyn8,			// address on the stack
	x_dyn16,
	x_dynprev8,
	x_dynprev16,
	x_reg8,			// imm = offset into the state
	x_reg16,
	x_ctx,			// imm = offset into the context (an s64)
	// binary
	x_add, x_sub, x_mul, x_div, x_mod,
	x_and, x_or, x_xor, x_shl, x_shr,
	x_eq, x_ne, x_lt, x_le, x_gt, x_ge,
	x_land, x_lor, x_min, x_max,
	// unary
	x_neg, x_not, x_bnot, x_s8, x_s16, x_abs,
};

#define OFF_RAM		((s64)pnes_offsetof(pnes_state_t, ram))
#define OFF_EXRAM	((s64)pnes_offsetof(pnes_state_t, ex_ram))

//
// Offset of a memory address inside the state, or -1 if it is not plain memory.
//
static s64 mem_offset(s64 addr)
{
	if((addr >= 0) && (addr < 0x2000))
	{
		return OFF_RAM + (addr & 0x7FF);
	}
	if((addr >= 0x6000) && (addr < 0x8000))
	{
		return OFF_EXRAM + (addr - 0x6000);
	}
	return -1;
}

static s64 mem_read8(const u8 *base, s64 addr)
{
	const s64 off = mem_offset(addr);
	return (off < 0) ? 0 : base[off];
}

static s64 mem_read16(const u8 *base, s64 addr)
{
	return mem_read8(base, addr) | (mem_read8(base, addr + 1) << 8);
}

// kind: bit 0 = 16 bit, bit 1 = reference state. Called from compiled code.
static s64 dyn_read(const expr_ctx_t *ctx, s64 addr, s64 kind)
{
	const u8 *base = (kind & 2) ? ctx->prev : (const u8 *)ctx->state;
	return (kind & 1) ? mem_read16(base, addr) : mem_read8(base, addr);
}

static s64 safe_div(s64 a, s64 b)
{
	if(0 == b)
	{
		return 0;
	}
	if(-1 == b)
	{
		return (s64)(0 - (u64)a);
	}
	return a / b;
}

static s64 safe_mod(s64 a, s64 b)
{
	if((0 == b) || (-1 == b))
	{
		return 0;
	}
	return a % b;
}

// ---------------------------------------------------------------------------------------
// Parser (recursive descent, emits postfix)
// ---------------------------------------------------------------------------------------

typedef struct parser
{
	const char *p;
	expr_t *e;
	bool prev;		// inside prev(...)
	u32 nesting;
	bool failed;
	char *err;
	size_t err_size;
	const char *start;
}
parser_t;

static void fail(parser_t *ps, const char *fmt, ...)
{
	if(ps->failed)
	{
		return;
	}
	ps->failed = true;
	if(ps->err && ps->err_size)
	{
		va_list args;
		int n = snprintf(ps->err, ps->err_size, "at column %d: ", (int)(ps->p - ps->start) + 1);
		va_start(args, fmt);
		if((n > 0) && ((size_t)n < ps->err_size))
		{
			vsnprintf(ps->err + n, ps->err_size - (size_t)n, fmt, args);
		}
		va_end(args);
	}
}

static void emit(parser_t *ps, u8 op, s64 imm)
{
	if(ps->failed)
	{
		return;
	}

	//
	// Fold operators on constants, so ram[$700 + 5] is still a direct read.
	//
	{
		expr_t *e = ps->e;
		const u32 args = (op >= x_neg) ? 1 : ((op >= x_add) ? 2 : 0);
		bool all_const = (args > 0) && (e->num_ops >= args);

		for(u32 i = 0; all_const && (i < args); ++i)
		{
			all_const = (x_const == e->ops[e->num_ops - 1 - i].op);
		}

		if(all_const)
		{
			expr_t tmp;
			tmp.num_ops = args + 1;
			memcpy(tmp.ops, e->ops + (e->num_ops - args), args * sizeof(tmp.ops[0]));
			tmp.ops[args].op = op;
			tmp.ops[args].imm = 0;
			e->num_ops -= args;
			e->ops[e->num_ops].op = x_const;
			e->ops[e->num_ops].imm = expr_eval(&tmp, NULL);
			++e->num_ops;
			return;
		}
	}
	if(ps->e->num_ops >= EXPR_MAX_OPS)
	{
		fail(ps, "expression too long");
		return;
	}
	ps->e->ops[ps->e->num_ops].op = op;
	ps->e->ops[ps->e->num_ops].imm = imm;
	++ps->e->num_ops;
}

static void skip_ws(parser_t *ps)
{
	while((' ' == *ps->p) || ('\t' == *ps->p))
	{
		++ps->p;
	}
}

static bool accept(parser_t *ps, const char *tok)
{
	skip_ws(ps);
	const size_t n = strlen(tok);
	if(0 != strncmp(ps->p, tok, n))
	{
		return false;
	}
	ps->p += n;
	return true;
}

// Accept an operator that must not be the prefix of a longer one ("<" but not "<<" / "<=").
static bool accept_op(parser_t *ps, const char *tok, const char *not_followed_by)
{
	skip_ws(ps);
	const size_t n = strlen(tok);
	if(0 != strncmp(ps->p, tok, n))
	{
		return false;
	}
	if(ps->p[n] && strchr(not_followed_by, ps->p[n]))
	{
		return false;
	}
	ps->p += n;
	return true;
}

static bool is_ident(char c)
{
	return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) || ('_' == c);
}

static bool accept_word(parser_t *ps, const char *word)
{
	skip_ws(ps);
	const size_t n = strlen(word);
	for(size_t i = 0; i < n; ++i)
	{
		char c = ps->p[i];
		if((c >= 'A') && (c <= 'Z'))
		{
			c = (char)(c - 'A' + 'a');
		}
		if(c != word[i])
		{
			return false;
		}
	}
	if(is_ident(ps->p[n]))
	{
		return false;
	}
	ps->p += n;
	return true;
}

static void expect(parser_t *ps, const char *tok)
{
	if(!accept(ps, tok))
	{
		fail(ps, "expected '%s'", tok);
	}
}

static void parse_expr(parser_t *ps);
static void parse_unary_op(parser_t *ps);
static void parse_unary(parser_t *ps);

static int digit_value(char c)
{
	if((c >= '0') && (c <= '9')) return c - '0';
	if((c >= 'a') && (c <= 'f')) return c - 'a' + 10;
	if((c >= 'A') && (c <= 'F')) return c - 'A' + 10;
	return 99;
}

static bool parse_number(parser_t *ps, s64 *out)
{
	int base = 10;
	u64 v = 0;
	u32 digits = 0;

	skip_ws(ps);
	if('$' == *ps->p)
	{
		base = 16;
		++ps->p;
	}
	else if(('0' == ps->p[0]) && (('x' == ps->p[1]) || ('X' == ps->p[1])))
	{
		base = 16;
		ps->p += 2;
	}
	else if('%' == *ps->p)
	{
		base = 2;
		++ps->p;
	}
	else if(!((*ps->p >= '0') && (*ps->p <= '9')))
	{
		return false;
	}

	while(digit_value(*ps->p) < base)
	{
		v = (v * (u64)base) + (u64)digit_value(*ps->p);
		++ps->p;
		++digits;
	}

	if((0 == digits) || is_ident(*ps->p))
	{
		fail(ps, "bad number");
		return true;
	}

	*out = (s64)v;
	return true;
}

// The last op emitted is a constant: take it back and return its value.
static bool pop_const(parser_t *ps, u32 first_op, s64 *out)
{
	expr_t *e = ps->e;
	if(ps->failed || (e->num_ops != (first_op + 1)) || (x_const != e->ops[first_op].op))
	{
		return false;
	}
	*out = e->ops[first_op].imm;
	--e->num_ops;
	return true;
}

static void parse_memory(parser_t *ps, bool wide)
{
	expect(ps, "[");
	const u32 first_op = ps->e->num_ops;
	parse_expr(ps);
	expect(ps, "]");

	s64 addr;
	if(!pop_const(ps, first_op, &addr))
	{
		emit(ps, (u8)((ps->prev ? x_dynprev8 : x_dyn8) + (wide ? 1 : 0)), 0);
		return;
	}

	const u8 op8 = ps->prev ? x_prev8 : x_ram8;
	const u8 op16 = ps->prev ? x_prev16 : x_ram16;
	const s64 lo = mem_offset(addr);
	const s64 hi = mem_offset(addr + 1);

	if(!wide)
	{
		emit(ps, (lo < 0) ? x_const : op8, (lo < 0) ? 0 : lo);
	}
	else if((lo >= 0) && (hi == (lo + 1)))
	{
		emit(ps, op16, lo);
	}
	else
	{
		// Straddles a mirror or the end of memory: two byte reads.
		emit(ps, (lo < 0) ? x_const : op8, (lo < 0) ? 0 : lo);
		emit(ps, (hi < 0) ? x_const : op8, (hi < 0) ? 0 : hi);
		emit(ps, x_const, 8);
		emit(ps, x_shl, 0);
		emit(ps, x_or, 0);
	}
}

static void parse_call1(parser_t *ps, u8 op)
{
	expect(ps, "(");
	parse_expr(ps);
	expect(ps, ")");
	emit(ps, op, 0);
}

static void parse_call2(parser_t *ps, u8 op)
{
	expect(ps, "(");
	parse_expr(ps);
	expect(ps, ",");
	parse_expr(ps);
	expect(ps, ")");
	emit(ps, op, 0);
}

static void parse_primary(parser_t *ps)
{
	s64 v = 0;

	if(ps->failed)
	{
		return;
	}

	if(accept(ps, "("))
	{
		parse_expr(ps);
		expect(ps, ")");
	}
	else if(parse_number(ps, &v))
	{
		emit(ps, x_const, v);
	}
	else if(accept_word(ps, "ram16"))	parse_memory(ps, true);
	else if(accept_word(ps, "ram"))		parse_memory(ps, false);
	else if(accept_word(ps, "prev"))
	{
		if(ps->prev)
		{
			fail(ps, "prev() inside prev()");
			return;
		}
		expect(ps, "(");
		ps->prev = true;
		parse_expr(ps);
		ps->prev = false;
		expect(ps, ")");
	}
	else if(accept_word(ps, "s8"))		parse_call1(ps, x_s8);
	else if(accept_word(ps, "s16"))		parse_call1(ps, x_s16);
	else if(accept_word(ps, "abs"))		parse_call1(ps, x_abs);
	else if(accept_word(ps, "min"))		parse_call2(ps, x_min);
	else if(accept_word(ps, "max"))		parse_call2(ps, x_max);
	else if(accept_word(ps, "input2"))	emit(ps, x_ctx, (s64)offsetof(expr_ctx_t, input) + 8);
	else if(accept_word(ps, "input"))	emit(ps, x_ctx, (s64)offsetof(expr_ctx_t, input));
	else if(accept_word(ps, "frame"))	emit(ps, x_ctx, (s64)offsetof(expr_ctx_t, frame));
	else if(accept_word(ps, "lag"))		emit(ps, x_ctx, (s64)offsetof(expr_ctx_t, lag));
	else if(accept_word(ps, "sp"))		emit(ps, x_reg8, (s64)pnes_offsetof(pnes_state_t, sp));
	else if(accept_word(ps, "pc"))		emit(ps, x_reg16, (s64)pnes_offsetof(pnes_state_t, pc));
	else if(accept_word(ps, "a"))		emit(ps, x_reg8, (s64)pnes_offsetof(pnes_state_t, a));
	else if(accept_word(ps, "x"))		emit(ps, x_reg8, (s64)pnes_offsetof(pnes_state_t, x));
	else if(accept_word(ps, "y"))		emit(ps, x_reg8, (s64)pnes_offsetof(pnes_state_t, y));
	else
	{
		skip_ws(ps);
		fail(ps, *ps->p ? "unexpected '%c'" : "unexpected end of expression", *ps->p);
	}
}

static void parse_unary(parser_t *ps)
{
	if(ps->nesting >= 64)
	{
		fail(ps, "expression nests too deep");
		return;
	}
	++ps->nesting;
	parse_unary_op(ps);
	--ps->nesting;
}

static void parse_unary_op(parser_t *ps)
{
	if(accept(ps, "-"))
	{
		parse_unary(ps);
		emit(ps, x_neg, 0);
	}
	else if(accept_op(ps, "!", "="))
	{
		parse_unary(ps);
		emit(ps, x_not, 0);
	}
	else if(accept(ps, "~"))
	{
		parse_unary(ps);
		emit(ps, x_bnot, 0);
	}
	else
	{
		parse_primary(ps);
	}
}

typedef struct binop
{
	const char *tok;
	const char *not_followed_by;
	u8 op;
}
binop_t;

#define LEVELS 10
static const binop_t g_levels[LEVELS][5] =
{
	{ { "||", "", x_lor } },
	{ { "&&", "", x_land } },
	{ { "|", "|", x_or } },
	{ { "^", "", x_xor } },
	{ { "&", "&", x_and } },
	{ { "==", "", x_eq }, { "!=", "", x_ne } },
	{ { "<=", "", x_le }, { ">=", "", x_ge }, { "<", "<=", x_lt }, { ">", ">=", x_gt } },
	{ { "<<", "", x_shl }, { ">>", "", x_shr } },
	{ { "+", "", x_add }, { "-", "", x_sub } },
	{ { "*", "", x_mul }, { "/", "", x_div }, { "%", "", x_mod } },
};

static void parse_level(parser_t *ps, int level)
{
	if(LEVELS == level)
	{
		parse_unary(ps);
		return;
	}

	parse_level(ps, level + 1);

	for(;;)
	{
		const binop_t *found = NULL;
		for(u32 i = 0; (i < 5) && g_levels[level][i].tok; ++i)
		{
			if(accept_op(ps, g_levels[level][i].tok, g_levels[level][i].not_followed_by))
			{
				found = &g_levels[level][i];
				break;
			}
		}
		if(!found || ps->failed)
		{
			return;
		}
		parse_level(ps, level + 1);
		emit(ps, found->op, 0);
	}
}

static void parse_expr(parser_t *ps)
{
	// Bound the recursion: the input is whatever a client sent.
	if(ps->nesting >= 64)
	{
		fail(ps, "expression nests too deep");
		return;
	}
	++ps->nesting;
	parse_level(ps, 0);
	--ps->nesting;
}

static int stack_effect(u8 op)
{
	if(op <= x_ctx)
	{
		return ((op >= x_dyn8) && (op <= x_dynprev16)) ? 0 : 1;
	}
	return (op >= x_neg) ? 0 : -1;
}

bool expr_parse(expr_t *e, const char *text, char *err, size_t err_size)
{
	parser_t ps;
	memset(&ps, 0, sizeof(ps));
	memset(e, 0, sizeof(*e));
	ps.p = ps.start = text;
	ps.e = e;
	ps.err = err;
	ps.err_size = err_size;

	parse_expr(&ps);
	skip_ws(&ps);
	if(!ps.failed && *ps.p)
	{
		fail(&ps, "unexpected '%c'", *ps.p);
	}

	// The parser cannot produce an unbalanced program; the depth limit is what can fail.
	int depth = 0;
	for(u32 i = 0; !ps.failed && (i < e->num_ops); ++i)
	{
		depth += stack_effect(e->ops[i].op);
		if(depth > EXPR_MAX_STACK)
		{
			fail(&ps, "expression nests too deep");
		}
	}

	if(ps.failed)
	{
		e->num_ops = 0;
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------------------
// Interpreter
// ---------------------------------------------------------------------------------------

s64 expr_eval(const expr_t *e, const expr_ctx_t *ctx)
{
	s64 st[EXPR_MAX_STACK + 1];
	u32 n = 0;
	const u8 *cur = ctx ? (const u8 *)ctx->state : NULL; // NULL: constants only (folding)

	for(u32 i = 0; i < e->num_ops; ++i)
	{
		const s64 imm = e->ops[i].imm;
		const u8 op = e->ops[i].op;
		s64 a, b;

		switch(op)
		{
			case x_const:		st[n++] = imm; continue;
			case x_ram8:		st[n++] = cur[imm]; continue;
			case x_ram16:		st[n++] = cur[imm] | (cur[imm + 1] << 8); continue;
			case x_prev8:		st[n++] = ctx->prev[imm]; continue;
			case x_prev16:		st[n++] = ctx->prev[imm] | (ctx->prev[imm + 1] << 8); continue;
			case x_dyn8:		st[n - 1] = dyn_read(ctx, st[n - 1], 0); continue;
			case x_dyn16:		st[n - 1] = dyn_read(ctx, st[n - 1], 1); continue;
			case x_dynprev8:	st[n - 1] = dyn_read(ctx, st[n - 1], 2); continue;
			case x_dynprev16:	st[n - 1] = dyn_read(ctx, st[n - 1], 3); continue;
			case x_reg8:		st[n++] = cur[imm]; continue;
			case x_reg16:		st[n++] = cur[imm] | (cur[imm + 1] << 8); continue;
			case x_ctx:			memcpy(&a, ((const u8 *)ctx) + imm, sizeof(a)); st[n++] = a; continue;
			default:			break;
		}

		if(op >= x_neg)
		{
			a = st[n - 1];
			switch(op)
			{
				case x_neg:		a = (s64)(0 - (u64)a); break;
				case x_not:		a = !a; break;
				case x_bnot:	a = ~a; break;
				case x_s8:		a = (s8)a; break;
				case x_s16:		a = (s16)a; break;
				case x_abs:		a = (a < 0) ? (s64)(0 - (u64)a) : a; break;
			}
			st[n - 1] = a;
			continue;
		}

		b = st[--n];
		a = st[n - 1];
		switch(op)
		{
			case x_add:		a = (s64)((u64)a + (u64)b); break;
			case x_sub:		a = (s64)((u64)a - (u64)b); break;
			case x_mul:		a = (s64)((u64)a * (u64)b); break;
			case x_div:		a = safe_div(a, b); break;
			case x_mod:		a = safe_mod(a, b); break;
			case x_and:		a &= b; break;
			case x_or:		a |= b; break;
			case x_xor:		a ^= b; break;
			case x_shl:		a = (s64)((u64)a << (b & 63)); break;
			case x_shr:		a = a >> (b & 63); break;
			case x_eq:		a = (a == b); break;
			case x_ne:		a = (a != b); break;
			case x_lt:		a = (a < b); break;
			case x_le:		a = (a <= b); break;
			case x_gt:		a = (a > b); break;
			case x_ge:		a = (a >= b); break;
			case x_land:	a = (a && b); break;
			case x_lor:		a = (a || b); break;
			case x_min:		a = (a < b) ? a : b; break;
			case x_max:		a = (a > b) ? a : b; break;
		}
		st[n - 1] = a;
	}

	return n ? st[n - 1] : 0;
}

// ---------------------------------------------------------------------------------------
// x64 (System V and Windows): a stack machine on the native stack.
//   rbx = state, r12 = context. Operands live on the stack; binary ops pop rcx then rax.
//   Only entry and the helper calls depend on the calling convention.
// ---------------------------------------------------------------------------------------

typedef struct emitter
{
	u8 *code;
	size_t size;
	size_t cap;
	int depth;	// values on the native stack
}
emitter_t;

static void put(emitter_t *m, const void *bytes, size_t n)
{
	if((m->size + n) <= m->cap)
	{
		memcpy(m->code + m->size, bytes, n);
	}
	m->size += n; // overflow is detected by the caller
}

#define PUT(m, ...) do { const u8 b_[] = { __VA_ARGS__ }; put((m), b_, sizeof(b_)); } while(0)

static void put_u32(emitter_t *m, u32 v)
{
	put(m, &v, sizeof(v));
}

static void put_u64(emitter_t *m, u64 v)
{
	put(m, &v, sizeof(v));
}

static void push_rax(emitter_t *m)
{
	PUT(m, 0x50);
	++m->depth;
}

static void pop_rax(emitter_t *m)
{
	PUT(m, 0x58);
	--m->depth;
}

static void pop_rcx(emitter_t *m)
{
	PUT(m, 0x59);
	--m->depth;
}

// call fn with the stack 16 byte aligned (it is aligned when depth is even). Windows
// also wants 32 bytes of shadow space for the callee.
static void call_helper(emitter_t *m, void *fn)
{
#ifdef PNES_WIN
	const u8 frame = (m->depth & 1) ? 0x28 : 0x20;
#else
	const u8 frame = (m->depth & 1) ? 0x08 : 0x00;
#endif
	if(frame)
	{
		PUT(m, 0x48, 0x83, 0xEC, frame);		// sub rsp, frame
	}
	PUT(m, 0x48, 0xB8);							// mov rax, imm64
	put_u64(m, (u64)(uptr)fn);
	PUT(m, 0xFF, 0xD0);							// call rax
	if(frame)
	{
		PUT(m, 0x48, 0x83, 0xC4, frame);		// add rsp, frame
	}
}

static void setcc(emitter_t *m, u8 cc)
{
	PUT(m, 0x48, 0x39, 0xC8);					// cmp rax, rcx
	PUT(m, 0x0F, cc, 0xC0);						// setcc al
	PUT(m, 0x0F, 0xB6, 0xC0);					// movzx eax, al
}

static void compile_op(emitter_t *m, const expr_op_t *o)
{
	const u32 imm32 = (u32)o->imm;

	switch(o->op)
	{
		case x_const:
			PUT(m, 0x48, 0xB8);					// mov rax, imm64
			put_u64(m, (u64)o->imm);
			push_rax(m);
			return;
		case x_ram8:
		case x_reg8:
			PUT(m, 0x0F, 0xB6, 0x83);			// movzx eax, byte [rbx + disp32]
			put_u32(m, imm32);
			push_rax(m);
			return;
		case x_ram16:
		case x_reg16:
			PUT(m, 0x0F, 0xB7, 0x83);			// movzx eax, word [rbx + disp32]
			put_u32(m, imm32);
			push_rax(m);
			return;
		case x_prev8:
		case x_prev16:
			PUT(m, 0x49, 0x8B, 0x44, 0x24, (u8)offsetof(expr_ctx_t, prev));	// mov rax, [r12 + prev]
			PUT(m, 0x0F, (x_prev8 == o->op) ? 0xB6 : 0xB7, 0x80);				// movzx eax, byte/word [rax + disp32]
			put_u32(m, imm32);
			push_rax(m);
			return;
		case x_dyn8:
		case x_dyn16:
		case x_dynprev8:
		case x_dynprev16:
#ifdef PNES_WIN
			PUT(m, 0x5A);						// pop rdx (address)
			--m->depth;
			PUT(m, 0x4C, 0x89, 0xE1);			// mov rcx, r12
			PUT(m, 0x41, 0xB8);					// mov r8d, kind
#else
			PUT(m, 0x5E);						// pop rsi (address)
			--m->depth;
			PUT(m, 0x4C, 0x89, 0xE7);			// mov rdi, r12
			PUT(m, 0xBA);						// mov edx, kind
#endif
			put_u32(m, (u32)(o->op - x_dyn8));
			call_helper(m, (void *)dyn_read);
			push_rax(m);
			return;
		case x_ctx:
			PUT(m, 0x49, 0x8B, 0x44, 0x24, (u8)o->imm);	// mov rax, [r12 + disp8]
			push_rax(m);
			return;
		default:
			break;
	}

	if(o->op >= x_neg)
	{
		pop_rax(m);
		switch(o->op)
		{
			case x_neg:		PUT(m, 0x48, 0xF7, 0xD8); break;										// neg rax
			case x_not:		PUT(m, 0x48, 0x85, 0xC0, 0x0F, 0x94, 0xC0, 0x0F, 0xB6, 0xC0); break;	// test rax,rax; sete al; movzx eax, al
			case x_bnot:	PUT(m, 0x48, 0xF7, 0xD0); break;										// not rax
			case x_s8:		PUT(m, 0x48, 0x0F, 0xBE, 0xC0); break;									// movsx rax, al
			case x_s16:		PUT(m, 0x48, 0x0F, 0xBF, 0xC0); break;									// movsx rax, ax
			case x_abs:		PUT(m, 0x48, 0x89, 0xC1, 0x48, 0xF7, 0xD8, 0x48, 0x0F, 0x4C, 0xC1); break;	// mov rcx,rax; neg rax; cmovl rax,rcx
		}
		push_rax(m);
		return;
	}

	pop_rcx(m);
	pop_rax(m);
	switch(o->op)
	{
		case x_add:		PUT(m, 0x48, 0x01, 0xC8); break;				// add rax, rcx
		case x_sub:		PUT(m, 0x48, 0x29, 0xC8); break;				// sub rax, rcx
		case x_mul:		PUT(m, 0x48, 0x0F, 0xAF, 0xC1); break;			// imul rax, rcx
		case x_div:
		case x_mod:
#ifdef PNES_WIN
			PUT(m, 0x48, 0x89, 0xCA);									// mov rdx, rcx
			PUT(m, 0x48, 0x89, 0xC1);									// mov rcx, rax
#else
			PUT(m, 0x48, 0x89, 0xC7);									// mov rdi, rax
			PUT(m, 0x48, 0x89, 0xCE);									// mov rsi, rcx
#endif
			call_helper(m, (x_div == o->op) ? (void *)safe_div : (void *)safe_mod);
			break;
		case x_and:		PUT(m, 0x48, 0x21, 0xC8); break;				// and rax, rcx
		case x_or:		PUT(m, 0x48, 0x09, 0xC8); break;				// or rax, rcx
		case x_xor:		PUT(m, 0x48, 0x31, 0xC8); break;				// xor rax, rcx
		case x_shl:		PUT(m, 0x48, 0xD3, 0xE0); break;				// shl rax, cl
		case x_shr:		PUT(m, 0x48, 0xD3, 0xF8); break;				// sar rax, cl
		case x_eq:		setcc(m, 0x94); break;
		case x_ne:		setcc(m, 0x95); break;
		case x_lt:		setcc(m, 0x9C); break;
		case x_le:		setcc(m, 0x9E); break;
		case x_gt:		setcc(m, 0x9F); break;
		case x_ge:		setcc(m, 0x9D); break;
		case x_land:
		case x_lor:
			PUT(m, 0x48, 0x85, 0xC0, 0x0F, 0x95, 0xC0);				// test rax,rax; setne al
			PUT(m, 0x48, 0x85, 0xC9, 0x0F, 0x95, 0xC1);				// test rcx,rcx; setne cl
			PUT(m, (x_land == o->op) ? 0x20 : 0x08, 0xC8);				// and/or al, cl
			PUT(m, 0x0F, 0xB6, 0xC0);									// movzx eax, al
			break;
		case x_min:		PUT(m, 0x48, 0x39, 0xC8, 0x48, 0x0F, 0x4F, 0xC1); break;	// cmp rax,rcx; cmovg rax,rcx
		case x_max:		PUT(m, 0x48, 0x39, 0xC8, 0x48, 0x0F, 0x4C, 0xC1); break;	// cmp rax,rcx; cmovl rax,rcx
	}
	push_rax(m);
}

bool expr_compile(expr_t *e)
{
	emitter_t m;

	if(e->native)
	{
		return true;
	}
	if(0 == e->num_ops)
	{
		return false;
	}

	memset(&m, 0, sizeof(m));
	m.cap = 64 + ((size_t)e->num_ops * 32);
	m.code = plat_code_alloc(m.cap);
	if(NULL == m.code)
	{
		return false;
	}

	// Three pushes on top of the return address leave the stack 16 byte aligned.
	PUT(&m, 0x53);					// push rbx
	PUT(&m, 0x41, 0x54);			// push r12
	PUT(&m, 0x41, 0x55);			// push r13
#ifdef PNES_WIN
	PUT(&m, 0x48, 0x89, 0xCB);		// mov rbx, rcx
	PUT(&m, 0x49, 0x89, 0xD4);		// mov r12, rdx
#else
	PUT(&m, 0x48, 0x89, 0xFB);		// mov rbx, rdi
	PUT(&m, 0x49, 0x89, 0xF4);		// mov r12, rsi
#endif

	for(u32 i = 0; i < e->num_ops; ++i)
	{
		compile_op(&m, e->ops + i);
	}

	PUT(&m, 0x58);					// pop rax
	PUT(&m, 0x41, 0x5D);			// pop r13
	PUT(&m, 0x41, 0x5C);			// pop r12
	PUT(&m, 0x5B);					// pop rbx
	PUT(&m, 0xC3);					// ret

	if((m.size > m.cap) || (1 != m.depth) || !plat_code_seal(m.code, m.cap))
	{
		plat_code_free(m.code, m.cap);
		return false;
	}

	e->code = m.code;
	e->code_size = m.cap;
	e->native = (expr_fn_t)(uptr)m.code;
	return true;
}

void expr_free(expr_t *e)
{
	if(e->code)
	{
		plat_code_free(e->code, e->code_size);
	}
	e->code = NULL;
	e->code_size = 0;
	e->native = NULL;
}
