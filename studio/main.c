#include <raylib.h>

#include <emu_view.h>
#include <session.h>
#include <text_field.h>

#include "activity_view.h"
#include "agent.h"
#include "bookmarks.h"
#include "config.h"
#include "crt_intro.h"
#include "models.h"
#include "plat.h"
#include "session_store.h"
#include "stats_view.h"
#include "term.h"
#include "term_render.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// A resumed agent that ends with an error within this long, with nothing typed to it, had no conversation to
// carry on: Claude Code says so within a second.
#define RESUME_FAIL_MS	6000

#define WARM_NONE	0
#define WARM_WAIT	1	// for the agent's input line
#define WARM_TYPED	2	// the command is on the input line
#define WARM_OPEN	3	// its panel is open and the servers are on their way up
#define SESSION_NAME_MAX	60
#define WS_NOTICE_MS	12000

typedef enum app_screen
{
	SCREEN_SESSIONS = 0,
	SCREEN_AGENT,
	SCREEN_MODEL,
	SCREEN_MODE,
	SCREEN_PICK_ROM,
	SCREEN_PICK_REPLAY,
	SCREEN_BOOKMARKS,
	SCREEN_PLAY,
	SCREEN_GOAL,
	SCREEN_CONFIRM_LAUNCH,
	SCREEN_WORKSPACE,
	SCREEN_CLOSING
}
app_screen_t;

typedef enum ws_tab
{
	TAB_ACTIVITY = 0,
	TAB_RESEARCH,
	TAB_STATS,
	TAB_PLAYGROUND,
	TAB_COUNT
}
ws_tab_t;

typedef struct app_state
{
	char repo_root[1024];
	char assets_dir[1088];
	char data_dir[1152]; // what is known about each ROM, whatever the session: where the configuration is
	studio_config_t cfg;

	app_screen_t screen;
	char banner_err[256];

	agent_info_t agents[AGENT_COUNT];
	agent_kind_t selected_agent;
	bool agent_installed;
	int agent_cursor;

	model_catalog_t models;
	int model_cursor;
	int model_scroll;
	int effort_cursor;
	char launch_model[128];
	char launch_effort[32];
	char launch_effort_name[32];

	studio_workflow_t workflow;
	int mode_cursor;
	ui_picker_t picker;

	char rom_path[1024];
	char rom_rel[1024];
	char rom_id[41];
	char replay_path[1024];
	char replay_rel[1024];

	studio_bookmark_list_t bookmarks;
	int bm_cursor;
	int bm_scroll;
	u64 nav_repeat_ms;

	text_edit_t goal;

	char pending_prompt[4096 + SESSION_GOAL_MAX];	// as the user is shown it: with the goal in it, whatever its length
	float prompt_scroll;
	u64 prompt_key_ms;

	// The game of the session: started in the play setup or with the workspace, gone with the session.
	emu_view_t emu;
	bool emu_active;
	bool game_shown;
	char game_dir[1400]; // where the game writes: session_dir points here
	bool picking_state; // a save state file is being chosen, to load
	bool remapping; // the bindings are being changed, in a dialog over the game
	int remap_at; // the action a key is waited for, REMAP_NONE while none is
	int remap_end; // waited for in turn: every action up to this one
	char game_err[256];

	ws_tab_t tab;
	bool confirm_close;
	term_state_t term;
	bool term_ready;
	term_renderer_t tr;
	plat_pty_t *pty;
	bool pty_alive;
	int pty_exit_code;
	plat_task_t *closing; // the agent of the session that is being closed is ending, on a thread

	// Chat I/O debug logging
	char chat_log_path[1200];
	char chat_raw_path[1200];
	FILE *chat_log_fp;
	FILE *chat_raw_fp;
	int strip_state; // 0=ground, 1=ESC, 2=CSI, 3=OSC

	activity_view_t activity;
	stats_view_t stats;

	// Saved sessions: the list of the first screen, and the one that is open in the workspace.
	char sessions_root[1152];
	studio_session_t *sessions;
	int num_sessions;
	int sess_cursor; // 0 is "new session", i + 1 is sessions[i]
	int sess_scroll;
	bool confirm_delete;
	studio_session_t sess;
	bool sess_open;
	// A search session is made when its ROM is picked, so that its bookmarks are kept in it from the first one
	// on. Until its agent is started it is a draft: one that is being set up.
	bool draft;
	bool naming_session;
	text_edit_t new_name;
	bool resumed; // the agent was started to carry on its conversation, not on the session's prompt
	bool chat_kept; // the agent that ended has a conversation to carry on
	int warm; // WARM_*: the agent's MCP servers are being started before anything is typed to it
	bool warm_began; // its panel has shown a server on its way up
	u64 warm_ms;
	bool typed_to; // something was typed to the agent since it was started
	u64 launch_ms;
	char ws_notice[160];
	u64 ws_notice_until_ms;
}
app_state_t;

static const char *path_basename(const char *path)
{
	const char *b = path;
	for(const char *p = path; *p; ++p)
	{
		if(('/' == *p) || ('\\' == *p))
		{
			b = p + 1;
		}
	}
	return b;
}

static void save_parent_as_last_dir(app_state_t *app, const char *file_path)
{
	char dir[1024];
	snprintf(dir, sizeof(dir), "%s", file_path);
	char *slash = strrchr(dir, '/');
	char *bslash = strrchr(dir, '\\');
	char *sep = (bslash && (!slash || (bslash > slash))) ? bslash : slash;
	if(sep && (sep > dir))
	{
		*sep = 0;
		if(plat_dir_exists(dir))
		{
			snprintf(app->cfg.last_dir, sizeof(app->cfg.last_dir), "%s", dir);
			config_save(&app->cfg);
		}
	}
}

static const char *picker_start_dir(const app_state_t *app)
{
	if(app->cfg.last_dir[0] && plat_dir_exists(app->cfg.last_dir))
	{
		return app->cfg.last_dir;
	}
	return app->repo_root;
}

static void make_rel_path(const char *repo_root, const char *abs_path, char *out, size_t cap)
{
	const size_t rlen = strlen(repo_root);
	if((0 == strncmp(abs_path, repo_root, rlen)) && (('/' == abs_path[rlen]) || ('\\' == abs_path[rlen])))
	{
		snprintf(out, cap, "%s", abs_path + rlen + 1);
	}
	else
	{
		snprintf(out, cap, "%s", abs_path);
	}
}

static void resolve_repo_root(char out[1024])
{
	char cwd[1024];
	if(!plat_getcwd(cwd, sizeof(cwd)))
	{
		snprintf(out, 1024, ".");
		return;
	}
	char probe[1088];
	snprintf(probe, sizeof(probe), "%s/.no-agent-access", cwd);
	if(plat_dir_exists(probe))
	{
		snprintf(out, 1024, "%s", cwd);
		return;
	}
	snprintf(probe, sizeof(probe), "%s/../.no-agent-access", cwd);
	if(plat_dir_exists(probe))
	{
		char *sep = strrchr(cwd, '/');
		char *bsep = strrchr(cwd, '\\');
		if(bsep && (!sep || (bsep > sep))) sep = bsep;
		if(sep && (sep > cwd))
		{
			*sep = 0;
			snprintf(out, 1024, "%s", cwd);
			return;
		}
	}
	snprintf(out, 1024, "%s", cwd);
}

static void chat_log_close(app_state_t *app)
{
	if(app->chat_log_fp)
	{
		fclose(app->chat_log_fp);
		app->chat_log_fp = NULL;
	}
	if(app->chat_raw_fp)
	{
		fclose(app->chat_raw_fp);
		app->chat_raw_fp = NULL;
	}
}

static void chat_log_open(app_state_t *app, const char *const *argv)
{
	chat_log_close(app);

	char stamp[32];
	const time_t now = time(NULL);
	strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));

	char name[64];
	snprintf(name, sizeof(name), "chat-%s.log", stamp);
	studio_session_path(app->sess.dir, SESSION_LOGS, name, app->chat_log_path, sizeof(app->chat_log_path));
	snprintf(name, sizeof(name), "chat-%s.raw.log", stamp);
	studio_session_path(app->sess.dir, SESSION_LOGS, name, app->chat_raw_path, sizeof(app->chat_raw_path));
	app->chat_log_fp = fopen(app->chat_log_path, "wb");
	app->chat_raw_fp = fopen(app->chat_raw_path, "wb");
	app->strip_state = 0;

	if(app->chat_log_fp)
	{
		fprintf(app->chat_log_fp, "=== pnes-studio session %s ===\nAgent: %s\nROM: %s\nCmd:",
			stamp, app->agents[app->selected_agent].display_name, app->rom_rel);
		for(int i = 0; argv[i]; ++i)
		{
			fprintf(app->chat_log_fp, " %s", argv[i]);
		}
		fprintf(app->chat_log_fp, "\n========================================\n");
		fflush(app->chat_log_fp);
	}
}

static void chat_log_output(app_state_t *app, const u8 *buf, int len)
{
	if(app->chat_raw_fp)
	{
		fwrite(buf, 1, (size_t)len, app->chat_raw_fp);
		fflush(app->chat_raw_fp);
	}
	if(!app->chat_log_fp)
	{
		return;
	}
	// Strip ANSI escape sequences for a clean human-readable transcript
	for(int i = 0; i < len; ++i)
	{
		const u8 c = buf[i];
		if(0 == app->strip_state)
		{
			if(0x1B == c) app->strip_state = 1;
			else if(('\n' == c) || ('\t' == c) || (c >= 0x20)) fputc(c, app->chat_log_fp);
		}
		else if(1 == app->strip_state)
		{
			if('[' == c) app->strip_state = 2;
			else if(']' == c) app->strip_state = 3;
			else app->strip_state = 0;
		}
		else if(2 == app->strip_state)
		{
			if((c >= 0x40) && (c <= 0x7E)) app->strip_state = 0;
		}
		else if(3 == app->strip_state)
		{
			if((0x07 == c) || ('\\' == c)) app->strip_state = 0;
		}
	}
	fflush(app->chat_log_fp);
}

static void pty_write_logged(const u8 *data, int len, void *ctx)
{
	app_state_t *app = (app_state_t *)ctx;
	app->typed_to = true;
	if(app->pty)
	{
		plat_pty_write(app->pty, data, len);
	}
	if(app->chat_raw_fp)
	{
		fprintf(app->chat_raw_fp, "\n[IN:%d]", len);
		fwrite(data, 1, (size_t)len, app->chat_raw_fp);
		fflush(app->chat_raw_fp);
	}
}

static void on_term_reply(const u8 *data, int len, void *ctx)
{
	app_state_t *app = (app_state_t *)ctx;
	if(app->pty)
	{
		plat_pty_write(app->pty, data, len);
	}
}

static bool screen_has(const term_state_t *t, const char *text)
{
	char line[512];
	for(int r = 0; r < t->rows; ++r)
	{
		int width = 0;
		const term_cell_t *cells = term_get_visible_row(t, r, &width);
		int n = 0;
		for(int c = 0; cells && (c < width) && (n < ((int)sizeof(line) - 1)); ++c)
		{
			const u32 cp = cells[c].cp;
			line[n++] = ((cp >= 32) && (cp < 127)) ? (char)cp : ' ';
		}
		line[n] = 0;
		if(NULL != strstr(line, text))
		{
			return true;
		}
	}
	return false;
}

//
// Antigravity starts the MCP servers of a plugin when the first message is sent to it, and by then the tools of
// that turn are settled: call_mcp_tool is unknown to it, and an agent that is carrying on a conversation takes
// the server for gone. Its /mcp panel starts them too, so that is opened once, before anything is typed.
//
static void warm_mcp(app_state_t *app)
{
	const u64 held = plat_get_ms() - app->warm_ms;
	if(!app->pty_alive || app->typed_to)
	{
		app->warm = WARM_NONE;
	}
	else if(WARM_WAIT == app->warm)
	{
		if(screen_has(&app->term, "? for shortcuts"))
		{
			plat_pty_write(app->pty, (const u8 *)"/mcp", 4);
			app->warm = WARM_TYPED;
			app->warm_ms = plat_get_ms();
		}
		else if(held > 30000)
		{
			app->warm = WARM_NONE;
		}
	}
	else if(WARM_TYPED == app->warm)
	{
		if(held > 300)
		{
			plat_pty_write(app->pty, (const u8 *)"\r", 1);
			app->warm = WARM_OPEN;
			app->warm_began = false;
			app->warm_ms = plat_get_ms();
		}
	}
	else
	{
		const bool open = screen_has(&app->term, "enter Actions");
		const bool rising = open && screen_has(&app->term, "initializing...");
		app->warm_began = app->warm_began || rising;
		const bool up = open && !rising && (app->warm_began || screen_has(&app->term, "Tools:"));
		if((up && (held > 600)) || (!open && (held > 3000)) || (held > 20000))
		{
			plat_pty_write(app->pty, (const u8 *)"\x1b", 1);
			app->warm = WARM_NONE;
		}
	}
}

static void stop_workspace(app_state_t *app)
{
	if(app->pty)
	{
		plat_pty_close(app->pty);
		app->pty = NULL;
	}
	app->pty_alive = false;
	if(app->term_ready)
	{
		term_free(&app->term);
		app->term_ready = false;
	}
	activity_view_shutdown(&app->activity);
	chat_log_close(app);
}

static void stop_emu(app_state_t *app)
{
	if(app->emu_active)
	{
		emu_view_shutdown(&app->emu);
		app->emu_active = false;
	}
	app->game_shown = false;
	app->remapping = false;
}

// Where the game of the session at hand keeps its save states: its bookmarks, and its slots.
static void bookmarks_dir(const app_state_t *app, char *out, size_t out_size)
{
	studio_session_path(app->sess.dir, SESSION_BOOKMARKS, NULL, out, out_size);
}

// The bookmarks of the session at hand, which are kept in its directory. Without a session there are none.
static void load_bookmarks(app_state_t *app)
{
	char dir[1400];
	bookmarks_dir(app, dir, sizeof(dir));
	if(app->sess.dir[0] && app->rom_id[0])
	{
		bookmarks_load(&app->bookmarks, dir, app->rom_id);
	}
	else
	{
		app->bookmarks.count = 0;
	}
}

// One bookmark of the session at hand gone, or with no id all of them: the list is what is left.
static void delete_bookmarks(app_state_t *app, int id)
{
	char dir[1400];
	bookmarks_dir(app, dir, sizeof(dir));
	if(id > 0)
	{
		bookmarks_delete_id(dir, app->rom_id, id);
	}
	else
	{
		bookmarks_delete_all(dir, app->rom_id);
	}
	load_bookmarks(app);
	if(app->bm_cursor >= app->bookmarks.count)
	{
		app->bm_cursor = (app->bookmarks.count > 0) ? (app->bookmarks.count - 1) : 0;
	}
}

// Where the Playground is when its session is left: a save state as a bookmark is, without being one.
static void playground_path(const app_state_t *app, char *out, size_t out_size)
{
	studio_session_path(app->sess.dir, SESSION_TEMP, "playground.pnessave", out, out_size);
}

static void save_playground(app_state_t *app)
{
	if(app->emu_active && app->sess.dir[0])
	{
		char state[1400];
		playground_path(app, state, sizeof(state));
		emu_view_save_state(&app->emu, state);
	}
}

// Kept while it is of the selected ROM: the play setup and the Playground are the same console.
static bool ensure_game(app_state_t *app, bool start_paused)
{
	if(app->emu_active && (0 == strcmp(app->emu.consoles[0].session.rom_id, app->rom_id)))
	{
		return true;
	}

	stop_emu(app);
	app->picking_state = false;
	// Its save states and its bookmarks are the session's.
	studio_session_make_dirs(app->sess.dir);
	bookmarks_dir(app, app->game_dir, sizeof(app->game_dir));
	session_dir = app->game_dir;
	char err[160] = { 0 };
	if(!emu_view_init_live(&app->emu, app->rom_path, true, NULL, -1, err, sizeof(err)))
	{
		snprintf(app->game_err, sizeof(app->game_err), "Emulator failed to load ROM: %s", err);
		return false;
	}
	emu_view_set_fonts(&app->emu, app->tr.font_reg, app->tr.font_bold);
	emu_view_init_textures(&app->emu);
	app->emu_active = true;
	app->game_err[0] = 0;

	// Where the game was when the session was left, exactly, and waiting.
	char state[1400];
	playground_path(app, state, sizeof(state));
	const bool back = plat_file_exists(state) && emu_view_load_state(&app->emu, state);
	if(start_paused || back)
	{
		emu_view_pause(&app->emu);
	}
	return true;
}

static bool game_on_screen(const app_state_t *app)
{
	return app->emu_active && ((SCREEN_PLAY == app->screen) || ((SCREEN_WORKSPACE == app->screen) && (TAB_PLAYGROUND == app->tab)));
}

// Off screen the game is paused, and stays paused until space, unless it is to keep running.
static void tick_game(app_state_t *app)
{
	const bool shown = game_on_screen(app);
	if(app->emu_active && !shown)
	{
		if(app->cfg.keep_game_running)
		{
			emu_view_update(&app->emu, false, false);
		}
		else if(app->game_shown)
		{
			emu_view_pause(&app->emu);
		}
	}
	if(shown && !app->game_shown)
	{
		load_bookmarks(app);
	}
	app->game_shown = shown;
}

static void ws_notice(app_state_t *app, const char *text)
{
	snprintf(app->ws_notice, sizeof(app->ws_notice), "%s", text);
	app->ws_notice_until_ms = plat_get_ms() + WS_NOTICE_MS;
}

