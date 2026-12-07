#include "tas.h"
#include "search.h"
#include "test.h"

#include "plat.h"

//
// Search tests. The oracle enumerates every sequence the dumb way (load the start state, run
// all frames on the JIT, evaluate with the expression interpreter) and applies the documented
// ranking; the threaded search must return exactly that, for any number of threads.
//

#define START 330 // on the ground at full speed in 1-1

#define A 0x01
#define B 0x02
#define L 0x40
#define R 0x80

static search_spec_t g_spec; // large: keep it off the stack
static pnes_snapshot_t *g_start;

static void must_parse(expr_t *e, const char *text)
{
	char err[128];
	if(!expr_parse(e, text, err, sizeof(err)))
	{
		CHECK(false, "'%s': %s", text, err);
	}
}

static void spec_begin(tas_t *t, const char *cond, bool any)
{
	memset(&g_spec, 0, sizeof(g_spec));
	must_parse(&g_spec.cond, cond);
	g_spec.any = any;
	g_spec.start = g_start;
	g_spec.start_lag = pnes->lag_frames;
	g_spec.start_frame = t->frame;
}

static void spec_segment(u32 frames, const u8 *inputs, u32 n)
{
	search_segment_t *s = g_spec.seg + g_spec.num_segments++;
	s->frames = frames;
	s->num_inputs = n;
	memcpy(s->inputs, inputs, n);
}

static void spec_value(const char *expr, const char *when)
{
	search_value_t *v = g_spec.value + g_spec.num_values++;
	must_parse(&v->expr, expr);
	if(when)
	{
		v->has_when = true;
		must_parse(&v->when, when);
	}
}

// ---------------------------------------------------------------------------------------
// Oracle
// ---------------------------------------------------------------------------------------

typedef struct oracle
{
	search_hit_t *hit;
	u32 count;
	u32 cap;
	u64 total_hits;
	u64 sequences;	// that exist (all of them, or those within max_presses)
	search_hit_t best[SEARCH_MAX_RESULTS];
	u32 num_best;
}
oracle_t;

static u32 presses_of(const u8 *in, u32 n)
{
	u32 p = 0;
	for(u32 i = 0; i < n; ++i)
	{
		for(u8 v = in[i]; v; v &= (u8)(v - 1))
		{
			++p;
		}
	}
	return p;
}

static bool same_group(const search_spec_t *s, const search_hit_t *a, const search_hit_t *b)
{
	if(s->has_key)
	{
		return a->key == b->key;
	}
	return (a->sampled == b->sampled) && (0 == memcmp(a->values, b->values, sizeof(s64) * s->num_values));
}

//
// With max_presses / press_frames only some of the sequences exist: those that read, from the
// first frame on, as default inputs and presses (one other input, held, inside its segment).
// dg: the index of each frame's input in its segment.
//
static bool oracle_exists(const search_spec_t *s, const u8 *dg, const u32 *seg_end, u32 depth)
{
	const u32 hold = s->press_frames ? s->press_frames : 1;
	u32 presses = 0;

	for(u32 f = 0; f < depth; )
	{
		if(0 == dg[f])
		{
			++f;
			continue;
		}
		if((f + hold) > seg_end[f])
		{
			return false;
		}
		for(u32 h = 1; h < hold; ++h)
		{
			if(dg[f + h] != dg[f])
			{
				return false;
			}
		}
		f += hold;
		++presses;
	}
	return (0 == s->max_presses) || (presses <= s->max_presses);
}

