#include "search.h"

#include "plat.h"

#include <stdatomic.h>

typedef struct hit_list
{
	u32 count;
	// Of a full list, the hit that every other is better than: one that is no better than it is not looked at
	// any further, which is most of them. Not known after the list was written to.
	u32 worst;
	bool worst_known;
	search_hit_t hit[SEARCH_MAX_RESULTS];
}
hit_list_t;

typedef struct worker
{
	pthread_t thread;
	u32 index;
	bool ready;
	bool failed;

	u64 lo;
	u64 hi;
	u64 budget;
	bool has_work;

	hit_list_t hits;

	// A line of its own per worker. Each worker writes its counts, once per sequence; nothing is shared while it runs.
	_Alignas(64) atomic_ullong done;
	atomic_ullong num_hits;
	atomic_ullong frames;
}
worker_t;

static struct
{
	pthread_mutex_t lock;
	pthread_cond_t wake;
	pthread_cond_t idle;

	worker_t *workers;
	u32 num_workers;
	char rom[1024];
	bool fceux;
	bool stopping;

	search_spec_t spec;
	u32 depth;
	u8 radix[SEARCH_MAX_DEPTH];
	u8 seg_end[SEARCH_MAX_DEPTH];
	const u8 *alphabet[SEARCH_MAX_DEPTH];
	u32 presses;
	u32 hold;
	// count[j][b]: ways to go on from frame j with b presses left. count[0][presses] is the total.
	u64 count[SEARCH_MAX_DEPTH + 1][SEARCH_MAX_DEPTH + 1];
	u64 total;
	u64 generation;
	u32 active;
	u32 used_threads;

	// A job (search_pool_run) is handed out and waited for without the lock: the beam search has two for every
	// frame it goes, and waking a hundred threads under a lock takes longer than a small one does. job_gen is a
	// new even number while a job can be joined, and odd in between.
	atomic_uint job_gen;
	atomic_uintptr_t job_fn;
	atomic_uintptr_t job_arg;
	atomic_uint job_threads;
	atomic_uint job_in;
	atomic_uint job_waiter;
	atomic_uint sleepers;
	atomic_bool stop;
	bool cancelled;
	bool have_results;
	struct timespec started;
	struct timespec ended;
	double seconds;

	// Every search that has ended: added once, when its workers are idle.
	search_totals_t totals;

	hit_list_t merged;
}
g;

static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void init_once(void)
{
	pthread_mutex_init(&g.lock, NULL);
	pthread_cond_init(&g.wake, NULL);
	pthread_cond_init(&g.idle, NULL);
	atomic_store(&g.job_gen, 1);
}

static void set_err(char *err, size_t err_size, const char *msg)
{
	if(err && err_size)
	{
		snprintf(err, err_size, "%s", msg);
	}
}

#define SATURATED ((u64)1 << 63)

static u64 sat_add(u64 a, u64 b)
{
	return (a >= (SATURATED - b)) ? SATURATED : (a + b);
}

static u64 sat_mul(u64 a, u64 b)
{
	return (b && (a > (SATURATED / b))) ? SATURATED : (a * b);
}

static u32 press_limit(const search_spec_t *spec, u32 depth)
{
	return (spec->max_presses && (spec->max_presses < depth)) ? spec->max_presses : depth;
}

static u32 press_hold(const search_spec_t *spec)
{
	return spec->press_frames ? spec->press_frames : 1;
}

static u32 lay_out(const search_spec_t *spec, u8 *others, u8 *seg_end, const u8 **alphabet)
{
	u32 depth = 0;
	for(u32 s = 0; s < spec->num_segments; ++s)
	{
		const u32 end = depth + spec->seg[s].frames;
		for(; depth < end; ++depth)
		{
			others[depth] = (u8)(spec->seg[s].num_inputs - 1);
			seg_end[depth] = (u8)end;
			if(alphabet)
			{
				alphabet[depth] = spec->seg[s].inputs;
			}
		}
	}
	return depth;
}