// Starts the agent of app->sess in the workspace. With `resume` it carries on the conversation it had there, if
// it has one: a new session, and one whose agent never got as far as having one, start on the session's prompt.
static bool start_workspace(app_state_t *app, bool resume)
{
	stop_workspace(app);
	app->banner_err[0] = 0;
	app->ws_notice[0] = 0;

	const float bar_h = 30.0f;
	const Rectangle ws_rect = { 0.0f, bar_h, (float)GetScreenWidth(), (float)GetScreenHeight() - bar_h };
	int cols = 100, rows = 30;
	term_renderer_grid_size(&app->tr, ws_rect, &cols, &rows);

	if(!term_init(&app->term, cols, rows, on_term_reply, app))
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "Out of memory initializing terminal.");
		return false;
	}
	app->term_ready = true;

	// What a session shows is what is in its directory, where the MCP server writes it: looking there is all
	// that opening one again takes.
	studio_session_make_dirs(app->sess.dir);
	stats_view_free(&app->stats);
	stats_view_init(&app->stats, app->sess.dir);
	activity_view_shutdown(&app->activity);
	activity_view_init(&app->activity, app->sess.dir);
	if(plat_file_exists(app->stats.live_path))
	{
		// A search that was cut off with the session's last agent left its progress saying it still runs.
		static const char idle[] = "{\"active\":false}";
		plat_write_file_atomic(app->stats.live_path, idle, sizeof(idle) - 1);
	}
	// What is in a session when it is opened has been seen: its tabs say what comes after.
	activity_view_poll(&app->activity);
	stats_view_poll(&app->stats);
	activity_data_seen(&app->activity.data);
	stats_view_seen(&app->stats);

	const agent_info_t *agent = &app->agents[app->selected_agent];
	char resume_id[128] = { 0 };
	if(resume)
	{
		studio_session_native_id(&app->sess, resume_id, sizeof(resume_id));
	}
	app->resumed = (0 != resume_id[0]);
	if(!app->resumed && (AGENT_CLAUDE == agent->kind))
	{
		// Claude Code takes the id of a new conversation from whoever starts it. The others choose their own,
		// which the MCP server writes to the session's directory when the agent first calls a tool.
		studio_session_new_uuid(app->sess.native_id);
	}
	if(!studio_session_save(&app->sess))
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "Unable to write the session to %.180s", app->sess.dir);
		stop_workspace(app);
		return false;
	}

	// The command line the prompt goes on has its limits: a long goal is put in a file of the session, and named.
	char prompt[4096] = { 0 };
	if(!app->resumed)
	{
		char goal_file[1400];
		studio_session_path(app->sess.dir, SESSION_LOGS, "goal.md", goal_file, sizeof(goal_file));
		for(char *c = goal_file; *c; ++c)
		{
			*c = ('\\' == *c) ? '/' : *c;
		}
		agent_build_prompt(app->workflow, app->rom_rel, app->replay_rel, app->goal.text, agent_goal_file(app->goal.text, goal_file) ? goal_file : NULL,
			&app->bookmarks, prompt, sizeof(prompt));
	}

	const char *argv[32];
	char storage[32][512];
	const agent_launch_t launch = { .session_uuid = app->sess.native_id, .resume_id = resume_id };
	agent_build_argv(agent, app->repo_root, app->sess.model, app->launch_effort, prompt, &launch, argv, storage);
	chat_log_open(app, argv);

	// The agent's MCP server writes in the session's directory and nowhere else. What it learns about the ROM is
	// kept for every session of it.
	char env_stats[1152], env_live[1152], env_save[1320], env_act[1152], env_find[1152], env_media[1152], env_session[1320], env_data[1200];
	snprintf(env_stats, sizeof(env_stats), "PNES_TAS_STATS_FILE=%s", app->stats.stats_path);
	snprintf(env_live, sizeof(env_live), "PNES_TAS_LIVE_STATS=%s", app->stats.live_path);
	snprintf(env_save, sizeof(env_save), "PNES_TAS_SAVE=");
	bookmarks_dir(app, env_save + strlen(env_save), sizeof(env_save) - strlen(env_save));
	snprintf(env_act, sizeof(env_act), "PNES_TAS_ACTIVITY_FILE=%s", app->activity.data.activity_path);
	snprintf(env_find, sizeof(env_find), "PNES_TAS_FINDINGS_FILE=%s", app->activity.data.findings_path);
	snprintf(env_media, sizeof(env_media), "PNES_TAS_MEDIA_DIR=%s", app->activity.data.media_dir);
	snprintf(env_session, sizeof(env_session), "PNES_TAS_SESSION_DIR=%s", app->sess.dir);
	snprintf(env_data, sizeof(env_data), "PNES_TAS_DATA=%s", app->data_dir);
	const char *env_kv[] = {
		env_stats, env_live, env_save, env_act, env_find, env_media, env_session, env_data,
		"PNES_STUDIO_PLAYGROUND=1",
		"CLAUDE_CODE_DISABLE_AUTO_MEMORY=1",
		NULL
	};

	app->pty = plat_pty_spawn(argv, app->repo_root, env_kv, cols, rows);
	if(!app->pty)
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "Failed to launch %s (%s).", agent->display_name, agent->exe_name);
		stop_workspace(app);
		return false;
	}

	if(resume && !app->resumed)
	{
		ws_notice(app, "No saved conversation for this session: started a new one.");
	}
	app->launch_ms = plat_get_ms();
	app->typed_to = false;
	app->warm = ((AGENT_AGY == agent->kind) && (0 == prompt[0])) ? WARM_WAIT : WARM_NONE;
	app->warm_ms = app->launch_ms;
	app->sess_open = true;
	app->pty_alive = true;
	app->pty_exit_code = 0;
	const bool playground = (WORKFLOW_PLAYGROUND == app->workflow);
	app->tab = playground ? TAB_PLAYGROUND : TAB_RESEARCH;
	app->confirm_close = false;
	app->screen = SCREEN_WORKSPACE;

	// Without a game the Playground says why: the session is still worth having. Where it is what the session
	// is for, it is what is shown, and it runs.
	ensure_game(app, !playground && !app->cfg.keep_game_running);
	return true;
}

static void refresh_sessions(app_state_t *app)
{
	free(app->sessions);
	app->num_sessions = studio_session_list(app->sessions_root, &app->sessions);
	if(app->sess_cursor > app->num_sessions)
	{
		app->sess_cursor = app->num_sessions;
	}
}

// Leaves the session that is being set up. With bookmarks it stays in the list, to be carried on with: they are
// someone's work. Without any there is nothing in it.
static void leave_draft(app_state_t *app)
{
	if(!app->draft)
	{
		return;
	}
	app->draft = false;
	load_bookmarks(app);
	if(app->bookmarks.count > 0)
	{
		save_playground(app);
		stop_emu(app);
		snprintf(app->sess.goal, sizeof(app->sess.goal), "%s", app->goal.text);
		studio_session_save(&app->sess);
	}
	else
	{
		stop_emu(app);
		studio_session_delete(&app->sess);
	}
	memset(&app->sess, 0, sizeof(app->sess));
	app->bookmarks.count = 0;
}

static void goto_sessions(app_state_t *app)
{
	leave_draft(app);
	refresh_sessions(app);
	app->confirm_delete = false;
	app->screen = SCREEN_SESSIONS;
}

// The agent ended, as it does when Ctrl+C is pressed once too often: it is started again in the session that
// is open, to carry on the chat it had. One that had none starts on the session's prompt, and says so.
static void resume_chat(app_state_t *app)
{
	if(start_workspace(app, true))
	{
		app->tab = TAB_RESEARCH;
		return;
	}
	app->sess_open = false;
	goto_sessions(app);
}

// Ends the agent, and with it everything it had running. The session stays as it is in its directory.
static void close_session(app_state_t *app)
{
	stop_workspace(app);
	if(app->sess_open)
	{
		save_playground(app);
		studio_session_save(&app->sess);
		app->sess_open = false;
	}
}

// Back to the list from the workspace, with the session that was open as the one to open again: it is the most
// recently used, which is the first.
static void close_to_sessions(app_state_t *app)
{
	close_session(app);
	stop_emu(app);
	app->banner_err[0] = 0;
	goto_sessions(app);
	app->sess_cursor = (app->num_sessions > 0) ? 1 : 0;
}

static void end_agent(void *pty)
{
	plat_pty_close((plat_pty_t *)pty);
}

// Closing a session ends its agent, and everything the agent started: it is asked to go, and given a moment to
// (plat_pty_close). That is waited for on a thread, with the window saying so: the rest follows when it is over.
static void begin_close(app_state_t *app)
{
	app->confirm_close = false;
	if(app->pty && (NULL != (app->closing = plat_task_start(end_agent, app->pty))))
	{
		app->pty = NULL;
		app->pty_alive = false;
	}
	// What the Activity tab is in the middle of making is waited for too: it is not taken from under it.
	if(app->closing || activity_view_busy(&app->activity))
	{
		app->screen = SCREEN_CLOSING;
		return;
	}
	close_to_sessions(app);
}

// What the screens up to here chose, as the session's.
static void fill_session(const app_state_t *app, studio_session_t *s)
{
	snprintf(s->name, sizeof(s->name), "%s", app->new_name.text);
	snprintf(s->agent, sizeof(s->agent), "%s", app->agents[app->selected_agent].id);
	snprintf(s->model, sizeof(s->model), "%s", app->launch_model);
	snprintf(s->effort, sizeof(s->effort), "%s", app->launch_effort);
	snprintf(s->effort_name, sizeof(s->effort_name), "%s", app->launch_effort_name);
	s->workflow = app->workflow;
	snprintf(s->rom_path, sizeof(s->rom_path), "%s", app->rom_path);
	snprintf(s->rom_rel, sizeof(s->rom_rel), "%s", app->rom_rel);
	snprintf(s->rom_id, sizeof(s->rom_id), "%s", app->rom_id);
	if(WORKFLOW_IMPROVE == app->workflow)
	{
		snprintf(s->replay_path, sizeof(s->replay_path), "%s", app->replay_path);
		snprintf(s->replay_rel, sizeof(s->replay_rel), "%s", app->replay_rel);
	}
	snprintf(s->goal, sizeof(s->goal), "%s", app->goal.text);
}

// The session of a search, made as soon as its ROM is known: a new one, with a game of its own and no bookmarks.
static bool begin_draft(app_state_t *app)
{
	leave_draft(app);
	stop_emu(app);

	studio_session_t *s = &app->sess;
	memset(s, 0, sizeof(*s));
	fill_session(app, s);
	s->setup = true;
	if(!studio_session_create(app->sessions_root, s))
	{
		memset(s, 0, sizeof(*s));
		snprintf(app->banner_err, sizeof(app->banner_err), "Unable to create a session in %.180s", app->sessions_root);
		return false;
	}
	app->draft = true;
	load_bookmarks(app);
	return true;
}

// The agent started on what the screens up to here chose: in the session that was being set up, or in a new one.
static bool launch_new_session(app_state_t *app)
{
	studio_session_t *s = &app->sess;
	const bool was_draft = app->draft;
	if(!was_draft)
	{
		memset(s, 0, sizeof(*s));
	}
	fill_session(app, s);
	s->setup = false;
	if(!was_draft && !studio_session_create(app->sessions_root, s))
	{
		memset(s, 0, sizeof(*s));
		snprintf(app->banner_err, sizeof(app->banner_err), "Unable to create a session in %.180s", app->sessions_root);
		return false;
	}
	if(!start_workspace(app, false))
	{
		char err[sizeof(app->banner_err)];
		snprintf(err, sizeof(err), "%s", app->banner_err);
		if(was_draft)
		{
			// Its bookmarks are still there: it goes on being set up.
			s->setup = true;
			studio_session_save(s);
		}
		else
		{
			studio_session_delete(s); // nothing ever ran in it
			memset(s, 0, sizeof(*s));
		}
		snprintf(app->banner_err, sizeof(app->banner_err), "%s", err);
		return false;
	}
	app->draft = false;
	return true;
}

// Puts the agent's configuration in place and makes it the one to launch. False, with the reason in
// banner_err, for one that is not installed.
static bool install_agent(app_state_t *app, int idx)
{
	if(!app->agents[idx].found)
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "%s (%s) is not installed or not on PATH.",
			app->agents[idx].display_name, app->agents[idx].exe_name);
		return false;
	}
	char err[200] = { 0 };
	if(!agent_install(app->repo_root, app->agents[idx].kind, err, sizeof(err)))
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "Install failed: %s", err);
		return false;
	}
	app->selected_agent = app->agents[idx].kind;
	app->agent_installed = true;
	app->banner_err[0] = 0;
	return true;
}

// Opens a saved session: its agent with its conversation, and its activity, findings and statistics.
static bool resume_session(app_state_t *app, const studio_session_t *picked)
{
	agent_kind_t kind;
	if(!agent_parse_id(picked->agent, &kind))
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "This session is for an agent studio does not know: '%.32s'.", picked->agent);
		return false;
	}
	if(!plat_file_exists(picked->rom_path))
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "The session's ROM is gone: %.200s", picked->rom_path);
		return false;
	}
	if(picked->replay_path[0] && !plat_file_exists(picked->replay_path))
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "The session's movie is gone: %.200s", picked->replay_path);
		return false;
	}
	if(!install_agent(app, (int)kind))
	{
		return false;
	}

	stop_emu(app);
	app->sess = *picked;
	app->workflow = picked->workflow;
	text_edit_set(&app->new_name, picked->name);
	snprintf(app->launch_model, sizeof(app->launch_model), "%s", picked->model);
	app->launch_effort[0] = 0;
	app->launch_effort_name[0] = 0;
	snprintf(app->rom_path, sizeof(app->rom_path), "%s", picked->rom_path);
	snprintf(app->rom_rel, sizeof(app->rom_rel), "%s", picked->rom_rel);
	snprintf(app->rom_id, sizeof(app->rom_id), "%s", picked->rom_id);
	if(0 == app->rom_id[0])
	{
		session_rom_id(app->rom_path, app->rom_id); // a session of before its bookmarks were its own
	}
	snprintf(app->replay_path, sizeof(app->replay_path), "%s", picked->replay_path);
	snprintf(app->replay_rel, sizeof(app->replay_rel), "%s", picked->replay_rel);
	text_edit_set(&app->goal, picked->goal);
	// For the prompt, should the agent have to start over.
	load_bookmarks(app);

	if(picked->setup && (WORKFLOW_SEARCH == picked->workflow))
	{
		// No agent was started on it yet: back to its bookmarks, with what it is to be started with.
		snprintf(app->launch_effort, sizeof(app->launch_effort), "%s", picked->effort);
		snprintf(app->launch_effort_name, sizeof(app->launch_effort_name), "%s", picked->effort_name);
		app->draft = true;
		app->bm_cursor = 0;
		app->bm_scroll = 0;
		app->banner_err[0] = 0;
		app->screen = SCREEN_BOOKMARKS;
		return true;
	}
	return start_workspace(app, true);
}

static void draw_tui_topbar(const app_state_t *app, const char *crumb)
{
	const float w = (float)GetScreenWidth();
	DrawRectangle(0, 0, (int)w, 30, TUI_BAR_BG);
	tui_hline(0.0f, 30.0f, w, TUI_BORDER);

	tui_badge(8.0f, 5.0f, "PNES-STUDIO", TUI_CYAN, TUI_BAR_BG, app->tr.font_bold);
	DrawTextEx(app->tr.font_bold, crumb, (Vector2){ 126.0f, 8.0f }, 14.0f, 0.0f, TUI_TEXT);

	if(app->agent_installed)
	{
		char tag[224];
		if(app->launch_model[0] && app->launch_effort[0])
		{
			snprintf(tag, sizeof(tag), "AGENT: %.32s (%.64s / %.24s)", app->agents[app->selected_agent].display_name, app->launch_model, app->launch_effort);
		}
		else if(app->launch_model[0])
		{
			snprintf(tag, sizeof(tag), "AGENT: %.32s (%.64s)", app->agents[app->selected_agent].display_name, app->launch_model);
		}
		else if(app->launch_effort[0])
		{
			snprintf(tag, sizeof(tag), "AGENT: %.32s (effort: %.24s)", app->agents[app->selected_agent].display_name, app->launch_effort);
		}
		else
		{
			snprintf(tag, sizeof(tag), "AGENT: %.32s", app->agents[app->selected_agent].display_name);
		}
		const Vector2 sz = MeasureTextEx(app->tr.font_bold, tag, 13.0f, 0.0f);
		tui_badge(w - sz.x - 24.0f, 5.0f, tag, TUI_SEL_BG, TUI_GREEN, app->tr.font_bold);
	}
}

// The name of the program in blocks, five rows high, in the colours of its icon: the two upper rows turquoise,
// the three lower ones pink. A block is one colour: nothing in it is finer than it is.
#define BANNER_COLS		49
#define BANNER_ROWS		5
#define BANNER_BLOCK	12

static const char banner_rows[BANNER_ROWS][BANNER_COLS + 1] = {
	"#### #   # #### ####    #### ### #  # ###  # ####",
	"#  # ##  # #    #       #     #  #  # #  # # #  #",
	"#### # # # ###  ####    ####  #  #  # #  # # #  #",
	"#    #  ## #       #       #  #  #  # #  # # #  #",
	"#    #   # #### ####    ####  #  #### ###  # ####"
};

static Color mix_color(Color a, Color b, float t)
{
	return (Color){
		(unsigned char)((float)a.r + (((float)b.r - (float)a.r) * t)),
		(unsigned char)((float)a.g + (((float)b.g - (float)a.g) * t)),
		(unsigned char)((float)a.b + (((float)b.b - (float)a.b) * t)),
		255
	};
}

// The colour of a block. Each row has its own, lighter above and deeper below, which drifts between two of a
// kind in a wave along the name. Now and then a glint runs across, leaning, and whitens what it is over.
static Color banner_color(int col, int row, double t)
{
	static const Color shades[BANNER_ROWS][2] = {
		{ { 96, 248, 240, 255 }, { 80, 255, 216, 255 } },
		{ { 0, 206, 220, 255 }, { 0, 232, 192, 255 } },
		{ { 255, 64, 160, 255 }, { 255, 100, 186, 255 } },
		{ { 244, 24, 132, 255 }, { 255, 56, 160, 255 } },
		{ { 200, 8, 104, 255 }, { 222, 26, 140, 255 } }
	};
	const Color white = { 255, 255, 255, 255 };
	const float wave = 0.5f + (0.5f * sinf(((float)col * 0.33f) - ((float)t * 1.7f) + ((row >= 2) ? 2.1f : 0.0f)));
	const float run = sinf((((float)col + ((float)row * 0.8f)) * 0.14f) - ((float)t * 1.25f));
	const float glint = (run > 0.93f) ? (((run - 0.93f) / 0.07f) * 0.7f) : 0.0f;
	return mix_color(mix_color(shades[row][0], shades[row][1], wave), white, glint);
}

static float draw_ascii_banner(const app_state_t *app, float y)
{
	const double t = GetTime();
	for(int row = 0; row < BANNER_ROWS; ++row)
	{
		for(int col = 0; col < BANNER_COLS; ++col)
		{
			if('#' == banner_rows[row][col])
			{
				DrawRectangle(24 + (col * BANNER_BLOCK), (int)y + (row * BANNER_BLOCK), BANNER_BLOCK, BANNER_BLOCK, banner_color(col, row, t));
			}
		}
	}
	const float below = y + (float)(BANNER_ROWS * BANNER_BLOCK);
	DrawTextEx(app->tr.font_reg, "AI-assisted NES glitch hunting & TAS workbench", (Vector2){ 24.0f, below + 10.0f }, 13.5f, 0.0f, TUI_MUTED);
	return below + 36.0f;
}

static float draw_error_box(const app_state_t *app, float y)
{
	if(0 == app->banner_err[0])
	{
		return y;
	}
	const Rectangle r = { 24.0f, y, (float)GetScreenWidth() - 48.0f, 38.0f };
	tui_box(r, "ERROR", NULL, TUI_RED, TUI_RED, (Color){ 46, 18, 28, 255 }, app->tr.font_bold);
	DrawTextEx(app->tr.font_bold, app->banner_err, (Vector2){ r.x + 14.0f, r.y + 12.0f }, 13.5f, 0.0f, TUI_RED);
	return y + 50.0f;
}

static void apply_model_selection(app_state_t *app, int m_idx, int e_idx, bool save_cfg)
{
	models_resolve_launch(&app->models, m_idx, e_idx,
		app->launch_model, sizeof(app->launch_model),
		app->launch_effort, sizeof(app->launch_effort),
		app->launch_effort_name, sizeof(app->launch_effort_name));
	if(save_cfg && ((int)app->selected_agent >= 0) && ((int)app->selected_agent < AGENT_COUNT))
	{
		snprintf(app->cfg.agent_model[app->selected_agent], sizeof(app->cfg.agent_model[app->selected_agent]), "%s", app->launch_model);
		snprintf(app->cfg.agent_effort[app->selected_agent], sizeof(app->cfg.agent_effort[app->selected_agent]), "%s", app->launch_effort_name);
		config_save(&app->cfg);
	}
}