static void oracle_run(const search_spec_t *s, oracle_t *o)
{
	u32 depth = 0;
	const u8 *alpha[SEARCH_MAX_DEPTH];
	u32 radix[SEARCH_MAX_DEPTH];
	u32 seg_end[SEARCH_MAX_DEPTH];
	u64 weight[SEARCH_MAX_DEPTH];

	for(u32 i = 0; i < s->num_segments; ++i)
	{
		const u32 end = depth + s->seg[i].frames;
		for(u32 f = 0; f < s->seg[i].frames; ++f)
		{
			alpha[depth] = s->seg[i].inputs;
			radix[depth] = s->seg[i].num_inputs;
			seg_end[depth] = end;
			++depth;
		}
	}
	u64 total = 1;
	for(s32 j = (s32)depth - 1; j >= 0; --j)
	{
		weight[j] = total;
		total *= radix[j];
	}

	memset(o, 0, sizeof(*o));
	o->cap = 1024;
	o->hit = malloc(sizeof(search_hit_t) * o->cap);

	// The sequences that exist are numbered in the order of the full product.
	u64 number = 0;
	u8 prev[SEARCH_MAX_DEPTH];
	bool have_prev = false;

	for(u64 idx = 0; idx < total; ++idx)
	{
		search_hit_t h;
		expr_ctx_t ctx;
		s64 values[SEARCH_MAX_VALUES] = { 0 };
		u32 sampled = 0;
		bool hit = false, dead = false;
		u64 rest = idx;

		u8 dg[SEARCH_MAX_DEPTH];
		for(u32 f = 0; f < depth; ++f)
		{
			dg[f] = (u8)((idx / weight[f]) % radix[f]);
		}
		if(!oracle_exists(s, dg, seg_end, depth))
		{
			continue;
		}
		const u64 this_number = number++;

		// Frames in common with the sequence before it.
		u32 shared = 0;
		while(have_prev && (shared < depth) && (prev[shared] == dg[shared]))
		{
			++shared;
		}
		memcpy(prev, dg, depth);
		have_prev = true;

		memset(&h, 0, sizeof(h));
		pnes_snapshot_load(s->start);
		pnes->lag_frames = s->start_lag;
		ctx.state = pnes;
		ctx.prev = s->start->data;

		for(u32 f = 0; (f < (depth + s->tail_frames)) && !hit && !dead; ++f)
		{
			u8 pad0;
			if(f < depth)
			{
				pad0 = alpha[f][rest / weight[f]];
				rest %= weight[f];
				h.inputs[f] = pad0;
			}
			else
			{
				pad0 = s->tail_pad0[f - depth];
			}

			pnes_set_input(0, pad0);
			pnes_set_input(1, s->pad1[f]);
			pnes_jit_run_frame();

			ctx.frame = (s64)s->start_frame + f + 1;
			ctx.lag = pnes->lag_frames;
			ctx.input[0] = pad0;
			ctx.input[1] = s->pad1[f];

			for(u32 v = 0; v < s->num_values; ++v)
			{
				if(s->value[v].has_when && !(sampled & (1u << v)) && expr_eval(&s->value[v].when, &ctx))
				{
					values[v] = expr_eval(&s->value[v].expr, &ctx);
					sampled |= 1u << v;
				}
			}

			h.hit_frame = f + 1;
			dead = s->has_prune && expr_eval(&s->prune, &ctx);
			hit = !dead && s->any && expr_eval(&s->cond, &ctx);
		}

		if(!dead && !hit && !s->any)
		{
			hit = (0 != expr_eval(&s->cond, &ctx));
		}
		if(!hit)
		{
			continue;
		}

		h.depth = (h.hit_frame < depth) ? h.hit_frame : depth;
		if(shared >= h.depth)
		{
			continue; // counted when the first sequence with these frames was tried
		}
		h.sequence = this_number;
		memset(h.inputs + h.depth, 0, SEARCH_MAX_DEPTH - h.depth);
		h.presses = presses_of(h.inputs, h.depth);
		h.sampled = sampled;
		for(u32 v = 0; v < s->num_values; ++v)
		{
			h.values[v] = (sampled & (1u << v)) ? values[v] : expr_eval(&s->value[v].expr, &ctx);
		}
		h.objective = s->has_objective ? expr_eval(&s->objective, &ctx) : 0;
		h.key = s->has_key ? (u64)expr_eval(&s->key, &ctx) : 0;

		++o->total_hits;
		if(o->count == o->cap)
		{
			o->cap *= 2;
			o->hit = realloc(o->hit, sizeof(search_hit_t) * o->cap);
		}
		o->hit[o->count++] = h;
	}

	// One per group (the best), then the best SEARCH_MAX_RESULTS of those, in order.
	const bool dedup = s->has_key || s->num_values;
	bool *gone = calloc(o->count ? o->count : 1, 1);
	for(u32 i = 0; dedup && (i < o->count); ++i)
	{
		for(u32 j = 0; !gone[i] && (j < o->count); ++j)
		{
			if((i != j) && !gone[j] && same_group(s, o->hit + i, o->hit + j) && search_hit_better(s, o->hit + j, o->hit + i))
			{
				gone[i] = true;
			}
		}
	}
	for(;;)
	{
		s32 best = -1;
		for(u32 i = 0; i < o->count; ++i)
		{
			if(!gone[i] && ((best < 0) || search_hit_better(s, o->hit + i, o->hit + best)))
			{
				best = (s32)i;
			}
		}
		if((best < 0) || (o->num_best == SEARCH_MAX_RESULTS))
		{
			break;
		}
		o->best[o->num_best++] = o->hit[best];
		gone[best] = true;
	}
	free(gone);
	free(o->hit);
	o->hit = NULL;
	o->sequences = number;
}