static void count_ways(u64 (*count)[SEARCH_MAX_DEPTH + 1], const u8 *others, const u8 *seg_end, u32 depth, u32 presses, u32 hold)
{
	for(u32 b = 0; b <= presses; ++b)
	{
		count[depth][b] = 1;
	}
	for(u32 j = depth; j-- > 0; )
	{
		const bool fits = (j + hold) <= seg_end[j];
		for(u32 b = 0; b <= presses; ++b)
		{
			count[j][b] = (b && fits) ? sat_add(count[j + 1][b], sat_mul(count[j + hold][b - 1], others[j])) : count[j + 1][b];
		}
	}
}

u64 search_total(const search_spec_t *spec, char *err, size_t err_size)
{
	u32 depth = 0;

	if((0 == spec->num_segments) || (spec->num_segments > SEARCH_MAX_SEGMENTS))
	{
		set_err(err, err_size, "a search needs 1 to 16 segments");
		return 0;
	}
	if(spec->tail_frames > SEARCH_MAX_TAIL)
	{
		set_err(err, err_size, "the tail is too long");
		return 0;
	}
	if(spec->num_values > SEARCH_MAX_VALUES)
	{
		set_err(err, err_size, "too many values to collect");
		return 0;
	}

	for(u32 s = 0; s < spec->num_segments; ++s)
	{
		const search_segment_t *seg = spec->seg + s;

		if((0 == seg->frames) || (0 == seg->num_inputs) || (seg->num_inputs > 256))
		{
			set_err(err, err_size, "a segment needs at least one frame and 1 to 256 inputs");
			return 0;
		}
		for(u32 i = 0; i < seg->num_inputs; ++i)
		{
			for(u32 j = 0; j < i; ++j)
			{
				if(seg->inputs[i] == seg->inputs[j])
				{
					set_err(err, err_size, "a segment lists the same input twice");
					return 0;
				}
			}
		}

		if((depth + seg->frames) > SEARCH_MAX_DEPTH)
		{
			set_err(err, err_size, "the window is longer than 64 frames");
			return 0;
		}
		depth += seg->frames;
	}
	if(spec->press_frames > SEARCH_MAX_DEPTH)
	{
		set_err(err, err_size, "a press is held for 1 to 64 frames");
		return 0;
	}

	u8 others[SEARCH_MAX_DEPTH];
	u8 seg_end[SEARCH_MAX_DEPTH];
	u64 count[SEARCH_MAX_DEPTH + 1][SEARCH_MAX_DEPTH + 1];
	const u32 presses = press_limit(spec, depth);

	lay_out(spec, others, seg_end, NULL);
	count_ways(count, others, seg_end, depth, presses, press_hold(spec));
	return count[0][presses];
}

static u32 popcount8(u8 v)
{
	u32 n = 0;
	for(; v; v &= (u8)(v - 1))
	{
		++n;
	}
	return n;
}

bool search_hit_better(const search_spec_t *spec, const search_hit_t *a, const search_hit_t *b)
{
	if(spec->has_objective && (a->objective != b->objective))
	{
		return spec->minimize ? (a->objective < b->objective) : (a->objective > b->objective);
	}
	if(a->hit_frame != b->hit_frame)
	{
		return a->hit_frame < b->hit_frame;
	}
	if(a->presses != b->presses)
	{
		return a->presses < b->presses;
	}
	if(a->sequence != b->sequence)
	{
		return a->sequence < b->sequence;
	}
	return a->depth < b->depth;
}

static bool dedups(const search_spec_t *spec)
{
	return spec->has_key || (spec->num_values > 0);
}

static void hit_list_add(const search_spec_t *spec, hit_list_t *l, const search_hit_t *h)
{
	const bool dedup = dedups(spec);
	u32 worst = 0;

	// No better than the worst of a full list: no better than the one with its key either, if there is one.
	if((SEARCH_MAX_RESULTS == l->count) && l->worst_known && !search_hit_better(spec, h, l->hit + l->worst))
	{
		return;
	}

	for(u32 i = 0; i < l->count; ++i)
	{
		search_hit_t *o = l->hit + i;

		const bool same = dedup
			? (o->key == h->key)
			: ((o->sequence == h->sequence) && (o->depth == h->depth));

		if(same)
		{
			if(search_hit_better(spec, h, o))
			{
				*o = *h;
				l->worst_known = false;
			}
			return;
		}
		if(search_hit_better(spec, l->hit + worst, o))
		{
			worst = i;
		}
	}

	if(l->count < SEARCH_MAX_RESULTS)
	{
		l->hit[l->count++] = *h;
		l->worst_known = false;
	}
	else if(search_hit_better(spec, h, l->hit + worst))
	{
		l->hit[worst] = *h;
		l->worst_known = false;
	}
	else
	{
		l->worst = worst;
		l->worst_known = true;
	}
}

