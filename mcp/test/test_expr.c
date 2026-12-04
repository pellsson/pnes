#include "expr.h"
#include "test.h"

//
// Expression tests: known values, syntax errors, and random expressions where the compiled
// code must agree with the interpreter on random states.
//

static pnes_snapshot_t *g_prev;
static expr_ctx_t g_ctx;

static u32 g_rng = 0x1234567;

static u32 rnd(void)
{
	g_rng ^= g_rng << 13;
	g_rng ^= g_rng >> 17;
	g_rng ^= g_rng << 5;
	return g_rng;
}

static void randomize_state(void)
{
	for(u32 i = 0; i < sizeof(pnes->ram); ++i)
	{
		pnes->ram[i] = (u8)rnd();
	}
	for(u32 i = 0; i < sizeof(pnes->ex_ram); ++i)
	{
		pnes->ex_ram[i] = (u8)rnd();
	}
	pnes->a = (u8)rnd();
	pnes->x = (u8)rnd();
	pnes->y = (u8)rnd();
	pnes->sp = (u8)rnd();
	pnes->pc = (u16)rnd();
	pnes_snapshot_save(g_prev);

	// The live state differs from the reference in some bytes, so prev() is visible.
	for(u32 i = 0; i < 300; ++i)
	{
		pnes->ram[rnd() & 0x7FF] = (u8)rnd();
		pnes->ex_ram[rnd() & 0x1FFF] = (u8)rnd();
	}

	g_ctx.state = pnes;
	g_ctx.prev = g_prev->data;
	g_ctx.frame = rnd() % 100000;
	g_ctx.lag = rnd() % 100;
	g_ctx.input[0] = rnd() & 0xFF;
	g_ctx.input[1] = rnd() & 0xFF;
}

// Evaluate text both ways; they must agree. Returns the value.
static s64 both(const char *text)
{
	static expr_t e;
	char err[128];

	if(!expr_parse(&e, text, err, sizeof(err)))
	{
		CHECK(false, "'%s' does not parse: %s", text, err);
		return 0;
	}

	const s64 vm = expr_eval(&e, &g_ctx);
	CHECK(expr_compile(&e), "'%s' does not compile", text);
	if(e.native)
	{
		const s64 native = e.native(pnes, &g_ctx);
		CHECK(vm == native, "'%s': interpreter %lld, compiled %lld", text, (long long)vm, (long long)native);
	}
	expr_free(&e);
	return vm;
}

#define VALUE(text, expected) \
	do { \
		const s64 got_ = both(text); \
		CHECK(got_ == (s64)(expected), "'%s' = %lld, expected %lld", text, (long long)got_, (long long)(s64)(expected)); \
	} while(0)