static bool hit_equal(const search_spec_t *s, const search_hit_t *a, const search_hit_t *b)
{
	return (a->sequence == b->sequence) && (a->depth == b->depth) && (a->hit_frame == b->hit_frame)
		&& (a->presses == b->presses) && (0 == memcmp(a->inputs, b->inputs, SEARCH_MAX_DEPTH))
		&& (a->objective == b->objective) && (a->sampled == b->sampled)
		&& (!s->has_key || (a->key == b->key))
		&& (0 == memcmp(a->values, b->values, sizeof(a->values)));
}

static u32 run_search(u32 threads, search_hit_t *out, search_status_t *st)
{
	char err[128] = "";
	if(!search_start(&g_spec, threads, err, sizeof(err)))
	{
		CHECK(false, "search_start: %s", err);
		memset(st, 0, sizeof(*st));
		return 0;
	}
	search_wait();
	search_status(st);
	return search_results(out, SEARCH_MAX_RESULTS);
}

// Runs the spec in g_spec against the oracle with 1, 2, 3 and all threads.
static void against_oracle(const char *name, u64 min_hits)
{
	static oracle_t o;
	static search_hit_t got[SEARCH_MAX_RESULTS];
	static const u32 threads[] = { 1, 2, 3, 7, 0 };
	const u64 total = search_total(&g_spec, NULL, 0);

	oracle_run(&g_spec, &o);
	CHECK(o.total_hits >= min_hits, "%s: the oracle only finds %llu hits, the test is too weak", name, (unsigned long long)o.total_hits);
	CHECK(o.sequences == total, "%s: %llu sequences, the oracle has %llu", name, (unsigned long long)total, (unsigned long long)o.sequences);

	for(u32 i = 0; i < pnes_countof(threads); ++i)
	{
		search_status_t st;
		const u32 n = run_search(threads[i], got, &st);
		u32 bad = 0;

		CHECK(!st.running && !st.cancelled, "%s/%u threads: running %d cancelled %d", name, threads[i], st.running, st.cancelled);
		CHECK((st.total == total) && (st.done == total), "%s/%u threads: %llu of %llu sequences done",
			name, threads[i], (unsigned long long)st.done, (unsigned long long)st.total);
		CHECK(st.hits == o.total_hits, "%s/%u threads: %llu hits, the oracle has %llu",
			name, threads[i], (unsigned long long)st.hits, (unsigned long long)o.total_hits);
		CHECK(n == o.num_best, "%s/%u threads: %u results, the oracle has %u", name, threads[i], n, o.num_best);

		for(u32 h = 0; (h < n) && (h < o.num_best); ++h)
		{
			if(!hit_equal(&g_spec, got + h, o.best + h))
			{
				if(0 == bad++)
				{
					printf("  %s/%u threads: result %u is seq %llu depth %u frame %u obj %lld, oracle seq %llu depth %u frame %u obj %lld\n",
						name, threads[i], h,
						(unsigned long long)got[h].sequence, got[h].depth, got[h].hit_frame, (long long)got[h].objective,
						(unsigned long long)o.best[h].sequence, o.best[h].depth, o.best[h].hit_frame, (long long)o.best[h].objective);
				}
			}
		}
		CHECK(0 == bad, "%s/%u threads: %u results differ from the oracle", name, threads[i], bad);
	}
	printf("  %-28s %7llu sequences, %6llu hits, %3u kept\n", name, (unsigned long long)total, (unsigned long long)o.total_hits, o.num_best);
}