static void hit_list_sort(const search_spec_t *spec, hit_list_t *l)
{
	for(u32 i = 1; i < l->count; ++i)
	{
		const search_hit_t h = l->hit[i];
		u32 j = i;
		for(; (j > 0) && search_hit_better(spec, &h, l->hit + (j - 1)); --j)
		{
			l->hit[j] = l->hit[j - 1];
		}
		l->hit[j] = h;
	}
}

static u64 fnv_values(const s64 *values, u32 n, u32 sampled)
{
	u64 h = 0xcbf29ce484222325ULL ^ sampled;
	for(u32 i = 0; i < n; ++i)
	{
		h = (h ^ (u64)values[i]) * 0x100000001b3ULL;
		h ^= h >> 29;
	}
	return h;
}

typedef struct path
{
	pnes_snapshot_t **snap;
	u32 lag[SEARCH_MAX_DEPTH + 1];
	s64 values[SEARCH_MAX_DEPTH + 1][SEARCH_MAX_VALUES];
	u32 sampled[SEARCH_MAX_DEPTH + 1];
	u8 digit[SEARCH_MAX_DEPTH];
	u32 valid;
}
path_t;

typedef struct frame_state
{
	s64 values[SEARCH_MAX_VALUES];
	u32 sampled;
}
frame_state_t;

static pnes_inline void run_one_frame(u8 pad0, u8 pad1)
{
	pnes_set_input(0, pad0);
	pnes_set_input(1, pad1);
	pnes_jit_run_frame();
}

static pnes_inline void sample_values(const search_spec_t *spec, const expr_ctx_t *ctx, frame_state_t *fs)
{
	for(u32 i = 0; i < spec->num_values; ++i)
	{
		const search_value_t *v = spec->value + i;
		if(v->has_when && !(fs->sampled & (1u << i)) && expr_run(&v->when, ctx))
		{
			fs->values[i] = expr_run(&v->expr, ctx);
			fs->sampled |= (1u << i);
		}
	}
}

static void record_hit(worker_t *w, const search_spec_t *spec, const expr_ctx_t *ctx, const frame_state_t *fs,
	u64 sequence, u32 depth, u32 hit_frame, const path_t *p, const u8 *leaf_digits, bool owned)
{
	search_hit_t h;
	memset(&h, 0, sizeof(h));

	h.sequence = sequence;
	h.depth = depth;
	h.hit_frame = hit_frame;

	for(u32 j = 0; j < depth; ++j)
	{
		const u8 d = (j < p->valid) ? p->digit[j] : leaf_digits[j];
		h.inputs[j] = g.alphabet[j][d];
		h.presses += popcount8(h.inputs[j]);
	}

	h.sampled = fs->sampled;
	for(u32 i = 0; i < spec->num_values; ++i)
	{
		h.values[i] = (fs->sampled & (1u << i)) ? fs->values[i] : expr_run(&spec->value[i].expr, ctx);
	}

	h.objective = spec->has_objective ? expr_run(&spec->objective, ctx) : 0;
	h.key = spec->has_key ? (u64)expr_run(&spec->key, ctx) : fnv_values(h.values, spec->num_values, 0);

	// A hit in two threads' shares is counted by the owner of its first sequence; the merge removes the copy.
	if(owned)
	{
		atomic_fetch_add_explicit(&w->num_hits, 1, memory_order_relaxed);
	}
	hit_list_add(spec, &w->hits, &h);
}