static void enter_model_screen(app_state_t *app, bool force_reload)
{
	const agent_kind_t k = app->selected_agent;
	if(force_reload || !app->models.loaded || (app->models.agent != k))
	{
		models_begin_load(&app->models, &app->agents[k], app->repo_root);
	}
	if(app->models.loaded)
	{
		models_find_selection(&app->models, app->cfg.agent_model[k], app->cfg.agent_effort[k], &app->model_cursor, &app->effort_cursor);
		apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
	}
	app->model_scroll = 0;
	app->banner_err[0] = 0;
	app->screen = SCREEN_MODEL;
}

static void select_agent_now(app_state_t *app, int idx)
{
	if((idx < 0) || (idx >= AGENT_COUNT) || !install_agent(app, idx))
	{
		return;
	}
	snprintf(app->cfg.default_agent, sizeof(app->cfg.default_agent), "%s", app->agents[idx].id);
	config_save(&app->cfg);
	app->mode_cursor = 0;
	enter_model_screen(app, false);
}

// One line of a session's goal: its line breaks as spaces.
static text_field_style_t field_style(const app_state_t *app, float size)
{
	return (text_field_style_t){ app->tr.font_reg, size, TUI_BRIGHT, TUI_TEXT_SEL, TUI_CYAN };
}

static void one_line(const char *src, char *out, size_t cap)
{
	size_t n = 0;
	for(const char *p = src; *p && ((n + 1) < cap); ++p)
	{
		out[n++] = (('\n' == *p) || ('\t' == *p)) ? ' ' : *p;
	}
	out[n] = 0;
}

static void screen_sessions(app_state_t *app)
{
	draw_tui_topbar(app, "/ sessions");
	float y = draw_ascii_banner(app, 44.0f);
	y = draw_error_box(app, y);

	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();
	const int rows = app->num_sessions + 1;
	const bool modal = app->confirm_delete || app->naming_session;
	int open_row = -1;
	int delete_row = -1;

	if(!modal)
	{
		if(tui_key_repeat(KEY_DOWN, &app->nav_repeat_ms) && ((app->sess_cursor + 1) < rows))
		{
			++app->sess_cursor;
		}
		else if(tui_key_repeat(KEY_UP, &app->nav_repeat_ms) && (app->sess_cursor > 0))
		{
			--app->sess_cursor;
		}
		if(IsKeyPressed(KEY_ENTER))
		{
			open_row = app->sess_cursor;
		}
		else if(IsKeyPressed(KEY_N))
		{
			open_row = 0;
		}
		else if((IsKeyPressed(KEY_D) || IsKeyPressed(KEY_DELETE)) && (app->sess_cursor > 0))
		{
			delete_row = app->sess_cursor;
		}
	}

	const Rectangle panel = { 20.0f, y, w - 40.0f, h - y - TUI_FOOTER_H - 14.0f };
	char right_t[64];
	snprintf(right_t, sizeof(right_t), "%d saved session%s", app->num_sessions, (1 == app->num_sessions) ? "" : "s");
	tui_box(panel, "SESSIONS", right_t, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	const Rectangle list_r = { panel.x + 12.0f, panel.y + 22.0f, panel.width - 24.0f, panel.height - 34.0f };
	DrawRectangleRec(list_r, TUI_BG);
	DrawRectangleLines((int)list_r.x, (int)list_r.y, (int)list_r.width, (int)list_r.height, TUI_BORDER);

	const float row_h = 46.0f;
	int vis = (int)(list_r.height / row_h);
	if(vis < 1) vis = 1;
	if(!modal && CheckCollisionPointRec(GetMousePosition(), list_r))
	{
		const float wh = GetMouseWheelMove();
		if(0.0f != wh) app->sess_scroll -= (wh > 0.0f) ? 2 : -2;
	}
	else
	{
		if(app->sess_cursor < app->sess_scroll) app->sess_scroll = app->sess_cursor;
		if(app->sess_cursor >= (app->sess_scroll + vis)) app->sess_scroll = app->sess_cursor - vis + 1;
	}
	const int max_sc = (rows > vis) ? (rows - vis) : 0;
	if(app->sess_scroll > max_sc) app->sess_scroll = max_sc;
	if(app->sess_scroll < 0) app->sess_scroll = 0;

	BeginScissorMode((int)list_r.x + 1, (int)list_r.y + 1, (int)list_r.width - 2, (int)list_r.height - 2);
	const Vector2 mp = GetMousePosition();
	for(int i = app->sess_scroll; (i < rows) && ((i - app->sess_scroll) < vis); ++i)
	{
		const Rectangle row = { list_r.x + 2.0f, list_r.y + 2.0f + ((float)(i - app->sess_scroll) * row_h), list_r.width - 4.0f, row_h - 2.0f };
		const bool hov = !modal && CheckCollisionPointRec(mp, row);
		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			app->sess_cursor = i;
		}
		const bool sel = (i == app->sess_cursor);
		const Color row_bg = sel ? TUI_SEL_BG : (hov ? TUI_HOV_BG : ((0 == (i & 1)) ? TUI_PANEL : TUI_BG));
		DrawRectangleRec(row, row_bg);

		if(0 == i)
		{
			DrawTextEx(app->tr.font_bold, sel ? "> + New Session" : "  + New Session", (Vector2){ row.x + 6.0f, row.y + 5.0f }, 14.5f, 0.0f, sel ? TUI_GREEN : TUI_TEXT);
			DrawTextEx(app->tr.font_reg, "    name it, then choose an agent, a workflow and a ROM", (Vector2){ row.x + 6.0f, row.y + 24.0f }, 12.5f, 0.0f, TUI_MUTED);
			if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
			{
				open_row = 0;
			}
			continue;
		}

		const studio_session_t *ss = app->sessions + (i - 1);
		agent_kind_t kind;
		const agent_info_t *agent = agent_parse_id(ss->agent, &kind) ? (app->agents + kind) : NULL;
		const bool usable = agent && agent->found;

		// By its name. One that was not given a name goes by its ROM.
		char head[140];
		snprintf(head, sizeof(head), "%s %.120s", sel ? ">" : " ", ss->name[0] ? ss->name : path_basename(ss->rom_path));
		DrawTextEx(sel ? app->tr.font_bold : app->tr.font_reg, head, (Vector2){ row.x + 6.0f, row.y + 5.0f }, 14.0f, 0.0f, usable ? (sel ? TUI_BRIGHT : TUI_TEXT) : TUI_MUTED);

		static const char *const kinds[] = { "SEARCH", "IMPROVE", "PLAY" };
		char what[300], sub[480];
		if(WORKFLOW_PLAYGROUND == ss->workflow)
		{
			snprintf(what, sizeof(what), "the game and the agent: nothing was asked of it to begin with");
		}
		else if(WORKFLOW_IMPROVE == ss->workflow)
		{
			if(ss->goal[0])
			{
				char goal[200];
				one_line(ss->goal, goal, sizeof(goal));
				snprintf(what, sizeof(what), "movie %.80s: %s", path_basename(ss->replay_path), goal);
			}
			else
			{
				snprintf(what, sizeof(what), "movie %.200s", path_basename(ss->replay_path));
			}
		}
		else if(ss->setup && !ss->goal[0])
		{
			snprintf(what, sizeof(what), "being set up: no agent was started on it yet");
		}
		else
		{
			one_line(ss->goal[0] ? ss->goal : "(no goal given)", what, sizeof(what));
		}
		snprintf(sub, sizeof(sub), "    %-16.16s  %-13.13s %-8s %.48s  -  %s", ss->updated[0] ? ss->updated : ss->created,
			agent ? agent->display_name : ss->agent, kinds[ss->workflow], path_basename(ss->rom_path), what);
		DrawTextEx(app->tr.font_reg, sub, (Vector2){ row.x + 6.0f, row.y + 24.0f }, 12.5f, 0.0f, (usable && (ss->goal[0] || ss->replay_path[0])) ? TUI_TEAL : TUI_MUTED);

		const Rectangle xbtn = { row.x + row.width - 80.0f, row.y + 9.0f, 72.0f, 26.0f };
		DrawRectangle((int)(xbtn.x - 110.0f), (int)row.y, (int)(row.width - (xbtn.x - 110.0f - row.x)), (int)row.height, row_bg);
		if(ss->setup)
		{
			tui_badge(xbtn.x - 100.0f, row.y + 12.0f, "SETUP", TUI_PANEL, TUI_AMBER, app->tr.font_bold);
		}
		else if(ss->has_findings)
		{
			tui_badge(xbtn.x - 100.0f, row.y + 12.0f, "FINDINGS", (Color){ 18, 62, 46, 255 }, TUI_GREEN, app->tr.font_bold);
		}
		if(tui_action(xbtn, "D", "Del", app->tr.font_reg, app->tr.font_bold, TUI_RED, false, !modal))
		{
			delete_row = i;
		}
		else if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			open_row = i;
		}
	}
	EndScissorMode();

	if(delete_row > 0)
	{
		app->sess_cursor = delete_row;
		app->confirm_delete = true;
	}
	else if(0 == open_row)
	{
		// The key that asked for it is not the first letter of its name.
		app->banner_err[0] = 0;
		app->naming_session = true;
		text_edit_set(&app->new_name, "");
		while(GetCharPressed())
		{
		}
		return;
	}
	else if(open_row > 0)
	{
		resume_session(app, app->sessions + (open_row - 1));
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Up/Down", "Navigate" },
		{ "Enter", "Open / Resume" },
		{ "N", "New Session" },
		{ "D", "Delete" }
	};
	tui_footer(hints, 4, app->tr.font_reg, app->tr.font_bold);

	if(app->confirm_delete && (app->sess_cursor > 0) && (app->sess_cursor <= app->num_sessions))
	{
		const studio_session_t *ss = app->sessions + (app->sess_cursor - 1);
		DrawRectangle(0, 0, (int)w, (int)h, (Color){ 6, 8, 12, 190 });
		const float mw = 580.0f, mh = 166.0f;
		const Rectangle mr = { (w - mw) * 0.5f, (h - mh) * 0.5f, mw, mh };
		tui_box(mr, "DELETE SESSION?", "confirm", TUI_RED, TUI_RED, TUI_PANEL, app->tr.font_bold);

		char line[200];
		if(ss->name[0])
		{
			snprintf(line, sizeof(line), "%.60s", ss->name);
		}
		else
		{
			snprintf(line, sizeof(line), "%.19s  %.60s", ss->created, path_basename(ss->rom_path));
		}
		DrawTextEx(app->tr.font_bold, line, (Vector2){ mr.x + 20.0f, mr.y + 30.0f }, 14.5f, 0.0f, TUI_BRIGHT);
		DrawTextEx(app->tr.font_reg, "Its activity, findings, movies, statistics and chat logs are removed.", (Vector2){ mr.x + 20.0f, mr.y + 56.0f }, 13.5f, 0.0f, TUI_MUTED);
		DrawTextEx(app->tr.font_reg, "Results saved to results/ and the agent's own history are kept.", (Vector2){ mr.x + 20.0f, mr.y + 76.0f }, 13.5f, 0.0f, TUI_MUTED);

		const bool do_delete = IsKeyPressed(KEY_Y) || IsKeyPressed(KEY_ENTER)
			|| tui_action((Rectangle){ mr.x + 20.0f, mr.y + mh - 52.0f, 236.0f, 36.0f }, "Y/Enter", "Delete Session", app->tr.font_reg, app->tr.font_bold, TUI_RED, true, true);
		const bool do_cancel = !do_delete && (IsKeyPressed(KEY_N) || IsKeyPressed(KEY_ESCAPE)
			|| tui_action((Rectangle){ mr.x + mw - 236.0f, mr.y + mh - 52.0f, 216.0f, 36.0f }, "N/Esc", "Keep It", app->tr.font_reg, app->tr.font_bold, TUI_CYAN, false, true));
		if(do_delete)
		{
			if(!studio_session_delete(ss))
			{
				snprintf(app->banner_err, sizeof(app->banner_err), "Unable to delete %.200s", ss->dir);
			}
			refresh_sessions(app);
			app->confirm_delete = false;
		}
		else if(do_cancel)
		{
			app->confirm_delete = false;
		}
	}
	else
	{
		app->confirm_delete = false;
	}

	if(app->naming_session)
	{
		DrawRectangle(0, 0, (int)w, (int)h, (Color){ 6, 8, 12, 190 });
		const float mw = 640.0f, mh = 178.0f;
		const Rectangle mr = { (w - mw) * 0.5f, (h - mh) * 0.5f, mw, mh };
		tui_box(mr, "NEW SESSION", "name", TUI_CYAN, TUI_CYAN, TUI_PANEL, app->tr.font_bold);
		DrawTextEx(app->tr.font_bold, "What is this session to be called?", (Vector2){ mr.x + 20.0f, mr.y + 28.0f }, 14.5f, 0.0f, TUI_BRIGHT);
		DrawTextEx(app->tr.font_reg, "It is listed under its name. Without one it goes by its ROM.", (Vector2){ mr.x + 20.0f, mr.y + 50.0f }, 13.0f, 0.0f, TUI_MUTED);

		const Rectangle edit_r = { mr.x + 20.0f, mr.y + 76.0f, mw - 40.0f, 34.0f };
		const Rectangle text_r = { edit_r.x + 10.0f, edit_r.y + 2.0f, edit_r.width - 20.0f, edit_r.height - 4.0f };
		const text_field_style_t st = field_style(app, 15.0f);
		text_field_keys(&app->new_name, &st);
		text_field_mouse(&app->new_name, text_r, &st);
		DrawRectangleRec(edit_r, TUI_BG);
		DrawRectangleLines((int)edit_r.x, (int)edit_r.y, (int)edit_r.width, (int)edit_r.height, TUI_CYAN);
		text_field_draw(&app->new_name, text_r, &st, true);

		const bool do_cancel = IsKeyPressed(KEY_ESCAPE)
			|| tui_action((Rectangle){ mr.x + 20.0f, mr.y + mh - 52.0f, 170.0f, 36.0f }, "Esc", "Cancel", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, true);
		const bool do_go = !do_cancel && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)
			|| tui_action((Rectangle){ mr.x + mw - 236.0f, mr.y + mh - 52.0f, 216.0f, 36.0f }, "Enter", "Continue ->", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, true, true));
		if(do_cancel)
		{
			app->naming_session = false;
		}
		else if(do_go)
		{
			// Called what was typed, less the spaces after it.
			char name[TEXT_EDIT_CAP];
			size_t n = strlen(app->new_name.text);
			memcpy(name, app->new_name.text, n + 1);
			while((n > 0) && (' ' == name[n - 1]))
			{
				name[--n] = 0;
			}
			text_edit_set(&app->new_name, name);
			app->naming_session = false;
			app->screen = SCREEN_AGENT;
		}
	}
}

static void screen_agent(app_state_t *app)
{
	draw_tui_topbar(app, "/ select-agent");
	float y = draw_ascii_banner(app, 44.0f);
	y = draw_error_box(app, y);

	if(IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_J))
	{
		app->agent_cursor = (app->agent_cursor + 1) % AGENT_COUNT;
	}
	else if(IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_K))
	{
		app->agent_cursor = (app->agent_cursor + AGENT_COUNT - 1) % AGENT_COUNT;
	}
	else if(IsKeyPressed(KEY_ONE)) { app->agent_cursor = 0; select_agent_now(app, 0); return; }
	else if(IsKeyPressed(KEY_TWO)) { app->agent_cursor = 1; select_agent_now(app, 1); return; }
	else if(IsKeyPressed(KEY_R)) { agent_detect_all(app->agents); }
	else if(IsKeyPressed(KEY_ENTER)) { select_agent_now(app, app->agent_cursor); return; }
	else if(IsKeyPressed(KEY_ESCAPE)) { app->banner_err[0] = 0; goto_sessions(app); return; }

	const float w = (float)GetScreenWidth() - 48.0f;
	const Rectangle list_box = { 24.0f, y, w, 34.0f + ((float)AGENT_COUNT * 48.0f) };
	tui_box(list_box, "SELECT CODING AGENT", "clean isolated launch (no global memory/config)", TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	const Vector2 mp = GetMousePosition();
	int clicked = -1;
	for(int i = 0; i < AGENT_COUNT; ++i)
	{
		const agent_info_t *a = app->agents + i;
		const Rectangle row = { list_box.x + 10.0f, list_box.y + 22.0f + ((float)i * 48.0f), list_box.width - 20.0f, 42.0f };
		const bool hov = CheckCollisionPointRec(mp, row);
		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			app->agent_cursor = i;
		}
		const bool sel = (i == app->agent_cursor);

		DrawRectangleRec(row, sel ? TUI_SEL_BG : (hov ? TUI_HOV_BG : TUI_BG));
		DrawRectangleLines((int)row.x, (int)row.y, (int)row.width, (int)row.height, sel ? (a->found ? TUI_CYAN : TUI_AMBER) : TUI_BORDER);

		char name_col[64];
		snprintf(name_col, sizeof(name_col), "%s [%d] %-16s", sel ? ">" : " ", i + 1, a->display_name);
		DrawTextEx(sel ? app->tr.font_bold : app->tr.font_reg, name_col, (Vector2){ row.x + 10.0f, row.y + 13.0f }, 15.0f, 0.0f, a->found ? (sel ? TUI_BRIGHT : TUI_TEXT) : TUI_MUTED);

		if(a->found)
		{
			tui_badge(row.x + 250.0f, row.y + 11.0f, "READY", (Color){ 18, 62, 46, 255 }, TUI_GREEN, app->tr.font_bold);
			DrawTextEx(app->tr.font_reg, a->exe_path, (Vector2){ row.x + 324.0f, row.y + 14.0f }, 13.0f, 0.0f, TUI_MUTED);
		}
		else
		{
			tui_badge(row.x + 250.0f, row.y + 11.0f, "MISSING", (Color){ 54, 28, 36, 255 }, TUI_RED, app->tr.font_bold);
			DrawTextEx(app->tr.font_reg, a->install_hint, (Vector2){ row.x + 338.0f, row.y + 14.0f }, 13.0f, 0.0f, TUI_MUTED);
		}

		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			clicked = i;
		}
	}
	if(clicked >= 0)
	{
		select_agent_now(app, clicked);
		return;
	}

	// Config & Install Preview panel
	y += list_box.height + 18.0f;
	const float det_h = app->cfg.last_dir[0] ? 124.0f : 98.0f;
	const Rectangle det_box = { 24.0f, y, w, det_h };
	const agent_info_t *cur = app->agents + app->agent_cursor;
	tui_box(det_box, "INSTALL & USER CONFIG", app->cfg.config_path, TUI_BORDER, TUI_TEAL, TUI_PANEL, app->tr.font_bold);

	const char *base_dst = (AGENT_CLAUDE == cur->kind) ? "CLAUDE.md" : "AGENTS.md";
	const char *skills_dst = (AGENT_CLAUDE == cur->kind) ? ".claude/skills/<skill>/SKILL.md" : ".agents/skills/<skill>/SKILL.md";
	const char *mcp_dst = (AGENT_CLAUDE == cur->kind) ? ".mcp.json" : ".agents/plugins/pnes/{plugin.json, mcp_config.json}";

	char l1[160], l2[160], l3[160];
	snprintf(l1, sizeof(l1), "Base Instructions : .no-agent-access/BASE.md   ->  %s", base_dst);
	snprintf(l2, sizeof(l2), "Skills & Shared   : .no-agent-access/skills/*  ->  %s", skills_dst);
	snprintf(l3, sizeof(l3), "MCP Descriptor    : .no-agent-access/mcp/*     ->  %s", mcp_dst);
	DrawTextEx(app->tr.font_reg, l1, (Vector2){ det_box.x + 16.0f, det_box.y + 20.0f }, 13.5f, 0.0f, TUI_TEXT);
	DrawTextEx(app->tr.font_reg, l2, (Vector2){ det_box.x + 16.0f, det_box.y + 42.0f }, 13.5f, 0.0f, TUI_TEXT);
	DrawTextEx(app->tr.font_reg, l3, (Vector2){ det_box.x + 16.0f, det_box.y + 64.0f }, 13.5f, 0.0f, TUI_TEXT);

	if(app->cfg.last_dir[0])
	{
		char ld[300];
		snprintf(ld, sizeof(ld), "Last Directory    : %.240s", app->cfg.last_dir);
		DrawTextEx(app->tr.font_reg, ld, (Vector2){ det_box.x + 16.0f, det_box.y + 94.0f }, 13.0f, 0.0f, TUI_MUTED);
	}

	const float ay = y + det_box.height + 16.0f;
	if(tui_action((Rectangle){ 24.0f, ay, 175.0f, 34.0f }, "R", "Rescan PATH", app->tr.font_reg, app->tr.font_bold, TUI_CYAN, false, true))
	{
		agent_detect_all(app->agents);
	}
	if(tui_action((Rectangle){ 212.0f, ay, 240.0f, 34.0f }, "Enter", "Install & Continue", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, true, cur->found))
	{
		select_agent_now(app, app->agent_cursor);
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Up/Down", "Navigate" },
		{ "Enter", "Install & Continue" },
		{ "1-3", "Quick Pick" },
		{ "R", "Rescan PATH" },
		{ "Esc", "Sessions" }
	};
	tui_footer(hints, 5, app->tr.font_reg, app->tr.font_bold);
}