// ---------------------------------------------------------------------------------------

static const u8 k_lr[] = { 0, L, R };
static const u8 k_lrab[] = { 0, A, B, A | B, L, L | A, L | B, L | A | B, R, R | A, R | B, R | A | B };
static const u8 k_ra[] = { R, R | A };
static const u8 k_all4[] = { 0, A, R, R | A };

static void test_total(void)
{
	char err[128];
	memset(&g_spec, 0, sizeof(g_spec));
	CHECK(0 == search_total(&g_spec, err, sizeof(err)), "no segments");
	spec_segment(3, k_lrab, 12);
	spec_segment(2, k_lr, 3);
	spec_segment(1, k_ra, 2);
	CHECK((12 * 12 * 12 * 9 * 2) == search_total(&g_spec, NULL, 0), "total of a chain");

	g_spec.seg[1].frames = 0;
	CHECK(0 == search_total(&g_spec, err, sizeof(err)), "a segment without frames");
	g_spec.seg[1].frames = 2;
	g_spec.seg[1].num_inputs = 0;
	CHECK(0 == search_total(&g_spec, err, sizeof(err)), "a segment without inputs");
	g_spec.seg[1].num_inputs = 3;
	g_spec.seg[1].inputs[2] = L;
	CHECK(0 == search_total(&g_spec, err, sizeof(err)), "a duplicate input");
	g_spec.seg[1].inputs[2] = R;
	g_spec.seg[0].frames = 62;
	CHECK(0 == search_total(&g_spec, err, sizeof(err)), "65 frames");
	g_spec.seg[0].frames = 61;
	CHECK(((u64)1 << 63) == search_total(&g_spec, NULL, 0), "a huge search saturates");
	g_spec.tail_frames = SEARCH_MAX_TAIL + 1;
	CHECK(0 == search_total(&g_spec, err, sizeof(err)), "too long a tail");

	// Few presses in a long window: counted, not multiplied.
	memset(&g_spec, 0, sizeof(g_spec));
	spec_segment(60, k_lrab, 8);
	g_spec.max_presses = 2;
	CHECK((1 + (60 * 7) + (1770 * 49)) == search_total(&g_spec, NULL, 0), "60 frames of 8 inputs, 2 presses");
	g_spec.press_frames = 2;
	CHECK((1 + (59 * 7) + (1653 * 49)) == search_total(&g_spec, NULL, 0), "60 frames of 8 inputs, 2 presses of 2 frames");
	g_spec.max_presses = 0;
	g_spec.press_frames = 60;
	CHECK(8 == search_total(&g_spec, NULL, 0), "one press as long as the window");
	g_spec.press_frames = 61;
	CHECK(1 == search_total(&g_spec, NULL, 0), "a press that does not fit");
	g_spec.press_frames = 65;
	CHECK(0 == search_total(&g_spec, err, sizeof(err)), "a press of 65 frames");
	memset(&g_spec, 0, sizeof(g_spec));
	spec_segment(64, k_lrab, 12);
	g_spec.max_presses = 40;
	CHECK(((u64)1 << 63) == search_total(&g_spec, NULL, 0), "a huge search with a press limit saturates");
}