static void run_range(worker_t *w, path_t *p)
{
	const search_spec_t *spec = &g.spec;
	const u32 depth = g.depth;
	u8 digit[SEARCH_MAX_DEPTH];
	u64 below[SEARCH_MAX_DEPTH];
	u64 span[SEARCH_MAX_DEPTH];
	expr_ctx_t ctx;
	u64 budget = w->budget;
	u64 frames = 0; // counted here, published with every finished sequence

	ctx.state = pnes;
	ctx.prev = spec->start->data;

	memcpy(p->snap[0], spec->start, sizeof(u32) + spec->start->size);
	p->lag[0] = spec->start_lag;
	p->sampled[0] = 0;
	p->valid = 0;

	u64 idx = w->lo;

	while((idx < w->hi) && budget && !atomic_load_explicit(&g.stop, memory_order_relaxed))
	{
		frame_state_t fs;
		u64 rest = idx;
		u32 k = 0;
		bool skipped = false;

		u32 left = g.presses;
		for(u32 j = 0; j < depth; )
		{
			const u64 plain = g.count[j + 1][left];
			if(rest < plain)
			{
				digit[j] = 0;
				below[j] = rest;
				span[j] = plain;
				++j;
				continue;
			}

			rest -= plain;
			--left;
			const u64 after = g.count[j + g.hold][left];
			const u8 d = (u8)(1 + (rest / after));
			rest %= after;
			for(const u32 end = j + g.hold; j < end; ++j)
			{
				digit[j] = d;
				below[j] = rest;
				span[j] = after;
			}
		}

		while((k < p->valid) && (p->digit[k] == digit[k]))
		{
			++k;
		}

		pnes_snapshot_load_lean(p->snap[k]);
		pnes->lag_frames = p->lag[k];
		memcpy(fs.values, p->values[k], sizeof(fs.values));
		fs.sampled = p->sampled[k];
		p->valid = k;

		for(u32 j = k; j < depth; ++j)
		{
			const u8 pad0 = g.alphabet[j][digit[j]];

			run_one_frame(pad0, spec->pad1[j]);
			++frames;

			ctx.frame = (s64)spec->start_frame + j + 1;
			ctx.lag = pnes->lag_frames;
			ctx.input[0] = pad0;
			ctx.input[1] = spec->pad1[j];

			sample_values(spec, &ctx, &fs);

			const bool pruned = spec->has_prune && expr_run(&spec->prune, &ctx);
			const bool early = !pruned && spec->any && expr_run(&spec->cond, &ctx);

			if(pruned || early)
			{
				const u64 first = idx - below[j];
				u64 next = first + span[j];

				if(early)
				{
					p->digit[j] = digit[j];
					record_hit(w, spec, &ctx, &fs, first, j + 1, j + 1, p, digit, first >= w->lo);
				}

				if(next > w->hi)
				{
					next = w->hi;
				}
				const u64 n = next - idx;
				atomic_fetch_add_explicit(&w->done, n, memory_order_relaxed);
				atomic_store_explicit(&w->frames, frames, memory_order_relaxed);
				budget = (budget > n) ? (budget - n) : 0;
				idx = next;
				skipped = true;
				break;
			}

			if(j < (depth - 1))
			{
				pnes_snapshot_save_lean(p->snap[j + 1]);
				p->lag[j + 1] = pnes->lag_frames;
				memcpy(p->values[j + 1], fs.values, sizeof(fs.values));
				p->sampled[j + 1] = fs.sampled;
				p->digit[j] = digit[j];
				p->valid = j + 1;
			}
		}

		if(skipped)
		{
			continue;
		}

		bool hit = false;
		bool dead = false;
		u32 hit_frame = depth;

		for(u32 f = 0; (f < spec->tail_frames) && !hit && !dead; ++f)
		{
			run_one_frame(spec->tail_pad0[f], spec->pad1[depth + f]);
			++frames;

			ctx.frame = (s64)spec->start_frame + depth + f + 1;
			ctx.lag = pnes->lag_frames;
			ctx.input[0] = spec->tail_pad0[f];
			ctx.input[1] = spec->pad1[depth + f];

			sample_values(spec, &ctx, &fs);

			dead = spec->has_prune && expr_run(&spec->prune, &ctx);
			if(!dead && spec->any && expr_run(&spec->cond, &ctx))
			{
				hit = true;
			}
			hit_frame = depth + f + 1;
		}

		if(!dead && !hit && !spec->any)
		{
			hit = (0 != expr_run(&spec->cond, &ctx));
		}

		if(hit)
		{
			record_hit(w, spec, &ctx, &fs, idx, depth, hit_frame, p, digit, true);
		}

		atomic_fetch_add_explicit(&w->done, 1, memory_order_relaxed);
		atomic_store_explicit(&w->frames, frames, memory_order_relaxed);
		--budget;
		++idx;
	}
}