static void test_values(void)
{
	randomize_state();

	pnes->ram[0x86] = 0x7B;
	pnes->ram[0x87] = 0x02;
	pnes->ram[0x7FF] = 0x11;
	pnes->ram[0x000] = 0x22;
	pnes->ex_ram[0x10] = 0x99;
	pnes->ex_ram[0x1FFF] = 0x44;
	g_prev->data[pnes_offsetof(pnes_state_t, ram) + 0x86] = 0x70;
	g_prev->data[pnes_offsetof(pnes_state_t, ram) + 0x87] = 0x01;
	pnes->a = 0x80;
	pnes->x = 0x05;
	pnes->y = 0xFE;
	pnes->sp = 0xFC;
	pnes->pc = 0x8082;
	g_ctx.frame = 1234;
	g_ctx.lag = 7;
	g_ctx.input[0] = 0x81;
	g_ctx.input[1] = 0x02;

	// numbers and arithmetic
	VALUE("42", 42);
	VALUE("$FF", 255);
	VALUE("0x1f", 31);
	VALUE("%1010", 10);
	VALUE("1 + 2 * 3", 7);
	VALUE("(1 + 2) * 3", 9);
	VALUE("10 - 3 - 2", 5);
	VALUE("100 / 7", 14);
	VALUE("100 % 7", 2);
	VALUE("-100 / 7", -14);
	VALUE("-100 % 7", -2);
	VALUE("5 / 0", 0);
	VALUE("5 % 0", 0);
	VALUE("7 % %11", 1);
	VALUE("-5", -5);
	VALUE("--5", 5);
	VALUE("- -5 + 1", 6);
	VALUE("~0", -1);
	VALUE("!0", 1);
	VALUE("!7", 0);
	VALUE("!!7", 1);
	VALUE("1 << 4", 16);
	VALUE("-16 >> 2", -4);
	VALUE("1 << 64", 1); // counts are taken modulo 64
	VALUE("$F0 & $3C", 0x30);
	VALUE("$F0 | $0F", 0xFF);
	VALUE("$F0 ^ $FF", 0x0F);
	VALUE("1 | 2 ^ 3 & 4", 3);
	VALUE("9223372036854775807 + 1", (s64)0x8000000000000000ULL);
	VALUE("(0 - 9223372036854775807 - 1) / -1", (s64)0x8000000000000000ULL);
	VALUE("(0 - 9223372036854775807 - 1) % -1", 0);

	// comparisons and logic
	VALUE("3 < 4", 1);
	VALUE("4 < 3", 0);
	VALUE("3 <= 3", 1);
	VALUE("3 > 3", 0);
	VALUE("3 >= 3", 1);
	VALUE("3 == 3", 1);
	VALUE("3 != 3", 0);
	VALUE("-1 < 1", 1);
	VALUE("1 && 2", 1);
	VALUE("1 && 0", 0);
	VALUE("0 || 0", 0);
	VALUE("0 || 9", 1);
	VALUE("1 || 0 && 0", 1);
	VALUE("1 < 2 == 1", 1);
	VALUE("1 + 1 == 2 && 2 * 2 == 4", 1);
	VALUE("1<<2<8", 1);
	VALUE("3!=4", 1);
	VALUE("!1==0", 1);

	// functions
	VALUE("s8($FF)", -1);
	VALUE("s8($7F)", 127);
	VALUE("s8($180)", -128);
	VALUE("s16($FFFF)", -1);
	VALUE("s16($8000)", -32768);
	VALUE("abs(-9)", 9);
	VALUE("abs(9)", 9);
	VALUE("abs(0 - 9223372036854775807 - 1)", (s64)0x8000000000000000ULL);
	VALUE("min(3, -4)", -4);
	VALUE("max(3, -4)", 3);
	VALUE("min(max(1, 2), 3)", 2);
	VALUE("MAX(1,2)", 2);

	// memory
	VALUE("ram[$86]", 0x7B);
	VALUE("ram[134]", 0x7B);
	VALUE("RAM[$86]", 0x7B);
	VALUE("ram16[$86]", 0x027B);
	VALUE("ram[$886]", 0x7B); // RAM is mirrored every 2K
	VALUE("ram[$1886]", 0x7B);
	VALUE("ram16[$7FF]", 0x2211); // wraps into the mirror
	VALUE("ram[$6010]", 0x99);
	VALUE("ram16[$7FFF]", 0x44); // the second byte is outside memory
	VALUE("ram[$2002]", 0); // registers are not memory
	VALUE("ram[$8000]", 0);
	VALUE("ram[-1]", 0);
	VALUE("ram[$80 + 6]", 0x7B); // constant address arithmetic
	VALUE("ram[x + $81]", 0x7B); // computed address
	VALUE("ram16[x + $81]", 0x027B);
	VALUE("ram[ram[$87] * $43]", 0x7B); // $02 * $43 = $86
	VALUE("prev(ram[$86])", 0x70);
	VALUE("prev(ram16[$86])", 0x0170);
	VALUE("prev(ram[x + $81])", 0x70);
	VALUE("prev(ram16[x + $81])", 0x0170);
	VALUE("ram[$86] - prev(ram[$86])", 0x0B);
	VALUE("ram[$86] != prev(ram[$86])", 1);
	VALUE("prev(ram[$86] + 1) + ram[$86]", 0x71 + 0x7B);

	// registers and context
	VALUE("a", 0x80);
	VALUE("x", 5);
	VALUE("y", 0xFE);
	VALUE("sp", 0xFC);
	VALUE("pc", 0x8082);
	VALUE("s8(a)", -128);
	VALUE("frame", 1234);
	VALUE("lag", 7);
	VALUE("input", 0x81);
	VALUE("input2", 0x02);
	VALUE("input & $80 && frame > 1000", 1);
	VALUE("a+x*y", 0x80 + (5 * 0xFE));
}