// Another model is the one: its effort is what the effort was, where it has that, and its own where it has not.
static void change_model(app_state_t *app, int to)
{
	const model_option_t *was = app->models.items + app->model_cursor;
	const model_option_t *now = app->models.items + to;
	char effort[sizeof(was->efforts[0])] = { 0 };

	if((app->effort_cursor >= 0) && (app->effort_cursor < was->num_efforts))
	{
		snprintf(effort, sizeof(effort), "%s", was->efforts[app->effort_cursor]);
	}
	app->model_cursor = to;
	app->effort_cursor = now->default_effort;
	for(int e = 0; e < now->num_efforts; ++e)
	{
		if(0 == strcmp(effort, now->efforts[e]))
		{
			app->effort_cursor = e;
		}
	}
	apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
}

static void screen_model(app_state_t *app)
{
	draw_tui_topbar(app, "/ select-model");
	float y = draw_ascii_banner(app, 44.0f);
	y = draw_error_box(app, y);

	if(app->models.loading && models_poll_load(&app->models))
	{
		models_find_selection(&app->models, app->cfg.agent_model[app->selected_agent], app->cfg.agent_effort[app->selected_agent], &app->model_cursor, &app->effort_cursor);
		apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
	}

	const float w = (float)GetScreenWidth() - 48.0f;
	const float h = (float)GetScreenHeight();

	if(IsKeyPressed(KEY_ESCAPE))
	{
		app->banner_err[0] = 0;
		app->screen = SCREEN_AGENT;
		return;
	}

	if(app->models.loading)
	{
		static const char *const spin_chars[4] = { "|", "/", "-", "\\" };
		const char *sp = spin_chars[(plat_get_ms() / 110) & 3];
		const Rectangle lbox = { 24.0f, y, w, 120.0f };
		tui_box(lbox, "LOADING MODELS", app->models.source_note, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);
		char msg[160];
		snprintf(msg, sizeof(msg), "[%s] Fetching available models for %s...", sp, app->agents[app->selected_agent].display_name);
		DrawTextEx(app->tr.font_bold, msg, (Vector2){ lbox.x + 18.0f, lbox.y + 44.0f }, 15.0f, 0.0f, TUI_CYAN);
		DrawTextEx(app->tr.font_reg, "Press Esc to go back to agent selection.", (Vector2){ lbox.x + 18.0f, lbox.y + 74.0f }, 13.0f, 0.0f, TUI_MUTED);

		static const tui_hint_t lhints[] = {
			{ "Esc", "Change Agent" }
		};
		tui_footer(lhints, 1, app->tr.font_reg, app->tr.font_bold);
		return;
	}

	if(app->models.count <= 0)
	{
		models_find_selection(&app->models, NULL, NULL, &app->model_cursor, &app->effort_cursor);
	}
	if(app->model_cursor >= app->models.count) app->model_cursor = 0;
	model_option_t *cur_m = (app->models.count > 0) ? (app->models.items + app->model_cursor) : NULL;
	if(cur_m && ((app->effort_cursor < 0) || (app->effort_cursor >= cur_m->num_efforts)))
	{
		app->effort_cursor = cur_m->default_effort;
	}

	int model_to = -1;
	if(app->models.count > 0)
	{
		if(IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_J))
		{
			model_to = (app->model_cursor + 1) % app->models.count;
		}
		else if(IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_K))
		{
			model_to = (app->model_cursor + app->models.count - 1) % app->models.count;
		}
		else if(IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_H))
		{
			if(cur_m && (cur_m->num_efforts > 0))
			{
				app->effort_cursor = (app->effort_cursor + cur_m->num_efforts - 1) % cur_m->num_efforts;
				apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
			}
		}
		else if(IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_L))
		{
			if(cur_m && (cur_m->num_efforts > 0))
			{
				app->effort_cursor = (app->effort_cursor + 1) % cur_m->num_efforts;
				apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
			}
		}
		else if(IsKeyPressed(KEY_R))
		{
			enter_model_screen(app, true);
			return;
		}
		else if(IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))
		{
			apply_model_selection(app, app->model_cursor, app->effort_cursor, true);
			app->screen = SCREEN_MODE;
			return;
		}
		else
		{
			for(int k = 0; (k < 9) && (k < app->models.count); ++k)
			{
				if(IsKeyPressed(KEY_ONE + k))
				{
					model_to = k;
					break;
				}
			}
		}
	}

	const bool model_changed = (model_to >= 0);
	if(model_changed)
	{
		change_model(app, model_to);
		cur_m = app->models.items + app->model_cursor;
	}

	// Layout: Model list box + Effort box + Action buttons + Footer
	const float effort_h = 104.0f;
	const float act_h = 52.0f;
	float list_h = (h - y - effort_h - act_h - TUI_FOOTER_H - 36.0f);
	if(list_h < 150.0f) list_h = 150.0f;

	const Rectangle list_box = { 24.0f, y, w, list_h };
	tui_box(list_box, "SELECT MODEL", app->models.source_note, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	const float row_h = 36.0f;
	const float inner_y = list_box.y + 18.0f;
	const float inner_h = list_box.height - 26.0f;
	const int vis_rows = ((int)(inner_h / row_h) > 1) ? (int)(inner_h / row_h) : 1;

	if(CheckCollisionPointRec(GetMousePosition(), list_box))
	{
		const float wh = GetMouseWheelMove();
		if(wh > 0.0f) app->model_scroll -= 2;
		else if(wh < 0.0f) app->model_scroll += 2;
	}
	if(model_changed)
	{
		if(app->model_cursor < app->model_scroll) app->model_scroll = app->model_cursor;
		if(app->model_cursor >= (app->model_scroll + vis_rows)) app->model_scroll = app->model_cursor - vis_rows + 1;
	}
	const int max_sc = (app->models.count > vis_rows) ? (app->models.count - vis_rows) : 0;
	if(app->model_scroll < 0) app->model_scroll = 0;
	if(app->model_scroll > max_sc) app->model_scroll = max_sc;

	const Vector2 mp = GetMousePosition();
	BeginScissorMode((int)(list_box.x + 6.0f), (int)inner_y, (int)(list_box.width - 12.0f), (int)inner_h);
	for(int i = app->model_scroll; (i < app->models.count) && (i < (app->model_scroll + vis_rows + 1)); ++i)
	{
		const model_option_t *m = app->models.items + i;
		const Rectangle row = { list_box.x + 10.0f, inner_y + ((float)(i - app->model_scroll) * row_h), list_box.width - 28.0f, row_h - 4.0f };
		const bool hov = CheckCollisionPointRec(mp, list_box) && CheckCollisionPointRec(mp, row);
		// The mouse over a model shows it lit. A click makes it the one, and a click on the one it is goes on.
		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			if(i == app->model_cursor)
			{
				apply_model_selection(app, app->model_cursor, app->effort_cursor, true);
				EndScissorMode();
				app->screen = SCREEN_MODE;
				return;
			}
			change_model(app, i);
			cur_m = app->models.items + i;
		}

		const bool sel = (i == app->model_cursor);
		DrawRectangleRec(row, sel ? TUI_SEL_BG : (hov ? TUI_HOV_BG : TUI_BG));
		DrawRectangleLines((int)row.x, (int)row.y, (int)row.width, (int)row.height, sel ? TUI_CYAN : TUI_BORDER);

		char head[160];
		if(i < 9) snprintf(head, sizeof(head), "%s [%d] %s", sel ? ">" : " ", i + 1, m->label);
		else snprintf(head, sizeof(head), "%s     %s", sel ? ">" : " ", m->label);
		DrawTextEx(sel ? app->tr.font_bold : app->tr.font_reg, head, (Vector2){ row.x + 10.0f, row.y + 8.0f }, 14.5f, 0.0f, sel ? TUI_BRIGHT : TUI_TEXT);

		if(0 == i)
		{
			tui_badge(row.x + row.width - 78.0f, row.y + 6.0f, "BEST", (Color){ 18, 62, 46, 255 }, TUI_GREEN, app->tr.font_bold);
		}
		if(m->id[0])
		{
			const Vector2 isz = MeasureTextEx(app->tr.font_reg, m->id, 12.5f, 0.0f);
			const float ix = row.x + row.width - isz.x - ((0 == i) ? 92.0f : 12.0f);
			if(ix > (row.x + 280.0f))
			{
				DrawTextEx(app->tr.font_reg, m->id, (Vector2){ ix, row.y + 9.0f }, 12.5f, 0.0f, TUI_MUTED);
			}
		}
	}
	EndScissorMode();

	// Scrollbar for model list if overflowing
	if(max_sc > 0)
	{
		const float sb_x = list_box.x + list_box.width - 13.0f;
		const float th = ((inner_h * ((float)vis_rows / (float)app->models.count)) > 24.0f)
			? (inner_h * ((float)vis_rows / (float)app->models.count)) : 24.0f;
		const float ty = inner_y + ((inner_h - th) * ((float)app->model_scroll / (float)max_sc));
		DrawRectangle((int)sb_x, (int)ty, 7, (int)th, TUI_CYAN);
	}

	// Reasoning Effort selector box
	y += list_box.height + 16.0f;
	const Rectangle eff_box = { 24.0f, y, w, effort_h };
	tui_box(eff_box, "REASONING EFFORT", "Left/Right or click to pick", TUI_BORDER_HI, TUI_AMBER, TUI_PANEL, app->tr.font_bold);

	if(cur_m)
	{
		float px = eff_box.x + 14.0f;
		const float py = eff_box.y + 22.0f;
		for(int e = 0; e < cur_m->num_efforts; ++e)
		{
			const char *ename = cur_m->efforts[e][0] ? cur_m->efforts[e] : "default";
			const float pw = MeasureTextEx(app->tr.font_bold, ename, 14.0f, 0.0f).x + 28.0f;
			const Rectangle pr = { px, py, pw, 32.0f };
			const bool sel = (e == app->effort_cursor);
			const bool hov = CheckCollisionPointRec(mp, pr);
			DrawRectangleRec(pr, sel ? (Color){ 54, 42, 22, 255 } : (hov ? TUI_HOV_BG : TUI_BG));
			DrawRectangleLines((int)pr.x, (int)pr.y, (int)pr.width, (int)pr.height, sel ? TUI_AMBER : TUI_BORDER);
			DrawTextEx(sel ? app->tr.font_bold : app->tr.font_reg, ename, (Vector2){ pr.x + 14.0f, pr.y + 8.0f }, 14.0f, 0.0f, sel ? TUI_AMBER : TUI_TEXT);
			if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
			{
				app->effort_cursor = e;
				apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
			}
			px += pw + 10.0f;
		}

		// Live launch-flags preview
		char preview[256];
		char fm[128], fe[32], fen[32];
		models_resolve_launch(&app->models, app->model_cursor, app->effort_cursor, fm, sizeof(fm), fe, sizeof(fe), fen, sizeof(fen));
		if(fm[0] && fe[0])
		{
			snprintf(preview, sizeof(preview), "Launch flags:  --model %s  --effort %s", fm, fe);
		}
		else if(fm[0])
		{
			snprintf(preview, sizeof(preview), "Launch flags:  --model %s", fm);
		}
		else if(fe[0])
		{
			snprintf(preview, sizeof(preview), "Launch flags:  --effort %s", fe);
		}
		else
		{
			snprintf(preview, sizeof(preview), "Launch flags:  (CLI default model & effort)");
		}
		DrawTextEx(app->tr.font_reg, preview, (Vector2){ eff_box.x + 14.0f, eff_box.y + 70.0f }, 13.0f, 0.0f, TUI_TEAL);
	}

	// Bottom action buttons
	const float ay = y + eff_box.height + 16.0f;
	if(tui_action((Rectangle){ 24.0f, ay, 185.0f, 34.0f }, "Esc", "Change Agent", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, true))
	{
		app->banner_err[0] = 0;
		app->screen = SCREEN_AGENT;
		return;
	}
	if(tui_action((Rectangle){ 222.0f, ay, 175.0f, 34.0f }, "R", "Refresh List", app->tr.font_reg, app->tr.font_bold, TUI_CYAN, false, true))
	{
		enter_model_screen(app, true);
		return;
	}
	if(tui_action((Rectangle){ 410.0f, ay, 210.0f, 34.0f }, "Enter", "Continue ->", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, true, app->models.count > 0))
	{
		apply_model_selection(app, app->model_cursor, app->effort_cursor, true);
		app->screen = SCREEN_MODE;
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Up/Down", "Model" },
		{ "Left/Right", "Effort" },
		{ "Enter", "Continue" },
		{ "R", "Refresh" },
		{ "Esc", "Change Agent" }
	};
	tui_footer(hints, 5, app->tr.font_reg, app->tr.font_bold);
}

static void launch_mode(app_state_t *app, studio_workflow_t workflow)
{
	leave_draft(app);
	stop_emu(app);
	app->bookmarks.count = 0;
	app->workflow = workflow;
	text_edit_set(&app->goal, "");
	app->banner_err[0] = 0;
	ui_picker_open(&app->picker, picker_start_dir(app));
	app->screen = SCREEN_PICK_ROM;
}

static void screen_mode(app_state_t *app)
{
	draw_tui_topbar(app, "/ select-workflow");
	float y = draw_ascii_banner(app, 44.0f);
	y = draw_error_box(app, y);

	enum { NUM_MODES = 3 };
	// In the order they are offered: what a row starts is its own to say.
	const struct { studio_workflow_t workflow; const char *title; const char *skill; const char *summary; Color accent; } modes[NUM_MODES] = {
		{ WORKFLOW_IMPROVE, "Improve a TAS Movie", "/pnes-improve-tas", "Pick a ROM + FM2/BK2 replay; the AI maps the game, triages segments, and finds frame saves.", TUI_GREEN },
		{ WORKFLOW_SEARCH, "Search for Glitches & Strategies", "/pnes-search", "Play in the embedded NES emulator, drop bookmarks (B), then let the AI search every spot.", TUI_CYAN },
		{ WORKFLOW_PLAYGROUND, "Playground", "no prompt", "Pick a ROM and go: the game, and the AI with its tools and skills. Nothing is asked of it until you do.", TUI_MAUVE }
	};
	if(IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_J))
	{
		app->mode_cursor = (app->mode_cursor + 1) % NUM_MODES;
	}
	else if(IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_K))
	{
		app->mode_cursor = (app->mode_cursor + NUM_MODES - 1) % NUM_MODES;
	}
	else if(IsKeyPressed(KEY_ONE)) { launch_mode(app, modes[0].workflow); return; }
	else if(IsKeyPressed(KEY_TWO)) { launch_mode(app, modes[1].workflow); return; }
	else if(IsKeyPressed(KEY_THREE)) { launch_mode(app, modes[2].workflow); return; }
	else if(IsKeyPressed(KEY_M)) { enter_model_screen(app, false); return; }
	else if(IsKeyPressed(KEY_ENTER)) { launch_mode(app, modes[app->mode_cursor].workflow); return; }
	else if(IsKeyPressed(KEY_ESCAPE)) { app->banner_err[0] = 0; app->screen = SCREEN_AGENT; return; }

	const float w = (float)GetScreenWidth() - 48.0f;
	const Rectangle menu_box = { 24.0f, y, w, 34.0f + ((float)NUM_MODES * 68.0f) };
	tui_box(menu_box, "CHOOSE WORKFLOW", "select a task", TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	const Vector2 mp = GetMousePosition();
	int clicked = -1;
	for(int i = 0; i < NUM_MODES; ++i)
	{
		const Rectangle row = { menu_box.x + 12.0f, menu_box.y + 22.0f + ((float)i * 68.0f), menu_box.width - 24.0f, 58.0f };
		const bool hov = CheckCollisionPointRec(mp, row);
		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			app->mode_cursor = i;
		}
		const bool sel = (i == app->mode_cursor);

		DrawRectangleRec(row, sel ? TUI_SEL_BG : (hov ? TUI_HOV_BG : TUI_BG));
		DrawRectangleLines((int)row.x, (int)row.y, (int)row.width, (int)row.height, sel ? modes[i].accent : TUI_BORDER);

		char head[96];
		snprintf(head, sizeof(head), "%s [%d] %s", sel ? ">" : " ", i + 1, modes[i].title);
		DrawTextEx(app->tr.font_bold, head, (Vector2){ row.x + 12.0f, row.y + 10.0f }, 15.0f, 0.0f, sel ? TUI_BRIGHT : TUI_TEXT);
		tui_badge(row.x + row.width - 172.0f, row.y + 8.0f, modes[i].skill, TUI_BAR_BG, modes[i].accent, app->tr.font_bold);
		DrawTextEx(app->tr.font_reg, modes[i].summary, (Vector2){ row.x + 30.0f, row.y + 33.0f }, 13.0f, 0.0f, TUI_MUTED);

		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			clicked = i;
		}
	}
	if(clicked >= 0)
	{
		launch_mode(app, modes[clicked].workflow);
		return;
	}

	y += menu_box.height + 16.0f;
	if(tui_action((Rectangle){ 24.0f, y, 185.0f, 34.0f }, "Esc", "Change Agent", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, true))
	{
		app->banner_err[0] = 0;
		app->screen = SCREEN_AGENT;
		return;
	}
	if(tui_action((Rectangle){ 222.0f, y, 195.0f, 34.0f }, "M", "Model & Effort", app->tr.font_reg, app->tr.font_bold, TUI_MAUVE, false, true))
	{
		enter_model_screen(app, false);
		return;
	}
	if(tui_action((Rectangle){ 430.0f, y, 195.0f, 34.0f }, "Enter", "Continue ->", app->tr.font_reg, app->tr.font_bold, TUI_CYAN, true, true))
	{
		launch_mode(app, modes[app->mode_cursor].workflow);
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Up/Down", "Navigate" },
		{ "Enter", "Select Workflow" },
		{ "1-3", "Quick Pick" },
		{ "M", "Model & Effort" },
		{ "Esc", "Change Agent" }
	};
	tui_footer(hints, 5, app->tr.font_reg, app->tr.font_bold);
}