typedef void (*pool_job_t)(void *arg, u32 thread, u32 threads);

// Whether there is a job to join that was not seen.
static bool pool_job_waits(u32 seen)
{
	const u32 gen = atomic_load(&g.job_gen);
	return (0 == (gen & 1)) && (gen != seen);
}

// How long a worker looks for the next job before it sleeps.
#define POOL_SPIN_NS	500000

static s64 ns_since(const struct timespec *from)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return ((s64)(now.tv_sec - from->tv_sec) * 1000000000LL) + (s64)(now.tv_nsec - from->tv_nsec);
}

// Joins the job that can be joined, if it is one this worker has not seen. True if there was one.
static bool pool_take_job(const worker_t *w, u32 *seen)
{
	const u32 gen = atomic_load(&g.job_gen);
	if((gen == *seen) || (gen & 1))
	{
		return false;
	}
	const pool_job_t fn = (pool_job_t)atomic_load(&g.job_fn);
	void *const arg = (void *)atomic_load(&g.job_arg);
	const u32 threads = atomic_load(&g.job_threads);

	// In, and then it is looked at again: whoever ends the job does it the other way around, so that either the
	// worker sees that it has ended or it is waited for.
	bool joined = false;
	atomic_fetch_add(&g.job_in, 1);
	if(gen == atomic_load(&g.job_gen))
	{
		*seen = gen;
		joined = true;
		if((w->index + 1) < threads)
		{
			fn(arg, w->index, threads);
		}
	}
	if((1 == atomic_fetch_sub(&g.job_in, 1)) && atomic_load(&g.job_waiter))
	{
		pthread_mutex_lock(&g.lock);
		pthread_cond_broadcast(&g.idle);
		pthread_mutex_unlock(&g.lock);
	}
	return joined;
}

static void *worker_main(void *arg)
{
	worker_t *w = arg;
	path_t *p = calloc(1, sizeof(*p));
	u64 seen = 0;
	u32 job_seen = atomic_load(&g.job_gen); // the jobs of before this worker are not its
	bool ok = (NULL != p) && pnes_initialize(NULL, NULL) && pnes_load_rom(g.rom);

	if(ok)
	{
		pnes_jit_set_exact_timing(true);
		pnes_set_fceux_quirks(g.fceux);
	}

	if(ok)
	{
		p->snap = calloc(SEARCH_MAX_DEPTH + 1, sizeof(*p->snap));
		ok = (NULL != p->snap);
		for(u32 i = 0; ok && (i <= SEARCH_MAX_DEPTH); ++i)
		{
			ok = (NULL != (p->snap[i] = pnes_snapshot_create()));
		}
	}

	pthread_mutex_lock(&g.lock);
	w->failed = !ok;
	w->ready = true;
	pthread_cond_broadcast(&g.idle);
	pthread_mutex_unlock(&g.lock);

	struct timespec spin_from;
	u32 spins = 0;
	while(ok)
	{
		if(pool_take_job(w, &job_seen))
		{
			spins = 0;
			continue;
		}

		// The next job of a beam search follows at once: for a moment it is looked for without sleeping.
		if(0 == spins)
		{
			clock_gettime(CLOCK_MONOTONIC, &spin_from);
		}
		if((++spins & 63) || (ns_since(&spin_from) < POOL_SPIN_NS))
		{
			plat_cpu_relax();
			continue;
		}
		spins = 0;

		// Asleep until there is a job, a search or the end. A job is announced without the lock, so a worker says
		// that it sleeps before it looks for one a last time: whoever announces one after that wakes it.
		pthread_mutex_lock(&g.lock);
		atomic_fetch_add(&g.sleepers, 1);
		while(!g.stopping && !((g.generation != seen) && w->has_work) && !pool_job_waits(job_seen))
		{
			pthread_cond_wait(&g.wake, &g.lock);
		}
		atomic_fetch_sub(&g.sleepers, 1);
		if(g.stopping)
		{
			pthread_mutex_unlock(&g.lock);
			break;
		}
		if((g.generation != seen) && w->has_work)
		{
			seen = g.generation;
			pthread_mutex_unlock(&g.lock);

			run_range(w, p);

			pthread_mutex_lock(&g.lock);
			w->has_work = false;
			if(0 == --g.active)
			{
				clock_gettime(CLOCK_MONOTONIC, &g.ended);
			}
			pthread_cond_broadcast(&g.idle);
		}
		pthread_mutex_unlock(&g.lock);
	}

	if(p)
	{
		for(u32 i = 0; p->snap && (i <= SEARCH_MAX_DEPTH); ++i)
		{
			free(p->snap[i]);
		}
		free(p->snap);
		free(p);
	}
	pnes_shutdown();
	return NULL;
}

