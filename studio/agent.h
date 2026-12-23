#ifndef __STUDIO_AGENT_H_DEF__
#define __STUDIO_AGENT_H_DEF__

#include "bookmarks.h"

#include <stdbool.h>
#include <stddef.h>

typedef enum agent_kind
{
	AGENT_CLAUDE = 0,
	AGENT_AGY,
	AGENT_COUNT
}
agent_kind_t;

typedef enum studio_workflow
{
	WORKFLOW_SEARCH = 0,
	WORKFLOW_IMPROVE,
	WORKFLOW_PLAYGROUND	// the game and the agent, and nothing asked of the agent: what it does is typed to it
}
studio_workflow_t;

typedef struct agent_info
{
	agent_kind_t kind;
	const char *id;				// "claude", "agy"
	const char *display_name;	// "Claude Code", "Antigravity"
	const char *short_name;		// "Claude", "Antigravity"
	const char *exe_name;		// "claude", "agy"
	const char *install_hint;
	bool found;
	char exe_path[512];
}
agent_info_t;

void agent_detect_all(agent_info_t out[AGENT_COUNT]);
bool agent_parse_id(const char *id, agent_kind_t *out);

// Remove all generated agent config files from repo_root.
bool agent_clean_all(const char *repo_root);

// Clean all targets, then install the selected agent's config from repo_root/.no-agent-access/.
bool agent_install(const char *repo_root, agent_kind_t kind, char *err, size_t err_size);

// A goal longer than this is not handed to the agent on its command line, which has its limits: it is put in a
// file, and the prompt says where.
#define AGENT_GOAL_INLINE_MAX	1500

// Build the initial prompt string for the selected workflow. goal_file is where a goal that is too long for the
// command line was written (agent_goal_file): the prompt then names it in place of the goal. NULL to have the
// goal in the prompt whatever its length, which is how the user is shown it.
void agent_build_prompt(studio_workflow_t wf, const char *rom_rel, const char *replay_rel, const char *goal, const char *goal_file, const studio_bookmark_list_t *bms, char *out, size_t out_size);
// Writes a goal that is too long for the command line to `path`. False when the goal is not that long, or could
// not be written: it is then to go in the prompt.
bool agent_goal_file(const char *goal, const char *path);

// Which conversation a launch is for. All NULL or empty: a new one, with whatever id the CLI gives it.
typedef struct agent_launch
{
	const char *session_uuid;	// the id a new conversation is to have. Only Claude Code takes one: the others pick their own.
	const char *resume_id;		// the CLI's own id of the conversation to carry on with, instead of a new one
}
agent_launch_t;

// Build NULL-terminated argv for spawning the agent CLI in a PTY (with clean/no-memory flags + optional model & effort).
// `prompt` pointer is referenced directly in argv_out if non-empty. `launch` may be NULL.
int agent_build_argv(const agent_info_t *info, const char *repo_root, const char *model, const char *effort, const char *prompt, const agent_launch_t *launch, const char *argv_out[32], char storage[32][512]);

#endif