static void screen_pick_rom(app_state_t *app)
{
	static const char *const crumbs[] = { "/ search / select-rom", "/ improve-tas / select-rom", "/ playground / select-rom" };
	draw_tui_topbar(app, crumbs[app->workflow]);
	float y = draw_error_box(app, 44.0f);

	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();
	const Rectangle picker_r = { 20.0f, y, w - 40.0f, h - y - TUI_FOOTER_H - 14.0f };

	const ui_picker_result_t res = ui_picker_draw(&app->picker, picker_r, "SELECT NES ROM (.nes)", ".nes", app->tr.font_reg, app->tr.font_bold);
	if(PICKER_BACK == res)
	{
		app->banner_err[0] = 0;
		app->screen = SCREEN_MODE;
		return;
	}
	if(PICKER_SELECTED == res)
	{
		snprintf(app->rom_path, sizeof(app->rom_path), "%s", app->picker.selected);
		make_rel_path(app->repo_root, app->rom_path, app->rom_rel, sizeof(app->rom_rel));
		save_parent_as_last_dir(app, app->rom_path);
		app->banner_err[0] = 0;
		if(!session_rom_id(app->rom_path, app->rom_id))
		{
			snprintf(app->banner_err, sizeof(app->banner_err), "Unable to read ROM file: %.200s", app->rom_path);
			return;
		}
		app->bookmarks.count = 0;
		app->bm_cursor = 0;
		app->bm_scroll = 0;
		if(WORKFLOW_SEARCH == app->workflow)
		{
			if(!begin_draft(app))
			{
				return;
			}
			app->screen = SCREEN_BOOKMARKS;
		}
		else if(WORKFLOW_PLAYGROUND == app->workflow)
		{
			// Nothing more to set up: the agent is started with nothing asked of it, and the game is there.
			launch_new_session(app);
		}
		else
		{
			ui_picker_open(&app->picker, picker_start_dir(app));
			app->screen = SCREEN_PICK_REPLAY;
		}
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Type", "Search/Filter" },
		{ "Up/Down", "Move" },
		{ "PgUp/PgDn", "Scroll" },
		{ "Enter", "Open/Select" },
		{ "Bksp", "Parent Dir" },
		{ "Esc", "Clear/Back" }
	};
	tui_footer(hints, 6, app->tr.font_reg, app->tr.font_bold);
}

static void enter_goal_screen(app_state_t *app)
{
	app->banner_err[0] = 0;
	while(GetCharPressed())
	{
	}
	app->screen = SCREEN_GOAL;
}

static void screen_pick_replay(app_state_t *app)
{
	char crumb[256];
	snprintf(crumb, sizeof(crumb), "/ improve-tas / %.120s / select-replay", path_basename(app->rom_path));
	draw_tui_topbar(app, crumb);
	float y = draw_error_box(app, 44.0f);

	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();
	const Rectangle picker_r = { 20.0f, y, w - 40.0f, h - y - TUI_FOOTER_H - 14.0f };

	const ui_picker_result_t res = ui_picker_draw(&app->picker, picker_r, "SELECT REPLAY MOVIE (.fm2 / .bk2)", ".fm2,.bk2", app->tr.font_reg, app->tr.font_bold);
	if(PICKER_BACK == res)
	{
		app->banner_err[0] = 0;
		ui_picker_open(&app->picker, picker_start_dir(app));
		app->screen = SCREEN_PICK_ROM;
		return;
	}
	if(PICKER_SELECTED == res)
	{
		snprintf(app->replay_path, sizeof(app->replay_path), "%s", app->picker.selected);
		make_rel_path(app->repo_root, app->replay_path, app->replay_rel, sizeof(app->replay_rel));
		save_parent_as_last_dir(app, app->replay_path);
		enter_goal_screen(app);
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Type", "Search/Filter" },
		{ "Up/Down", "Move" },
		{ "PgUp/PgDn", "Scroll" },
		{ "Enter", "Open/Select" },
		{ "Bksp", "Parent Dir" },
		{ "Esc", "Clear/Back" }
	};
	tui_footer(hints, 6, app->tr.font_reg, app->tr.font_bold);
}

static bool enter_play_mode(app_state_t *app)
{
	if(!ensure_game(app, false))
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "%s", app->game_err);
		return false;
	}
	app->banner_err[0] = 0;
	app->screen = SCREEN_PLAY;
	return true;
}

// Back from the bookmarks. A session that has some is kept, and is the first of the list; one without is not a
// session yet, and it is its ROM that is chosen again.
static void bookmarks_back(app_state_t *app)
{
	app->banner_err[0] = 0;
	if(app->bookmarks.count > 0)
	{
		goto_sessions(app);
		app->sess_cursor = (app->num_sessions > 0) ? 1 : 0;
		return;
	}
	leave_draft(app);
	ui_picker_open(&app->picker, picker_start_dir(app));
	app->screen = SCREEN_PICK_ROM;
}

