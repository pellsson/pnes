#ifndef __PNES_TAS_SEARCH_H_DEF__
#define __PNES_TAS_SEARCH_H_DEF__

#include <pnes.h>

#include "expr.h"

// Every input sequence of a window (segments of frames and allowed inputs), then an optional tail.
// Sequences are numbered in input order, first frame most significant; each thread takes a contiguous share.

#define SEARCH_MAX_SEGMENTS	16
#define SEARCH_MAX_DEPTH	64
#define SEARCH_MAX_TAIL		3600
#define SEARCH_MAX_RESULTS	1024
#define SEARCH_MAX_VALUES	8
#define SEARCH_MAX_THREADS	256

typedef struct search_segment
{
	u32 frames;
	u32 num_inputs;
	u8 inputs[256];
}
search_segment_t;

typedef struct search_value
{
	expr_t expr;
	bool has_when;
	expr_t when;
}
search_value_t;

typedef struct search_spec
{
	u32 num_segments;
	search_segment_t seg[SEARCH_MAX_SEGMENTS];

	u32 tail_frames;
	u8 tail_pad0[SEARCH_MAX_TAIL];
	u8 pad1[SEARCH_MAX_DEPTH + SEARCH_MAX_TAIL];

	expr_t cond;
	bool any;

	bool has_prune;
	expr_t prune;

	bool has_objective;
	bool minimize;
	expr_t objective;

	bool has_key;
	expr_t key;

	u32 num_values;
	search_value_t value[SEARCH_MAX_VALUES];

	u64 max_sequences;
	u32 max_presses;
	u32 press_frames;	// frames a press is held (0: one)

	const pnes_snapshot_t *start;
	u32 start_lag;
	u32 start_frame;
}
search_spec_t;

typedef struct search_hit
{
	u64 sequence;
	u32 depth;
	u32 hit_frame;
	u32 presses;
	u8 inputs[SEARCH_MAX_DEPTH];
	s64 objective;
	u64 key;
	s64 values[SEARCH_MAX_VALUES];
	u32 sampled;
}
search_hit_t;

typedef struct search_status
{
	bool running;
	bool cancelled;
	u64 total;
	u64 done;
	u64 hits;
	u64 frames;
	double seconds;
	u32 threads;
}
search_status_t;

// What the searches of this process have emulated, the one that is running included.
typedef struct search_totals
{
	u64 searches;
	u64 sequences;
	u64 frames;
	double seconds;			// wall time with a search running
	double thread_seconds;	// the same, times the threads of each search
}
search_totals_t;

u64 search_total(const search_spec_t *spec, char *err, size_t err_size);

bool search_pool_start(const char *rom, u32 threads);
void search_pool_stop(void);
u32 search_pool_threads(void);

// spec->start must stay valid until the search has ended.
bool search_start(const search_spec_t *spec, u32 threads, char *err, size_t err_size);
void search_cancel(void);
void search_wait(void);
void search_status(search_status_t *out);
void search_totals(search_totals_t *out);

// Runs fn on up to `threads` threads at once (0: all there are), each with its own console, and returns when none
// is in it any more. The calling thread is one of them, with its console, and is not kept waiting for the others to
// wake up: fn is to share the work out as it goes, so that it gets done by whoever is there. False, with nothing
// run, without workers or while a search is running.
bool search_pool_run(void (*fn)(void *arg, u32 thread, u32 threads), void *arg, u32 threads);

u32 search_results(search_hit_t *out, u32 max);

bool search_hit_better(const search_spec_t *spec, const search_hit_t *a, const search_hit_t *b);

#endif
