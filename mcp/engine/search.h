#ifndef __PNES_TAS_SEARCH_H_DEF__
#define __PNES_TAS_SEARCH_H_DEF__

#include <pnes.h>

#include "expr.h"

//
// Brute force input search on the JIT.
//
// From a start state, try every input sequence of a window: a chain of segments, each a
// number of frames and the controller 1 values allowed on them. After the window comes an
// optional tail of frames with given input. A sequence is a hit when the condition holds:
// at the very end, or (any) on the first frame boundary where it becomes true.
//
// max_presses makes a long window with few button presses affordable: only the sequences
// with at most that many presses are tried. A press is press_frames frames in a row (one
// unless given) that hold one input other than the first one of their segment; all other
// frames have that first input (the default, usually no buttons). A press does not cross
// into the next segment. 60 frames of 8 inputs with at most 2 presses are 87 thousand
// sequences instead of 8^60.
//
// Sequences are numbered 0 .. total-1 in the order of their inputs (first frame most
// significant, a segment's inputs in the order given) and each thread takes an equal,
// contiguous share. A thread walks its share depth first with one
// snapshot per window frame, so the frames a run of sequences have in common are emulated
// once: the last frame's alternatives each cost a restore and one frame.
//
// At most SEARCH_MAX_RESULTS hits are kept: the best by objective (if given), then the
// earliest hit, the fewest button presses, the lowest sequence number. Hits with the same
// key (if given, else the same collected values) count as one; the total number of hits
// found is reported separately. The outcome does not depend on the number of threads.
//

#define SEARCH_MAX_SEGMENTS	16
#define SEARCH_MAX_DEPTH	64
#define SEARCH_MAX_TAIL		3600
#define SEARCH_MAX_RESULTS	128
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
	bool has_when;	// sample on the first frame where `when` holds instead of at the hit
	expr_t when;
}
search_value_t;

typedef struct search_spec
{
	u32 num_segments;
	search_segment_t seg[SEARCH_MAX_SEGMENTS];

	u32 tail_frames;
	u8 tail_pad0[SEARCH_MAX_TAIL];						// controller 1 during the tail
	u8 pad1[SEARCH_MAX_DEPTH + SEARCH_MAX_TAIL];		// controller 2, window then tail

	expr_t cond;
	bool any;

	bool has_prune;		// give up on a sequence (and all that share its start) when this holds
	expr_t prune;

	bool has_objective;
	bool minimize;
	expr_t objective;

	bool has_key;
	expr_t key;

	u32 num_values;
	search_value_t value[SEARCH_MAX_VALUES];

	u64 max_sequences;	// stop after this many (0: no limit)
	u32 max_presses;	// presses a sequence may have (0: any number)
	u32 press_frames;	// frames a press is held (0: one)

	// The start state: a snapshot taken at a frame boundary, and what is not in it.
	const pnes_snapshot_t *start;
	u32 start_lag;
	u32 start_frame;
}
search_spec_t;

typedef struct search_hit
{
	u64 sequence;		// number of the (first) sequence that hits
	u32 depth;			// window frames that matter: inputs[0 .. depth)
	u32 hit_frame;		// frames after the start at which the condition held (1 ..)
	u32 presses;
	u8 inputs[SEARCH_MAX_DEPTH];
	s64 objective;
	u64 key;
	s64 values[SEARCH_MAX_VALUES];
	u32 sampled;		// bit i: values[i] was sampled by its `when`
}
search_hit_t;

typedef struct search_status
{
	bool running;
	bool cancelled;		// stopped before all sequences were tried (cancel or max_sequences)
	u64 total;			// sequences in the search
	u64 done;			// sequences tried or skipped as part of a pruned / early hit group
	u64 hits;			// hits found, before removing equivalents and before the cap
	u64 frames;			// frames emulated
	double seconds;
	u32 threads;
}
search_status_t;

// Number of sequences, or 0 if the spec is malformed (and why in err). Saturates at 2^63.
u64 search_total(const search_spec_t *spec, char *err, size_t err_size);

// Worker threads, each with its own emulator instance on `rom`. threads 0: one per CPU.
bool search_pool_start(const char *rom, u32 threads);
void search_pool_stop(void);
u32 search_pool_threads(void);

// The spec is copied; spec->start must stay valid until the search has ended. Expressions
// are compiled here. threads 0: all. Fails if a search is running or the spec is bad.
bool search_start(const search_spec_t *spec, u32 threads, char *err, size_t err_size);
void search_cancel(void);
void search_wait(void);
void search_status(search_status_t *out);

//
// Run fn(arg, thread, threads) once on each of `threads` pool threads (0: all), each on its own
// emulator instance, and wait for all of them. For other parallel work than the brute force
// search (the beam search). Returns false, without calling fn, when there is no pool or a
// search is running. The results of a finished search stay.
//
bool search_pool_run(void (*fn)(void *arg, u32 thread, u32 threads), void *arg, u32 threads);

// Best hits first. Only when no search is running. Returns the number written.
u32 search_results(search_hit_t *out, u32 max);

// For tests: the order hits are ranked in. True if a ranks before b.
bool search_hit_better(const search_spec_t *spec, const search_hit_t *a, const search_hit_t *b);

#endif // __PNES_TAS_SEARCH_H_DEF__