static void screen_bookmarks(app_state_t *app)
{
	char crumb[256];
	snprintf(crumb, sizeof(crumb), "/ search / %.140s / bookmarks", path_basename(app->rom_path));
	draw_tui_topbar(app, crumb);
	float y = draw_error_box(app, 44.0f);

	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();
	const Rectangle panel = { 20.0f, y, w - 40.0f, h - y - TUI_FOOTER_H - 60.0f };

	char right_t[64];
	snprintf(right_t, sizeof(right_t), "%d bookmark%s", app->bookmarks.count, (1 == app->bookmarks.count) ? "" : "s");
	tui_box(panel, "SAVED BOOKMARKS", right_t, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	if(IsKeyPressed(KEY_ESCAPE))
	{
		bookmarks_back(app);
		return;
	}
	if(IsKeyPressed(KEY_P))
	{
		enter_play_mode(app);
		return;
	}
	if((IsKeyPressed(KEY_S) || IsKeyPressed(KEY_ENTER)) && (app->bookmarks.count > 0))
	{
		enter_goal_screen(app);
		return;
	}
	if(IsKeyPressed(KEY_ENTER) && (0 == app->bookmarks.count))
	{
		enter_play_mode(app);
		return;
	}
	if(IsKeyPressed(KEY_C) && (app->bookmarks.count > 0))
	{
		delete_bookmarks(app, 0);
		app->bm_scroll = 0;
	}
	if(IsKeyPressed(KEY_D) && (app->bookmarks.count > 0) && (app->bm_cursor < app->bookmarks.count))
	{
		delete_bookmarks(app, app->bookmarks.items[app->bm_cursor].id);
	}

	const Rectangle list_r = { panel.x + 12.0f, panel.y + 42.0f, panel.width - 24.0f, panel.height - 54.0f };
	DrawTextEx(app->tr.font_bold, "   ID    FRAME      TITLE & MESSAGE FOR AI", (Vector2){ list_r.x + 6.0f, panel.y + 20.0f }, 13.0f, 0.0f, TUI_MUTED);
	DrawRectangleRec(list_r, TUI_BG);
	DrawRectangleLines((int)list_r.x, (int)list_r.y, (int)list_r.width, (int)list_r.height, TUI_BORDER);

	if(0 == app->bookmarks.count)
	{
		DrawTextEx(app->tr.font_reg,
			"  No bookmarks yet in this session.\n\n  Press [P] or [Enter] to launch the embedded emulator, play to the spots\n  you want to investigate, and press [B] to drop a bookmark (Title + Message for AI).",
			(Vector2){ list_r.x + 14.0f, list_r.y + 20.0f }, 14.0f, 0.0f, TUI_MUTED);
	}
	else
	{
		const float row_h = 44.0f;
		int vis = (int)(list_r.height / row_h);
		if(vis < 1) vis = 1;

		if(tui_key_repeat(KEY_DOWN, &app->nav_repeat_ms) && ((app->bm_cursor + 1) < app->bookmarks.count))
		{
			++app->bm_cursor;
		}
		else if(tui_key_repeat(KEY_UP, &app->nav_repeat_ms) && (app->bm_cursor > 0))
		{
			--app->bm_cursor;
		}
		if(CheckCollisionPointRec(GetMousePosition(), list_r))
		{
			const float wh = GetMouseWheelMove();
			if(0.0f != wh) app->bm_scroll -= (wh > 0.0f) ? 2 : -2;
		}
		if(app->bm_cursor < app->bm_scroll) app->bm_scroll = app->bm_cursor;
		if(app->bm_cursor >= (app->bm_scroll + vis)) app->bm_scroll = app->bm_cursor - vis + 1;
		const int max_sc = (app->bookmarks.count > vis) ? (app->bookmarks.count - vis) : 0;
		if(app->bm_scroll > max_sc) app->bm_scroll = max_sc;
		if(app->bm_scroll < 0) app->bm_scroll = 0;

		BeginScissorMode((int)list_r.x + 1, (int)list_r.y + 1, (int)list_r.width - 2, (int)list_r.height - 2);
		const Vector2 mp = GetMousePosition();
		int del_id = -1;
		for(int i = app->bm_scroll; (i < app->bookmarks.count) && ((i - app->bm_scroll) < vis); ++i)
		{
			const studio_bookmark_t *bm = app->bookmarks.items + i;
			const Rectangle row = { list_r.x + 2.0f, list_r.y + 2.0f + ((float)(i - app->bm_scroll) * row_h), list_r.width - 4.0f, row_h - 2.0f };
			const bool hov = CheckCollisionPointRec(mp, row);
			if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
			{
				app->bm_cursor = i;
			}
			const bool sel = (i == app->bm_cursor);
			DrawRectangleRec(row, sel ? TUI_SEL_BG : (hov ? TUI_HOV_BG : ((0 == (i & 1)) ? TUI_PANEL : TUI_BG)));

			char desc[256];
			snprintf(desc, sizeof(desc), "%s #%-4d %-9u  %s  [%s]",
				sel ? ">" : " ", bm->id, bm->frame, bm->text[0] ? bm->text : "(untitled)", bm->time);
			DrawTextEx(sel ? app->tr.font_bold : app->tr.font_reg, desc, (Vector2){ row.x + 6.0f, row.y + 4.0f }, 13.5f, 0.0f, sel ? TUI_BRIGHT : TUI_TEXT);

			char sub[300];
			snprintf(sub, sizeof(sub), "                   AI: %s", bm->note[0] ? bm->note : "(no per-bookmark message)");
			DrawTextEx(app->tr.font_reg, sub, (Vector2){ row.x + 6.0f, row.y + 22.0f }, 12.5f, 0.0f, bm->note[0] ? TUI_TEAL : TUI_MUTED);

			const Rectangle xbtn = { row.x + row.width - 80.0f, row.y + 8.0f, 72.0f, 26.0f };
			if(tui_action(xbtn, "D", "Del", app->tr.font_reg, app->tr.font_bold, TUI_RED, false, true))
			{
				del_id = bm->id;
			}
		}
		EndScissorMode();
		if(del_id > 0)
		{
			delete_bookmarks(app, del_id);
		}
	}

	const float by = h - TUI_FOOTER_H - 48.0f;
	const bool has_marks = (app->bookmarks.count > 0);
	if(tui_action((Rectangle){ 20.0f, by, 162.0f, 36.0f }, "Esc", has_marks ? "Sessions" : "Change ROM", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, true))
	{
		bookmarks_back(app);
		return;
	}
	if(app->bookmarks.count > 0)
	{
		if(tui_action((Rectangle){ 194.0f, by, 140.0f, 36.0f }, "C", "Clear All", app->tr.font_reg, app->tr.font_bold, TUI_RED, false, true))
		{
			delete_bookmarks(app, 0);
		}
	}
	if(tui_action((Rectangle){ w - 472.0f, by, 224.0f, 36.0f }, "P", "Play & Add Bookmarks", app->tr.font_reg, app->tr.font_bold, TUI_CYAN, 0 == app->bookmarks.count, true))
	{
		enter_play_mode(app);
		return;
	}
	if(tui_action((Rectangle){ w - 236.0f, by, 216.0f, 36.0f }, "S", "Set Goal & Search ->", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, app->bookmarks.count > 0, app->bookmarks.count > 0))
	{
		enter_goal_screen(app);
		return;
	}

	const tui_hint_t hints[] = {
		{ "P", "Play & Add Bookmarks" },
		{ "S/Enter", "Set Goal & Search" },
		{ "D", "Delete" },
		{ "C", "Clear All" },
		{ "Esc", has_marks ? "Sessions (session is kept)" : "Change ROM" }
	};
	tui_footer(hints, 5, app->tr.font_reg, app->tr.font_bold);
}

typedef enum game_action
{
	GAME_NONE = 0,
	GAME_DONE,
	GAME_BACK
}
game_action_t;

#define REMAP_NONE	(-1)

// What an action is bound to, for the list of the controls: its key, or without one its button.
static void bound_to(emu_action_t action, char *out, size_t size)
{
	const emu_binding_t *b = emu_bindings + action;
	const emu_binding_t key_only = { b->key, 0, 0 };
	emu_binding_name(b->key ? &key_only : b, out, size);
}

// A line of the controls: what an action is bound to, or two of them, and what for.
static void control_line(char *out, size_t size, emu_action_t one, int two, const char *what)
{
	char keys[64], a[24], b[24];
	bound_to(one, a, sizeof(a));
	if(two >= 0)
	{
		bound_to((emu_action_t)two, b, sizeof(b));
		snprintf(keys, sizeof(keys), "%s / %s", a, b);
	}
	else
	{
		snprintf(keys, sizeof(keys), "%s", a);
	}
	snprintf(out, size, "%-10s %s", keys, what);
}

// A save state file to load: any of this game, from anywhere. The game waits while one is chosen.
static void pick_state_file(app_state_t *app)
{
	ui_picker_open(&app->picker, picker_start_dir(app));
	app->picking_state = true;
	emu_view_pause(&app->emu);
	while(GetCharPressed())
	{
	}
}

// The bindings are changed in a dialog over the game, which waits meanwhile.
static void open_remap(app_state_t *app)
{
	app->remapping = true;
	app->remap_at = REMAP_NONE;
	app->remap_end = REMAP_NONE;
	emu_view_pause(&app->emu);
}

// A key or a button is waited for, for each action from `first` up to `end` in turn.
static void remap_from(app_state_t *app, int first, int end)
{
	app->remap_at = first;
	app->remap_end = end;
	emu_view_capture_binding(NULL);
}

// The bindings as they now are, are the configuration's too, and written.
static void keep_bindings(app_state_t *app)
{
	memcpy(app->cfg.bindings, emu_bindings, sizeof(emu_bindings));
	config_save(&app->cfg);
}

static bool remap_cell(const app_state_t *app, Rectangle cell, const char *text, bool waiting, bool input)
{
	const bool hov = input && CheckCollisionPointRec(GetMousePosition(), cell);
	DrawRectangleRec(cell, TUI_BG);
	DrawRectangleLines((int)cell.x, (int)cell.y, (int)cell.width, (int)cell.height, waiting ? TUI_AMBER : (hov ? TUI_CYAN : TUI_BORDER));
	BeginScissorMode((int)cell.x + 2, (int)cell.y, (int)cell.width - 4, (int)cell.height);
	DrawTextEx(waiting ? app->tr.font_bold : app->tr.font_reg, text, (Vector2){ cell.x + 8.0f, cell.y + 5.0f }, 13.0f, 0.0f, waiting ? TUI_AMBER : (hov ? TUI_BRIGHT : TUI_TEXT));
	EndScissorMode();
	return hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

// A column of the dialog: the actions from `first` up to `end`, each with what it is bound to. One that is
// clicked waits for its key. Without a width for them the names of the actions are someone else's to show.
static void remap_rows(app_state_t *app, float x, float y, float label_w, float cell_w, emu_action_t first, emu_action_t end, bool input)
{
	for(int a = first; a < end; ++a)
	{
		const bool waiting = (a == app->remap_at);
		char name[64];
		emu_binding_name(emu_bindings + a, name, sizeof(name));
		if(label_w > 0.0f)
		{
			DrawTextEx(app->tr.font_reg, emu_action_name((emu_action_t)a), (Vector2){ x, y + 5.0f }, 13.0f, 0.0f, TUI_TEXT);
		}
		if(remap_cell(app, (Rectangle){ x + label_w, y, cell_w, 24.0f }, waiting ? "press a key or a button" : name, waiting, input))
		{
			remap_from(app, a, a + 1);
		}
		y += 27.0f;
	}
}

// The bindings, over the game: the two controllers in one box, the emulator's own keys in the other. A binding
// that is clicked, and each one in turn after "Remap All", takes the key or the controller button pressed next.
static void draw_remap(app_state_t *app, Rectangle area, bool input)
{
	const Font reg = app->tr.font_reg, bold = app->tr.font_bold;
	const float mw = (area.width < 900.0f) ? (area.width - 20.0f) : 880.0f;
	const float mh = 424.0f;
	const float top = area.y + ((area.height > (mh + 16.0f)) ? ((area.height - mh) * 0.5f) : 8.0f);
	const Rectangle mr = { area.x + ((area.width - mw) * 0.5f), top, mw, mh };

	if(REMAP_NONE != app->remap_at)
	{
		// Esc leaves the binding as it is, Delete leaves it with nothing.
		emu_binding_t got;
		if(!input || IsKeyPressed(KEY_ESCAPE))
		{
			app->remap_at = REMAP_NONE;
			emu_view_capture_binding(NULL);
		}
		else if(emu_view_capture_binding(&got))
		{
			if((KEY_DELETE == got.key) || (KEY_BACKSPACE == got.key))
			{
				emu_bindings[app->remap_at] = (emu_binding_t){ 0, 0, 0 };
			}
			else
			{
				emu_binding_set(emu_bindings, (emu_action_t)app->remap_at, &got);
			}
			keep_bindings(app);
			app->remap_at = ((app->remap_at + 1) < app->remap_end) ? (app->remap_at + 1) : REMAP_NONE;
		}
	}
	else if(input && IsKeyPressed(KEY_ESCAPE))
	{
		app->remapping = false;
		return;
	}

	DrawRectangleRec(area, (Color){ 6, 8, 12, 200 });
	tui_box(mr, "REMAP KEYBINDINGS", "keyboard and controllers", TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, bold);

	const float rows_h = 8.0f * 27.0f;
	const float box_h = 34.0f + rows_h + 44.0f;
	const float gw = (mw - 42.0f) * 0.58f;
	const float ew = (mw - 42.0f) - gw;
	const Rectangle game_r = { mr.x + 14.0f, mr.y + 26.0f, gw, box_h };
	const Rectangle emu_r = { game_r.x + gw + 14.0f, game_r.y, ew, box_h };
	const float rows_y = game_r.y + 34.0f;
	const float all_y = rows_y + rows_h + 4.0f;

	// Gameplay: the buttons of the first controller, and next to them those of the second.
	const float name_w = 62.0f;
	const float pad_w = (gw - 24.0f - name_w - 10.0f) * 0.5f;
	const float p1_x = game_r.x + 12.0f + name_w;
	const float p2_x = p1_x + pad_w + 10.0f;
	tui_box(game_r, "GAMEPLAY", "the two controllers", TUI_BORDER, TUI_GREEN, TUI_PANEL, bold);
	DrawTextEx(bold, "Player 1", (Vector2){ p1_x, game_r.y + 14.0f }, 13.0f, 0.0f, TUI_GREEN);
	DrawTextEx(bold, "Player 2", (Vector2){ p2_x, game_r.y + 14.0f }, 13.0f, 0.0f, TUI_GREEN);
	remap_rows(app, game_r.x + 12.0f, rows_y, name_w, pad_w, EMU_P1_A, EMU_P2_A, input);
	remap_rows(app, p2_x, rows_y, 0.0f, pad_w, EMU_P2_A, EMU_PAUSE, input);
	if(tui_action((Rectangle){ p1_x, all_y, pad_w, 30.0f }, NULL, "Remap All", reg, bold, TUI_GREEN, false, input))
	{
		remap_from(app, EMU_P1_A, EMU_P2_A);
	}
	if(tui_action((Rectangle){ p2_x, all_y, pad_w, 30.0f }, NULL, "Remap All", reg, bold, TUI_GREEN, false, input))
	{
		remap_from(app, EMU_P2_A, EMU_PAUSE);
	}

	// Emulator: what is not the game's.
	const float act_w = 118.0f;
	const float key_w = ew - 24.0f - act_w;
	tui_box(emu_r, "EMULATOR", "pause, rewind, save states", TUI_BORDER, TUI_AMBER, TUI_PANEL, bold);
	remap_rows(app, emu_r.x + 12.0f, rows_y, act_w, key_w, EMU_PAUSE, EMU_ACTION_COUNT, input);
	if(tui_action((Rectangle){ emu_r.x + 12.0f + act_w, all_y, key_w, 30.0f }, NULL, "Remap All", reg, bold, TUI_AMBER, false, input))
	{
		remap_from(app, EMU_PAUSE, EMU_ACTION_COUNT);
	}

	char status[200];
	if(REMAP_NONE != app->remap_at)
	{
		const emu_action_t at = (emu_action_t)app->remap_at;
		snprintf(status, sizeof(status), "%s%s: press its key, or its controller button.   Esc: leave it   Delete: none",
			(at < EMU_P2_A) ? "Player 1 " : ((at < EMU_PAUSE) ? "Player 2 " : ""), emu_action_name(at));
	}
	else
	{
		snprintf(status, sizeof(status), "Click a binding to change it. A key or a button does one thing: what had it before, has it no more.");
	}
	DrawTextEx(reg, status, (Vector2){ mr.x + 16.0f, game_r.y + box_h + 12.0f }, 13.0f, 0.0f, (REMAP_NONE != app->remap_at) ? TUI_AMBER : TUI_MUTED);

	const float by = mr.y + mh - 46.0f;
	if(tui_action((Rectangle){ mr.x + 14.0f, by, 200.0f, 32.0f }, NULL, "Defaults: Gameplay", reg, bold, TUI_GREEN, false, input))
	{
		emu_bindings_default(emu_bindings, EMU_P1_A, EMU_PAUSE);
		keep_bindings(app);
		app->remap_at = REMAP_NONE;
	}
	if(tui_action((Rectangle){ mr.x + 224.0f, by, 200.0f, 32.0f }, NULL, "Defaults: Emulator", reg, bold, TUI_AMBER, false, input))
	{
		emu_bindings_default(emu_bindings, EMU_PAUSE, EMU_ACTION_COUNT);
		keep_bindings(app);
		app->remap_at = REMAP_NONE;
	}
	if(tui_action((Rectangle){ mr.x + mw - 174.0f, by, 160.0f, 32.0f }, "Esc", "Close", reg, bold, TUI_CYAN, true, input))
	{
		app->remapping = false;
	}
}

// The game and its side panel: the play setup before a session, the Playground tab during one.
static game_action_t draw_game(app_state_t *app, Rectangle r, bool in_workspace, bool accept_input)
{
	const float side_w = ((r.width * 0.31f) > 356.0f) ? 356.0f : (r.width * 0.31f);
	const float bottom = r.y + r.height;
	const Rectangle emu_r = { r.x, r.y, r.width - side_w, r.height };
	const Rectangle side_r = { r.x + r.width - side_w, r.y, side_w, r.height };
	const bool was_remapping = app->remapping;
	game_action_t act = GAME_NONE;

	if(!accept_input)
	{
		while(GetCharPressed())
		{
		}
	}

	if(accept_input && !app->picking_state && !app->remapping && !app->emu.naming
		&& (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)) && IsKeyPressed(KEY_O))
	{
		pick_state_file(app);
	}
	const bool free_input = accept_input && !app->picking_state && !app->remapping;

	// The Enter that saves a bookmark is not the one that says the bookmarks are done.
	const bool was_naming = app->emu.naming;
	emu_view_update(&app->emu, free_input, false);
	if(app->emu.last_bookmark_id > 0)
	{
		load_bookmarks(app);
	}

	DrawRectangleRec(emu_r, BLACK);
	emu_view_draw(&app->emu, emu_r, true);

	DrawRectangleRec(side_r, TUI_BG);
	DrawLine((int)side_r.x, (int)r.y, (int)side_r.x, (int)bottom, TUI_BORDER_HI);

	float y = r.y + 16.0f;
	const float px = side_r.x + 14.0f;
	const float pw = side_r.width - 28.0f;

	tui_badge(px, y, in_workspace ? "PLAYGROUND" : "PLAY SETUP", in_workspace ? TUI_MAUVE : TUI_CYAN, TUI_BAR_BG, app->tr.font_bold);
	DrawTextEx(app->tr.font_bold, path_basename(app->rom_path), (Vector2){ px + 102.0f, y + 3.0f }, 13.5f, 0.0f, TUI_TEXT);
	y += 28.0f;

	if(app->emu.paused)
	{
		char key[48], paused[80];
		bound_to(EMU_PAUSE, key, sizeof(key));
		snprintf(paused, sizeof(paused), "PAUSED: %s to resume", key);
		DrawTextEx(app->tr.font_bold, paused, (Vector2){ px, y }, 13.0f, 0.0f, TUI_AMBER);
	}
	y += 24.0f;

	// The controls as they are bound: the first controller, the emulator's own, and what no one can change.
	enum { MAX_LINES = 14, LINE_SIZE = 96 };
	char lines[MAX_LINES][LINE_SIZE];
	int num_lines = 0;
	if((KEY_UP == emu_bindings[EMU_P1_UP].key) && (KEY_DOWN == emu_bindings[EMU_P1_DOWN].key)
		&& (KEY_LEFT == emu_bindings[EMU_P1_LEFT].key) && (KEY_RIGHT == emu_bindings[EMU_P1_RIGHT].key))
	{
		snprintf(lines[num_lines++], LINE_SIZE, "%-10s %s", "Arrows", "D-pad");
	}
	else
	{
		char up[24], down[24], left[24], right[24];
		bound_to(EMU_P1_UP, up, sizeof(up));
		bound_to(EMU_P1_DOWN, down, sizeof(down));
		bound_to(EMU_P1_LEFT, left, sizeof(left));
		bound_to(EMU_P1_RIGHT, right, sizeof(right));
		snprintf(lines[num_lines++], LINE_SIZE, "%s %s %s %s  D-pad", up, down, left, right);
	}
	control_line(lines[num_lines++], LINE_SIZE, EMU_P1_A, EMU_P1_B, "A / B");
	control_line(lines[num_lines++], LINE_SIZE, EMU_P1_START, EMU_P1_SELECT, "Start / Select");
	control_line(lines[num_lines++], LINE_SIZE, EMU_PAUSE, -1, "Pause / Resume");
	control_line(lines[num_lines++], LINE_SIZE, EMU_STEP, -1, "Step 1 frame (paused)");
	control_line(lines[num_lines++], LINE_SIZE, EMU_REWIND, -1, "Rewind (Shift = 1 sec)");
	control_line(lines[num_lines++], LINE_SIZE, EMU_FAST_FORWARD, -1, "Fast forward (hold)");
	snprintf(lines[num_lines++], LINE_SIZE, "F1 - F10   Load (Shift+F1..10 Save)");
	if(emu_bindings[EMU_SAVE_STATE].key || emu_bindings[EMU_SAVE_STATE].button || emu_bindings[EMU_LOAD_STATE].key || emu_bindings[EMU_LOAD_STATE].button)
	{
		control_line(lines[num_lines++], LINE_SIZE, EMU_SAVE_STATE, EMU_LOAD_STATE, "Save / Load, last slot");
	}
	snprintf(lines[num_lines++], LINE_SIZE, "Ctrl+R     Reset (+Shift: power cycle)");
	const int mark_line = num_lines;
	control_line(lines[num_lines++], LINE_SIZE, EMU_BOOKMARK, -1, "Bookmark (Tab switches)");
	if(!in_workspace)
	{
		snprintf(lines[num_lines++], LINE_SIZE, "Enter      Done -> Set Search Goal");
		snprintf(lines[num_lines++], LINE_SIZE, "F12        Return to Bookmarks");
	}

	const Rectangle ctrl_r = { px, y, pw, 30.0f + ((float)num_lines * 19.5f) + 68.0f };
	tui_box(ctrl_r, "CONTROLS", "interpreter", TUI_BORDER, TUI_TEAL, TUI_PANEL, app->tr.font_bold);
	float hy = y + 18.0f;
	BeginScissorMode((int)ctrl_r.x + 2, (int)ctrl_r.y + 10, (int)ctrl_r.width - 4, (int)ctrl_r.height - 12);
	for(int i = 0; i < num_lines; ++i)
	{
		const Color col = (i < mark_line) ? TUI_TEXT : ((i == mark_line) ? TUI_AMBER : ((i == (mark_line + 1)) ? TUI_GREEN : TUI_CYAN));
		DrawTextEx((i < mark_line) ? app->tr.font_reg : app->tr.font_bold, lines[i], (Vector2){ px + 12.0f, hy }, 12.5f, 0.0f, col);
		hy += 19.5f;
	}
	EndScissorMode();
	if(tui_action((Rectangle){ px + 10.0f, hy + 4.0f, pw - 20.0f, 28.0f }, NULL, "Remap Keybindings", app->tr.font_reg, app->tr.font_bold, TUI_TEAL, false, free_input && !app->emu.naming))
	{
		open_remap(app);
	}
	if(tui_action((Rectangle){ px + 10.0f, hy + 36.0f, pw - 20.0f, 28.0f }, "Ctrl+O", "Load Save State File", app->tr.font_reg, app->tr.font_bold, TUI_TEAL, false, free_input && !app->emu.naming))
	{
		pick_state_file(app);
	}
	y += ctrl_r.height + 16.0f;

	char bm_cnt[48];
	snprintf(bm_cnt, sizeof(bm_cnt), app->bookmarks.count ? "%d: click to go there, x deletes" : "%d saved", app->bookmarks.count);
	const float list_h = (bottom - (in_workspace ? 62.0f : 108.0f)) - y;
	const Rectangle bm_r = { px, y, pw, list_h };
	const bool has_room = (list_h >= 44.0f);
	int go_to = 0, gone = 0;

	// In a window too small for it there is no list: what is under it comes first.
	if(has_room)
	{
		tui_box(bm_r, "BOOKMARKS", bm_cnt, TUI_BORDER, TUI_AMBER, TUI_PANEL, app->tr.font_bold);
		BeginScissorMode((int)bm_r.x + 2, (int)bm_r.y + 14, (int)bm_r.width - 4, (int)bm_r.height - 18);
		if(0 == app->bookmarks.count)
		{
			char key[48], hint[160];
			bound_to(EMU_BOOKMARK, key, sizeof(key));
			snprintf(hint, sizeof(hint), "Press [%s] while playing to mark\nspots (Title + Message for AI).", key);
			DrawTextEx(app->tr.font_reg, hint, (Vector2){ bm_r.x + 12.0f, bm_r.y + 20.0f }, 13.0f, 0.0f, TUI_MUTED);
		}
		else
		{
			const Vector2 mouse = GetMousePosition();
			const bool over_list = free_input && !app->emu.naming && CheckCollisionPointRec(mouse, bm_r);
			float by = bm_r.y + 18.0f;
			for(int i = app->bookmarks.count - 1; (i >= 0) && (by < (bm_r.y + bm_r.height - 16.0f)); --i)
			{
				const studio_bookmark_t *bm = app->bookmarks.items + i;
				char line[200];

				// A bookmark is a save state: clicked, the game is there. The x at its end takes it away.
				const Rectangle row = { bm_r.x + 4.0f, by - 2.0f, bm_r.width - 8.0f, bm->note[0] ? 36.0f : 19.0f };
				const Rectangle del_r = { row.x + row.width - 22.0f, row.y + 1.0f, 20.0f, 17.0f };
				const bool on_row = over_list && CheckCollisionPointRec(mouse, row);
				const bool on_del = on_row && CheckCollisionPointRec(mouse, del_r);
				if(on_row)
				{
					DrawRectangleRec(row, TUI_SEL_BG);
					if(IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
					{
						gone = on_del ? bm->id : 0;
						go_to = on_del ? 0 : bm->id;
					}
				}
				snprintf(line, sizeof(line), "#%-2d f%-6u %s", bm->id, bm->frame, bm->text[0] ? bm->text : "(untitled)");
				DrawTextEx(app->tr.font_bold, line, (Vector2){ bm_r.x + 10.0f, by }, 12.5f, 0.0f, TUI_GREEN);
				DrawRectangleRec(del_r, on_del ? (Color){ 70, 28, 40, 255 } : (on_row ? TUI_SEL_BG : TUI_PANEL));
				DrawRectangleLines((int)del_r.x, (int)del_r.y, (int)del_r.width, (int)del_r.height, on_del ? TUI_RED : TUI_BORDER);
				DrawTextEx(app->tr.font_bold, "x", (Vector2){ del_r.x + 6.0f, del_r.y + 1.0f }, 13.0f, 0.0f, on_del ? TUI_RED : TUI_MUTED);
				by += 17.0f;
				if(bm->note[0] && (by < (bm_r.y + bm_r.height - 16.0f)))
				{
					char sub[300];
					snprintf(sub, sizeof(sub), "    %s", bm->note);
					DrawTextEx(app->tr.font_reg, sub, (Vector2){ bm_r.x + 10.0f, by }, 12.0f, 0.0f, TUI_TEAL);
					by += 17.0f;
				}
				by += 4.0f;
			}
		}
		EndScissorMode();
	}
	if(gone > 0)
	{
		delete_bookmarks(app, gone);
	}
	if(go_to > 0)
	{
		char dir[1400], state[1536];
		bookmarks_dir(app, dir, sizeof(dir));
		session_bookmark_path(dir, app->rom_id, go_to, state, sizeof(state));
		emu_view_load_state(&app->emu, state);
	}

	if(app->picking_state && accept_input)
	{
		const Rectangle pr = { emu_r.x + 16.0f, emu_r.y + 16.0f, emu_r.width - 32.0f, emu_r.height - 32.0f };
		DrawRectangleRec(emu_r, (Color){ 6, 8, 12, 220 });
		const ui_picker_result_t res = ui_picker_draw(&app->picker, pr, "LOAD SAVE STATE (.pnessave)", ".pnessave", app->tr.font_reg, app->tr.font_bold);
		if(PICKER_SELECTED == res)
		{
			emu_view_load_state(&app->emu, app->picker.selected);
		}
		app->picking_state = (PICKER_NONE == res);
	}

	// A search is of bookmarks: there is no going on without one.
	const bool can_act = free_input && !app->emu.naming && !was_naming;
	const bool has_bm = (app->bookmarks.count > 0);
	if(in_workspace)
	{
		if(tui_toggle((Rectangle){ px, bottom - 48.0f, pw, 34.0f }, "Keep running in background", app->cfg.keep_game_running,
			app->tr.font_reg, app->tr.font_bold, TUI_MAUVE, free_input))
		{
			app->cfg.keep_game_running = !app->cfg.keep_game_running;
			config_save(&app->cfg);
		}
	}
	else
	{
		if(tui_action((Rectangle){ px, bottom - 94.0f, pw, 38.0f }, "Enter", has_bm ? "Done -> Set Goal" : "Done (needs a bookmark)",
			app->tr.font_reg, app->tr.font_bold, TUI_GREEN, has_bm, can_act && has_bm)
			|| (can_act && has_bm && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))))
		{
			act = GAME_DONE;
		}
		if(tui_action((Rectangle){ px, bottom - 48.0f, pw, 32.0f }, "F12", "Return to Bookmarks",
			app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, can_act) || (can_act && IsKeyPressed(KEY_F12)))
		{
			act = (GAME_NONE == act) ? GAME_BACK : act;
		}
	}

	// The bindings are changed over all of it. From the frame after the click that asked for it: that click is
	// not one in the dialog.
	if(was_remapping && app->remapping)
	{
		draw_remap(app, r, accept_input && !app->picking_state);
	}
	return act;
}

static void screen_play(app_state_t *app)
{
	const Rectangle r = { 0.0f, 0.0f, (float)GetScreenWidth(), (float)GetScreenHeight() };
	const game_action_t act = draw_game(app, r, false, true);
	if(GAME_NONE == act)
	{
		return;
	}

	load_bookmarks(app);
	if(GAME_DONE == act)
	{
		enter_goal_screen(app);
	}
	else
	{
		app->screen = SCREEN_BOOKMARKS;
	}
}

static void draw_wrapped_text(Font font, const char *text, Rectangle box, float font_size, Color col)
{
	const float line_h = font_size * 1.35f;
	const float max_w = box.width - 20.0f;
	float x = box.x + 10.0f;
	float y = box.y + 10.0f;
	const float max_y = box.y + box.height - line_h;

	BeginScissorMode((int)box.x + 2, (int)box.y + 2, (int)box.width - 4, (int)box.height - 4);
	char ch_s[2] = { 0, 0 };
	for(const char *p = text; *p && (y <= max_y); ++p)
	{
		if('\n' == *p)
		{
			x = box.x + 10.0f;
			y += line_h;
			continue;
		}
		ch_s[0] = *p;
		const Vector2 sz = MeasureTextEx(font, ch_s, font_size, 0.0f);
		if((x + sz.x) > (box.x + 10.0f + max_w))
		{
			x = box.x + 10.0f;
			y += line_h;
			if(y > max_y) break;
		}
		DrawTextEx(font, ch_s, (Vector2){ x, y }, font_size, 0.0f, col);
		x += sz.x;
	}
	EndScissorMode();
}

// Back from the goal: to the bookmarks of a search, to the movies of an improvement.
static void goal_back(app_state_t *app)
{
	if(WORKFLOW_IMPROVE == app->workflow)
	{
		ui_picker_open(&app->picker, picker_start_dir(app));
		app->screen = SCREEN_PICK_REPLAY;
		return;
	}
	app->screen = SCREEN_BOOKMARKS;
}