static void test_oracle(tas_t *t)
{
	// Everything hits: checks the cap, the ranking and that every sequence is tried once.
	spec_begin(t, "1", false);
	spec_segment(2, k_lrab, 12);
	spec_segment(2, k_lr, 3);
	against_oracle("everything", 1296);

	// A plain end condition on position, no dedup.
	spec_begin(t, "ram[$86] != prev(ram[$86]) && (ram[$86] & 1)", false);
	spec_segment(1, k_lr, 3);
	spec_segment(3, k_lrab, 12);
	spec_segment(1, k_ra, 2);
	against_oracle("end condition", 10);

	// Objective: furthest right, with the subpixel as tie breaker, deduped by collected values.
	spec_begin(t, "1", false);
	spec_segment(4, k_lrab, 12);
	g_spec.tail_frames = 6;
	memset(g_spec.tail_pad0, R | B, 6);
	g_spec.has_objective = true;
	must_parse(&g_spec.objective, "ram[$6D] * 65536 + ram[$86] * 256 + ram[$400]");
	spec_value("ram[$86]", NULL);
	spec_value("s8(ram[$57])", NULL);
	spec_value("ram[$CE]", NULL);
	against_oracle("objective max + values", 100);

	g_spec.minimize = true;
	against_oracle("objective min", 100);

	// Explicit key: one result per x speed.
	spec_begin(t, "1", false);
	spec_segment(5, k_all4, 4);
	spec_segment(2, k_lr, 3);
	g_spec.has_key = true;
	must_parse(&g_spec.key, "ram[$57]");
	spec_value("ram[$57]", NULL);
	against_oracle("key", 1000);

	// any: the first frame where the player leaves the ground, with the window cut short.
	spec_begin(t, "ram[$1D] != 0", true);
	spec_segment(3, k_all4, 4);
	spec_segment(3, k_lr, 3);
	g_spec.tail_frames = 4;
	against_oracle("any, early hits", 5);

	// any + values sampled by their own condition + prune.
	spec_begin(t, "s8(ram[$57]) <= prev(s8(ram[$57])) - 2", true);
	spec_segment(2, k_lrab, 12);
	spec_segment(3, k_all4, 4);
	g_spec.tail_frames = 3;
	memset(g_spec.tail_pad0, R, 3);
	g_spec.has_prune = true;
	must_parse(&g_spec.prune, "input & $40 && frame > 331");
	spec_value("ram[$86]", "input & 1");
	spec_value("frame", "ram[$1D] != 0");
	spec_value("lag * 1000 + input2", NULL);
	g_spec.pad1[1] = 0x33;
	g_spec.pad1[6] = 0x44;
	against_oracle("any + when + prune", 5);

	// Prune at the last window frame, and in the tail.
	spec_begin(t, "1", false);
	spec_segment(4, k_all4, 4);
	g_spec.has_prune = true;
	must_parse(&g_spec.prune, "(input & 1) && frame == 334");
	against_oracle("prune last frame", 100);
	g_spec.tail_frames = 5;
	memset(g_spec.tail_pad0, A, 5);
	must_parse(&g_spec.prune, "ram[$1D] == 1 && frame >= 336");
	against_oracle("prune in tail", 0);

	// Nothing hits.
	spec_begin(t, "ram[$86] == 300", false);
	spec_segment(3, k_lr, 3);
	against_oracle("no hits", 0);

	// One sequence, and fewer sequences than threads.
	spec_begin(t, "1", false);
	spec_segment(5, k_ra, 1);
	against_oracle("one sequence", 1);
	spec_begin(t, "ram[$86] > 0", true);
	spec_segment(1, k_lr, 3);
	against_oracle("three sequences", 1);

	// The longest window.
	spec_begin(t, "1", false);
	spec_segment(62, k_ra, 1);
	spec_segment(2, k_all4, 4);
	g_spec.has_objective = true;
	must_parse(&g_spec.objective, "ram[$86] + ram[$6D] * 256");
	against_oracle("64 frame window", 16);

	//
	// max_presses: a long window in which only a few frames leave the default input.
	// Everything hits, to check every sequence is tried once and numbered in order.
	//
	spec_begin(t, "1", false);
	spec_segment(7, k_all4, 4);
	g_spec.max_presses = 2;
	against_oracle("7 frames, 2 presses", 211);

	// One press: where it is and what it is.
	spec_begin(t, "ram[$86] != prev(ram[$86])", false);
	spec_segment(6, k_lrab, 12);
	g_spec.max_presses = 1;
	against_oracle("6 frames, 1 press", 1);

	// Segments with different inputs, an early hit and a prune, deduped by value.
	spec_begin(t, "ram[$86] > prev(ram[$86]) + 1", true);
	spec_segment(3, k_lr, 3);
	spec_segment(4, k_all4, 4);
	spec_segment(2, k_lrab, 12);
	g_spec.max_presses = 3;
	g_spec.has_prune = true;
	must_parse(&g_spec.prune, "ram[$86] < prev(ram[$86])");
	spec_value("ram[$86]", NULL);
	against_oracle("3 segments, 3 presses", 1);

	// A limit that is not one: as many presses as frames.
	spec_begin(t, "1", false);
	spec_segment(4, k_lr, 3);
	g_spec.max_presses = 4;
	against_oracle("4 frames, 4 presses", 81);

	//
	// press_frames: a press is one input held for several frames.
	//
	spec_begin(t, "1", false);
	spec_segment(8, k_all4, 4);
	g_spec.max_presses = 2;
	g_spec.press_frames = 2;
	against_oracle("8 frames, 2 held presses", 157);

	// Any number of them, in segments they must not cross (the 2 frame one never has a
	// press of 3), with an early hit and a prune.
	spec_begin(t, "ram[$86] > prev(ram[$86]) + 1", true);
	spec_segment(4, k_lr, 3);
	spec_segment(2, k_lrab, 12);
	spec_segment(5, k_all4, 4);
	g_spec.press_frames = 3;
	g_spec.has_prune = true;
	must_parse(&g_spec.prune, "ram[$86] < prev(ram[$86])");
	spec_value("ram[$86]", NULL);
	against_oracle("3 segments, held presses", 1);

	// Everything hits after two frames: a hit in the middle of a press is counted once.
	{
		char cond[64];
		snprintf(cond, sizeof(cond), "frame >= %u", t->frame + 2);
		spec_begin(t, cond, true);
	}
	spec_segment(5, k_all4, 4);
	g_spec.max_presses = 2;
	g_spec.press_frames = 2;
	against_oracle("early hit inside a press", 7);

	// A window brute force could never do: 60 frames, 12 inputs, 2 presses.
	spec_begin(t, "1", false);
	spec_segment(60, k_lrab, 12);
	g_spec.max_presses = 2;
	CHECK((1 + (60 * 11) + (1770 * 121)) == search_total(&g_spec, NULL, 0), "60 frames of 12 inputs with 2 presses: %llu sequences",
		(unsigned long long)search_total(&g_spec, NULL, 0));
	g_spec.press_frames = 2;
	CHECK((1 + (59 * 11) + (1653 * 121)) == search_total(&g_spec, NULL, 0), "60 frames of 12 inputs with 2 presses of 2 frames: %llu sequences",
		(unsigned long long)search_total(&g_spec, NULL, 0));
	g_spec.press_frames = 0;
	{
		static search_hit_t got[SEARCH_MAX_RESULTS];
		search_status_t st;
		g_spec.has_objective = true;
		must_parse(&g_spec.objective, "ram[$86] + ram[$6D] * 256");
		const u32 n = run_search(0, got, &st);
		u32 off = 0;
		for(u32 f = 0; n && (f < 60); ++f)
		{
			off += (0 != got[0].inputs[f]);
		}
		CHECK((st.done == st.total) && (st.total == 214831) && (n > 0) && (off <= 2), "the sparse 60 frame search: %llu of %llu done, %u results, %u presses in the best",
			(unsigned long long)st.done, (unsigned long long)st.total, n, off);
	}
}

