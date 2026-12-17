#include <raylib.h>

#include <emu_view.h>
#include <session.h>

#include "activity_view.h"
#include "agent.h"
#include "bookmarks.h"
#include "config.h"
#include "crt_intro.h"
#include "models.h"
#include "plat.h"
#include "stats_view.h"
#include "term.h"
#include "term_render.h"
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef enum app_screen
{
	SCREEN_AGENT = 0,
	SCREEN_MODEL,
	SCREEN_MODE,
	SCREEN_PICK_ROM,
	SCREEN_PICK_REPLAY,
	SCREEN_BOOKMARKS,
	SCREEN_PLAY,
	SCREEN_GOAL,
	SCREEN_CONFIRM_LAUNCH,
	SCREEN_WORKSPACE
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
	char save_dir[1088];
	char assets_dir[1088];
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

	char goal[1024];
	int goal_len;
	u64 goal_bs_ms;

	char pending_prompt[4096];
	float prompt_scroll;
	u64 prompt_key_ms;

	// The game of the session: started in the play setup or with the workspace, gone with the session.
	emu_view_t emu;
	bool emu_active;
	bool game_shown;
	char game_err[256];

	ws_tab_t tab;
	bool confirm_new_session;
	term_state_t term;
	bool term_ready;
	term_renderer_t tr;
	plat_pty_t *pty;
	bool pty_alive;
	int pty_exit_code;

	// Chat I/O debug logging
	char chat_log_path[1200];
	char chat_raw_path[1200];
	FILE *chat_log_fp;
	FILE *chat_raw_fp;
	int strip_state; // 0=ground, 1=ESC, 2=CSI, 3=OSC

	activity_view_t activity;
	stats_view_t stats;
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
	plat_mkdir_p(app->save_dir);

	char stamp[32];
	const time_t now = time(NULL);
	strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));

	snprintf(app->chat_log_path, sizeof(app->chat_log_path), "%.1080s/studio-chat-%s.log", app->save_dir, stamp);
	snprintf(app->chat_raw_path, sizeof(app->chat_raw_path), "%.1080s/studio-chat-%s.raw.log", app->save_dir, stamp);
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
}

// Kept while it is of the selected ROM: the play setup and the Playground are the same console.
static bool ensure_game(app_state_t *app, bool start_paused)
{
	if(app->emu_active && (0 == strcmp(app->emu.consoles[0].session.rom_id, app->rom_id)))
	{
		return true;
	}

	stop_emu(app);
	session_dir = app->save_dir;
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
	if(start_paused)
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
		bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
	}
	app->game_shown = shown;
}

static bool start_workspace(app_state_t *app)
{
	stop_workspace(app);
	app->banner_err[0] = 0;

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

	stats_view_reset_files(&app->stats);
	activity_view_reset(&app->activity);
	plat_mkdir_p(app->save_dir);

	char prompt[4096];
	agent_build_prompt(app->workflow, app->rom_rel, app->replay_rel, app->goal, &app->bookmarks, prompt, sizeof(prompt));

	const char *argv[32];
	char storage[32][512];
	agent_build_argv(&app->agents[app->selected_agent], app->repo_root, app->launch_model, app->launch_effort, prompt, argv, storage);
	chat_log_open(app, argv);

	char env_stats[1152], env_live[1152], env_save[1152], env_act[1152], env_find[1152], env_media[1152];
	snprintf(env_stats, sizeof(env_stats), "PNES_TAS_STATS_FILE=%s", app->stats.stats_path);
	snprintf(env_live, sizeof(env_live), "PNES_TAS_LIVE_STATS=%s", app->stats.live_path);
	snprintf(env_save, sizeof(env_save), "PNES_TAS_SAVE=%s", app->save_dir);
	snprintf(env_act, sizeof(env_act), "PNES_TAS_ACTIVITY_FILE=%s", app->activity.data.activity_path);
	snprintf(env_find, sizeof(env_find), "PNES_TAS_FINDINGS_FILE=%s", app->activity.data.findings_path);
	snprintf(env_media, sizeof(env_media), "PNES_TAS_MEDIA_DIR=%s", app->activity.data.media_dir);
	const char *env_kv[] = {
		env_stats, env_live, env_save, env_act, env_find, env_media,
		"PNES_STUDIO_PLAYGROUND=1",
		"CLAUDE_CODE_DISABLE_AUTO_MEMORY=1",
		NULL
	};

	app->pty = plat_pty_spawn(argv, app->repo_root, env_kv, cols, rows);
	if(!app->pty)
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "Failed to launch %s (%s).",
			app->agents[app->selected_agent].display_name, app->agents[app->selected_agent].exe_name);
		stop_workspace(app);
		return false;
	}

	app->pty_alive = true;
	app->pty_exit_code = 0;
	app->tab = TAB_RESEARCH;
	app->confirm_new_session = false;
	app->screen = SCREEN_WORKSPACE;

	// Without a game the Playground says why: the session is still worth having.
	ensure_game(app, !app->cfg.keep_game_running);
	return true;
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