u32 search_pool_threads(void)
{
	return g.num_workers;
}

bool search_pool_start(const char *rom, u32 threads)
{
	pthread_once(&g_once, init_once);

	if(g.num_workers)
	{
		return false;
	}

	if(0 == threads)
	{
		const long n = sysconf(_SC_NPROCESSORS_ONLN);
		threads = (n > 0) ? (u32)n : 1;
	}
	if(threads > SEARCH_MAX_THREADS)
	{
		threads = SEARCH_MAX_THREADS;
	}

	snprintf(g.rom, sizeof(g.rom), "%s", rom);
	g.fceux = pnes_fceux_quirks(); // the workers behave as the session's console does
	g.stopping = false;

	g.used_threads = 0;
	g.total = 0;
	g.merged.count = 0;
	g.have_results = false;
	g.cancelled = false;
	if(NULL == (g.workers = plat_aligned_alloc(64, sizeof(worker_t) * threads)))
	{
		return false;
	}
	memset(g.workers, 0, sizeof(worker_t) * threads);

	u32 started = 0;
	for(u32 i = 0; i < threads; ++i)
	{
		g.workers[i].index = i;
		if(0 != pthread_create(&g.workers[i].thread, NULL, worker_main, g.workers + i))
		{
			break;
		}
		++started;
	}
	g.num_workers = started;

	bool ok = (started == threads);
	pthread_mutex_lock(&g.lock);
	for(u32 i = 0; i < started; ++i)
	{
		while(!g.workers[i].ready)
		{
			pthread_cond_wait(&g.idle, &g.lock);
		}
		ok = ok && !g.workers[i].failed;
	}
	pthread_mutex_unlock(&g.lock);

	if(!ok)
	{
		search_pool_stop();
	}
	return ok;
}

void search_pool_stop(void)
{
	if(0 == g.num_workers)
	{
		return;
	}

	search_cancel();
	search_wait();

	pthread_mutex_lock(&g.lock);
	g.stopping = true;
	pthread_cond_broadcast(&g.wake);
	pthread_mutex_unlock(&g.lock);

	for(u32 i = 0; i < g.num_workers; ++i)
	{
		pthread_join(g.workers[i].thread, NULL);
	}

	plat_aligned_free(g.workers);
	g.workers = NULL;
	g.num_workers = 0;
	g.used_threads = 0;
	g.merged.count = 0;
	g.have_results = false;
}

static u64 split_point(u64 total, u32 i, u32 threads)
{
	return ((total / threads) * i) + (((total % threads) * i) / threads);
}

static void free_spec_code(search_spec_t *s)
{
	expr_free(&s->cond);
	expr_free(&s->prune);
	expr_free(&s->objective);
	expr_free(&s->key);
	for(u32 i = 0; i < SEARCH_MAX_VALUES; ++i)
	{
		expr_free(&s->value[i].expr);
		expr_free(&s->value[i].when);
	}
}