static void test_limits(tas_t *t)
{
	static search_hit_t got[SEARCH_MAX_RESULTS];
	search_status_t st;
	char err[128];

	// A sequence limit, split over the threads.
	static const u32 threads[] = { 1, 4, 0 };
	for(u32 i = 0; i < pnes_countof(threads); ++i)
	{
		spec_begin(t, "1", false);
		spec_segment(4, k_lrab, 12);
		g_spec.max_sequences = 1001;
		run_search(threads[i], got, &st);
		CHECK((1001 == st.done) && (1001 == st.hits) && st.cancelled && !st.running,
			"limit 1001 with %u threads: done %llu hits %llu cancelled %d", threads[i],
			(unsigned long long)st.done, (unsigned long long)st.hits, st.cancelled);
	}

	// Cancel a search that would take forever.
	spec_begin(t, "ram[$86] == 300", false);
	spec_segment(20, k_lrab, 12);
	CHECK(search_start(&g_spec, 0, err, sizeof(err)), "start a huge search: %s", err);
	CHECK(!search_start(&g_spec, 0, err, sizeof(err)), "a second search while one runs must be refused");
	CHECK(0 == search_results(got, SEARCH_MAX_RESULTS), "no results while a search runs");

	struct timespec nap = { 0, 200 * 1000 * 1000 };
	nanosleep(&nap, NULL);
	search_status(&st);
	CHECK(st.running && (st.done > 0) && (st.done < st.total) && (st.frames >= st.done), "progress while running: done %llu frames %llu",
		(unsigned long long)st.done, (unsigned long long)st.frames);
	const u64 done_before = st.done;
	printf("  %.0f sequences/s, %.0f frames/s on %u threads\n", (double)st.done / st.seconds, (double)st.frames / st.seconds, st.threads);

	search_cancel();
	search_wait();
	search_status(&st);
	CHECK(!st.running && st.cancelled && (st.done >= done_before) && (st.done < st.total), "cancel: running %d cancelled %d", st.running, st.cancelled);
	CHECK(0 == search_results(got, SEARCH_MAX_RESULTS), "the cancelled search had no hits");

	// And the pool is fine afterwards.
	spec_begin(t, "1", false);
	spec_segment(2, k_lr, 3);
	CHECK(9 == run_search(0, got, &st), "a search after a cancelled one");
	CHECK((9 == st.done) && !st.cancelled, "status after a cancelled search");

	// Bad specs.
	memset(&g_spec, 0, sizeof(g_spec));
	spec_segment(2, k_lr, 3);
	g_spec.start = g_start;
	CHECK(!search_start(&g_spec, 0, err, sizeof(err)), "a search without a condition must be refused");
	spec_begin(t, "1", false);
	spec_segment(2, k_lr, 3);
	g_spec.start = NULL;
	CHECK(!search_start(&g_spec, 0, err, sizeof(err)), "a search without a start state must be refused");
	spec_begin(t, "1", false);
	CHECK(!search_start(&g_spec, 0, err, sizeof(err)), "a search without segments must be refused");
}