static void test_errors(void)
{
	static const char *bad[] =
	{
		"", " ", "1 +", "+", "(1", "1)", "ram[", "ram[1", "ram 1", "foo", "1 2", "min(1)", "min(1,2,3)",
		"prev(prev(ram[1]))", "$", "0x", "%2", "12ab", "1 === 2", "a b", "ram16", "&& 1", "1 !", "@",
	};

	static expr_t e;
	for(u32 i = 0; i < pnes_countof(bad); ++i)
	{
		char err[128] = "";
		const bool ok = expr_parse(&e, bad[i], err, sizeof(err));
		CHECK(!ok, "'%s' should not parse", bad[i]);
		CHECK(ok || err[0], "'%s' fails without a message", bad[i]);
		CHECK(ok || !expr_compile(&e), "'%s' compiled after failing to parse", bad[i]);
	}

	// Nesting: fine while the evaluation stack is shallow, refused when it is not.
	char deep[4096];
	size_t n = 0;
	for(u32 i = 0; i < 20; ++i)
	{
		n += (size_t)snprintf(deep + n, sizeof(deep) - n, "(");
	}
	n += (size_t)snprintf(deep + n, sizeof(deep) - n, "x");
	for(u32 i = 0; i < 20; ++i)
	{
		n += (size_t)snprintf(deep + n, sizeof(deep) - n, "+x)");
	}
	CHECK(expr_parse(&e, deep, NULL, 0), "20 levels of left nesting should parse");

	n = 0;
	for(u32 i = 0; i < 40; ++i)
	{
		n += (size_t)snprintf(deep + n, sizeof(deep) - n, "x+(");
	}
	n += (size_t)snprintf(deep + n, sizeof(deep) - n, "x");
	for(u32 i = 0; i < 40; ++i)
	{
		n += (size_t)snprintf(deep + n, sizeof(deep) - n, ")");
	}
	CHECK(!expr_parse(&e, deep, NULL, 0), "an expression needing a 41 deep stack should be refused");

	// Thousands of parentheses or unary operators must not overflow the C stack.
	static char abuse[40000];
	memset(abuse, '(', 20000);
	abuse[20000] = 0;
	CHECK(!expr_parse(&e, abuse, NULL, 0), "20000 open parentheses should be refused");
	memset(abuse, '-', 20000);
	abuse[20000] = '1';
	abuse[20001] = 0;
	CHECK(!expr_parse(&e, abuse, NULL, 0), "20000 unary minuses should be refused");

	// So must an overlong one.
	static char huge[8192];
	n = 0;
	for(u32 i = 0; i < 400; ++i)
	{
		n += (size_t)snprintf(huge + n, sizeof(huge) - n, "x+");
	}
	snprintf(huge + n, sizeof(huge) - n, "x");
	CHECK(!expr_parse(&e, huge, NULL, 0), "an 800 op expression should be refused");
}

