#include "activity_data.h"
#include "agent.h"
#include "bookmarks.h"
#include "config.h"
#include "plat.h"
#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failed = 0;

static void check(bool cond, const char *what)
{
	++g_checks;
	if(!cond)
	{
		++g_failed;
		printf("  FAIL: %s\n", what);
	}
}

static char g_reply_buf[256];
static int g_reply_len = 0;

static void cap_reply(const u8 *data, int len, void *ctx)
{
	(void)ctx;
	for(int i = 0; (i < len) && (g_reply_len < ((int)sizeof(g_reply_buf) - 1)); ++i)
	{
		g_reply_buf[g_reply_len++] = (char)data[i];
	}
	g_reply_buf[g_reply_len] = 0;
}

static void feed_str(term_state_t *t, const char *s)
{
	term_feed(t, (const u8 *)s, strlen(s));
}

static void test_terminal(void)
{
	printf("=== Terminal VT100 / UTF-8 ===\n");
	term_state_t t;
	check(term_init(&t, 40, 10, cap_reply, NULL), "term_init");

	// Basic text + cursor positioning + 24-bit truecolor SGR
	feed_str(&t, "Hello\r\n\x1b[38;2;10;20;30m\x1b[1mWorld");
	int w = 0;
	const term_cell_t *r0 = term_get_visible_row(&t, 0, &w);
	const term_cell_t *r1 = term_get_visible_row(&t, 1, &w);
	check((40 == w) && ('H' == r0[0].cp) && ('o' == r0[4].cp), "row 0 text");
	check(('W' == r1[0].cp) && (0x0A141EFFu == r1[0].fg) && (0 != (r1[0].attr & TERM_ATTR_BOLD)), "row 1 truecolor + bold");

	// Split multi-byte UTF-8 box drawing character U+2500 (0xE2 0x94 0x80) and Braille U+280B (0xE2 0xA0 0x8B)
	const u8 part1[] = { 0xE2 };
	const u8 part2[] = { 0x94, 0x80, 0xE2, 0xA0 };
	const u8 part3[] = { 0x8B };
	term_feed(&t, part1, sizeof(part1));
	term_feed(&t, part2, sizeof(part2));
	term_feed(&t, part3, sizeof(part3));
	check((0x2500u == r1[5].cp) && (0x280Bu == r1[6].cp), "split UTF-8 decoding");

	// DSR cursor position report (CSI 6n) and OSC 11 background query
	g_reply_len = 0;
	feed_str(&t, "\x1b[3;5H\x1b[6n");
	check(0 == strcmp(g_reply_buf, "\x1b[3;5R"), "CSI 6n DSR reply");

	g_reply_len = 0;
	feed_str(&t, "\x1b]11;?\x07");
	check(0 == strcmp(g_reply_buf, "\x1b]11;rgb:1313/1616/1e1e\x1b\\"), "OSC 11 dark bg reply");

	// Alternate screen preserves primary screen contents
	feed_str(&t, "\x1b[?1049hALT SCREEN");
	check(t.alt_active, "alt screen entered");
	const term_cell_t *ar0 = term_get_visible_row(&t, 0, &w);
	check('A' == ar0[0].cp, "alt screen content");
	feed_str(&t, "\x1b[?1049l");
	check(!t.alt_active, "alt screen exited");
	r0 = term_get_visible_row(&t, 0, &w);
	check('H' == r0[0].cp, "primary screen restored");

	// Scrollback + selection copy
	feed_str(&t, "\x1b[10;1H");
	for(int i = 0; i < 15; ++i)
	{
		char line[32];
		snprintf(line, sizeof(line), "\r\nLine %02d", i);
		feed_str(&t, line);
	}
	check(t.sb_count >= 10, "scrollback accumulated");
	term_scroll_view(&t, 5);
	check(5 == t.scroll_offset, "scroll view up");
	term_scroll_view(&t, -5);
	check(0 == t.scroll_offset, "scroll view back to live");

	t.sel_active = true;
	t.sel_r0 = 9; t.sel_c0 = 0;
	t.sel_r1 = 9; t.sel_c1 = 6;
	char *sel = term_copy_selection(&t);
	check((NULL != sel) && (0 == strcmp(sel, "Line 14")), "selection copy");
	free(sel);

	// DECSTBM scroll region (top=1, bot=6) still captures scrollback, and CSI 3J preserves it
	const int sb_before = t.sb_count;
	feed_str(&t, "\x1b[1;6r\x1b[6;1H\r\nReg1\r\nReg2\r\nReg3");
	check(t.sb_count >= (sb_before + 3), "DECSTBM scroll region pushes scrollback");
	const int sb_after = t.sb_count;
	feed_str(&t, "\x1b[3J");
	check(t.sb_count == sb_after, "CSI 3J preserves scrollback");

	term_free(&t);
}