static void draw_goal_movie(const app_state_t *app, Rectangle r)
{
	tui_box(r, "MOVIE TO IMPROVE", NULL, TUI_BORDER, TUI_AMBER, TUI_PANEL, app->tr.font_bold);

	char line[400];
	snprintf(line, sizeof(line), "  ROM    %.300s", app->rom_rel);
	DrawTextEx(app->tr.font_reg, line, (Vector2){ r.x + 8.0f, r.y + 22.0f }, 13.0f, 0.0f, TUI_TEXT);
	snprintf(line, sizeof(line), "  Movie  %.300s", app->replay_rel);
	DrawTextEx(app->tr.font_reg, line, (Vector2){ r.x + 8.0f, r.y + 43.0f }, 13.0f, 0.0f, TUI_TEXT);
}

static void draw_goal_bookmarks(const app_state_t *app, Rectangle sum_r)
{
	char bm_tag[64];
	snprintf(bm_tag, sizeof(bm_tag), "%d bookmark%s ready", app->bookmarks.count, (1 == app->bookmarks.count) ? "" : "s");
	tui_box(sum_r, "BOOKMARKS TO SEARCH", bm_tag, TUI_BORDER, TUI_AMBER, TUI_PANEL, app->tr.font_bold);

	BeginScissorMode((int)sum_r.x + 4, (int)sum_r.y + 16, (int)sum_r.width - 8, (int)sum_r.height - 22);
	float sy = sum_r.y + 18.0f;
	for(int i = 0; (i < app->bookmarks.count) && (sy < (sum_r.y + sum_r.height - 16.0f)); ++i)
	{
		const studio_bookmark_t *bm = app->bookmarks.items + i;
		char line[400];
		if(bm->note[0])
		{
			snprintf(line, sizeof(line), "  #%-2d  frame %-7u  %-24s  |  AI: %s", bm->id, bm->frame, bm->text[0] ? bm->text : "(untitled)", bm->note);
		}
		else
		{
			snprintf(line, sizeof(line), "  #%-2d  frame %-7u  %s", bm->id, bm->frame, bm->text[0] ? bm->text : "(untitled)");
		}
		DrawTextEx(app->tr.font_reg, line, (Vector2){ sum_r.x + 8.0f, sy }, 13.0f, 0.0f, TUI_TEXT);
		sy += 21.0f;
	}
	EndScissorMode();
}

static void screen_goal(app_state_t *app)
{
	const bool improve = (WORKFLOW_IMPROVE == app->workflow);
	char crumb[256];
	if(improve)
	{
		snprintf(crumb, sizeof(crumb), "/ improve-tas / %.80s / %.80s / goal", path_basename(app->rom_path), path_basename(app->replay_path));
	}
	else
	{
		snprintf(crumb, sizeof(crumb), "/ search / %.120s / goal", path_basename(app->rom_path));
	}
	draw_tui_topbar(app, crumb);
	float y = draw_error_box(app, 44.0f);

	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();

	// Shift+Enter is a line break in the text, Enter alone sends it off.
	const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
	const text_field_style_t st = field_style(app, 15.0f);
	text_field_keys(&app->goal, &st);
	if(IsKeyPressed(KEY_ESCAPE))
	{
		goal_back(app);
		return;
	}
	if(!shift && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)))
	{
		agent_build_prompt(app->workflow, app->rom_rel, app->replay_rel, app->goal.text, NULL, &app->bookmarks, app->pending_prompt, sizeof(app->pending_prompt));
		app->prompt_scroll = 0.0f;
		app->banner_err[0] = 0;
		app->screen = SCREEN_CONFIRM_LAUNCH;
		return;
	}

	const float sum_h = improve ? 76.0f : 160.0f;
	const Rectangle sum_r = { 20.0f, y, w - 40.0f, sum_h };
	if(improve)
	{
		draw_goal_movie(app, sum_r);
	}
	else
	{
		draw_goal_bookmarks(app, sum_r);
	}

	y += sum_h + 20.0f;

	const float goal_h = (h - TUI_FOOTER_H - 64.0f) - y;
	const Rectangle goal_r = { 20.0f, y, w - 40.0f, (goal_h > 120.0f) ? goal_h : 120.0f };
	char len_tag[32];
	snprintf(len_tag, sizeof(len_tag), "%u/%u chars", app->goal.len, app->goal.max_len);
	tui_box(goal_r, "GOAL / INSTRUCTIONS FOR AI", len_tag, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	DrawTextEx(app->tr.font_reg, improve
			? "Optional: ideas, focus areas and constraints for the AI (category rules such as warpless or no left+right):"
			: "Describe what you want the AI to look for across these bookmarks (clips, skips, faster inputs, constraints):",
		(Vector2){ goal_r.x + 14.0f, goal_r.y + 18.0f }, 13.5f, 0.0f, TUI_MUTED);

	const Rectangle edit_r = { goal_r.x + 14.0f, goal_r.y + 44.0f, goal_r.width - 28.0f, goal_r.height - 58.0f };
	const Rectangle text_r = { edit_r.x + 10.0f, edit_r.y + 10.0f, edit_r.width - 20.0f, edit_r.height - 20.0f };
	DrawRectangleRec(edit_r, TUI_BG);
	DrawRectangleLines((int)edit_r.x, (int)edit_r.y, (int)edit_r.width, (int)edit_r.height, TUI_CYAN);
	if(0 == app->goal.len)
	{
		draw_wrapped_text(app->tr.font_reg, improve
				? "e.g. Warpless, no left+right. Start with the castle levels, and check whether the boss fights can be shortened... (Enter with nothing typed is fine)"
				: "e.g. Look for a wall clip into the pipe at bookmark #1 without dying, or check if we can save frames entering the door at bookmark #2...",
			edit_r, 14.5f, TUI_MUTED);
	}
	text_field_mouse(&app->goal, text_r, &st);
	text_field_draw(&app->goal, text_r, &st, true);

	const float by = h - TUI_FOOTER_H - 48.0f;
	if(tui_action((Rectangle){ 20.0f, by, 210.0f, 36.0f }, "Esc", improve ? "Back to Movies" : "Back to Bookmarks", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, true))
	{
		goal_back(app);
		return;
	}
	if(tui_action((Rectangle){ w - 260.0f, by, 240.0f, 36.0f }, "Enter", improve ? "Launch AI Improve ->" : "Launch AI Search ->", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, true, true))
	{
		agent_build_prompt(app->workflow, app->rom_rel, app->replay_rel, app->goal.text, NULL, &app->bookmarks, app->pending_prompt, sizeof(app->pending_prompt));
		app->prompt_scroll = 0.0f;
		app->banner_err[0] = 0;
		app->screen = SCREEN_CONFIRM_LAUNCH;
		return;
	}

	static const tui_hint_t search_hints[] = {
		{ "Enter", "Launch AI Search" },
		{ "Shift+Enter", "New Line" },
		{ "Ctrl+V", "Paste" },
		{ "Ctrl+Z", "Undo" },
		{ "Esc", "Back to Bookmarks" }
	};
	static const tui_hint_t improve_hints[] = {
		{ "Enter", "Launch AI Improve" },
		{ "Shift+Enter", "New Line" },
		{ "Ctrl+V", "Paste" },
		{ "Ctrl+Z", "Undo" },
		{ "Esc", "Back to Movies" }
	};
	tui_footer(improve ? improve_hints : search_hints, 5, app->tr.font_reg, app->tr.font_bold);
}

static float draw_prompt_wrapped(Font font, const char *text, float x, float y, float max_w, float font_size, Color col, bool draw, float clip_top, float clip_bot)
{
	const float line_h = font_size * 1.35f;
	float cx = x;
	float cy = y;
	const char *p = text;
	while(*p)
	{
		if('\n' == *p)
		{
			cx = x;
			cy += line_h;
			++p;
			continue;
		}
		const char *ws = p;
		while(*p && (' ' != *p) && ('\n' != *p)) ++p;
		const char *we = p;
		const bool had_sp = (' ' == *p);
		if(had_sp) ++p;

		char tok[384];
		const size_t wl = (size_t)(we - ws);
		const size_t cl = (wl < (sizeof(tok) - 2)) ? wl : (sizeof(tok) - 2);
		memcpy(tok, ws, cl);
		tok[cl] = 0;

		const float ww = MeasureTextEx(font, tok, font_size, 0.0f).x;
		const float sw = had_sp ? MeasureTextEx(font, " ", font_size, 0.0f).x : 0.0f;
		if((cx > x) && ((cx + ww) > (x + max_w)))
		{
			cx = x;
			cy += line_h;
		}
		if(ww <= max_w)
		{
			if(draw && ((cy + line_h) >= clip_top) && (cy <= clip_bot) && (cl > 0))
			{
				DrawTextEx(font, tok, (Vector2){ cx, cy }, font_size, 0.0f, col);
			}
			cx += ww + (had_sp ? sw : 0.0f);
		}
		else
		{
			size_t pos = 0;
			while(pos < cl)
			{
				char chbuf[384];
				size_t n = 0;
				while((pos + n) < cl)
				{
					chbuf[n] = tok[pos + n];
					chbuf[n + 1] = 0;
					if((n > 0) && ((cx + MeasureTextEx(font, chbuf, font_size, 0.0f).x) > (x + max_w)))
					{
						chbuf[n] = 0;
						break;
					}
					++n;
				}
				if(0 == n) { chbuf[0] = tok[pos]; chbuf[1] = 0; n = 1; }
				if(draw && ((cy + line_h) >= clip_top) && (cy <= clip_bot))
				{
					DrawTextEx(font, chbuf, (Vector2){ cx, cy }, font_size, 0.0f, col);
				}
				cx += MeasureTextEx(font, chbuf, font_size, 0.0f).x;
				pos += n;
				if(pos < cl) { cx = x; cy += line_h; }
			}
			if(had_sp) cx += sw;
		}
	}
	return (cy - y) + line_h;
}

static void screen_confirm_launch(app_state_t *app)
{
	draw_tui_topbar(app, "/ confirm-prompt");
	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();

	// Centered modal confirmation dialog
	DrawRectangle(0, 30, (int)w, (int)(h - 30.0f), (Color){ 8, 10, 16, 255 });
	float mw = w * 0.80f;
	float mh = h * 0.78f;
	if(mw > 920.0f) mw = 920.0f;
	if(mw < 560.0f) mw = w - 40.0f;
	if(mh > 640.0f) mh = 640.0f;
	if(mh < 360.0f) mh = h - 90.0f;
	const Rectangle mr = { (w - mw) * 0.5f, 30.0f + (((h - 30.0f - TUI_FOOTER_H) - mh) * 0.5f), mw, mh };

	char right_tag[160];
	if(app->launch_model[0] && app->launch_effort[0])
	{
		snprintf(right_tag, sizeof(right_tag), "%.32s (%.64s / %.24s)", app->agents[app->selected_agent].display_name, app->launch_model, app->launch_effort);
	}
	else if(app->launch_model[0])
	{
		snprintf(right_tag, sizeof(right_tag), "%.32s (%.64s)", app->agents[app->selected_agent].display_name, app->launch_model);
	}
	else
	{
		snprintf(right_tag, sizeof(right_tag), "%.32s", app->agents[app->selected_agent].display_name);
	}

	tui_box(mr, "CONFIRM AI PROMPT", right_tag, TUI_CYAN, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	DrawTextEx(app->tr.font_bold, "Is it OK to send this prompt to the AI?", (Vector2){ mr.x + 20.0f, mr.y + 22.0f }, 16.0f, 0.0f, TUI_BRIGHT);
	DrawTextEx(app->tr.font_reg, "Review the exact message below. No goes back to the sessions: one that has bookmarks is kept.", (Vector2){ mr.x + 20.0f, mr.y + 46.0f }, 13.0f, 0.0f, TUI_MUTED);

	const Rectangle pbox = { mr.x + 20.0f, mr.y + 74.0f, mr.width - 40.0f, mr.height - 144.0f };
	DrawRectangleRec(pbox, TUI_BG);
	DrawRectangleLines((int)pbox.x, (int)pbox.y, (int)pbox.width, (int)pbox.height, TUI_BORDER);

	const float inner_w = pbox.width - 30.0f;
	const float total_h = draw_prompt_wrapped(app->tr.font_reg, app->pending_prompt, pbox.x + 12.0f, pbox.y + 10.0f, inner_w, 13.5f, TUI_TEXT, false, 0.0f, 0.0f);
	const float view_h = pbox.height - 20.0f;
	const float max_sc = (total_h > view_h) ? (total_h - view_h) : 0.0f;

	if(CheckCollisionPointRec(GetMousePosition(), pbox))
	{
		const float wh = GetMouseWheelMove();
		if(0.0f != wh) app->prompt_scroll -= wh * 42.0f;
	}
	if(tui_key_repeat(KEY_DOWN, &app->prompt_key_ms)) app->prompt_scroll += 36.0f;
	else if(tui_key_repeat(KEY_UP, &app->prompt_key_ms)) app->prompt_scroll -= 36.0f;
	else if(tui_key_repeat(KEY_PAGE_DOWN, &app->prompt_key_ms)) app->prompt_scroll += view_h * 0.8f;
	else if(tui_key_repeat(KEY_PAGE_UP, &app->prompt_key_ms)) app->prompt_scroll -= view_h * 0.8f;
	if(app->prompt_scroll < 0.0f) app->prompt_scroll = 0.0f;
	if(app->prompt_scroll > max_sc) app->prompt_scroll = max_sc;

	BeginScissorMode((int)(pbox.x + 2.0f), (int)(pbox.y + 2.0f), (int)(pbox.width - 4.0f), (int)(pbox.height - 4.0f));
	draw_prompt_wrapped(app->tr.font_reg, app->pending_prompt, pbox.x + 12.0f, pbox.y + 10.0f - app->prompt_scroll, inner_w, 13.5f, TUI_TEXT, true, pbox.y, pbox.y + pbox.height);
	EndScissorMode();

	if(max_sc > 0.5f)
	{
		const float sb_x = pbox.x + pbox.width - 11.0f;
		const float sb_h = pbox.height - 12.0f;
		float th = sb_h * (view_h / total_h);
		if(th < 24.0f) th = 24.0f;
		const float ty = pbox.y + 6.0f + ((sb_h - th) * (app->prompt_scroll / max_sc));
		DrawRectangle((int)sb_x, (int)ty, 7, (int)th, TUI_CYAN);
	}

	const float by = mr.y + mr.height - 52.0f;
	const bool do_no = IsKeyPressed(KEY_N) || IsKeyPressed(KEY_ESCAPE)
		|| tui_action((Rectangle){ mr.x + 20.0f, by, 236.0f, 36.0f }, "N/Esc", "No, Back to Start", app->tr.font_reg, app->tr.font_bold, TUI_RED, false, true);
	const bool do_yes = !do_no && (IsKeyPressed(KEY_Y) || IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)
		|| tui_action((Rectangle){ mr.x + mr.width - 266.0f, by, 246.0f, 36.0f }, "Y/Enter", "Yes, Send Prompt", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, true, true));

	if(do_no)
	{
		// A session that has bookmarks is kept, with the goal it was given.
		stop_emu(app);
		app->banner_err[0] = 0;
		goto_sessions(app);
		text_edit_set(&app->goal, "");
		return;
	}
	if(do_yes)
	{
		launch_new_session(app);
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Y/Enter", "Yes, Send Prompt" },
		{ "N/Esc", "No, Back to Start" },
		{ "Up/Down/PgUp/PgDn", "Scroll Prompt" }
	};
	tui_footer(hints, 3, app->tr.font_reg, app->tr.font_bold);
}

typedef struct ws_tab_desc
{
	const char *label;
	const char *hint;
	char badge[48];
	Color accent;
	bool good; // a green badge
}
ws_tab_desc_t;

static Color dimmed(Color c, int percent)
{
	return (Color){ (unsigned char)((c.r * percent) / 100), (unsigned char)((c.g * percent) / 100), (unsigned char)((c.b * percent) / 100), 255 };
}

// The width of a tab of the workspace bar. Drawn at x, and asked for a click, when `clicked` is given.
static float ws_tab(const app_state_t *app, const ws_tab_desc_t *d, float x, bool hints, bool active, bool *clicked)
{
	const float bar_h = 30.0f;
	const float label_w = MeasureTextEx(app->tr.font_bold, d->label, 13.5f, 0.0f).x;
	const float hint_w = hints ? (MeasureTextEx(app->tr.font_reg, d->hint, 12.5f, 0.0f).x + 8.0f) : 0.0f;
	const float badge_w = d->badge[0] ? (MeasureTextEx(app->tr.font_bold, d->badge, 13.0f, 0.0f).x + 22.0f) : 0.0f;
	const float tw = 10.0f + label_w + 8.0f + hint_w + badge_w + 2.0f;

	if(!clicked)
	{
		return tw;
	}

	const Rectangle tr = { x, 3.0f, tw, bar_h - 4.0f };
	const bool hov = !app->confirm_close && CheckCollisionPointRec(GetMousePosition(), tr);
	// A tab that is not the open one keeps its colour, far back.
	const Color line = active ? d->accent : dimmed(d->accent, 30);
	const Color text = active ? d->accent : dimmed(d->accent, hov ? 70 : 45);
	DrawRectangleRec(tr, active ? TUI_SEL_BG : (hov ? TUI_HOV_BG : TUI_BAR_BG));
	DrawRectangle((int)tr.x, (int)(bar_h - 2.0f), (int)tr.width, 2, line);
	DrawTextEx(app->tr.font_bold, d->label, (Vector2){ tr.x + 10.0f, tr.y + 6.0f }, 13.5f, 0.0f, text);
	if(hints)
	{
		DrawTextEx(app->tr.font_reg, d->hint, (Vector2){ tr.x + 18.0f + label_w, tr.y + 6.0f }, 12.5f, 0.0f, TUI_MUTED);
	}
	if(d->badge[0])
	{
		tui_badge(tr.x + 18.0f + label_w + hint_w, tr.y + 3.0f, d->badge,
			d->good ? (Color){ 18, 62, 46, 255 } : TUI_PANEL, d->good ? TUI_GREEN : TUI_AMBER, app->tr.font_bold);
	}
	*clicked = hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
	return tw;
}

static void screen_closing(app_state_t *app)
{
	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();
	const Rectangle box = { (w - 560.0f) * 0.5f, (h - 150.0f) * 0.5f, 560.0f, 150.0f };
	char line[200];

	draw_tui_topbar(app, "/ closing-session");
	tui_box(box, "CLOSING SESSION", NULL, TUI_BORDER_HI, TUI_AMBER, TUI_PANEL, app->tr.font_bold);
	tui_spinner((Vector2){ box.x + 54.0f, box.y + 76.0f }, 22.0f, TUI_AMBER);
	snprintf(line, sizeof(line), "Closing %.120s", app->sess.name[0] ? app->sess.name : path_basename(app->rom_path));
	DrawTextEx(app->tr.font_bold, line, (Vector2){ box.x + 100.0f, box.y + 46.0f }, 15.0f, 0.0f, TUI_BRIGHT);
	DrawTextEx(app->tr.font_reg, "The agent is asked to stop, with everything it started.", (Vector2){ box.x + 100.0f, box.y + 72.0f }, 13.5f, 0.0f, TUI_MUTED);
	DrawTextEx(app->tr.font_reg, "It is given a moment to do so by itself.", (Vector2){ box.x + 100.0f, box.y + 92.0f }, 13.5f, 0.0f, TUI_MUTED);
	while(GetCharPressed())
	{
	}

	activity_view_poll(&app->activity);
	if(app->closing && plat_task_done(app->closing))
	{
		app->closing = NULL;
	}
	if(!app->closing && !activity_view_busy(&app->activity))
	{
		close_to_sessions(app);
	}
}