bool search_start(const search_spec_t *spec, u32 threads, char *err, size_t err_size)
{
	pthread_once(&g_once, init_once);

	if(0 == g.num_workers)
	{
		set_err(err, err_size, "no worker threads");
		return false;
	}

	const u64 total = search_total(spec, err, err_size);
	if(0 == total)
	{
		return false;
	}
	if(!spec->start || (0 == spec->cond.num_ops))
	{
		set_err(err, err_size, "a search needs a start state and a condition");
		return false;
	}

	pthread_mutex_lock(&g.lock);
	if(g.active)
	{
		pthread_mutex_unlock(&g.lock);
		set_err(err, err_size, "a search is already running");
		return false;
	}

	free_spec_code(&g.spec);
	g.spec = *spec;

	// The copies must not share (and later free) the caller's compiled code.
	g.spec.cond.native = NULL; g.spec.cond.code = NULL;
	g.spec.prune.native = NULL; g.spec.prune.code = NULL;
	g.spec.objective.native = NULL; g.spec.objective.code = NULL;
	g.spec.key.native = NULL; g.spec.key.code = NULL;
	for(u32 i = 0; i < SEARCH_MAX_VALUES; ++i)
	{
		g.spec.value[i].expr.native = NULL; g.spec.value[i].expr.code = NULL;
		g.spec.value[i].when.native = NULL; g.spec.value[i].when.code = NULL;
	}

	bool ok = expr_compile(&g.spec.cond);
	ok = ok && (!g.spec.has_prune || expr_compile(&g.spec.prune));
	ok = ok && (!g.spec.has_objective || expr_compile(&g.spec.objective));
	ok = ok && (!g.spec.has_key || expr_compile(&g.spec.key));
	for(u32 i = 0; ok && (i < g.spec.num_values); ++i)
	{
		ok = expr_compile(&g.spec.value[i].expr)
			&& (!g.spec.value[i].has_when || expr_compile(&g.spec.value[i].when));
	}
	if(!ok)
	{
		pthread_mutex_unlock(&g.lock);
		set_err(err, err_size, "an expression is missing or does not compile");
		return false;
	}

	g.depth = lay_out(&g.spec, g.radix, g.seg_end, g.alphabet);
	g.presses = press_limit(&g.spec, g.depth);
	g.hold = press_hold(&g.spec);
	count_ways(g.count, g.radix, g.seg_end, g.depth, g.presses, g.hold);

	if((0 == threads) || (threads > g.num_workers))
	{
		threads = g.num_workers;
	}
	if((u64)threads > total)
	{
		threads = (u32)total;
	}

	u64 budget_left = g.spec.max_sequences ? g.spec.max_sequences : ~(u64)0;
	for(u32 i = 0; i < g.num_workers; ++i)
	{
		worker_t *w = g.workers + i;
		w->has_work = (i < threads);
		w->hits.count = 0;
		atomic_store(&w->done, 0);
		atomic_store(&w->num_hits, 0);
		atomic_store(&w->frames, 0);

		if(!w->has_work)
		{
			continue;
		}

		w->lo = split_point(total, i, threads);
		w->hi = split_point(total, i + 1, threads);

		if(g.spec.max_sequences)
		{
			const u64 share = (g.spec.max_sequences / threads) + ((i < (g.spec.max_sequences % threads)) ? 1 : 0);
			w->budget = (share < budget_left) ? share : budget_left;
			budget_left -= w->budget;
		}
		else
		{
			w->budget = ~(u64)0;
		}
	}

	g.total = total;
	g.used_threads = threads;
	g.active = threads;
	g.cancelled = false;
	g.have_results = false;
	g.merged.count = 0;
	atomic_store(&g.stop, false);
	clock_gettime(CLOCK_MONOTONIC, &g.started);
	++g.generation;
	pthread_cond_broadcast(&g.wake);
	pthread_mutex_unlock(&g.lock);
	return true;
}

void search_cancel(void)
{
	atomic_store(&g.stop, true);
}

static double seconds_from_start(const struct timespec *to)
{
	return (double)(to->tv_sec - g.started.tv_sec) + ((double)(to->tv_nsec - g.started.tv_nsec) / 1e9);
}

static double elapsed(void)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return seconds_from_start(&now);
}

static void finish_locked(void)
{
	if(g.have_results || (0 == g.generation))
	{
		return;
	}

	// Up to when the last worker went idle, not up to when somebody came to ask.
	g.seconds = g.used_threads ? seconds_from_start(&g.ended) : 0.0;
	g.merged.count = 0;

	u64 done = 0;
	u64 frames = 0;
	for(u32 i = 0; i < g.used_threads; ++i)
	{
		const worker_t *w = g.workers + i;
		done += atomic_load(&w->done);
		frames += atomic_load(&w->frames);
		for(u32 h = 0; h < w->hits.count; ++h)
		{
			hit_list_add(&g.spec, &g.merged, w->hits.hit + h);
		}
	}
	hit_list_sort(&g.spec, &g.merged);
	g.cancelled = (done < g.total);
	g.have_results = true;

	if(g.used_threads)
	{
		g.totals.searches += 1;
		g.totals.sequences += done;
		g.totals.frames += frames;
		g.totals.seconds += g.seconds;
		g.totals.thread_seconds += g.seconds * g.used_threads;
	}
}