// How the share boundaries fall is covered by `done == total` and `hits == oracle` above for
// 1, 2, 3, 7 and all threads; here the searches are large enough that every thread works.
static void test_speed_scaling(tas_t *t)
{
	static search_hit_t got[SEARCH_MAX_RESULTS];
	search_status_t one, all;

	spec_begin(t, "ram[$86] == 300", false);
	spec_segment(5, k_lrab, 12);
	run_search(1, got, &one);
	run_search(0, got, &all);
	CHECK((one.done == one.total) && (all.done == all.total) && (all.frames >= one.frames),
		"frames: %llu on one thread, %llu on %u", (unsigned long long)one.frames, (unsigned long long)all.frames, all.threads);

	// Depth first with shared starts: far fewer frames than sequences * depth.
	CHECK(one.frames < (one.total * 5 / 4), "one thread emulated %llu frames for %llu sequences of 5 frames",
		(unsigned long long)one.frames, (unsigned long long)one.total);
	printf("  %llu sequences of 5 frames: %llu frames emulated, %.2fs on 1 thread, %.2fs on %u\n",
		(unsigned long long)one.total, (unsigned long long)one.frames, one.seconds, all.seconds, all.threads);
}

// Hits found on the JIT hold on the interpreter too (in ordinary gameplay).
static void test_interpreter_agrees(tas_t *t)
{
	static search_hit_t got[SEARCH_MAX_RESULTS];
	search_status_t st;

	tas_seek(t, START, tas_engine_emu);
	spec_begin(t, "ram[$86] - prev(ram[$86]) >= 9", false);
	spec_segment(4, k_lrab, 12);
	spec_value("ram[$86]", NULL);
	spec_value("ram[$57]", NULL);
	spec_value("ram[$CE]", NULL);
	const u32 n = run_search(0, got, &st);
	CHECK(n >= 3, "only %u distinct outcomes to verify", n);

	u32 agree = 0;
	for(u32 i = 0; i < n; ++i)
	{
		const int b = tas_branch_new(t, 0);
		tas_branch_select(t, b);
		for(u32 f = 0; f < got[i].depth; ++f)
		{
			tas_branch_set(t, b, START + f, 0, got[i].inputs[f]);
		}
		tas_seek(t, START + got[i].hit_frame, tas_engine_emu);
		agree += (pnes->ram[0x86] == got[i].values[0]) && (pnes->ram[0x57] == got[i].values[1]) && (pnes->ram[0xCE] == got[i].values[2]);
		tas_branch_select(t, 0);
		tas_branch_delete(t, b);
	}
	CHECK(agree == n, "%u of %u JIT hits give the same values on the interpreter", agree, n);
}