static void screen_workspace(app_state_t *app)
{
	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();
	const float bar_h = 30.0f;
	const Rectangle body_r = { 0.0f, bar_h, w, h - bar_h };

	// Poll PTY output continuously regardless of active tab & stream to chat logs
	if(app->pty)
	{
		u8 buf[8192];
		for(int iter = 0; iter < 64; ++iter)
		{
			const int n = plat_pty_read(app->pty, buf, (int)sizeof(buf));
			if(n > 0)
			{
				term_feed(&app->term, buf, (size_t)n);
				chat_log_output(app, buf, n);
			}
			else
			{
				break;
			}
		}
		const bool was_alive = app->pty_alive;
		app->pty_alive = plat_pty_alive(app->pty, &app->pty_exit_code);
		if(WARM_NONE != app->warm)
		{
			warm_mcp(app);
		}
		if(was_alive && !app->pty_alive)
		{
			// Asked once, when it ends: it is read from the session's directory.
			char id[128];
			app->chat_kept = studio_session_native_id(&app->sess, id, sizeof(id));
		}

		// An agent told to carry on a conversation it does not have says so and ends at once (Claude Code).
		// The session then gets a new conversation, started on the prompt it began with. One that was typed
		// to ended because of that, whatever it was.
		if(!app->pty_alive && app->resumed && !app->typed_to && (0 != app->pty_exit_code) && ((plat_get_ms() - app->launch_ms) < RESUME_FAIL_MS))
		{
			studio_session_forget_native_id(&app->sess);
			if(start_workspace(app, false))
			{
				ws_notice(app, "The saved conversation could not be resumed: started a new one.");
			}
			else
			{
				app->sess_open = false;
				goto_sessions(app);
			}
			return;
		}
	}

	if(app->term_ready)
	{
		static u64 sync_since = 0;
		if(app->term.sync_active)
		{
			const u64 now = plat_get_ms();
			if(0 == sync_since)
			{
				sync_since = now;
			}
			else if((now - sync_since) > 200)
			{
				term_end_sync(&app->term);
				sync_since = 0;
			}
		}
		else
		{
			sync_since = 0;
		}
		int cols = 0, rows = 0;
		term_renderer_grid_size(&app->tr, body_r, &cols, &rows);
		if((cols != app->term.cols) || (rows != app->term.rows))
		{
			term_resize(&app->term, cols, rows);
			if(app->pty)
			{
				plat_pty_resize(app->pty, cols, rows);
			}
		}
	}

	// Poll Activity/Findings and Stats continuously
	activity_view_poll(&app->activity);
	stats_view_poll(&app->stats);

	// Non-conflicting tab shortcuts: Alt+1 .. Alt+4
	const bool alt = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
	bool switched_tab = false;
	for(int i = 0; alt && !app->confirm_close && (i < TAB_COUNT); ++i)
	{
		if(IsKeyPressed(KEY_ONE + i))
		{
			app->tab = (ws_tab_t)i;
			switched_tab = true;
		}
	}

	ws_tab_desc_t tabs[TAB_COUNT] = {
		{ "Activity", "(Alt+1)", "", TUI_AMBER, false },
		{ "TAS Research", "(Alt+2)", "", TUI_CYAN, false },
		{ "Stats", "(Alt+3)", "", TUI_GREEN, false },
		{ "Playground", "(Alt+4)", "", TUI_MAUVE, false }
	};
	// A tab says what came since it was last the open one. The open one has seen it all.
	if(TAB_ACTIVITY == app->tab)
	{
		activity_data_seen(&app->activity.data);
	}
	else if(TAB_STATS == app->tab)
	{
		stats_view_seen(&app->stats);
	}
	activity_data_badge(&app->activity.data, tabs[TAB_ACTIVITY].badge, sizeof(tabs[TAB_ACTIVITY].badge), &tabs[TAB_ACTIVITY].good);
	if(tabs[TAB_ACTIVITY].good)
	{
		tabs[TAB_ACTIVITY].accent = TUI_GREEN;
	}
	stats_view_badge(&app->stats, tabs[TAB_STATS].badge, sizeof(tabs[TAB_STATS].badge), &tabs[TAB_STATS].good);
	if(app->emu_active)
	{
		snprintf(tabs[TAB_PLAYGROUND].badge, sizeof(tabs[TAB_PLAYGROUND].badge), "%s", app->emu.paused ? "PAUSED" : "RUNNING");
		tabs[TAB_PLAYGROUND].good = !app->emu.paused;
	}

	DrawRectangle(0, 0, (int)w, (int)bar_h, TUI_BAR_BG);
	tui_hline(0.0f, bar_h, w, TUI_BORDER);
	tui_badge(6.0f, 5.0f, "PNES", TUI_CYAN, TUI_BAR_BG, app->tr.font_bold);

	// The shortcuts go first when the tabs would run into [New Session].
	float tx = 62.0f;
	float need = tx;
	for(int i = 0; i < TAB_COUNT; ++i)
	{
		need += ws_tab(app, tabs + i, 0.0f, true, false, NULL) + 6.0f;
	}
	const bool hints = (need <= (w - 160.0f));
	for(int i = 0; i < TAB_COUNT; ++i)
	{
		bool clicked = false;
		tx += ws_tab(app, tabs + i, tx, hints, (ws_tab_t)i == app->tab, &clicked) + 6.0f;
		if(clicked)
		{
			app->tab = (ws_tab_t)i;
			switched_tab = true;
		}
	}

	// Right side: Agent | ROM | [Close Session]
	if(tui_action((Rectangle){ w - 152.0f, 3.0f, 146.0f, bar_h - 6.0f }, NULL, "Close Session", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, !app->confirm_close))
	{
		if(!app->pty_alive)
		{
			// Nothing is running that closing would stop.
			begin_close(app);
			return;
		}
		app->confirm_close = true;
		while(GetCharPressed())
		{
		}
	}
	{
		const bool notice = app->ws_notice[0] && (plat_get_ms() < app->ws_notice_until_ms);
		char meta[256];
		if(notice)
		{
			snprintf(meta, sizeof(meta), "%s", app->ws_notice);
		}
		else
		{
			snprintf(meta, sizeof(meta), "%.60s%s%.48s  |  %.100s", app->sess.name, app->sess.name[0] ? "  |  " : "",
				app->agents[app->selected_agent].display_name, path_basename(app->rom_path));
		}
		const Vector2 sz = MeasureTextEx(app->tr.font_reg, meta, 13.0f, 0.0f);
		if(notice || ((w - 166.0f - sz.x) > (tx + 12.0f)))
		{
			if(notice)
			{
				DrawRectangle((int)(w - 174.0f - sz.x), 1, (int)(sz.x + 16.0f), (int)bar_h - 2, TUI_BAR_BG);
			}
			DrawTextEx(app->tr.font_reg, meta, (Vector2){ w - 166.0f - sz.x, 8.0f }, 13.0f, 0.0f, notice ? TUI_AMBER : TUI_MUTED);
		}
	}

	// Active tab body
	if(TAB_ACTIVITY == app->tab)
	{
		while(GetCharPressed())
		{
		}
		activity_view_draw(&app->activity, body_r, app->rom_path, app->tr.font_reg, app->tr.font_bold, !app->confirm_close);
	}
	else if(TAB_RESEARCH == app->tab)
	{
		// On the line that says the agent ended: the way back into its chat. A click on it is not one in the
		// terminal under it, which would begin a selection there.
		const bool ended = app->pty && !app->pty_alive;
		const Rectangle resume_r = { body_r.x + body_r.width - 236.0f, body_r.y + body_r.height - 31.0f, 224.0f, 28.0f };
		const bool on_resume = ended && CheckCollisionPointRec(GetMousePosition(), resume_r);
		if(!switched_tab && !app->confirm_close && !on_resume)
		{
			const bool typing = app->pty_alive && (WARM_TYPED != app->warm) && (WARM_OPEN != app->warm);
			term_renderer_input(&app->tr, &app->term, typing ? pty_write_logged : NULL, app, body_r, true);
		}
		else
		{
			while(GetCharPressed())
			{
			}
		}
		term_renderer_draw(&app->tr, &app->term, body_r, !app->confirm_close, app->pty_alive, app->pty_exit_code);
		if(ended)
		{
			const bool can = !app->confirm_close && !switched_tab;
			const bool key = can && !alt && !IsKeyDown(KEY_LEFT_CONTROL) && !IsKeyDown(KEY_RIGHT_CONTROL) && IsKeyPressed(KEY_R);
			if(tui_action(resume_r, "R", app->chat_kept ? "Resume Chat" : "Start New Chat", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, true, can) || key)
			{
				resume_chat(app);
				return;
			}
		}
	}
	else if(TAB_STATS == app->tab)
	{
		while(GetCharPressed())
		{
		}
		stats_view_draw(&app->stats, body_r, app->tr.font_reg, app->tr.font_bold, !app->confirm_close);
	}
	else if(app->emu_active)
	{
		draw_game(app, body_r, true, !switched_tab && !app->confirm_close);
	}
	else
	{
		while(GetCharPressed())
		{
		}
		const Rectangle er = { body_r.x + 24.0f, body_r.y + 24.0f, body_r.width - 48.0f, 56.0f };
		tui_box(er, "PLAYGROUND", NULL, TUI_RED, TUI_RED, TUI_PANEL, app->tr.font_bold);
		DrawTextEx(app->tr.font_bold, app->game_err[0] ? app->game_err : "No game is loaded.", (Vector2){ er.x + 14.0f, er.y + 24.0f }, 13.5f, 0.0f, TUI_RED);
	}

	// Confirmation modal before ending the running agent
	if(app->confirm_close)
	{
		DrawRectangle(0, 0, (int)w, (int)h, (Color){ 6, 8, 12, 190 });
		const float mw = 580.0f, mh = 166.0f;
		const Rectangle mr = { (w - mw) * 0.5f, (h - mh) * 0.5f, mw, mh };
		tui_box(mr, "CLOSE SESSION?", "confirm", TUI_RED, TUI_RED, TUI_PANEL, app->tr.font_bold);

		DrawTextEx(app->tr.font_bold, "Stop the agent and go back to the sessions?", (Vector2){ mr.x + 20.0f, mr.y + 30.0f }, 14.5f, 0.0f, TUI_BRIGHT);
		DrawTextEx(app->tr.font_reg, "What it is doing right now, searches and Playground included, is stopped.", (Vector2){ mr.x + 20.0f, mr.y + 56.0f }, 13.5f, 0.0f, TUI_MUTED);
		DrawTextEx(app->tr.font_reg, "The session is kept, and can be resumed from the list.", (Vector2){ mr.x + 20.0f, mr.y + 76.0f }, 13.5f, 0.0f, TUI_MUTED);

		// Closing stops what is running, so it takes the one key that means it. Enter is the way out.
		const bool do_quit = IsKeyPressed(KEY_Y)
			|| tui_action((Rectangle){ mr.x + 20.0f, mr.y + mh - 52.0f, 236.0f, 36.0f }, "Y", "Close Session", app->tr.font_reg, app->tr.font_bold, TUI_RED, false, true);
		const bool do_cancel = !do_quit && (IsKeyPressed(KEY_N) || IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_ESCAPE)
			|| tui_action((Rectangle){ mr.x + mw - 236.0f, mr.y + mh - 52.0f, 216.0f, 36.0f }, "N/Enter", "Keep Running", app->tr.font_reg, app->tr.font_bold, TUI_CYAN, true, true));

		if(do_quit)
		{
			begin_close(app);
			return;
		}
		if(do_cancel)
		{
			app->confirm_close = false;
			while(GetCharPressed())
			{
			}
		}
	}
}

int main(int argc, const char *argv[])
{
	static app_state_t app;
	memset(&app, 0, sizeof(app));
	text_edit_init(&app.goal, (u32)sizeof(app.sess.goal) - 1, TEXT_EDIT_MULTILINE);
	text_edit_init(&app.new_name, SESSION_NAME_MAX, 0);
	resolve_repo_root(app.repo_root);
	snprintf(app.assets_dir, sizeof(app.assets_dir), "%s/studio/assets", app.repo_root);

	// Everything studio keeps is where its configuration is: the sessions, each a directory of its own, and what
	// is known about each ROM. Nothing of it is in the checkout.
	char kept[1024];
	config_load(&app.cfg);
	memcpy(emu_bindings, app.cfg.bindings, sizeof(emu_bindings));
	config_dir(&app.cfg, kept, sizeof(kept));
	studio_sessions_root(kept, app.sessions_root, sizeof(app.sessions_root));
	snprintf(app.data_dir, sizeof(app.data_dir), "%s/data", kept);

	// One studio at a time: two would write the agent configuration of a checkout under each other, and could
	// open the same session. Asking how to use it is the one thing that needs no lock.
	bool wants_help = false;
	for(int i = 1; i < argc; ++i)
	{
		wants_help = wants_help || (0 == strcmp(argv[i], "--help")) || (0 == strcmp(argv[i], "-h"));
	}
	if(!wants_help)
	{
		char lock_path[1152];
		snprintf(lock_path, sizeof(lock_path), "%s/studio.lock", kept);
		plat_mkdir_p(kept);
		if(!plat_instance_lock(lock_path))
		{
			if(plat_file_exists(lock_path))
			{
				fprintf(stderr, "pnes-studio is already running: only one at a time (%s).\n", lock_path);
			}
			else
			{
				fprintf(stderr, "Unable to create %s\n", lock_path);
			}
			return 1;
		}
	}

	if(argc > 1)
	{
		int i = 1;
		if((0 == strcmp(argv[i], "--help")) || (0 == strcmp(argv[i], "-h")))
		{
			printf("Usage: %s [--install claude|agy] [--clean-agent]\n", argv[0]);
			return 0;
		}
		if(0 == strcmp(argv[i], "--clean-agent"))
		{
			if(!agent_clean_all(app.repo_root))
			{
				fprintf(stderr, "Failed to clean agent files in %s\n", app.repo_root);
				return 1;
			}
			printf("Cleaned all generated agent configuration files in %s\n", app.repo_root);
			return 0;
		}
		if(0 == strcmp(argv[i], "--install"))
		{
			if((i + 1) >= argc)
			{
				fprintf(stderr, "--install requires a target: claude or agy\n");
				return 1;
			}
			agent_kind_t kind;
			if(!agent_parse_id(argv[++i], &kind))
			{
				fprintf(stderr, "Unknown agent '%s' (expected claude or agy)\n", argv[i]);
				return 1;
			}
			char err[256] = { 0 };
			if(!agent_install(app.repo_root, kind, err, sizeof(err)))
			{
				fprintf(stderr, "Install failed: %s\n", err);
				return 1;
			}
			printf("Installed %s configuration into %s\n", argv[i], app.repo_root);
			return 0;
		}
		fprintf(stderr, "Unknown option: %s\n", argv[i]);
		return 1;
	}

	agent_detect_all(app.agents);
	models_init(&app.models);
	{
		agent_kind_t saved_kind;
		if(app.cfg.default_agent[0] && agent_parse_id(app.cfg.default_agent, &saved_kind))
		{
			app.agent_cursor = (int)saved_kind;
		}
	}
	stats_view_init(&app.stats, app.sessions_root);
	activity_view_init(&app.activity, app.sessions_root);
	goto_sessions(&app);

	// On a scaled display the window and everything drawn in it grow by the scale, and the layout keeps its units.
	SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI);
	InitWindow(1280, 800, "pnes-studio");
	{
		// Window sizes are in physical pixels. A scaled window can be larger than its monitor.
		const float dpi = GetWindowScaleDPI().x;
		const int monitor = GetCurrentMonitor();
		const int max_w = (GetMonitorWidth(monitor) * 9) / 10;
		const int max_h = (GetMonitorHeight(monitor) * 9) / 10;
		const int min_w = (int)(900.0f * dpi);
		const int min_h = (int)(600.0f * dpi);
		if((max_w > 0) && (max_h > 0))
		{
			SetWindowMinSize((min_w < max_w) ? min_w : max_w, (min_h < max_h) ? min_h : max_h);
			if((GetRenderWidth() > max_w) || (GetRenderHeight() > max_h))
			{
				SetWindowSize((GetRenderWidth() < max_w) ? GetRenderWidth() : max_w, (GetRenderHeight() < max_h) ? GetRenderHeight() : max_h);
			}
		}
		else
		{
			SetWindowMinSize(min_w, min_h);
		}
	}
	SetTargetFPS(60);
	SetExitKey(KEY_NULL);

	term_renderer_init(&app.tr, app.assets_dir, 16.0f);

#ifndef PNES_WIN
	// The icon of the window (res/regen_icon.py). On Windows the window has it from the executable.
	{
		char icon_path[1200];
		snprintf(icon_path, sizeof(icon_path), "%s/logo.png", app.assets_dir);
		if(plat_file_exists(icon_path))
		{
			const Image icon = LoadImage(icon_path);
			SetWindowIcon(icon);
			UnloadImage(icon);
		}
	}
#endif

	crt_intro_t crt;
	crt_intro_init(&crt, GetRenderWidth(), GetRenderHeight());

	while(!WindowShouldClose())
	{
		const bool use_crt = crt_intro_begin(&crt);
		if(!use_crt)
		{
			BeginDrawing();
		}
		ClearBackground(TUI_BG);

		tick_game(&app);
		switch(app.screen)
		{
			case SCREEN_SESSIONS:		screen_sessions(&app); break;
			case SCREEN_AGENT:			screen_agent(&app); break;
			case SCREEN_MODEL:			screen_model(&app); break;
			case SCREEN_MODE:			screen_mode(&app); break;
			case SCREEN_PICK_ROM:		screen_pick_rom(&app); break;
			case SCREEN_PICK_REPLAY:	screen_pick_replay(&app); break;
			case SCREEN_BOOKMARKS:		screen_bookmarks(&app); break;
			case SCREEN_PLAY:			screen_play(&app); break;
			case SCREEN_GOAL:			screen_goal(&app); break;
			case SCREEN_CONFIRM_LAUNCH:	screen_confirm_launch(&app); break;
			case SCREEN_WORKSPACE:		screen_workspace(&app); break;
			case SCREEN_CLOSING:		screen_closing(&app); break;
		}

		if(use_crt)
		{
			crt_intro_end(&crt);
		}
		else
		{
			EndDrawing();
		}
	}

	// The window goes first. The agent of a session that is still open is ended after it: that takes the moment
	// the agent is given, which a window that is going is not kept for.
	plat_pty_t *last_agent = app.pty;
	app.pty = NULL;
	crt_intro_shutdown(&crt);
	models_shutdown(&app.models);
	ui_picker_free(&app.picker);
	leave_draft(&app);
	close_session(&app);
	stop_emu(&app);
	free(app.sessions);
	term_renderer_free(&app.tr);
	CloseWindow();
	if(app.closing)
	{
		plat_task_join(app.closing);
	}
	plat_pty_close(last_agent);
	return 0;
}