static float draw_ascii_banner(const app_state_t *app, float y)
{
	static const char *const art[] = {
		"\xe2\x96\x88\xe2\x96\x80\xe2\x96\x88 \xe2\x96\x88\xe2\x96\x84\xe2\x96\x91\xe2\x96\x88 \xe2\x96\x88\xe2\x96\x80\xe2\x96\x80 \xe2\x96\x88\xe2\x96\x80   \xe2\x96\x88\xe2\x96\x80 \xe2\x96\x80\xe2\x96\x88\xe2\x96\x80 \xe2\x96\x88\xe2\x96\x91\xe2\x96\x88 \xe2\x96\x88\xe2\x96\x80\xe2\x96\x84 \xe2\x96\x88 \xe2\x96\x88\xe2\x96\x80\xe2\x96\x88",
		"\xe2\x96\x88\xe2\x96\x80\xe2\x96\x80 \xe2\x96\x88\xe2\x96\x91\xe2\x96\x80\xe2\x96\x88 \xe2\x96\x88\xe2\x96\x88\xe2\x96\x84 \xe2\x96\x84\xe2\x96\x88   \xe2\x96\x84\xe2\x96\x88 \xe2\x96\x91\xe2\x96\x88\xe2\x96\x91 \xe2\x96\x88\xe2\x96\x84\xe2\x96\x88 \xe2\x96\x88\xe2\x96\x84\xe2\x96\x80 \xe2\x96\x88 \xe2\x96\x88\xe2\x96\x84\xe2\x96\x88"
	};
	DrawTextEx(app->tr.font_bold, art[0], (Vector2){ 24.0f, y }, 18.0f, 0.0f, TUI_CYAN);
	DrawTextEx(app->tr.font_bold, art[1], (Vector2){ 24.0f, y + 20.0f }, 18.0f, 0.0f, TUI_MAUVE);
	DrawTextEx(app->tr.font_reg, "AI-assisted NES glitch hunting & TAS workbench", (Vector2){ 24.0f, y + 46.0f }, 13.5f, 0.0f, TUI_MUTED);
	return y + 72.0f;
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
	if((idx < 0) || (idx >= AGENT_COUNT))
	{
		return;
	}
	if(!app->agents[idx].found)
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "%s (%s) is not installed or not on PATH.",
			app->agents[idx].display_name, app->agents[idx].exe_name);
		return;
	}
	char err[256] = { 0 };
	if(agent_install(app->repo_root, app->agents[idx].kind, err, sizeof(err)))
	{
		app->selected_agent = app->agents[idx].kind;
		app->agent_installed = true;
		snprintf(app->cfg.default_agent, sizeof(app->cfg.default_agent), "%s", app->agents[idx].id);
		config_save(&app->cfg);
		app->banner_err[0] = 0;
		app->mode_cursor = 0;
		enter_model_screen(app, false);
	}
	else
	{
		snprintf(app->banner_err, sizeof(app->banner_err), "Install failed: %s", err);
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
	else if(IsKeyPressed(KEY_THREE)) { app->agent_cursor = 2; select_agent_now(app, 2); return; }
	else if(IsKeyPressed(KEY_R)) { agent_detect_all(app->agents); }
	else if(IsKeyPressed(KEY_ENTER)) { select_agent_now(app, app->agent_cursor); return; }

	const float w = (float)GetScreenWidth() - 48.0f;
	const Rectangle list_box = { 24.0f, y, w, 178.0f };
	tui_box(list_box, "SELECT CODING AGENT", "clean isolated launch (no global memory/config)", TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	const Vector2 mp = GetMousePosition();
	const bool mmoved = tui_mouse_moved();
	int clicked = -1;
	for(int i = 0; i < AGENT_COUNT; ++i)
	{
		const agent_info_t *a = app->agents + i;
		const Rectangle row = { list_box.x + 10.0f, list_box.y + 22.0f + ((float)i * 48.0f), list_box.width - 20.0f, 42.0f };
		const bool hov = CheckCollisionPointRec(mp, row);
		if(hov && (mmoved || IsMouseButtonPressed(MOUSE_BUTTON_LEFT)))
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
	const char *mcp_dst = (AGENT_CLAUDE == cur->kind) ? ".mcp.json"
		: ((AGENT_AGY == cur->kind) ? ".agents/plugins/pnes/{plugin.json, mcp_config.json}" : ".codex/config.toml (+ -c overrides)");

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
		{ "R", "Rescan PATH" }
	};
	tui_footer(hints, 4, app->tr.font_reg, app->tr.font_bold);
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

	bool model_changed = false;
	if(app->models.count > 0)
	{
		if(IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_J))
		{
			app->model_cursor = (app->model_cursor + 1) % app->models.count;
			model_changed = true;
		}
		else if(IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_K))
		{
			app->model_cursor = (app->model_cursor + app->models.count - 1) % app->models.count;
			model_changed = true;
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
					app->model_cursor = k;
					model_changed = true;
					break;
				}
			}
		}
	}

	if(model_changed && (app->models.count > 0))
	{
		cur_m = app->models.items + app->model_cursor;
		app->effort_cursor = cur_m->default_effort;
		apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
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
	const bool mmoved = tui_mouse_moved();
	BeginScissorMode((int)(list_box.x + 6.0f), (int)inner_y, (int)(list_box.width - 12.0f), (int)inner_h);
	for(int i = app->model_scroll; (i < app->models.count) && (i < (app->model_scroll + vis_rows + 1)); ++i)
	{
		const model_option_t *m = app->models.items + i;
		const Rectangle row = { list_box.x + 10.0f, inner_y + ((float)(i - app->model_scroll) * row_h), list_box.width - 28.0f, row_h - 4.0f };
		const bool hov = CheckCollisionPointRec(mp, list_box) && CheckCollisionPointRec(mp, row);
		if(hov && mmoved && (i != app->model_cursor))
		{
			app->model_cursor = i;
			cur_m = app->models.items + i;
			app->effort_cursor = cur_m->default_effort;
			apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
		}
		if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			if(i == app->model_cursor)
			{
				apply_model_selection(app, app->model_cursor, app->effort_cursor, true);
				EndScissorMode();
				app->screen = SCREEN_MODE;
				return;
			}
			app->model_cursor = i;
			cur_m = app->models.items + i;
			app->effort_cursor = cur_m->default_effort;
			apply_model_selection(app, app->model_cursor, app->effort_cursor, false);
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
			if(AGENT_CODEX == app->selected_agent)
			{
				snprintf(preview, sizeof(preview), "Launch flags:  --model %s  -c model_reasoning_effort=\"%s\"", fm, fe);
			}
			else
			{
				snprintf(preview, sizeof(preview), "Launch flags:  --model %s  --effort %s", fm, fe);
			}
		}
		else if(fm[0])
		{
			snprintf(preview, sizeof(preview), "Launch flags:  --model %s", fm);
		}
		else if(fe[0])
		{
			if(AGENT_CODEX == app->selected_agent)
			{
				snprintf(preview, sizeof(preview), "Launch flags:  -c model_reasoning_effort=\"%s\"", fe);
			}
			else
			{
				snprintf(preview, sizeof(preview), "Launch flags:  --effort %s", fe);
			}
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

static void launch_mode(app_state_t *app, int idx)
{
	stop_emu(app);
	app->workflow = (0 == idx) ? WORKFLOW_SEARCH : WORKFLOW_IMPROVE;
	app->goal[0] = 0;
	app->goal_len = 0;
	app->banner_err[0] = 0;
	ui_picker_open(&app->picker, picker_start_dir(app));
	app->screen = SCREEN_PICK_ROM;
}

static void screen_mode(app_state_t *app)
{
	draw_tui_topbar(app, "/ select-workflow");
	float y = draw_ascii_banner(app, 44.0f);
	y = draw_error_box(app, y);

	if(IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_J) || IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_K))
	{
		app->mode_cursor ^= 1;
	}
	else if(IsKeyPressed(KEY_ONE)) { launch_mode(app, 0); return; }
	else if(IsKeyPressed(KEY_TWO)) { launch_mode(app, 1); return; }
	else if(IsKeyPressed(KEY_M)) { enter_model_screen(app, false); return; }
	else if(IsKeyPressed(KEY_ENTER)) { launch_mode(app, app->mode_cursor); return; }
	else if(IsKeyPressed(KEY_ESCAPE)) { app->banner_err[0] = 0; app->screen = SCREEN_AGENT; return; }

	const float w = (float)GetScreenWidth() - 48.0f;
	const Rectangle menu_box = { 24.0f, y, w, 170.0f };
	tui_box(menu_box, "CHOOSE WORKFLOW", "select a task", TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	static const struct { const char *title; const char *skill; const char *summary; Color accent; } modes[2] = {
		{ "Search for Glitches & Strategies", "/pnes-search", "Play in the embedded NES emulator, drop bookmarks (B), then let the AI search every spot.", TUI_CYAN },
		{ "Improve a TAS Movie", "/pnes-improve-tas", "Pick a ROM + FM2/BK2 replay; the AI maps the game, triages segments, and finds frame saves.", TUI_GREEN }
	};

	const Vector2 mp = GetMousePosition();
	const bool mmoved = tui_mouse_moved();
	int clicked = -1;
	for(int i = 0; i < 2; ++i)
	{
		const Rectangle row = { menu_box.x + 12.0f, menu_box.y + 22.0f + ((float)i * 68.0f), menu_box.width - 24.0f, 58.0f };
		const bool hov = CheckCollisionPointRec(mp, row);
		if(hov && (mmoved || IsMouseButtonPressed(MOUSE_BUTTON_LEFT)))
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
		launch_mode(app, clicked);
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
		launch_mode(app, app->mode_cursor);
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Up/Down", "Navigate" },
		{ "Enter", "Select Workflow" },
		{ "1-2", "Quick Pick" },
		{ "M", "Model & Effort" },
		{ "Esc", "Change Agent" }
	};
	tui_footer(hints, 5, app->tr.font_reg, app->tr.font_bold);
}

static void screen_pick_rom(app_state_t *app)
{
	draw_tui_topbar(app, (WORKFLOW_SEARCH == app->workflow) ? "/ search / select-rom" : "/ improve-tas / select-rom");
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
		bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
		app->bm_cursor = 0;
		app->bm_scroll = 0;
		if(WORKFLOW_SEARCH == app->workflow)
		{
			app->screen = SCREEN_BOOKMARKS;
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
		agent_build_prompt(app->workflow, app->rom_rel, app->replay_rel, app->goal, &app->bookmarks, app->pending_prompt, sizeof(app->pending_prompt));
		app->prompt_scroll = 0.0f;
		app->banner_err[0] = 0;
		app->screen = SCREEN_CONFIRM_LAUNCH;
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

static void enter_goal_screen(app_state_t *app)
{
	app->banner_err[0] = 0;
	while(GetCharPressed())
	{
	}
	app->screen = SCREEN_GOAL;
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
		app->banner_err[0] = 0;
		ui_picker_open(&app->picker, picker_start_dir(app));
		app->screen = SCREEN_PICK_ROM;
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
		bookmarks_delete_all(app->save_dir, app->rom_id);
		bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
		app->bm_cursor = 0;
		app->bm_scroll = 0;
	}
	if(IsKeyPressed(KEY_D) && (app->bookmarks.count > 0) && (app->bm_cursor < app->bookmarks.count))
	{
		bookmarks_delete_id(app->save_dir, app->rom_id, app->bookmarks.items[app->bm_cursor].id);
		bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
		if(app->bm_cursor >= app->bookmarks.count) app->bm_cursor = (app->bookmarks.count > 0) ? (app->bookmarks.count - 1) : 0;
	}

	const Rectangle list_r = { panel.x + 12.0f, panel.y + 42.0f, panel.width - 24.0f, panel.height - 54.0f };
	DrawTextEx(app->tr.font_bold, "   ID    FRAME      TITLE & MESSAGE FOR AI", (Vector2){ list_r.x + 6.0f, panel.y + 20.0f }, 13.0f, 0.0f, TUI_MUTED);
	DrawRectangleRec(list_r, TUI_BG);
	DrawRectangleLines((int)list_r.x, (int)list_r.y, (int)list_r.width, (int)list_r.height, TUI_BORDER);

	if(0 == app->bookmarks.count)
	{
		DrawTextEx(app->tr.font_reg,
			"  No bookmarks yet for this ROM.\n\n  Press [P] or [Enter] to launch the embedded emulator, play to the spots\n  you want to investigate, and press [B] to drop a bookmark (Title + Message for AI).",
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
		const bool mmoved = tui_mouse_moved();
		int del_id = -1;
		for(int i = app->bm_scroll; (i < app->bookmarks.count) && ((i - app->bm_scroll) < vis); ++i)
		{
			const studio_bookmark_t *bm = app->bookmarks.items + i;
			const Rectangle row = { list_r.x + 2.0f, list_r.y + 2.0f + ((float)(i - app->bm_scroll) * row_h), list_r.width - 4.0f, row_h - 2.0f };
			const bool hov = CheckCollisionPointRec(mp, row);
			if(hov && (mmoved || IsMouseButtonPressed(MOUSE_BUTTON_LEFT)))
			{
				app->bm_cursor = i;
			}
			const bool sel = (i == app->bm_cursor);
			DrawRectangleRec(row, sel ? TUI_SEL_BG : ((0 == (i & 1)) ? TUI_PANEL : TUI_BG));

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
		if(del_id >= 0)
		{
			bookmarks_delete_id(app->save_dir, app->rom_id, del_id);
			bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
			if(app->bm_cursor >= app->bookmarks.count) app->bm_cursor = (app->bookmarks.count > 0) ? (app->bookmarks.count - 1) : 0;
		}
	}

	const float by = h - TUI_FOOTER_H - 48.0f;
	if(tui_action((Rectangle){ 20.0f, by, 162.0f, 36.0f }, "Esc", "Change ROM", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, true))
	{
		app->banner_err[0] = 0;
		ui_picker_open(&app->picker, picker_start_dir(app));
		app->screen = SCREEN_PICK_ROM;
		return;
	}
	if(app->bookmarks.count > 0)
	{
		if(tui_action((Rectangle){ 194.0f, by, 140.0f, 36.0f }, "C", "Clear All", app->tr.font_reg, app->tr.font_bold, TUI_RED, false, true))
		{
			bookmarks_delete_all(app->save_dir, app->rom_id);
			bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
			app->bm_cursor = 0;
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

	static const tui_hint_t hints[] = {
		{ "P", "Play & Add Bookmarks" },
		{ "S/Enter", "Set Goal & Search" },
		{ "D", "Delete" },
		{ "C", "Clear All" },
		{ "Esc", "Change ROM" }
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

// The game and its side panel: the play setup before a session, the Playground tab during one.
static game_action_t draw_game(app_state_t *app, Rectangle r, bool in_workspace, bool accept_input)
{
	const float side_w = ((r.width * 0.31f) > 356.0f) ? 356.0f : (r.width * 0.31f);
	const float bottom = r.y + r.height;
	const Rectangle emu_r = { r.x, r.y, r.width - side_w, r.height };
	const Rectangle side_r = { r.x + r.width - side_w, r.y, side_w, r.height };
	game_action_t act = GAME_NONE;

	if(!accept_input)
	{
		while(GetCharPressed())
		{
		}
	}
	emu_view_update(&app->emu, accept_input, false);
	if(app->emu.last_bookmark_id > 0)
	{
		bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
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
		DrawTextEx(app->tr.font_bold, "PAUSED: Space to resume", (Vector2){ px, y }, 13.0f, 0.0f, TUI_AMBER);
	}
	y += 24.0f;

	static const char *const keys[] = {
		"Arrows     D-pad",
		"X / Z      A / B",
		"S / A      Start / Select",
		"Space      Pause / Resume",
		".  (dot)   Step 1 frame (paused)",
		",  (comma) Rewind (Shift = 1 sec)",
		"F (hold)   Fast forward",
		"F1 - F10   Load (Shift+F1..10 Save)",
		"Ctrl+R     Reset (+Shift: power cycle)",
		"B          Bookmark (Tab switches)"
	};
	static const char *const setup_keys[] = {
		"F11        Done -> Set Search Goal",
		"F12        Return to Bookmarks"
	};
	static const char *const tab_keys[] = {
		"Alt+2      Chat: brief the AI"
	};
	const size_t num_keys = sizeof(keys) / sizeof(keys[0]);
	const char *const *more = in_workspace ? tab_keys : setup_keys;
	const size_t num_more = in_workspace ? (sizeof(tab_keys) / sizeof(tab_keys[0])) : (sizeof(setup_keys) / sizeof(setup_keys[0]));

	const Rectangle ctrl_r = { px, y, pw, 30.0f + ((float)(num_keys + num_more) * 19.5f) };
	tui_box(ctrl_r, "CONTROLS", "interpreter", TUI_BORDER, TUI_TEAL, TUI_PANEL, app->tr.font_bold);
	float hy = y + 18.0f;
	for(size_t i = 0; i < num_keys; ++i)
	{
		const bool is_hi = ((num_keys - 1) == i);
		DrawTextEx(is_hi ? app->tr.font_bold : app->tr.font_reg, keys[i], (Vector2){ px + 12.0f, hy }, 12.5f, 0.0f, is_hi ? TUI_AMBER : TUI_TEXT);
		hy += 19.5f;
	}
	for(size_t i = 0; i < num_more; ++i)
	{
		DrawTextEx(app->tr.font_bold, more[i], (Vector2){ px + 12.0f, hy }, 12.5f, 0.0f, ((0 == i) && !in_workspace) ? TUI_GREEN : TUI_CYAN);
		hy += 19.5f;
	}
	y += ctrl_r.height + 16.0f;

	char bm_cnt[32];
	snprintf(bm_cnt, sizeof(bm_cnt), "%d saved", app->bookmarks.count);
	const float list_h = (bottom - (in_workspace ? 62.0f : 108.0f)) - y;
	const Rectangle bm_r = { px, y, pw, (list_h > 64.0f) ? list_h : 64.0f };
	tui_box(bm_r, "BOOKMARKS", bm_cnt, TUI_BORDER, TUI_AMBER, TUI_PANEL, app->tr.font_bold);

	BeginScissorMode((int)bm_r.x + 2, (int)bm_r.y + 14, (int)bm_r.width - 4, (int)bm_r.height - 18);
	if(0 == app->bookmarks.count)
	{
		DrawTextEx(app->tr.font_reg, "Press [B] while playing to mark\nspots (Title + Message for AI).", (Vector2){ bm_r.x + 12.0f, bm_r.y + 20.0f }, 13.0f, 0.0f, TUI_MUTED);
	}
	else
	{
		float by = bm_r.y + 18.0f;
		for(int i = app->bookmarks.count - 1; (i >= 0) && (by < (bm_r.y + bm_r.height - 16.0f)); --i)
		{
			const studio_bookmark_t *bm = app->bookmarks.items + i;
			char line[200];
			snprintf(line, sizeof(line), "#%-2d f%-6u %s", bm->id, bm->frame, bm->text[0] ? bm->text : "(untitled)");
			DrawTextEx(app->tr.font_bold, line, (Vector2){ bm_r.x + 10.0f, by }, 12.5f, 0.0f, TUI_GREEN);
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

	if(in_workspace)
	{
		const bool keep = app->cfg.keep_game_running;
		if(tui_action((Rectangle){ px, bottom - 48.0f, pw, 34.0f }, NULL, keep ? "Keep running in background: ON" : "Keep running in background: OFF",
			app->tr.font_reg, app->tr.font_bold, TUI_MAUVE, keep, accept_input))
		{
			app->cfg.keep_game_running = !keep;
			config_save(&app->cfg);
		}
		return GAME_NONE;
	}

	// A search is of bookmarks: there is no going on without one.
	const bool can_act = accept_input && !app->emu.naming;
	const bool has_bm = (app->bookmarks.count > 0);
	if(tui_action((Rectangle){ px, bottom - 94.0f, pw, 38.0f }, "F11", has_bm ? "Done -> Set Goal" : "Done (needs a bookmark)",
		app->tr.font_reg, app->tr.font_bold, TUI_GREEN, has_bm, can_act && has_bm) || (can_act && has_bm && IsKeyPressed(KEY_F11)))
	{
		act = GAME_DONE;
	}
	if(tui_action((Rectangle){ px, bottom - 48.0f, pw, 32.0f }, "F12", "Return to Bookmarks",
		app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, can_act) || (can_act && IsKeyPressed(KEY_F12)))
	{
		act = (GAME_NONE == act) ? GAME_BACK : act;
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

	bookmarks_load(&app->bookmarks, app->save_dir, app->rom_id);
	if(GAME_DONE == act)
	{
		enter_goal_screen(app);
	}
	else
	{
		app->screen = SCREEN_BOOKMARKS;
	}
}

static void draw_wrapped_text(Font font, const char *text, Rectangle box, float font_size, Color col, bool show_caret)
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
	if(show_caret && (y <= max_y))
	{
		DrawRectangle((int)x, (int)y, 2, (int)font_size, TUI_CYAN);
	}
	EndScissorMode();
}

static void screen_goal(app_state_t *app)
{
	char crumb[256];
	snprintf(crumb, sizeof(crumb), "/ search / %.120s / goal", path_basename(app->rom_path));
	draw_tui_topbar(app, crumb);
	float y = draw_error_box(app, 44.0f);

	const float w = (float)GetScreenWidth();
	const float h = (float)GetScreenHeight();

	const bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
	const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
	if(ctrl && IsKeyPressed(KEY_V))
	{
		const char *clip = GetClipboardText();
		if(clip)
		{
			for(const char *p = clip; *p && (app->goal_len < ((int)sizeof(app->goal) - 1)); ++p)
			{
				const unsigned char c = (unsigned char)*p;
				if(('\n' == c) || ((c >= 0x20) && (c < 0x7F)))
				{
					app->goal[app->goal_len++] = (char)c;
					app->goal[app->goal_len] = 0;
				}
			}
		}
	}
	for(int ch = GetCharPressed(); ch; ch = GetCharPressed())
	{
		if(!ctrl && (ch >= 0x20) && (ch < 0x7F) && (app->goal_len < ((int)sizeof(app->goal) - 1)))
		{
			app->goal[app->goal_len++] = (char)ch;
			app->goal[app->goal_len] = 0;
		}
	}
	if(tui_key_repeat(KEY_BACKSPACE, &app->goal_bs_ms) && (app->goal_len > 0))
	{
		app->goal[--app->goal_len] = 0;
	}
	if(shift && IsKeyPressed(KEY_ENTER) && (app->goal_len < ((int)sizeof(app->goal) - 1)))
	{
		app->goal[app->goal_len++] = '\n';
		app->goal[app->goal_len] = 0;
	}
	if(IsKeyPressed(KEY_ESCAPE))
	{
		app->screen = SCREEN_BOOKMARKS;
		return;
	}
	if(!shift && IsKeyPressed(KEY_ENTER))
	{
		agent_build_prompt(app->workflow, app->rom_rel, app->replay_rel, app->goal, &app->bookmarks, app->pending_prompt, sizeof(app->pending_prompt));
		app->prompt_scroll = 0.0f;
		app->banner_err[0] = 0;
		app->screen = SCREEN_CONFIRM_LAUNCH;
		return;
	}

	const float sum_h = 160.0f;
	const Rectangle sum_r = { 20.0f, y, w - 40.0f, sum_h };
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

	y += sum_h + 20.0f;

	const float goal_h = (h - TUI_FOOTER_H - 64.0f) - y;
	const Rectangle goal_r = { 20.0f, y, w - 40.0f, (goal_h > 120.0f) ? goal_h : 120.0f };
	char len_tag[32];
	snprintf(len_tag, sizeof(len_tag), "%d/%d chars", app->goal_len, (int)sizeof(app->goal) - 1);
	tui_box(goal_r, "GOAL / INSTRUCTIONS FOR AI", len_tag, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, app->tr.font_bold);

	DrawTextEx(app->tr.font_reg, "Describe what you want the AI to look for across these bookmarks (clips, skips, faster inputs, constraints):",
		(Vector2){ goal_r.x + 14.0f, goal_r.y + 18.0f }, 13.5f, 0.0f, TUI_MUTED);

	const Rectangle edit_r = { goal_r.x + 14.0f, goal_r.y + 44.0f, goal_r.width - 28.0f, goal_r.height - 58.0f };
	DrawRectangleRec(edit_r, TUI_BG);
	DrawRectangleLines((int)edit_r.x, (int)edit_r.y, (int)edit_r.width, (int)edit_r.height, TUI_CYAN);

	const bool blink = ((plat_get_ms() / 500) & 1) == 0;
	if(app->goal_len > 0)
	{
		draw_wrapped_text(app->tr.font_reg, app->goal, edit_r, 15.0f, TUI_BRIGHT, blink);
	}
	else
	{
		draw_wrapped_text(app->tr.font_reg,
			"e.g. Look for a wall clip into the pipe at bookmark #1 without dying, or check if we can save frames entering the door at bookmark #2...",
			edit_r, 14.5f, TUI_MUTED, false);
		if(blink)
		{
			DrawRectangle((int)(edit_r.x + 10.0f), (int)(edit_r.y + 10.0f), 2, 15, TUI_CYAN);
		}
	}

	const float by = h - TUI_FOOTER_H - 48.0f;
	if(tui_action((Rectangle){ 20.0f, by, 210.0f, 36.0f }, "Esc", "Back to Bookmarks", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, true))
	{
		app->screen = SCREEN_BOOKMARKS;
		return;
	}
	if(tui_action((Rectangle){ w - 260.0f, by, 240.0f, 36.0f }, "Enter", "Launch AI Search ->", app->tr.font_reg, app->tr.font_bold, TUI_GREEN, true, true))
	{
		agent_build_prompt(app->workflow, app->rom_rel, app->replay_rel, app->goal, &app->bookmarks, app->pending_prompt, sizeof(app->pending_prompt));
		app->prompt_scroll = 0.0f;
		app->banner_err[0] = 0;
		app->screen = SCREEN_CONFIRM_LAUNCH;
		return;
	}

	static const tui_hint_t hints[] = {
		{ "Enter", "Launch AI Search" },
		{ "Shift+Enter", "New Line" },
		{ "Ctrl+V", "Paste" },
		{ "Esc", "Back to Bookmarks" }
	};
	tui_footer(hints, 4, app->tr.font_reg, app->tr.font_bold);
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
	DrawTextEx(app->tr.font_reg, "Review the exact message below. Choosing No cancels launch and returns to the start.", (Vector2){ mr.x + 20.0f, mr.y + 46.0f }, 13.0f, 0.0f, TUI_MUTED);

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
		stop_emu(app);
		app->banner_err[0] = 0;
		app->goal[0] = 0;
		app->goal_len = 0;
		app->screen = SCREEN_MODE;
		return;
	}
	if(do_yes)
	{
		start_workspace(app);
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
	const bool hov = !app->confirm_new_session && CheckCollisionPointRec(GetMousePosition(), tr);
	DrawRectangleRec(tr, active ? TUI_SEL_BG : (hov ? TUI_HOV_BG : TUI_BAR_BG));
	if(active)
	{
		DrawRectangle((int)tr.x, (int)(bar_h - 2.0f), (int)tr.width, 2, d->accent);
	}
	DrawTextEx(app->tr.font_bold, d->label, (Vector2){ tr.x + 10.0f, tr.y + 6.0f }, 13.5f, 0.0f, active ? d->accent : TUI_MUTED);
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
		for(int iter = 0; iter < 8; ++iter)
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
		app->pty_alive = plat_pty_alive(app->pty, &app->pty_exit_code);
	}

	if(app->term_ready)
	{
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
	for(int i = 0; alt && !app->confirm_new_session && (i < TAB_COUNT); ++i)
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
	const bool hints = (need <= (w - 140.0f));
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

	// Right side: Agent | ROM | [New Session]
	if(tui_action((Rectangle){ w - 134.0f, 3.0f, 128.0f, bar_h - 6.0f }, NULL, "New Session", app->tr.font_reg, app->tr.font_bold, TUI_AMBER, false, !app->confirm_new_session))
	{
		app->confirm_new_session = true;
		while(GetCharPressed())
		{
		}
	}
	{
		char meta[256];
		snprintf(meta, sizeof(meta), "%.48s  |  %.140s", app->agents[app->selected_agent].display_name, path_basename(app->rom_path));
		const Vector2 sz = MeasureTextEx(app->tr.font_reg, meta, 13.0f, 0.0f);
		if((w - 148.0f - sz.x) > (tx + 12.0f))
		{
			DrawTextEx(app->tr.font_reg, meta, (Vector2){ w - 148.0f - sz.x, 8.0f }, 13.0f, 0.0f, TUI_MUTED);
		}
	}

	// Active tab body
	if(TAB_ACTIVITY == app->tab)
	{
		while(GetCharPressed())
		{
		}
		activity_view_draw(&app->activity, body_r, app->rom_path, app->chat_log_path, app->stats.stats_path, app->tr.font_reg, app->tr.font_bold, !app->confirm_new_session);
	}
	else if(TAB_RESEARCH == app->tab)
	{
		if(!switched_tab && !app->confirm_new_session)
		{
			term_renderer_input(&app->tr, &app->term, app->pty_alive ? pty_write_logged : NULL, app, body_r, true);
		}
		else
		{
			while(GetCharPressed())
			{
			}
		}
		term_renderer_draw(&app->tr, &app->term, body_r, !app->confirm_new_session, app->pty_alive, app->pty_exit_code);
	}
	else if(TAB_STATS == app->tab)
	{
		while(GetCharPressed())
		{
		}
		stats_view_draw(&app->stats, body_r, app->tr.font_reg, app->tr.font_bold);
	}
	else if(app->emu_active)
	{
		draw_game(app, body_r, true, !switched_tab && !app->confirm_new_session);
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

	// Confirmation modal before killing the running session
	if(app->confirm_new_session)
	{
		DrawRectangle(0, 0, (int)w, (int)h, (Color){ 6, 8, 12, 190 });
		const float mw = 540.0f, mh = 166.0f;
		const Rectangle mr = { (w - mw) * 0.5f, (h - mh) * 0.5f, mw, mh };
		tui_box(mr, "QUIT CURRENT SESSION?", "confirm", TUI_RED, TUI_RED, TUI_PANEL, app->tr.font_bold);

		DrawTextEx(app->tr.font_bold, "Terminate the active AI session and start a new one?", (Vector2){ mr.x + 20.0f, mr.y + 30.0f }, 14.5f, 0.0f, TUI_BRIGHT);
		DrawTextEx(app->tr.font_reg, "The agent in this terminal and the Playground game will be closed.", (Vector2){ mr.x + 20.0f, mr.y + 56.0f }, 13.5f, 0.0f, TUI_MUTED);

		const bool do_quit = IsKeyPressed(KEY_Y) || IsKeyPressed(KEY_ENTER)
			|| tui_action((Rectangle){ mr.x + 20.0f, mr.y + mh - 52.0f, 236.0f, 36.0f }, "Y/Enter", "Quit Session", app->tr.font_reg, app->tr.font_bold, TUI_RED, true, true);
		const bool do_cancel = !do_quit && (IsKeyPressed(KEY_N) || IsKeyPressed(KEY_ESCAPE)
			|| tui_action((Rectangle){ mr.x + mw - 236.0f, mr.y + mh - 52.0f, 216.0f, 36.0f }, "N/Esc", "Keep Running", app->tr.font_reg, app->tr.font_bold, TUI_CYAN, false, true));

		if(do_quit)
		{
			app->confirm_new_session = false;
			stop_workspace(app);
			stop_emu(app);
			app->banner_err[0] = 0;
			app->screen = SCREEN_MODE;
			return;
		}
		if(do_cancel)
		{
			app->confirm_new_session = false;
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
	resolve_repo_root(app.repo_root);
	snprintf(app.save_dir, sizeof(app.save_dir), "%s/save", app.repo_root);
	snprintf(app.assets_dir, sizeof(app.assets_dir), "%s/studio/assets", app.repo_root);

	for(int i = 1; i < argc; ++i)
	{
		if((0 == strcmp(argv[i], "--help")) || (0 == strcmp(argv[i], "-h")))
		{
			printf("Usage: %s [--install claude|agy|codex] [--clean-agent]\n", argv[0]);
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
				fprintf(stderr, "--install requires a target: claude, agy, or codex\n");
				return 1;
			}
			agent_kind_t kind;
			if(!agent_parse_id(argv[++i], &kind))
			{
				fprintf(stderr, "Unknown agent '%s' (expected claude, agy, or codex)\n", argv[i]);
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

	config_load(&app.cfg);
	agent_detect_all(app.agents);
	models_init(&app.models);
	stats_view_init(&app.stats, app.save_dir);
	activity_view_init(&app.activity, app.repo_root, app.save_dir);
	app.screen = SCREEN_AGENT;
	{
		agent_kind_t saved_kind;
		if(app.cfg.default_agent[0] && agent_parse_id(app.cfg.default_agent, &saved_kind))
		{
			app.agent_cursor = (int)saved_kind;
		}
	}

	SetConfigFlags(FLAG_WINDOW_RESIZABLE);
	InitWindow(1280, 800, "pnes-studio");
	SetWindowMinSize(900, 600);
	SetTargetFPS(60);
	SetExitKey(KEY_NULL);

	term_renderer_init(&app.tr, app.assets_dir, 16.0f);

	crt_intro_t crt;
	crt_intro_init(&crt, GetScreenWidth(), GetScreenHeight());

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

	crt_intro_shutdown(&crt);
	models_shutdown(&app.models);
	ui_picker_free(&app.picker);
	stop_emu(&app);
	stop_workspace(&app);
	term_renderer_free(&app.tr);
	CloseWindow();
	return 0;
}