bool search_pool_run(void (*fn)(void *arg, u32 thread, u32 threads), void *arg, u32 threads)
{
	if(0 == g.num_workers)
	{
		return false;
	}
	pthread_mutex_lock(&g.lock);
	if(g.active)
	{
		pthread_mutex_unlock(&g.lock);
		return false;
	}
	finish_locked();
	pthread_mutex_unlock(&g.lock);

	if((0 == threads) || (threads > g.num_workers))
	{
		threads = g.num_workers;
	}
	if(1 == threads)
	{
		fn(arg, 0, 1);
		return true;
	}

	// This thread is the last of them. It starts at once, and the workers join as they wake up.
	atomic_store(&g.job_fn, (uintptr_t)fn);
	atomic_store(&g.job_arg, (uintptr_t)arg);
	atomic_store(&g.job_threads, threads);
	atomic_fetch_add(&g.job_gen, 1);
	if(atomic_load(&g.sleepers))
	{
		pthread_mutex_lock(&g.lock);
		pthread_cond_broadcast(&g.wake);
		pthread_mutex_unlock(&g.lock);
	}
	fn(arg, threads - 1, threads);

	// No one joins any more, and those who are in it are waited for.
	atomic_fetch_add(&g.job_gen, 1);
	struct timespec from;
	clock_gettime(CLOCK_MONOTONIC, &from);
	for(u32 spins = 1; atomic_load(&g.job_in); ++spins)
	{
		if((spins & 63) || (ns_since(&from) < POOL_SPIN_NS))
		{
			plat_cpu_relax();
			continue;
		}
		pthread_mutex_lock(&g.lock);
		atomic_store(&g.job_waiter, 1);
		while(atomic_load(&g.job_in))
		{
			pthread_cond_wait(&g.idle, &g.lock);
		}
		atomic_store(&g.job_waiter, 0);
		pthread_mutex_unlock(&g.lock);
	}
	return true;
}

void search_wait(void)
{
	if(0 == g.num_workers)
	{
		return;
	}
	pthread_mutex_lock(&g.lock);
	while(g.active)
	{
		pthread_cond_wait(&g.idle, &g.lock);
	}
	finish_locked();
	pthread_mutex_unlock(&g.lock);
}

void search_status(search_status_t *out)
{
	memset(out, 0, sizeof(*out));
	if(0 == g.num_workers)
	{
		return;
	}

	pthread_mutex_lock(&g.lock);
	out->running = (0 != g.active);
	if(!out->running)
	{
		finish_locked();
	}
	out->total = g.total;
	out->threads = g.used_threads;
	for(u32 i = 0; i < g.used_threads; ++i)
	{
		out->done += atomic_load(&g.workers[i].done);
		out->hits += atomic_load(&g.workers[i].num_hits);
		out->frames += atomic_load(&g.workers[i].frames);
	}
	out->seconds = out->running ? elapsed() : g.seconds;
	out->cancelled = !out->running && g.cancelled;
	pthread_mutex_unlock(&g.lock);
}

void search_totals(search_totals_t *out)
{
	pthread_once(&g_once, init_once);

	pthread_mutex_lock(&g.lock);
	if(g.num_workers && !g.active)
	{
		finish_locked();
	}
	*out = g.totals;
	if(g.num_workers && g.active)
	{
		const double seconds = elapsed();
		out->searches += 1;
		for(u32 i = 0; i < g.used_threads; ++i)
		{
			out->sequences += atomic_load(&g.workers[i].done);
			out->frames += atomic_load(&g.workers[i].frames);
		}
		out->seconds += seconds;
		out->thread_seconds += seconds * g.used_threads;
	}
	pthread_mutex_unlock(&g.lock);
}

u32 search_results(search_hit_t *out, u32 max)
{
	u32 n = 0;

	if(0 == g.num_workers)
	{
		return 0;
	}

	pthread_mutex_lock(&g.lock);
	if(!g.active)
	{
		finish_locked();
		n = (g.merged.count < max) ? g.merged.count : max;
		memcpy(out, g.merged.hit, n * sizeof(*out));
	}
	pthread_mutex_unlock(&g.lock);
	return n;
}