// A random expression as text.
static size_t gen(char *out, size_t cap, u32 depth)
{
	static const char *bin[] = { "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "==", "!=", "<", "<=", ">", ">=", "&&", "||" };
	static const char *leaf[] = { "a", "x", "y", "sp", "pc", "frame", "lag", "input", "input2" };
	const u32 r = rnd() % 100;

	if((0 == depth) || (r < 22))
	{
		switch(rnd() % 7)
		{
			case 0:		return (size_t)snprintf(out, cap, "%u", rnd() % 300);
			case 1:		return (size_t)snprintf(out, cap, "$%X", rnd() & 0xFFFF);
			case 2:		return (size_t)snprintf(out, cap, "ram[$%X]", rnd() & 0x7FF);
			case 3:		return (size_t)snprintf(out, cap, "ram16[$%X]", (rnd() % 12) ? (rnd() & 0x7FFF) : 0x7FF);
			case 4:		return (size_t)snprintf(out, cap, "prev(ram%s[$%X])", (rnd() & 1) ? "16" : "", rnd() & 0x7FF);
			case 5:		return (size_t)snprintf(out, cap, "ram[$%X]", 0x6000 + (rnd() & 0x1FFF));
			default:	return (size_t)snprintf(out, cap, "%s", leaf[rnd() % pnes_countof(leaf)]);
		}
	}

	size_t n = 0;
	if(r < 70)
	{
		n += (size_t)snprintf(out + n, cap - n, "(");
		n += gen(out + n, cap - n, depth - 1);
		n += (size_t)snprintf(out + n, cap - n, " %s ", bin[rnd() % pnes_countof(bin)]);
		n += gen(out + n, cap - n, depth - 1);
		n += (size_t)snprintf(out + n, cap - n, ")");
	}
	else if(r < 80)
	{
		static const char *un[] = { "-", "!", "~" };
		n += (size_t)snprintf(out + n, cap - n, "%s", un[rnd() % 3]);
		n += gen(out + n, cap - n, depth - 1);
	}
	else if(r < 88)
	{
		static const char *fn[] = { "s8", "s16", "abs" };
		n += (size_t)snprintf(out + n, cap - n, "%s(", fn[rnd() % 3]);
		n += gen(out + n, cap - n, depth - 1);
		n += (size_t)snprintf(out + n, cap - n, ")");
	}
	else if(r < 94)
	{
		n += (size_t)snprintf(out + n, cap - n, "%s(", (rnd() & 1) ? "min" : "max");
		n += gen(out + n, cap - n, depth - 1);
		n += (size_t)snprintf(out + n, cap - n, ", ");
		n += gen(out + n, cap - n, depth - 1);
		n += (size_t)snprintf(out + n, cap - n, ")");
	}
	else
	{
		// computed address, sometimes against the reference state
		const bool prev = (rnd() & 1);
		n += (size_t)snprintf(out + n, cap - n, "%sram%s[", prev ? "prev(" : "", (rnd() & 1) ? "16" : "");
		n += gen(out + n, cap - n, depth - 1);
		n += (size_t)snprintf(out + n, cap - n, "]%s", prev ? ")" : "");
	}
	return n;
}

static void test_random(void)
{
	static char text[1 << 16];
	static expr_t e;
	u32 mismatches = 0, parsed = 0, compiled = 0, nonzero = 0;
	const u32 total = 20000;

	for(u32 i = 0; i < total; ++i)
	{
		gen(text, sizeof(text), 1 + (rnd() % 5));

		if(!expr_parse(&e, text, NULL, 0))
		{
			continue; // too long or too deep: fine, it was refused
		}
		++parsed;

		if(!expr_compile(&e))
		{
			continue;
		}
		++compiled;

		for(u32 s = 0; s < 3; ++s)
		{
			if((0 == s) || (0 == (i % 50)))
			{
				randomize_state();
			}
			const s64 vm = expr_eval(&e, &g_ctx);
			const s64 native = e.native(pnes, &g_ctx);
			nonzero += (0 != vm);
			if(vm != native)
			{
				if(mismatches++ < 5)
				{
					printf("  '%s': interpreter %lld, compiled %lld\n", text, (long long)vm, (long long)native);
				}
			}
		}
		expr_free(&e);
	}

	CHECK(parsed > (total * 9 / 10), "only %u of %u random expressions parsed", parsed, total);
	CHECK(compiled == parsed, "%u parsed but only %u compiled", parsed, compiled);
	CHECK(nonzero > (total / 2), "random expressions are nearly always zero (%u), the test is too weak", nonzero);
	CHECK(0 == mismatches, "%u random expressions differ between interpreter and compiled code", mismatches);
}

void test_expr(void)
{
	printf("=== Expressions ===\n");

	g_prev = pnes_snapshot_create();
	memset(&g_ctx, 0, sizeof(g_ctx));

	test_values();
	test_errors();
	test_random();

	free(g_prev);
}