static void test_bookmarks_and_agent(void)
{
	printf("=== Bookmarks & Agent Installer ===\n");
	char root[512];
	snprintf(root, sizeof(root), "/tmp/pnes-studio-test-%llu", (unsigned long long)plat_get_ms());
	check(plat_mkdir_p(root), "create temp workspace");

	// Copy .no-agent-access/ into temp workspace by reading real repo's files
	char dst_naa[600], dst_skills[640], dst_shared[680], dst_mcp[640];
	snprintf(dst_naa, sizeof(dst_naa), "%s/.no-agent-access", root);
	snprintf(dst_skills, sizeof(dst_skills), "%s/skills", dst_naa);
	snprintf(dst_shared, sizeof(dst_shared), "%s/shared", dst_skills);
	snprintf(dst_mcp, sizeof(dst_mcp), "%s/mcp", dst_naa);
	check(plat_mkdir_p(dst_shared) && plat_mkdir_p(dst_mcp), "create temp .no-agent-access tree");

	char p[1024];
	snprintf(p, sizeof(p), "%s/BASE.md", dst_naa);
	check(plat_copy_file(".no-agent-access/BASE.md", p), "copy BASE.md");
	snprintf(p, sizeof(p), "%s/pnes-search.md", dst_skills);
	check(plat_copy_file(".no-agent-access/skills/pnes-search.md", p), "copy pnes-search.md");
	snprintf(p, sizeof(p), "%s/pnes-improve-tas.md", dst_skills);
	check(plat_copy_file(".no-agent-access/skills/pnes-improve-tas.md", p), "copy pnes-improve-tas.md");
	snprintf(p, sizeof(p), "%s/know-the-game.md", dst_shared);
	check(plat_copy_file(".no-agent-access/skills/shared/know-the-game.md", p), "copy know-the-game.md");
	snprintf(p, sizeof(p), "%s/servers.json", dst_mcp);
	check(plat_copy_file(".no-agent-access/mcp/servers.json", p), "copy servers.json");

	char err[256] = { 0 };
	// 1. Install Claude
	check(agent_install(root, AGENT_CLAUDE, err, sizeof(err)), "install claude");
	snprintf(p, sizeof(p), "%s/CLAUDE.md", root); check(plat_file_exists(p), "CLAUDE.md exists");
	snprintf(p, sizeof(p), "%s/.mcp.json", root); check(plat_file_exists(p), ".mcp.json exists");
	snprintf(p, sizeof(p), "%s/.claude/skills/pnes-search/SKILL.md", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, ".claude/skills/shared/know-the-game.md")) && (NULL == strstr(txt, "{{shared:")),
			"claude skill template expanded");
		free(txt);
	}

	// 2. Install Antigravity -> removes Claude files, writes AGENTS.md + .agents/skills + plugin mcp_config.json
	check(agent_install(root, AGENT_AGY, err, sizeof(err)), "install agy");
	snprintf(p, sizeof(p), "%s/CLAUDE.md", root); check(!plat_file_exists(p), "CLAUDE.md cleaned");
	snprintf(p, sizeof(p), "%s/.mcp.json", root); check(!plat_file_exists(p), ".mcp.json cleaned");
	snprintf(p, sizeof(p), "%s/.claude", root); check(!plat_dir_exists(p), ".claude/ cleaned");
	snprintf(p, sizeof(p), "%s/AGENTS.md", root); check(plat_file_exists(p), "AGENTS.md exists for agy");
	snprintf(p, sizeof(p), "%s/.agents/plugins/pnes/plugin.json", root); check(plat_file_exists(p), "agy plugin.json exists");
	snprintf(p, sizeof(p), "%s/.agents/plugins/pnes/mcp_config.json", root); check(plat_file_exists(p), "agy mcp_config.json exists");
	snprintf(p, sizeof(p), "%s/.agents/skills/pnes-search/SKILL.md", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, ".agents/skills/shared/know-the-game.md")) && (NULL != strstr(txt, "Antigravity")),
			"agy skill template expanded");
		free(txt);
	}

	// 3. Install Codex -> removes Agy plugin, writes AGENTS.md + .agents/skills + .codex/config.toml
	check(agent_install(root, AGENT_CODEX, err, sizeof(err)), "install codex");
	snprintf(p, sizeof(p), "%s/.agents/plugins", root); check(!plat_dir_exists(p), "agy plugin cleaned");
	snprintf(p, sizeof(p), "%s/.codex/config.toml", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, "[mcp_servers.\"pnes-tas\"]")), "codex config.toml valid");
		free(txt);
	}

	// 4. Clean all
	check(agent_clean_all(root), "agent_clean_all");
	snprintf(p, sizeof(p), "%s/AGENTS.md", root); check(!plat_file_exists(p), "AGENTS.md cleaned");
	snprintf(p, sizeof(p), "%s/.codex", root); check(!plat_dir_exists(p), ".codex cleaned");

	// 5. Bookmarks read + delete
	char save_dir[640];
	snprintf(save_dir, sizeof(save_dir), "%s/save", root);
	check(plat_mkdir_p(save_dir), "create save dir");
	const char *rom_id = "0123456789abcdef0123456789abcdef01234567";
	snprintf(p, sizeof(p), "%s/%s-bookmarks.jsonl", save_dir, rom_id);
	const char *sample = "{\"id\":1,\"frame\":420,\"lag\":3,\"time\":\"2026-12-17 18:00\",\"fm2\":\"x.fm2\",\"text\":\"pipe \\\"clip\\\"\",\"note\":\"clip into pipe wall\"}\n"
		"{\"id\":2,\"frame\":900,\"lag\":5,\"time\":\"2026-12-17 18:01\",\"fm2\":\"y.fm2\",\"text\":\"wall zip\",\"note\":\"zip right through block\"}\n";
	check(plat_write_file_atomic(p, sample, strlen(sample)), "write sample bookmarks");

	studio_bookmark_list_t bms;
	check(bookmarks_load(&bms, save_dir, rom_id) && (2 == bms.count) && (420 == bms.items[0].frame)
		&& (0 == strcmp(bms.items[0].text, "pipe \"clip\"")) && (0 == strcmp(bms.items[0].note, "clip into pipe wall")),
		"bookmarks_load parses title and AI message");
	check(bookmarks_delete_id(save_dir, rom_id, 1), "bookmarks_delete_id");
	check(bookmarks_load(&bms, save_dir, rom_id) && (1 == bms.count) && (2 == bms.items[0].id)
		&& (0 == strcmp(bms.items[0].note, "zip right through block")), "bookmark 1 removed and bookmark 2 note preserved");

	// Prompt builder sanity check (search with goal + bookmark note, and improve)
	char prompt[1024];
	agent_build_prompt(WORKFLOW_SEARCH, "smb.nes", NULL, "Find a wall clip", &bms, prompt, sizeof(prompt));
	check((NULL != strstr(prompt, "pnes-search")) && (NULL != strstr(prompt, "Find a wall clip")) && (NULL != strstr(prompt, "zip right through block")),
		"search prompt includes goal and bookmark AI message");

	agent_build_prompt(WORKFLOW_IMPROVE, "smb.nes", "smbwarp.fm2", "warpless", NULL, prompt, sizeof(prompt));
	check((NULL != strstr(prompt, "pnes-improve-tas")) && (NULL != strstr(prompt, "smb.nes")) && (NULL != strstr(prompt, "smbwarp.fm2")) && (NULL != strstr(prompt, "warpless")),
		"improve prompt built");

	check(bookmarks_delete_all(save_dir, rom_id), "bookmarks_delete_all");
	check(bookmarks_load(&bms, save_dir, rom_id) && (0 == bms.count), "all bookmarks removed");

	// Clean launch flags + --model check across all 3 agents
	{
		agent_info_t infos[AGENT_COUNT];
		agent_detect_all(infos);
		const char *argv[32];
		char storage[32][512];

		int ac = agent_build_argv(&infos[AGENT_CLAUDE], root, "opus", "hi", argv, storage);
		bool has_proj = false, has_strict = false, has_model = false;
		for(int i = 0; i < ac; ++i)
		{
			if(0 == strcmp(argv[i], "--setting-sources")) has_proj = true;
			if(0 == strcmp(argv[i], "--strict-mcp-config")) has_strict = true;
			if((0 == strcmp(argv[i], "--model")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "opus"))) has_model = true;
		}
		check(has_proj && has_strict && has_model, "claude clean flags + model");

		ac = agent_build_argv(&infos[AGENT_AGY], root, "gemini-pro", "hi", argv, storage);
		bool has_nosrv = false;
		has_model = false;
		for(int i = 0; i < ac; ++i)
		{
			if(0 == strcmp(argv[i], "--no-server")) has_nosrv = true;
			if((0 == strcmp(argv[i], "--model")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "gemini-pro"))) has_model = true;
		}
		check(has_nosrv && has_model, "agy clean flags + model");

		ac = agent_build_argv(&infos[AGENT_CODEX], root, "o3", "hi", argv, storage);
		bool has_noalt = false, has_dis = false;
		has_model = false;
		for(int i = 0; i < ac; ++i)
		{
			if(0 == strcmp(argv[i], "--no-alt-screen")) has_noalt = true;
			if((0 == strcmp(argv[i], "--disable")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "memories"))) has_dis = true;
			if((0 == strcmp(argv[i], "--model")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "o3"))) has_model = true;
		}
		check(has_noalt && has_dis && has_model, "codex clean flags + model");
	}

	// Config round-trip
	{
		studio_config_t wcfg, rcfg;
		memset(&wcfg, 0, sizeof(wcfg));
		snprintf(wcfg.config_path, sizeof(wcfg.config_path), "%s/cfg/config", root);
		snprintf(wcfg.last_dir, sizeof(wcfg.last_dir), "/tmp/roms");
		snprintf(wcfg.default_agent, sizeof(wcfg.default_agent), "claude");
		snprintf(wcfg.default_model, sizeof(wcfg.default_model), "sonnet");
		check(config_save(&wcfg), "config_save");
		// Read back via direct parse check
		char *raw = NULL;
		check(plat_read_file(wcfg.config_path, &raw, NULL)
			&& (NULL != strstr(raw, "last_dir=/tmp/roms"))
			&& (NULL != strstr(raw, "default_agent=claude"))
			&& (NULL != strstr(raw, "default_model=sonnet")), "config file contents");
		free(raw);
		(void)rcfg;
	}

	// Activity & Findings JSON polling + Save Result bundle export
	{
		activity_data_t ad;
		activity_data_init(&ad, root, save_dir);
		check(plat_mkdir_p(ad.media_dir), "create media dir");
		char fm2[1200], png[1200], chatlog[1200];
		snprintf(fm2, sizeof(fm2), "%s/finding-1.fm2", ad.media_dir);
		snprintf(png, sizeof(png), "%s/finding-1.png", ad.media_dir);
		snprintf(chatlog, sizeof(chatlog), "%s/chat.log", save_dir);
		plat_write_file_atomic(fm2, "version 3\n", 10);
		plat_write_file_atomic(png, "PNG", 3);
		plat_write_file_atomic(chatlog, "session transcript\n", 19);

		char act_json[2048];
		snprintf(act_json, sizeof(act_json),
			"{\"rom\":\"smb.nes\",\"items\":[{\"id\":1,\"time\":\"19:00:01\",\"kind\":\"searching\",\"message\":\"Testing pipe clip\",\"frame\":420,\"screenshot\":\"%s\"}]}",
			png);
		check(plat_write_file_atomic(ad.activity_path, act_json, strlen(act_json)), "write activity json");

		char find_json[4096];
		snprintf(find_json, sizeof(find_json),
			"{\"time\":\"2026-12-17 19:05:00\",\"rom\":\"smb.nes\",\"summary\":\"Found a clean wall clip.\",\"findings\":["
			"{\"id\":1,\"type\":\"input_sequence\",\"title\":\"Pipe Wall Clip\",\"description\":\"Clips right into pipe\",\"start_frame\":400,\"hit_frame\":420,\"frames_saved\":12,\"verified\":true,\"fm2\":\"%.1024s\",\"screenshot\":\"%.1024s\"}]}",
			fm2, png);
		check(plat_write_file_atomic(ad.findings_path, find_json, strlen(find_json)), "write findings json");

		check(activity_data_poll(&ad) && (1 == ad.num_items) && ad.has_findings && (1 == ad.num_findings)
			&& (400 == ad.findings[0].start_frame) && (0 == strcmp(ad.findings[0].title, "Pipe Wall Clip")),
			"activity_data_poll parses progress and findings");

		char out_dir[1200] = { 0 };
		check(activity_save_result(&ad, "smb.nes", chatlog, NULL, out_dir, sizeof(out_dir)), "activity_save_result");
		char check_p[1400];
		snprintf(check_p, sizeof(check_p), "%s/report.md", out_dir); check(plat_file_exists(check_p), "saved report.md");
		snprintf(check_p, sizeof(check_p), "%s/findings.json", out_dir); check(plat_file_exists(check_p), "saved findings.json");
		snprintf(check_p, sizeof(check_p), "%s/finding-1-pipe-wall-clip.fm2", out_dir); check(plat_file_exists(check_p), "saved finding fm2");
		snprintf(check_p, sizeof(check_p), "%s/screenshots/finding-1-pipe-wall-clip.png", out_dir); check(plat_file_exists(check_p), "saved finding png");
		snprintf(check_p, sizeof(check_p), "%s/chat.log", out_dir); check(plat_file_exists(check_p), "saved chat.log");
	}

	plat_rmdir_rf(root);
}

int main(void)
{
	test_terminal();
	test_bookmarks_and_agent();
	printf("\n%d checks, %d failed\n", g_checks, g_failed);
	printf("%s\n", g_failed ? "=== STUDIO TESTS FAILED ===" : "=== STUDIO TESTS PASSED ===");
	return g_failed ? 1 : 0;
}