void test_search(tas_t *t)
{
	printf("=== Search ===\n");

	test_total();
	if(getenv("TAS_DUMP"))
	{
		for(u32 f = 0; f < 3000; f += 20)
		{
			tas_seek(t, f, tas_engine_emu);
			printf("%4u: mode %02X state %02X x %02X:%02X spd %3d float %u y %02X in %02X\n", f, pnes->ram[0x770], pnes->ram[0x0E],
				pnes->ram[0x6D], pnes->ram[0x86], (s8)pnes->ram[0x57], pnes->ram[0x1D], pnes->ram[0xCE], tas_branch_get(t, 0, f, 0));
		}
	}

	CHECK(search_pool_start(ROM, 0), "start the worker threads");
	CHECK(search_pool_threads() >= 1, "no worker threads");
	CHECK(!search_pool_start(ROM, 0), "a second pool must be refused");

	tas_branch_select(t, 0);
	tas_seek(t, START, tas_engine_emu);
	g_start = pnes_snapshot_create();
	pnes_snapshot_save(g_start);

	test_oracle(t);
	test_limits(t);
	test_speed_scaling(t);

	// The oracle ran the JIT on this thread: the live state is no longer the movie's.
	t->pure = false;
	t->mid = true; // force a reload
	tas_seek(t, START, tas_engine_emu);
	test_interpreter_agrees(t);

	free(g_start);
	search_pool_stop();
	CHECK(0 == search_pool_threads(), "pool stopped");
	CHECK(search_pool_start(ROM, 2) && (2 == search_pool_threads()), "restart the pool with two threads");
	{
		// A smaller pool must not see anything of the search the larger one ran last.
		static search_hit_t none[SEARCH_MAX_RESULTS];
		search_status_t st;
		search_status(&st);
		CHECK(!st.running && (0 == st.total) && (0 == st.threads) && (0 == search_results(none, SEARCH_MAX_RESULTS)), "a fresh pool has no search");
		tas_seek(t, START, tas_engine_emu);
		g_start = pnes_snapshot_create();
		pnes_snapshot_save(g_start);
		spec_begin(t, "1", false);
		spec_segment(3, k_lr, 3);
		CHECK((27 == run_search(0, none, &st)) && (2 == st.threads) && (27 == st.done), "a search on the two thread pool");
		free(g_start);
	}
	search_pool_stop();

	g_start = NULL;
}
