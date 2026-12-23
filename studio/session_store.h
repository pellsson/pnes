#ifndef __STUDIO_SESSION_STORE_H_DEF__
#define __STUDIO_SESSION_STORE_H_DEF__

#include "agent.h"

#include <stdbool.h>
#include <stddef.h>

// A studio session is a directory, and all of it: nothing of a session is written anywhere else. session.json
// in it is studio's: what was asked of which agent. The game writes its bookmarks and save states there as they
// are made, and where the Playground was when the session was closed. Everything else is written by the agent's
// MCP server as the session runs (activity, findings, the report, media, stats, and the agent CLI's own id for
// the conversation), so nothing has to be copied to keep a session or to open one.
//
// What is where in it. Next to session.json there is only what the MCP server keeps to carry on from.
#define SESSION_FINDINGS	"findings"		// what the run found: the report, the findings with their movies and pictures, what the agent exported
#define SESSION_BOOKMARKS	"bookmarks"		// the game's save states: the bookmarks, and the slots
#define SESSION_LOGS		"logs"			// what was said and done: the chat, the activity, the statistics
#define SESSION_ACTIVITY	"logs/activity"	// the pictures of the activity
#define SESSION_TEMP		"temp"			// what is of use only while the session is open: where the Playground was, how far a search is
// What the user asks for is as long as the field it is typed into takes (TEXT_EDIT_CAP).
#define SESSION_GOAL_MAX	16384

typedef struct studio_session
{
	char id[128];			// the directory's name: the session's name, or its ROM without one, numbered if taken
	char dir[1280];
	char name[96];			// what the user called it: may be empty
	char created[24];		// YYYY-MM-DD HH:MM:SS
	char updated[24];
	char agent[16];			// agent_info_t.id
	char model[128];
	char effort[32];		// what the agent is started with, and what that is called
	char effort_name[32];
	studio_workflow_t workflow;
	char rom_path[1024];
	char rom_rel[1024];
	char rom_id[41];
	char replay_path[1024];
	char replay_rel[1024];
	char goal[SESSION_GOAL_MAX];
	char native_id[128];	// the agent CLI's id for the conversation, where studio chose it (Claude)
	bool setup;				// it has its bookmarks, but no agent was started on it yet
	bool has_findings;		// not in session.json: whether findings were reported
}
studio_session_t;

// Where sessions are kept: session/ where the configuration is. The one place that decides it.
void studio_sessions_root(const char *config_dir, char *out, size_t out_size);

// <dir>/<sub>/<name> for one of the directories above, and the directory itself without a name.
void studio_session_path(const char *dir, const char *sub, const char *name, char *out, size_t out_size);
// Makes the directories above: a session that is opened has them, whatever was done to it since.
bool studio_session_make_dirs(const char *dir);

// Makes the directory and its session.json. Everything but id, dir, created and updated is the caller's to set.
bool studio_session_create(const char *root, studio_session_t *s);
// Writes session.json, with `updated` set to now.
bool studio_session_save(studio_session_t *s);
// A session of before its directory had directories of its own is put in order as it is loaded: once.
bool studio_session_load(const char *dir, studio_session_t *out);
// Every session there is, most recently used first. Returns how many, in *out, which is the caller's to free
// (NULL when there are none).
int studio_session_list(const char *root, studio_session_t **out);
bool studio_session_delete(const studio_session_t *s);

// The agent CLI's id for the session's conversation: what the CLI told the MCP server, else what studio chose.
bool studio_session_native_id(const studio_session_t *s, char *out, size_t out_size);
// Forgets what the CLI told the MCP server: for a conversation that turned out to be gone.
void studio_session_forget_native_id(studio_session_t *s);
void studio_session_new_uuid(char out[37]);

#endif
