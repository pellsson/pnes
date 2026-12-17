#ifndef __STUDIO_MODELS_H_DEF__
#define __STUDIO_MODELS_H_DEF__

#include "agent.h"
#include "plat.h"

#include <stdbool.h>
#include <stddef.h>

#define MODEL_MAX_EFFORTS 8
#define MODEL_MAX_ITEMS   48

typedef struct model_option
{
	char id[128];
	char label[128];
	char efforts[MODEL_MAX_EFFORTS][24];
	char effort_model_ids[MODEL_MAX_EFFORTS][128];
	bool effort_via_flag[MODEL_MAX_EFFORTS];
	int num_efforts;
	int default_effort;
}
model_option_t;

typedef struct model_catalog
{
	agent_kind_t agent;
	model_option_t items[MODEL_MAX_ITEMS];
	int count;
	bool loaded;
	bool loading;
	char source_note[128];

	// Async PTY fetch state (used for `agy models`)
	plat_pty_t *fetch_pty;
	char *fetch_buf;
	size_t fetch_len;
	size_t fetch_cap;
	u64 fetch_start_ms;
}
model_catalog_t;

void models_init(model_catalog_t *cat);
void models_shutdown(model_catalog_t *cat);

// Begin populating `cat` for the given agent (instant for claude/codex, async for agy).
void models_begin_load(model_catalog_t *cat, const agent_info_t *agent, const char *cwd);

// Poll async model fetch; returns true on the frame loading completes.
bool models_poll_load(model_catalog_t *cat);

// Direct parsers (also used by unit tests).
void models_load_claude(model_catalog_t *cat);
void models_parse_agy_output(model_catalog_t *cat, const char *raw_output);
void models_parse_codex_json(model_catalog_t *cat, const char *json);

// Find matching (model_idx, effort_idx) for saved config values, or best default (index 0, highest effort).
void models_find_selection(const model_catalog_t *cat, const char *saved_model, const char *saved_effort, int *out_model_idx, int *out_effort_idx);

// Resolve exact CLI launch values for `(model_idx, effort_idx)`.
void models_resolve_launch(const model_catalog_t *cat, int model_idx, int effort_idx,
	char *out_model, size_t model_cap, char *out_effort_flag, size_t effort_cap,
	char *out_effort_name, size_t name_cap);

#endif
