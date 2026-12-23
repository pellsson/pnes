#include "activity_data.h"
#include "agent.h"
#include "bookmarks.h"
#include "config.h"
#include "models.h"
#include "plat.h"
#include "session_store.h"
#include "term.h"

#include <raylib.h>
#include <savestate.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void test_text_edit(int *checks, int *failed);
void test_text_field(int *checks, int *failed);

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

// A bookmark as the game writes one: a save state with a title and a note. The state itself is of no console.
static bool write_bookmark(const char *dir, const char *rom_id, int id, u32 frame, u32 lag, const char *title, const char *note)
{
	static u8 snap[64], log[1024], cmd[1024];
	pnes_savestate_t st;
	char path[1536];

	memset(&st, 0, sizeof(st));
	st.frame = frame;
	st.lag = lag;
	st.saved_at = 1797530400; // 2026-12-17 in any time zone
	for(int i = 0; i < 20; ++i)
	{
		unsigned int byte = 0;
		sscanf(rom_id + (i * 2), "%2x", &byte);
		st.rom_sha1[i] = (u8)byte;
	}
	snprintf(st.title, sizeof(st.title), "%s", title);
	snprintf(st.note, sizeof(st.note), "%s", note);
	st.snap_size = sizeof(snap);
	st.snap = snap;
	st.log = log;
	st.cmd = cmd;
	snprintf(path, sizeof(path), "%s/%s-bm-%d.pnessave", dir, rom_id, id);
	return (frame <= sizeof(log)) && pnes_savestate_write(path, &st);
}

// What a task does: counts to what it was given, a little at a time.
static volatile int g_task_count = 0;

static void count_task(void *arg)
{
	const int to = *(const int *)arg;
	const u64 until = plat_get_ms() + 60;
	while(plat_get_ms() < until)
	{
	}
	g_task_count = to;
}

static void test_tasks(void)
{
	printf("=== Tasks ===\n");
	int first = 7, second = 9;
	plat_task_t *t = plat_task_start(count_task, &first);
	check(NULL != t, "a task is started");
	if(t)
	{
		const bool at_once = plat_task_done(t);
		const u64 until = plat_get_ms() + 5000;
		bool done = at_once;
		while(!done && (plat_get_ms() < until))
		{
			done = plat_task_done(t);
		}
		check(!at_once && done && (7 == g_task_count), "it is not done at once, and is done when it has done its work");
	}
	t = plat_task_start(count_task, &second);
	check(NULL != t, "another is started");
	if(t)
	{
		plat_task_join(t);
		check(9 == g_task_count, "and waited for");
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

	// Multi-page selection spanning scrollback (virt < 0) into active screen (virt >= 0)
	t.sel_active = true;
	t.sel_r0 = -2; t.sel_c0 = 0;
	t.sel_r1 = 0; t.sel_c1 = 6;
	sel = term_copy_selection(&t);
	check((NULL != sel) && (NULL != strstr(sel, "Line 03")) && (NULL != strstr(sel, "Line 05")), "scrollback selection copy");
	free(sel);
	t.sel_active = false;

	// DECSTBM scroll region (top=1, bot=6) still captures scrollback, and CSI 3J preserves it
	const int sb_before = t.sb_count;
	feed_str(&t, "\x1b[1;6r\x1b[6;1H\r\nReg1\r\nReg2\r\nReg3");
	check(t.sb_count >= (sb_before + 3), "DECSTBM scroll region pushes scrollback");
	const int sb_after = t.sb_count;
	feed_str(&t, "\x1b[3J");
	check(t.sb_count == sb_after, "CSI 3J preserves scrollback");

	// Reset scroll region, test CBT (CSI Z) and CHT (CSI I) tab navigation
	feed_str(&t, "\x1b[r\x1b[2J\x1b[1;26H"); // col 25 (0-based)
	feed_str(&t, "\x1b[Z");
	check(24 == t.cx, "CSI Z moves back 1 tab stop (25 -> 24)");
	feed_str(&t, "\x1b[2Z");
	check(8 == t.cx, "CSI 2Z moves back 2 tab stops (24 -> 8)");
	feed_str(&t, "\x1b[2I");
	check(24 == t.cx, "CSI 2I moves forward 2 tab stops (8 -> 24)");

	// Kitty keyboard pop (CSI < 1 u) must NOT trigger restore_cursor (CSI u)
	feed_str(&t, "\x1b[2;3H\x1b[s\x1b[5;12H\x1b[<1u");
	check((11 == t.cx) && (4 == t.cy), "CSI < 1 u does not fall through to restore_cursor");

	// DECSCUSR cursor style (CSI Ps SP q)
	feed_str(&t, "\x1b[2 q");
	check((2 == t.cursor_shape) && !t.cursor_blink, "CSI 2 SP q sets steady block cursor");
	feed_str(&t, "\x1b[0 q");
	check((0 == t.cursor_shape) && t.cursor_blink, "CSI 0 SP q resets default blinking bar cursor");

	// SGR colon subparameters: 4:0 clears underline without resetting fg; 38:2::r:g:b sets truecolor
	feed_str(&t, "\x1b[m\x1b[38:2::17:34:51m\x1b[4:3mA\x1b[4:0mB");
	r0 = term_get_visible_row(&t, 4, &w);
	check(('A' == r0[11].cp) && (0x112233FFu == r0[11].fg) && (0 != (r0[11].attr & TERM_ATTR_UNDERLINE)) && (0 == (r0[11].attr & TERM_ATTR_ITALIC)),
		"SGR 38:2::r:g:b and 4:3 curly underline");
	check(('B' == r0[12].cp) && (0x112233FFu == r0[12].fg) && (0 == (r0[12].attr & TERM_ATTR_UNDERLINE)),
		"SGR 4:0 disables underline without resetting color");

	// CSI b (REP) + zero-width variation selector does not advance cursor
	feed_str(&t, "\x1b[m\x1b[7;1HX\x1b[3b\xef\xb8\x8fY");
	const term_cell_t *r6 = term_get_visible_row(&t, 6, &w);
	check(('X' == r6[0].cp) && ('X' == r6[3].cp) && ('Y' == r6[4].cp), "CSI b REP and zero-width codepoint");

	// Synchronized output (?2026) freezes displayed frame & answers DECRQM (?2026$p)
	g_reply_len = 0;
	feed_str(&t, "\x1b[?2026$p");
	check(0 == strcmp(g_reply_buf, "\x1b[?2026;2$y"), "DECRQM ?2026 reports reset");
	feed_str(&t, "\x1b[8;1HOLD\x1b[?2026h\x1b[8;1HNEW");
	const term_cell_t *r7 = term_get_visible_row(&t, 7, &w);
	check(('O' == r7[0].cp) && ('L' == r7[1].cp) && ('D' == r7[2].cp), "?2026h holds previous frame while redrawing");
	g_reply_len = 0;
	feed_str(&t, "\x1b[?2026$p");
	check(0 == strcmp(g_reply_buf, "\x1b[?2026;1$y"), "DECRQM ?2026 reports set");
	feed_str(&t, "\x1b[?2026l");
	r7 = term_get_visible_row(&t, 7, &w);
	check(('N' == r7[0].cp) && ('E' == r7[1].cp) && ('W' == r7[2].cp), "?2026l reveals completed frame");

	// DL (CSI M) resets cursor column and does not pollute scrollback
	const int sb_dl = t.sb_count;
	feed_str(&t, "\x1b[1;10H\x1b[M");
	check((0 == t.cx) && (t.sb_count == sb_dl), "CSI M resets cx and does not push to scrollback");

	term_free(&t);
}

static void test_bookmarks_and_agent(void)
{
	printf("=== Bookmarks & Agent Installer ===\n");
	char root[512];
	snprintf(root, sizeof(root), "/tmp/pnes-studio-test-%llu", (unsigned long long)plat_get_ms());
	check(plat_mkdir_p(root), "create temp workspace");

	// Copy .no-agent-access/ into temp workspace by reading real repo's files
	char dst_naa[600], dst_skills[640], dst_shared[680], dst_mcp[640], dst_claude[640], dst_agy[640];
	snprintf(dst_naa, sizeof(dst_naa), "%s/.no-agent-access", root);
	snprintf(dst_skills, sizeof(dst_skills), "%s/skills", dst_naa);
	snprintf(dst_shared, sizeof(dst_shared), "%s/shared", dst_skills);
	snprintf(dst_mcp, sizeof(dst_mcp), "%s/mcp", dst_naa);
	snprintf(dst_claude, sizeof(dst_claude), "%s/claude", dst_naa);
	snprintf(dst_agy, sizeof(dst_agy), "%s/agy", dst_naa);
	check(plat_mkdir_p(dst_shared) && plat_mkdir_p(dst_mcp) && plat_mkdir_p(dst_claude) && plat_mkdir_p(dst_agy), "create temp .no-agent-access tree");

	char p[1024];
	snprintf(p, sizeof(p), "%s/BASE.md", dst_naa);
	check(plat_copy_file(".no-agent-access/BASE.md", p), "copy BASE.md");
	snprintf(p, sizeof(p), "%s/BASE.append.md", dst_claude);
	check(plat_copy_file(".no-agent-access/claude/BASE.append.md", p), "copy claude BASE.append.md");
	snprintf(p, sizeof(p), "%s/BASE.append.md", dst_agy);
	check(plat_copy_file(".no-agent-access/agy/BASE.append.md", p), "copy agy BASE.append.md");
	snprintf(p, sizeof(p), "%s/pnes-search.md", dst_skills);
	check(plat_copy_file(".no-agent-access/skills/pnes-search.md", p), "copy pnes-search.md");
	snprintf(p, sizeof(p), "%s/pnes-improve-tas.md", dst_skills);
	check(plat_copy_file(".no-agent-access/skills/pnes-improve-tas.md", p), "copy pnes-improve-tas.md");
	snprintf(p, sizeof(p), "%s/shared-instruction.md", dst_shared);
	check(plat_copy_file(".no-agent-access/skills/shared/shared-instruction.md", p), "copy shared-instruction.md");
	snprintf(p, sizeof(p), "%s/servers.json", dst_mcp);
	check(plat_copy_file(".no-agent-access/mcp/servers.json", p), "copy servers.json");

	char err[256] = { 0 };
	// 1. Install Claude
	check(agent_install(root, AGENT_CLAUDE, err, sizeof(err)), "install claude");
	snprintf(p, sizeof(p), "%s/CLAUDE.md", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, "mcp__pnes-tas__")) && (NULL != strstr(txt, "ToolSearch")),
			"CLAUDE.md includes claude MCP instructions");
		free(txt);
	}
	snprintf(p, sizeof(p), "%s/.mcp.json", root); check(plat_file_exists(p), ".mcp.json exists");
	snprintf(p, sizeof(p), "%s/.claude/skills/pnes-search/SKILL.md", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, ".claude/skills/shared/shared-instruction.md")) && (NULL == strstr(txt, "{{shared:")),
			"claude skill template expanded");
		free(txt);
	}

	// 2. Install Antigravity -> removes Claude files, writes AGENTS.md + .agents/skills + plugin mcp_config.json
	check(agent_install(root, AGENT_AGY, err, sizeof(err)), "install agy");
	snprintf(p, sizeof(p), "%s/CLAUDE.md", root); check(!plat_file_exists(p), "CLAUDE.md cleaned");
	snprintf(p, sizeof(p), "%s/.mcp.json", root); check(!plat_file_exists(p), ".mcp.json cleaned");
	snprintf(p, sizeof(p), "%s/.claude", root); check(!plat_dir_exists(p), ".claude/ cleaned");
	snprintf(p, sizeof(p), "%s/AGENTS.md", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, "pnes_pnes-tas")) && (NULL != strstr(txt, "call_mcp_tool")),
			"AGENTS.md includes agy MCP instructions");
		free(txt);
	}
	snprintf(p, sizeof(p), "%s/.agents/plugins/pnes/plugin.json", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, "\"version\": \"1.0.0\"")),
			"agy plugin.json exists with version");
		free(txt);
	}
	snprintf(p, sizeof(p), "%s/.agents/plugins/pnes/mcp_config.json", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, "\"cwd\": ")) && (NULL != strstr(txt, root)),
			"agy mcp_config.json sets cwd to repo root");
		free(txt);
	}
	snprintf(p, sizeof(p), "%s/.agents/skills/pnes-search/SKILL.md", root);
	{
		char *txt = NULL;
		check(plat_read_file(p, &txt, NULL) && (NULL != strstr(txt, ".agents/skills/shared/shared-instruction.md")) && (NULL != strstr(txt, "Antigravity")),
			"agy skill template expanded");
		free(txt);
	}

	// 3. Clean all
	check(agent_clean_all(root), "agent_clean_all");
	snprintf(p, sizeof(p), "%s/AGENTS.md", root); check(!plat_file_exists(p), "AGENTS.md cleaned");
	snprintf(p, sizeof(p), "%s/.agents", root); check(!plat_dir_exists(p), ".agents cleaned");

	// 5. Bookmarks read + delete
	char save_dir[640];
	snprintf(save_dir, sizeof(save_dir), "%s/save", root);
	check(plat_mkdir_p(save_dir), "create save dir");
	const char *rom_id = "0123456789abcdef0123456789abcdef01234567";
	// Bookmarks are save states, named for what they are. The second is written first: they are listed by id.
	check(write_bookmark(save_dir, rom_id, 2, 900, 5, "wall zip", "zip right through block")
		&& write_bookmark(save_dir, rom_id, 1, 420, 3, "pipe \"clip\"", "clip into pipe wall"), "write two bookmarks");
	// What is not one: a save state of the slots, a bookmark of another ROM, and a file that only has the name.
	snprintf(p, sizeof(p), "%s/%s-3.pnessave", save_dir, rom_id);
	check(write_bookmark(save_dir, "ffffffffffffffffffffffffffffffffffffffff", 1, 10, 0, "other game", "")
		&& plat_write_file_atomic(p, "PNESSAVE", 8), "write a save state that is no bookmark");
	snprintf(p, sizeof(p), "%s/%s-bm-7.pnessave", save_dir, rom_id);
	check(plat_write_file_atomic(p, "PNESSAVE and then nothing a save state has", 42), "write a file with the name of a bookmark");

	studio_bookmark_list_t bms;
	check(bookmarks_load(&bms, save_dir, rom_id) && (2 == bms.count) && (1 == bms.items[0].id) && (420 == bms.items[0].frame) && (3 == bms.items[0].lag)
		&& (0 == strcmp(bms.items[0].text, "pipe \"clip\"")) && (0 == strcmp(bms.items[0].note, "clip into pipe wall"))
		&& (0 == strncmp(bms.items[0].time, "2026-12-1", 9)) && (2 == bms.items[1].id) && (900 == bms.items[1].frame),
		"bookmarks_load reads the save states that are bookmarks of the ROM: their frame, title and AI message");
	// Bookmarks are of the directory they are kept in: a session's. Another directory has none of them.
	{
		char other[640];
		studio_bookmark_list_t none;
		snprintf(other, sizeof(other), "%s/other-session", root);
		check(plat_mkdir_p(other) && bookmarks_load(&none, other, rom_id) && (0 == none.count), "another directory has no bookmarks of this ROM");
		check(!bookmarks_delete_id(other, rom_id, 1) && bookmarks_load(&bms, save_dir, rom_id) && (2 == bms.count), "and deleting there takes none from here");
	}
	check(bookmarks_delete_id(save_dir, rom_id, 1), "bookmarks_delete_id");
	check(bookmarks_load(&bms, save_dir, rom_id) && (1 == bms.count) && (2 == bms.items[0].id)
		&& (0 == strcmp(bms.items[0].note, "zip right through block")), "bookmark 1 removed and bookmark 2 note preserved");

	// Prompt builder sanity check (search with goal + bookmark note, and improve)
	char prompt[1024];
	agent_build_prompt(WORKFLOW_SEARCH, "smb.nes", NULL, "Find a wall clip", NULL, &bms, prompt, sizeof(prompt));
	check((NULL != strstr(prompt, "pnes-search")) && (NULL != strstr(prompt, "Find a wall clip")) && (NULL != strstr(prompt, "zip right through block")),
		"search prompt includes goal and bookmark AI message");

	agent_build_prompt(WORKFLOW_IMPROVE, "smb.nes", "smbwarp.fm2", "warpless", NULL, NULL, prompt, sizeof(prompt));
	check((NULL != strstr(prompt, "pnes-improve-tas")) && (NULL != strstr(prompt, "smb.nes")) && (NULL != strstr(prompt, "smbwarp.fm2")) && (NULL != strstr(prompt, "warpless")),
		"improve prompt built");

	agent_build_prompt(WORKFLOW_PLAYGROUND, "smb.nes", NULL, "left over from another session", NULL, &bms, prompt, sizeof(prompt));
	check(0 == prompt[0], "nothing is asked of the agent of a playground");

	// A goal of some pages: shown whole, and handed to the agent in a file, since a command line has its limits.
	{
		static char long_goal[SESSION_GOAL_MAX], shown[4096 + SESSION_GOAL_MAX], sent[4096];
		char goal_path[1400];
		char *back = NULL;
		size_t back_len = 0;
		memset(long_goal, 'g', sizeof(long_goal) - 1);
		memcpy(long_goal + sizeof(long_goal) - 9, "the end.", 8);
		snprintf(goal_path, sizeof(goal_path), "%s/goal.md", save_dir);
		check(!agent_goal_file("Find a wall clip", goal_path) && !plat_file_exists(goal_path), "a short goal needs no file");
		check(agent_goal_file(long_goal, goal_path) && plat_read_file(goal_path, &back, &back_len) && (back_len == strlen(long_goal))
			&& (0 == memcmp(back, long_goal, back_len)), "a long goal is written to its file, all of it");
		free(back);
		agent_build_prompt(WORKFLOW_SEARCH, "smb.nes", NULL, long_goal, NULL, &bms, shown, sizeof(shown));
		check((NULL != strstr(shown, "the end.")) && (NULL != strstr(shown, "zip right through block")), "the user is shown a long goal whole, with what comes after it");
		agent_build_prompt(WORKFLOW_SEARCH, "smb.nes", NULL, long_goal, goal_path, &bms, sent, sizeof(sent));
		check((NULL != strstr(sent, goal_path)) && (NULL == strstr(sent, "gggg")) && (NULL != strstr(sent, "zip right through block")) && (strlen(sent) < 2000),
			"the agent is told where to read it");
		agent_build_prompt(WORKFLOW_IMPROVE, "smb.nes", "smbwarp.fm2", long_goal, goal_path, NULL, sent, sizeof(sent));
		check((NULL != strstr(sent, goal_path)) && (NULL == strstr(sent, "gggg")) && (NULL != strstr(sent, "start looking for improvements")), "of an improvement too");
		agent_build_prompt(WORKFLOW_SEARCH, "smb.nes", NULL, "Find a wall clip", goal_path, &bms, sent, sizeof(sent));
		check((NULL != strstr(sent, "Find a wall clip")) && (NULL == strstr(sent, goal_path)), "and a short goal is in the prompt as it was");
		plat_remove_file(goal_path);
	}

	check(bookmarks_delete_all(save_dir, rom_id), "bookmarks_delete_all");
	snprintf(p, sizeof(p), "%s/%s-3.pnessave", save_dir, rom_id);
	check(bookmarks_load(&bms, save_dir, rom_id) && (0 == bms.count) && plat_file_exists(p), "all bookmarks removed, and no other save state");

	// Clean launch flags + --model + effort check across both agents
	{
		agent_info_t infos[AGENT_COUNT];
		agent_detect_all(infos);
		const char *argv[32];
		char storage[32][512];

		int ac = agent_build_argv(&infos[AGENT_CLAUDE], root, "opus", "max", "hi", NULL, argv, storage);
		bool has_proj = false, has_strict = false, has_model = false, has_effort = false, has_mcp_allow = false;
		for(int i = 0; i < ac; ++i)
		{
			if(0 == strcmp(argv[i], "--setting-sources")) has_proj = true;
			if(0 == strcmp(argv[i], "--strict-mcp-config")) has_strict = true;
			if((0 == strcmp(argv[i], "--settings")) && ((i + 1) < ac)
				&& (NULL != strstr(argv[i + 1], "\"enableAllProjectMcpServers\":true"))
				&& (NULL != strstr(argv[i + 1], "\"mcp__pnes-tas__*\""))
				&& (NULL != strstr(argv[i + 1], "\"mcp__pnes_tas__*\"")))
			{
				has_mcp_allow = true;
			}
			if((0 == strcmp(argv[i], "--model")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "opus"))) has_model = true;
			if((0 == strcmp(argv[i], "--effort")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "max"))) has_effort = true;
		}
		check(has_proj && has_strict && has_mcp_allow && has_model && has_effort, "claude clean flags + mcp allow + model + effort");

		ac = agent_build_argv(&infos[AGENT_AGY], root, "gemini-pro-orchestrator-neon", "xhigh", "hi", NULL, argv, storage);
		bool has_nosrv = false;
		has_model = false;
		has_effort = false;
		has_mcp_allow = false;
		for(int i = 0; i < ac; ++i)
		{
			if(0 == strcmp(argv[i], "--no-server")) has_nosrv = true;
			if((0 == strcmp(argv[i], "--settings")) && ((i + 1) < ac)
				&& (NULL != strstr(argv[i + 1], "\"mcp(pnes_pnes-tas/*)\""))
				&& (NULL != strstr(argv[i + 1], "\"mcp(pnes-tas/*)\"")))
			{
				has_mcp_allow = true;
			}
			if((0 == strcmp(argv[i], "--model")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "gemini-pro-orchestrator-neon"))) has_model = true;
			if((0 == strcmp(argv[i], "--effort")) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], "xhigh"))) has_effort = true;
		}
		check(has_nosrv && has_mcp_allow && has_model && has_effort, "agy clean flags + mcp allow + model + effort");
	}

	// Model catalog parsing & best-default selection across both CLIs
	{
		model_catalog_t cat;
		models_init(&cat);
		int mi = 0, ei = 0;
		char lm[128], le[32], len[32];

		// Claude
		models_load_claude(&cat);
		models_find_selection(&cat, NULL, NULL, &mi, &ei);
		models_resolve_launch(&cat, mi, ei, lm, sizeof(lm), le, sizeof(le), len, sizeof(len));
		check((0 == mi) && (0 == strcmp(lm, "fable")) && (0 == strcmp(le, "max")), "claude best default = fable/max");

		// Agy output with realistic PTY \r\n line endings + >600 bytes of spinner frames + \x1b[K
		char agy_raw[2048] = { 0 };
		size_t ap = 0;
		for(int s = 0; s < 22; ++s)
		{
			ap += (size_t)snprintf(agy_raw + ap, sizeof(agy_raw) - ap, "\r\xe2\xa0\x8b Fetching available models...");
		}
		snprintf(agy_raw + ap, sizeof(agy_raw) - ap,
			"\r\x1b[Kgemini-4-neon-high            Gemini 4 Neon (High)\r\n"
			"gemini-4-neon-xhigh           Gemini 4 Neon (XHigh)\r\n"
			"gemini-4-neon-low             Gemini 4 Neon (Low)\r\n"
			"gemini-pro-orchestrator-neon  Orchestrator (Neon)\r\n");
		models_parse_agy_output(&cat, agy_raw);
		models_find_selection(&cat, NULL, NULL, &mi, &ei);
		models_resolve_launch(&cat, mi, ei, lm, sizeof(lm), le, sizeof(le), len, sizeof(len));
		check((cat.count >= 3) && (0 == mi) && (0 == strcmp(lm, "gemini-4-neon-xhigh")) && (0 == le[0]) && (0 == strcmp(len, "xhigh")),
			"agy parses PTY CRLF + long spinner and defaults to top family highest effort");
		models_find_selection(&cat, "gemini-4-neon-low", "low", &mi, &ei);
		models_resolve_launch(&cat, mi, ei, lm, sizeof(lm), le, sizeof(le), len, sizeof(len));
		check((0 == mi) && (0 == strcmp(lm, "gemini-4-neon-low")), "agy restores saved effort variant");
		models_find_selection(&cat, "gemini-pro-orchestrator-neon", "high", &mi, &ei);
		models_resolve_launch(&cat, mi, ei, lm, sizeof(lm), le, sizeof(le), len, sizeof(len));
		check((1 == mi) && (0 == strcmp(lm, "gemini-pro-orchestrator-neon")) && (0 == strcmp(le, "high")),
			"agy non-suffixed model uses --effort flag");
		models_shutdown(&cat);
	}

	// What the keys and the controllers are bound to.
	{
		emu_binding_t b[EMU_ACTION_COUNT];
		char name[64], key[24];
		bool named = true;

		memset(b, 0x7F, sizeof(b));
		emu_bindings_default(b, 0, EMU_ACTION_COUNT);
		check((KEY_X == b[EMU_P1_A].key) && (KEY_Z == b[EMU_P1_B].key) && (KEY_A == b[EMU_P1_SELECT].key) && (KEY_S == b[EMU_P1_START].key)
			&& (KEY_UP == b[EMU_P1_UP].key) && (KEY_RIGHT == b[EMU_P1_RIGHT].key) && (0 == b[EMU_P1_A].pad) && (0 != b[EMU_P1_A].button),
			"the first controller: the keys it always had, and the first pad");
		check((0 == b[EMU_P2_A].key) && (1 == b[EMU_P2_A].pad) && (b[EMU_P1_A].button == b[EMU_P2_A].button) && (0 == b[EMU_P2_RIGHT].key) && (0 != b[EMU_P2_RIGHT].button),
			"the second controller: the second pad, and no keys");
		check((KEY_SPACE == b[EMU_PAUSE].key) && (KEY_PERIOD == b[EMU_STEP].key) && (KEY_COMMA == b[EMU_REWIND].key) && (KEY_F == b[EMU_FAST_FORWARD].key)
			&& (KEY_B == b[EMU_BOOKMARK].key) && (0 == b[EMU_REWIND].button) && (0 == b[EMU_SAVE_STATE].key) && (0 == b[EMU_LOAD_STATE].button),
			"the emulator's own: the keys they always had, nothing on a pad, and saving and loading for someone to bind");
		for(int a = 0; a < EMU_ACTION_COUNT; ++a)
		{
			named = named && emu_action_name((emu_action_t)a)[0] && emu_action_id((emu_action_t)a)[0] && emu_binding_valid(b + a);
			for(int o = 0; o < a; ++o)
			{
				named = named && (0 != strcmp(emu_action_id((emu_action_t)a), emu_action_id((emu_action_t)o)))
					&& (!b[a].key || (b[a].key != b[o].key)) && (!b[a].button || (b[a].button != b[o].button) || (b[a].pad != b[o].pad));
			}
		}
		check(named, "every action has a name and a name of its own to be written down by, and no two the same key or button");

		emu_binding_name(b + EMU_P1_A, name, sizeof(name));
		check(0 == strcmp(name, "X / Pad1 A"), "a binding is called by its key and its button");
		emu_binding_name(b + EMU_P2_UP, name, sizeof(name));
		check(0 == strcmp(name, "Pad2 D-Up"), "by its button alone");
		emu_binding_name(b + EMU_PAUSE, name, sizeof(name));
		check(0 == strcmp(name, "Space"), "by its key alone");
		emu_binding_name(b + EMU_SAVE_STATE, name, sizeof(name));
		check(0 == strcmp(name, "--"), "and one that has neither says so");
		b[EMU_LOAD_STATE] = (emu_binding_t){ KEY_F5, 2, EMU_STICK + 3 };
		emu_binding_name(b + EMU_LOAD_STATE, name, sizeof(name));
		check(0 == strcmp(name, "F5 / Pad3 LS Down"), "a stick pushed one way is a button");
		b[EMU_LOAD_STATE] = (emu_binding_t){ 0, 0, EMU_STICK + 4 };
		emu_binding_name(b + EMU_LOAD_STATE, name, sizeof(name));
		check(0 == strcmp(name, "Pad1 RS Left"), "of either stick");
		b[EMU_LOAD_STATE] = (emu_binding_t){ 0, 0, 0 };
		emu_key_name(KEY_KP_3, key, sizeof(key));
		check(0 == strcmp(key, "Num 3"), "a key of the keypad");
		emu_key_name(KEY_COMMA, key, sizeof(key));
		check(0 == strcmp(key, ","), "a key that is a character");
		emu_key_name(KEY_LEFT_SHIFT, key, sizeof(key));
		check(0 == strcmp(key, "L Shift"), "a key that has a name");

		const emu_binding_t key_x = { KEY_X, 0, 0 };
		const emu_binding_t pad_a = { 0, 0, b[EMU_P1_A].button };
		const s32 button_a = b[EMU_P1_A].button;
		emu_binding_set(b, EMU_REWIND, &key_x);
		check((KEY_X == b[EMU_REWIND].key) && (0 == b[EMU_P1_A].key) && (button_a == b[EMU_P1_A].button), "a key given to an action is taken from the one that had it, which keeps its button");
		emu_binding_set(b, EMU_FAST_FORWARD, &pad_a);
		check((button_a == b[EMU_FAST_FORWARD].button) && (KEY_F == b[EMU_FAST_FORWARD].key) && (0 == b[EMU_P1_A].button) && (button_a == b[EMU_P2_A].button),
			"and so is a button, of that pad only: the action keeps its key");
		emu_bindings_default(b, EMU_P1_A, EMU_PAUSE);
		check((KEY_X == b[EMU_P1_A].key) && (button_a == b[EMU_P1_A].button) && (0 == b[EMU_REWIND].key) && (0 == b[EMU_FAST_FORWARD].button) && (KEY_F == b[EMU_FAST_FORWARD].key),
			"the controllers as they were to begin with: what of theirs another action had, it has no more");

		const emu_binding_t bad[] = { { -1, 0, 0 }, { KEY_KB_MENU + 1, 0, 0 }, { 0, EMU_GAMEPADS, 1 }, { 0, -1, 1 }, { 0, 0, GAMEPAD_BUTTON_RIGHT_THUMB + 1 }, { 0, 0, EMU_STICK_END }, { 0, 0, -2 } };
		const emu_binding_t good[] = { { 0, 0, 0 }, { KEY_KB_MENU, 3, GAMEPAD_BUTTON_RIGHT_THUMB }, { 0, 0, EMU_STICK }, { 0, 0, EMU_STICK_END - 1 } };
		bool told = true;
		for(size_t i = 0; i < (sizeof(bad) / sizeof(bad[0])); ++i)
		{
			told = told && !emu_binding_valid(bad + i);
		}
		for(size_t i = 0; i < (sizeof(good) / sizeof(good[0])); ++i)
		{
			told = told && emu_binding_valid(good + i);
		}
		check(told, "a binding is of a key, a pad and a button there are");
	}

	// Config round-trip
	{
		studio_config_t wcfg, rcfg;
		memset(&wcfg, 0, sizeof(wcfg));
		char cfg_home[600];
		snprintf(cfg_home, sizeof(cfg_home), "%s/cfg", root);
		snprintf(wcfg.config_path, sizeof(wcfg.config_path), "%s/pnes-studio/config", cfg_home);
		snprintf(wcfg.last_dir, sizeof(wcfg.last_dir), "/tmp/roms");
		snprintf(wcfg.default_agent, sizeof(wcfg.default_agent), "claude");
		snprintf(wcfg.agent_model[AGENT_CLAUDE], sizeof(wcfg.agent_model[AGENT_CLAUDE]), "opus");
		snprintf(wcfg.agent_effort[AGENT_CLAUDE], sizeof(wcfg.agent_effort[AGENT_CLAUDE]), "max");
		wcfg.keep_game_running = true;
		emu_bindings_default(wcfg.bindings, 0, EMU_ACTION_COUNT);
		wcfg.bindings[EMU_REWIND] = (emu_binding_t){ KEY_R, 2, EMU_STICK + 1 };
		wcfg.bindings[EMU_P2_START] = (emu_binding_t){ 0, 0, 0 };
		check(config_save(&wcfg), "config_save");
		// Read back via direct parse check
		char *raw = NULL;
		check(plat_read_file(wcfg.config_path, &raw, NULL)
			&& (NULL != strstr(raw, "last_dir=/tmp/roms"))
			&& (NULL != strstr(raw, "default_agent=claude"))
			&& (NULL != strstr(raw, "model_claude=opus"))
			&& (NULL != strstr(raw, "effort_claude=max"))
			&& (NULL != strstr(raw, "keep_game_running=1")), "config file contents");
		free(raw);

		// And through config_load, which looks the file up in the user's configuration directory
#ifdef PNES_WIN
		_putenv_s("APPDATA", cfg_home);
#else
		setenv("XDG_CONFIG_HOME", cfg_home, 1);
#endif
		config_load(&rcfg);
		check((0 == strcmp(rcfg.config_path, wcfg.config_path))
			&& (0 == strcmp(rcfg.agent_model[AGENT_CLAUDE], "opus"))
			&& (0 == strcmp(rcfg.agent_effort[AGENT_CLAUDE], "max"))
			&& rcfg.keep_game_running,
			"config_load reads the model, effort and keep_game_running");
		check(0 == memcmp(rcfg.bindings, wcfg.bindings, sizeof(wcfg.bindings)), "and what the keys and the controllers are bound to");

		// A configuration of before there were bindings, and one with lines that say nothing there is.
		{
			const char *old_cfg = "last_dir=/tmp/roms\nkeep_game_running=1\n";
			const char *odd_cfg = "bind_pause=80,0,0\nbind_rewind=999999,0,0\nbind_step=46,9,1\nbind_p1_a=65,0,40\nbind_nosuch=1,0,0\nbind_bookmark=x\n";
			emu_binding_t first[EMU_ACTION_COUNT];
			studio_config_t ocfg;
			emu_bindings_default(first, 0, EMU_ACTION_COUNT);
			check(plat_write_file_atomic(wcfg.config_path, old_cfg, strlen(old_cfg)), "write a configuration without bindings");
			config_load(&ocfg);
			check(ocfg.keep_game_running && (0 == memcmp(ocfg.bindings, first, sizeof(first))), "without them the keys are what they are to begin with");
			check(plat_write_file_atomic(wcfg.config_path, odd_cfg, strlen(odd_cfg)), "write bindings that are not all bindings");
			config_load(&ocfg);
			first[EMU_PAUSE] = (emu_binding_t){ KEY_P, 0, 0 };
			check(0 == memcmp(ocfg.bindings, first, sizeof(first)), "a key, a controller or a button there is not, and an action there is not, change nothing");
		}
		wcfg.keep_game_running = false;
		check(config_save(&wcfg), "config_save again");
		config_load(&rcfg);
		check(!rcfg.keep_game_running && (0 == strcmp(rcfg.last_dir, "/tmp/roms")), "keep_game_running is off again");
	}

	// Activity & Findings JSON polling + Save Result bundle export
	{
		static activity_data_t ad;
		activity_data_init(&ad, save_dir);
		check(studio_session_make_dirs(save_dir) && plat_dir_exists(ad.media_dir) && plat_dir_exists(ad.findings_dir), "the directories of a session");
		char fm2[1200], png[1200];
		snprintf(fm2, sizeof(fm2), "%s/finding-1.fm2", ad.findings_dir);
		snprintf(png, sizeof(png), "%s/finding-1.png", ad.findings_dir);
		plat_write_file_atomic(fm2, "version 3\n", 10);
		plat_write_file_atomic(png, "PNG", 3);
		{
			char want[1200];
			snprintf(want, sizeof(want), "%s/findings/findings.json", save_dir);
			check(0 == strcmp(ad.findings_path, want), "the findings are in findings/");
			snprintf(want, sizeof(want), "%s/logs/activity.json", save_dir);
			check(0 == strcmp(ad.activity_path, want), "the activity is in logs/");
			snprintf(want, sizeof(want), "%s/logs/activity", save_dir);
			check(0 == strcmp(ad.media_dir, want), "and its pictures with it");
		}

		char act_json[2048];
		snprintf(act_json, sizeof(act_json),
			"{\"rom\":\"smb.nes\",\"items\":[{\"id\":1,\"time\":\"19:00:01\",\"kind\":\"searching\",\"message\":\"Testing pipe clip\",\"frame\":420,\"screenshot\":\"%s\"}]}",
			png);
		check(plat_write_file_atomic(ad.activity_path, act_json, strlen(act_json)), "write activity json");

		char find_json[4096];
		snprintf(find_json, sizeof(find_json),
			"{\"time\":\"2026-12-17 19:05:00\",\"rom\":\"smb.nes\",\"movie\":\"/gone/findings/finding-1.fm2\",\"movie_frames\":17880,"
			"\"original\":\"/movies/smbwarp.fm2\",\"original_frames\":17882,\"summary\":\"Found a clean wall clip.\",\"findings\":["
			"{\"id\":1,\"type\":\"input_sequence\",\"title\":\"Pipe Wall Clip\",\"description\":\"Clips right into pipe\",\"start_frame\":400,\"hit_frame\":420,\"frames_saved\":12,\"verified\":true,\"fm2\":\"%.1024s\",\"screenshot\":\"%.1024s\"}]}",
			fm2, png);
		check(plat_write_file_atomic(ad.findings_path, find_json, strlen(find_json)), "write findings json");

		check(activity_data_poll(&ad) && (1 == ad.num_items) && ad.has_findings && (1 == ad.num_findings)
			&& (400 == ad.findings[0].start_frame) && (0 == strcmp(ad.findings[0].title, "Pipe Wall Clip")),
			"activity_data_poll parses progress and findings");
		check((1 == ad.num_passes) && (1 == ad.passes[0].id) && (0 == ad.passes[0].first) && (1 == ad.passes[0].count)
			&& (0 == strcmp(ad.passes[0].ended, "2026-12-17 19:05:00")) && (0 == strcmp(ad.passes[0].started, ad.passes[0].ended))
			&& (0 == strcmp(ad.passes[0].summary, "Found a clean wall clip.")), "findings of before there were passes are one pass, and ended");
		check((0 == strcmp(ad.passes[0].movie, fm2)) && (17880 == ad.passes[0].movie_frames) && (0 == strcmp(ad.passes[0].original, "/movies/smbwarp.fm2"))
			&& (17882 == ad.passes[0].original_frames), "with the whole movie the run made, and the one it was made from");
		check(0 == strcmp(ad.dir, save_dir), "and it is all of the one directory, the session's");

		// A movie and a picture written down where they no longer are, as by a session that was moved: found
		// by their names, where such files are kept.
		char shot[1200];
		snprintf(shot, sizeof(shot), "%s/prog-1.png", ad.media_dir);
		plat_write_file_atomic(shot, "PNG", 3);
		const char *moved_act = "{\"items\":[{\"id\":1,\"message\":\"m\",\"screenshot\":\"C:\\\\gone\\\\studio-media\\\\prog-1.png\"},"
			"{\"id\":2,\"message\":\"n\",\"screenshot\":\"/gone/studio-media/prog-9.png\"}]}";
		const char *moved_find = "{\"summary\":\"s\",\"findings\":[{\"id\":1,\"type\":\"glitch\",\"title\":\"t\",\"fm2\":\"/gone/studio-media/finding-1.fm2\",\"screenshot\":\"\"}]}";
		ad.last_poll_ms = 0;
		ad.activity_mtime = 0;
		ad.findings_mtime = 0;
		check(plat_write_file_atomic(ad.activity_path, moved_act, strlen(moved_act)) && plat_write_file_atomic(ad.findings_path, moved_find, strlen(moved_find))
			&& activity_data_poll(&ad) && (2 == ad.num_items) && (1 == ad.num_findings), "activity and findings of a session that was moved");
		check((0 == strcmp(ad.items[0].screenshot, shot)) && (0 == strcmp(ad.findings[0].fm2, fm2)), "a picture and a movie are found by their names");
		check((0 == strcmp(ad.items[1].screenshot, "/gone/studio-media/prog-9.png")) && (0 == ad.findings[0].screenshot[0]), "one that is nowhere stays as written, and none stays none");
		check((1 == ad.num_passes) && (0 == ad.passes[0].movie[0]) && (0 == ad.passes[0].original[0]) && (0 == ad.passes[0].movie_frames),
			"findings without a movie of their own have none");

		// Passes: each has its summary, its movie and its findings. One that was not ended is still going on.
		char badge[32];
		bool good = false;
		const char *two = "{\"rom\":\"smb.nes\",\"rom_path\":\"/roms/smb.nes\",\"passes\":["
			"{\"pass\":1,\"started\":\"2026-12-20 18:00:00\",\"ended\":\"2026-12-20 18:30:00\",\"summary\":\"First.\",\"movie\":\"/gone/finding-1.fm2\","
			"\"movie_frames\":100,\"original\":\"/movies/a.fm2\",\"original_frames\":101,\"findings\":["
			"{\"id\":1,\"type\":\"improvement\",\"title\":\"One\",\"start_frame\":5},{\"id\":2,\"type\":\"dead_end\",\"title\":\"Two, {not] an object\"}]},"
			"{\"pass\":2,\"started\":\"2026-12-20 19:00:00\",\"ended\":\"\",\"summary\":\"\",\"movie\":\"\",\"movie_frames\":0,\"original\":\"\",\"original_frames\":0,"
			"\"findings\":[{\"id\":1,\"type\":\"glitch\",\"title\":\"Three\"}]}]}";
		const char *more = "{\"rom\":\"smb.nes\",\"passes\":["
			"{\"pass\":1,\"started\":\"a\",\"ended\":\"b\",\"summary\":\"First.\",\"findings\":[{\"id\":1,\"title\":\"One\"},{\"id\":2,\"title\":\"Two\"}]},"
			"{\"pass\":2,\"started\":\"c\",\"ended\":\"%s\",\"summary\":\"\",\"findings\":[{\"id\":1,\"title\":\"Three\"},{\"id\":2,\"title\":\"Four\"}]}]}";
		ad.last_poll_ms = 0;
		ad.findings_mtime = 0;
		check(plat_write_file_atomic(ad.findings_path, two, strlen(two)) && activity_data_poll(&ad) && (2 == ad.num_passes) && (3 == ad.num_findings)
			&& (0 == strcmp(ad.findings_rom, "smb.nes")), "two passes");
		check((1 == ad.passes[0].id) && (0 == ad.passes[0].first) && (2 == ad.passes[0].count) && (0 == strcmp(ad.passes[0].summary, "First."))
			&& (0 == strcmp(ad.passes[0].ended, "2026-12-20 18:30:00")) && (0 == strcmp(ad.passes[0].movie, fm2)) && (100 == ad.passes[0].movie_frames)
			&& (0 == strcmp(ad.passes[0].original, "/movies/a.fm2")) && (101 == ad.passes[0].original_frames), "the first with its summary and its movie");
		check((2 == ad.passes[1].id) && (2 == ad.passes[1].first) && (1 == ad.passes[1].count) && (0 == ad.passes[1].ended[0]) && (0 == ad.passes[1].movie[0])
			&& (0 == strcmp(ad.passes[1].started, "2026-12-20 19:00:00")), "the second still going on, and without a movie");
		check((5 == ad.findings[0].start_frame) && (0 == strcmp(ad.findings[1].title, "Two, {not] an object")) && (0 == strcmp(ad.findings[2].title, "Three"))
			&& (0 == strcmp(ad.findings[2].type, "glitch")), "each with its own findings");

		// The badge of the tab: what came since it was last seen.
		activity_data_badge(&ad, badge, sizeof(badge), &good);
		check((0 == strcmp(badge, "DONE: 3")) && good, "nothing was seen yet: a pass that ended, and three findings");
		activity_data_seen(&ad);
		activity_data_badge(&ad, badge, sizeof(badge), &good);
		check((0 == badge[0]) && !good, "seen: there is nothing to say");
		snprintf(find_json, sizeof(find_json), more, "");
		ad.last_poll_ms = 0;
		ad.findings_mtime = 0;
		check(plat_write_file_atomic(ad.findings_path, find_json, strlen(find_json)) && activity_data_poll(&ad) && (4 == ad.num_findings), "another finding in the pass that goes on");
		activity_data_badge(&ad, badge, sizeof(badge), &good);
		check((0 == strcmp(badge, "FOUND: 1")) && good, "one was found since");
		snprintf(find_json, sizeof(find_json), more, "d");
		ad.last_poll_ms = 0;
		ad.findings_mtime = 0;
		check(plat_write_file_atomic(ad.findings_path, find_json, strlen(find_json)) && activity_data_poll(&ad) && (0 != ad.passes[1].ended[0]), "and the pass is ended");
		activity_data_badge(&ad, badge, sizeof(badge), &good);
		check((0 == strcmp(badge, "DONE: 1")) && good, "it is done, with the one that was found since");
		activity_data_seen(&ad);
		ad.items[ad.num_items - 1].id += 2;
		activity_data_badge(&ad, badge, sizeof(badge), &good);
		check((0 == strcmp(badge, "1 log")) && !good, "what was done since is not a finding");
		activity_data_seen(&ad);
		activity_data_badge(&ad, badge, sizeof(badge), &good);
		check(0 == badge[0], "and is seen as well");

		// There is no most of them: every pass and every finding is kept, and every text whole.
		enum { MANY_PASSES = 40, MANY_FINDINGS = 300, LONG_TEXT = 5000 };
		static char many[128 * 1024];
		size_t at = (size_t)snprintf(many, sizeof(many), "{\"passes\":[");
		for(int i = 1; i <= MANY_PASSES; ++i)
		{
			at += (size_t)snprintf(many + at, sizeof(many) - at, "%s{\"pass\":%d,\"ended\":\"e\",\"findings\":[{\"id\":1,\"title\":\"p%d\"}]}", (1 == i) ? "" : ",", i, i);
		}
		at += (size_t)snprintf(many + at, sizeof(many) - at, "]}");
		ad.last_poll_ms = 0;
		ad.findings_mtime = 0;
		check(plat_write_file_atomic(ad.findings_path, many, at) && activity_data_poll(&ad) && (MANY_PASSES == ad.num_passes)
			&& (MANY_PASSES == ad.num_findings), "many passes");
		check((1 == ad.passes[0].id) && (0 == ad.passes[0].first) && (0 == strcmp(ad.findings[0].title, "p1"))
			&& (MANY_PASSES == ad.passes[MANY_PASSES - 1].id) && ((MANY_PASSES - 1) == ad.passes[MANY_PASSES - 1].first)
			&& (0 == ad.passes[0].summary[0]) && (0 == ad.findings[0].description[0]), "all of them are kept, and a text that is not there is empty");
		at = (size_t)snprintf(many, sizeof(many), "{\"passes\":[");
		for(int i = 1; i <= 3; ++i)
		{
			at += (size_t)snprintf(many + at, sizeof(many) - at, "%s{\"pass\":%d,\"summary\":\"", (1 == i) ? "" : ",", i);
			memset(many + at, 's', LONG_TEXT);
			at += LONG_TEXT;
			at += (size_t)snprintf(many + at, sizeof(many) - at, "\",\"findings\":[{\"id\":0,\"title\":\"long\",\"description\":\"a\\nb ");
			memset(many + at, 'd', LONG_TEXT);
			at += LONG_TEXT;
			at += (size_t)snprintf(many + at, sizeof(many) - at, "\"}");
			for(int k = 1; k <= MANY_FINDINGS; ++k)
			{
				at += (size_t)snprintf(many + at, sizeof(many) - at, ",{\"id\":%d,\"title\":\"p%d f%d\"}", k, i, k);
			}
			at += (size_t)snprintf(many + at, sizeof(many) - at, "]}");
		}
		at += (size_t)snprintf(many + at, sizeof(many) - at, "]}");
		ad.last_poll_ms = 0;
		ad.findings_mtime = 0;
		check(plat_write_file_atomic(ad.findings_path, many, at) && activity_data_poll(&ad) && (3 == ad.num_passes) && ((3 * (MANY_FINDINGS + 1)) == ad.num_findings),
			"many findings");
		check((1 == ad.passes[0].id) && (0 == ad.passes[0].first) && ((MANY_FINDINGS + 1) == ad.passes[0].count) && (3 == ad.passes[2].id)
			&& ((2 * (MANY_FINDINGS + 1)) == ad.passes[2].first) && (0 == strcmp(ad.findings[1].title, "p1 f1"))
			&& (0 == strcmp(ad.findings[ad.num_findings - 1].title, "p3 f300")), "each in its pass");
		check((LONG_TEXT == strlen(ad.passes[2].summary)) && ((LONG_TEXT + 4) == strlen(ad.findings[0].description))
			&& (0 == strncmp(ad.findings[0].description, "a\nb d", 5)), "a long summary and a long description are whole");

		at = (size_t)snprintf(many, sizeof(many), "{\"items\":[");
		for(int i = 1; i <= 1000; ++i)
		{
			at += (size_t)snprintf(many + at, sizeof(many) - at, "%s{\"id\":%d,\"kind\":\"progress\",\"message\":\"m%d\"}", (1 == i) ? "" : ",", i, i);
		}
		at += (size_t)snprintf(many + at, sizeof(many) - at, ",{\"id\":1001,\"message\":\"");
		memset(many + at, 'm', LONG_TEXT);
		at += LONG_TEXT;
		at += (size_t)snprintf(many + at, sizeof(many) - at, "\"}]}");
		ad.last_poll_ms = 0;
		ad.activity_mtime = 0;
		check(plat_write_file_atomic(ad.activity_path, many, at) && activity_data_poll(&ad) && (1001 == ad.num_items) && (0 == strcmp(ad.items[0].message, "m1"))
			&& (0 == strcmp(ad.items[999].message, "m1000")) && (LONG_TEXT == strlen(ad.items[1000].message)), "many updates, and a long one whole");
		activity_data_free(&ad);
		check((0 == ad.num_items) && (0 == ad.num_passes) && (0 == ad.num_findings) && !ad.has_findings, "and all of it is let go of");
	}

	plat_rmdir_rf(root);
}

// Where an argument is in argv, -1 if it is not.
static int arg_at(const char **argv, int ac, const char *arg)
{
	for(int i = 0; i < ac; ++i)
	{
		if(0 == strcmp(argv[i], arg))
		{
			return i;
		}
	}
	return -1;
}

// Whether `arg` is in argv with `value` right after it.
static bool arg_is(const char **argv, int ac, const char *arg, const char *value)
{
	const int i = arg_at(argv, ac, arg);
	return (i >= 0) && ((i + 1) < ac) && (0 == strcmp(argv[i + 1], value));
}

static void test_sessions(void)
{
	printf("=== Sessions ===\n");
	char save[512], root[600], p[1500];
	snprintf(save, sizeof(save), "/tmp/pnes-studio-test-sessions-%llu", (unsigned long long)plat_get_ms());
	studio_sessions_root(save, root, sizeof(root));

	studio_session_t *list = NULL;
	check((0 == studio_session_list(root, &list)) && (NULL == list), "no sessions before the first");

	const char *goal = "Find a \"wall clip\" in 1-2.\nUnder 30 frames\tor not at all: C:\\roms, 100% {\"rom_path\": \"x\"}";
	studio_session_t a;
	memset(&a, 0, sizeof(a));
	snprintf(a.agent, sizeof(a.agent), "agy");
	snprintf(a.model, sizeof(a.model), "gemini-test");
	a.workflow = WORKFLOW_SEARCH;
	snprintf(a.rom_path, sizeof(a.rom_path), "/roms/Super Mario Bros. (W) [!].nes");
	snprintf(a.rom_rel, sizeof(a.rom_rel), "../roms/Super Mario Bros. (W) [!].nes");
	snprintf(a.rom_id, sizeof(a.rom_id), "0123456789abcdef0123456789abcdef01234567");
	snprintf(a.goal, sizeof(a.goal), "%s", goal);
	check(studio_session_create(root, &a), "create a session");
	check((0 == strcmp(a.id, "super-mario-bros-w")) && plat_dir_exists(a.dir) && (19 == strlen(a.created)), "it is a directory named for its ROM, as it has no name");
	{
		static const char *const subs[] = { SESSION_FINDINGS, SESSION_BOOKMARKS, SESSION_LOGS, SESSION_ACTIVITY, SESSION_TEMP };
		bool all = true;
		for(size_t i = 0; i < (sizeof(subs) / sizeof(subs[0])); ++i)
		{
			studio_session_path(a.dir, subs[i], NULL, p, sizeof(p));
			all = all && plat_dir_exists(p);
		}
		studio_session_path(a.dir, SESSION_TEMP, "x.tmp", p, sizeof(p));
		check(all && (strlen(p) > 11) && (0 == strcmp(p + strlen(p) - 11, "/temp/x.tmp")), "with a directory for its findings, its bookmarks, its logs and what is temporary");
	}

	studio_session_t b;
	check(studio_session_load(a.dir, &b), "load it");
	check((0 == strcmp(b.id, a.id)) && (0 == strcmp(b.dir, a.dir)) && (0 == strcmp(b.created, a.created)) && (0 == strcmp(b.updated, a.updated))
		&& (0 == strcmp(b.agent, "agy")) && (0 == strcmp(b.model, "gemini-test")) && (WORKFLOW_SEARCH == b.workflow)
		&& (0 == strcmp(b.rom_path, a.rom_path)) && (0 == strcmp(b.rom_rel, a.rom_rel)) && (0 == strcmp(b.rom_id, a.rom_id))
		&& (0 == b.replay_path[0]) && (0 == b.native_id[0]) && !b.has_findings, "as it was saved");
	check(0 == strcmp(b.goal, goal), "a goal with quotes, lines and what looks like a key");

	// One more for the same ROM: the name is taken.
	studio_session_t c;
	memset(&c, 0, sizeof(c));
	snprintf(c.agent, sizeof(c.agent), "claude");
	c.workflow = WORKFLOW_IMPROVE;
	snprintf(c.rom_path, sizeof(c.rom_path), "%s", a.rom_path);
	snprintf(c.replay_path, sizeof(c.replay_path), "/movies/run.fm2");
	snprintf(c.replay_rel, sizeof(c.replay_rel), "../movies/run.fm2");
	check(studio_session_create(root, &c) && (0 == strcmp(c.id, "super-mario-bros-w-2")) && (0 != strcmp(c.dir, a.dir)), "a second session has its own directory");
	check(studio_session_load(c.dir, &b) && (WORKFLOW_IMPROVE == b.workflow) && (0 == strcmp(b.replay_rel, "../movies/run.fm2")) && (0 == b.goal[0]), "a movie and no goal");

	// A playground: a ROM, an agent, and nothing asked of it.
	{
		studio_session_t play;
		memset(&play, 0, sizeof(play));
		snprintf(play.agent, sizeof(play.agent), "claude");
		snprintf(play.name, sizeof(play.name), "just playing");
		play.workflow = WORKFLOW_PLAYGROUND;
		snprintf(play.rom_path, sizeof(play.rom_path), "%s", a.rom_path);
		check(studio_session_create(root, &play) && studio_session_load(play.dir, &b) && (WORKFLOW_PLAYGROUND == b.workflow) && !b.setup && (0 == b.goal[0]),
			"a playground session is kept as one");
		check(studio_session_delete(&play), "delete it");
	}

	// A session that was given a name, and is being set up: no agent was started on it yet.
	const char *name = "1-2 pipe \"clip\", {\"goal\": \"x\"}";
	studio_session_t d;
	memset(&d, 0, sizeof(d));
	snprintf(d.name, sizeof(d.name), "%s", name);
	snprintf(d.agent, sizeof(d.agent), "claude");
	snprintf(d.effort, sizeof(d.effort), "high");
	snprintf(d.effort_name, sizeof(d.effort_name), "High");
	d.workflow = WORKFLOW_SEARCH;
	d.setup = true;
	snprintf(d.rom_path, sizeof(d.rom_path), "%s", a.rom_path);
	snprintf(d.goal, sizeof(d.goal), "%s", goal);
	check(studio_session_create(root, &d) && (0 == strcmp(d.id, "1-2-pipe-clip-goal-x")), "a named session is a directory named for its name");
	check(studio_session_load(d.dir, &b) && (0 == strcmp(b.name, name)) && b.setup && (0 == strcmp(b.effort, "high")) && (0 == strcmp(b.effort_name, "High"))
		&& (0 == strcmp(b.goal, goal)), "its name, that it is being set up, and what it is to be started with");
	d.setup = false;
	check(studio_session_save(&d) && studio_session_load(d.dir, &b) && !b.setup && (0 == strcmp(b.name, name)), "started: no longer being set up");
	check(studio_session_load(a.dir, &b) && !b.setup && (0 == b.name[0]) && (0 == b.effort[0]), "a session without a name is not being set up either");
	// A session.json of before sessions had names: one that was started.
	snprintf(p, sizeof(p), "%s/session.json", d.dir);
	const char *old_json = "{\n\t\"version\": 1,\n\t\"id\": \"old\",\n\t\"agent\": \"claude\",\n\t\"rom_path\": \"/roms/x.nes\",\n\t\"goal\": \"g\"\n}\n";
	check(plat_write_file_atomic(p, old_json, strlen(old_json)) && studio_session_load(d.dir, &b) && !b.setup && (0 == b.name[0]) && (0 == strcmp(b.goal, "g")),
		"a session of before names: started, without a name");
	check(studio_session_delete(&d) && !plat_dir_exists(d.dir), "delete the named session");

	// A session of before its directory had directories of its own: put in order when it is loaded, once.
	{
		static const struct
		{
			const char *was;
			const char *is;
		}
		files[] = {
			{ "studio-chat-20261217-101010.log", "logs/chat-20261217-101010.log" },
			{ "studio-chat-20261217-101010.raw.log", "logs/chat-20261217-101010.raw.log" },
			{ "studio-activity.json", "logs/activity.json" },
			{ "studio-stats.json", "logs/stats.json" },
			{ "studio-live.json", "temp/live.json" },
			{ "studio-findings.json", "findings/findings.json" },
			{ "report.md", "findings/report.md" },
			{ "playground.pnessave", "temp/playground.pnessave" },
			{ "0123456789abcdef0123456789abcdef01234567-bm-1.pnessave", "bookmarks/0123456789abcdef0123456789abcdef01234567-bm-1.pnessave" },
			{ "0123456789abcdef0123456789abcdef01234567-3.pnessave", "bookmarks/0123456789abcdef0123456789abcdef01234567-3.pnessave" },
			{ "gui-branch0.fm2", "temp/gui-branch0.fm2" },
			{ "play-branch2.fm2", "temp/play-branch2.fm2" },
			{ "studio-media/prog-1.png", "logs/activity/prog-1.png" },
			{ "studio-media/finding-1.fm2", "findings/finding-1.fm2" },
			{ "studio-media/finding-1.png", "findings/finding-1.png" },
			{ "studio-agent.json", "studio-agent.json" },
			{ "studio-mcp-state.json", "studio-mcp-state.json" },
			{ "my-own.fm2", "my-own.fm2" },
			{ "notes/kept.txt", "notes/kept.txt" }
		};
		const size_t num_files = sizeof(files) / sizeof(files[0]);
		char flat[700], media[800];
		studio_session_t old;
		bool made = true, moved = true;

		snprintf(flat, sizeof(flat), "%s/flat-session", root);
		snprintf(media, sizeof(media), "%s/studio-media", flat);
		made = plat_mkdir_p(media);
		snprintf(media, sizeof(media), "%s/notes", flat);
		made = plat_mkdir_p(media) && made;
		for(size_t i = 0; i < num_files; ++i)
		{
			snprintf(p, sizeof(p), "%s/%s", flat, files[i].was);
			made = plat_write_file_atomic(p, files[i].was, strlen(files[i].was)) && made;
		}
		const char *flat_json = "{\n\t\"version\": 1,\n\t\"id\": \"flat-session\",\n\t\"updated\": \"2026-12-01 10:00:00\",\n\t\"agent\": \"claude\",\n"
			"\t\"rom_path\": \"/roms/x.nes\",\n\t\"name\": \"Flat\",\n\t\"goal\": \"g\"\n}\n";
		snprintf(p, sizeof(p), "%s/session.json", flat);
		check(made && plat_write_file_atomic(p, flat_json, strlen(flat_json)), "a session as they were: everything in the one directory");

		check(studio_session_load(flat, &old) && (0 == strcmp(old.name, "Flat")) && old.has_findings, "it is loaded, and has its findings");
		for(size_t i = 0; i < num_files; ++i)
		{
			char *text = NULL;
			size_t len = 0;
			snprintf(p, sizeof(p), "%s/%s", flat, files[i].is);
			const bool there = plat_read_file(p, &text, &len) && (len == strlen(files[i].was)) && (0 == memcmp(text, files[i].was, len));
			free(text);
			snprintf(p, sizeof(p), "%s/%s", flat, files[i].was);
			if(!there || ((0 != strcmp(files[i].was, files[i].is)) && plat_file_exists(p)))
			{
				moved = false;
				printf("    not where it belongs: %s\n", files[i].was);
			}
		}
		snprintf(media, sizeof(media), "%s/studio-media", flat);
		check(moved && !plat_dir_exists(media), "every file it had is where such files now are, and what is not known is where it was");

		char *json = NULL;
		snprintf(p, sizeof(p), "%s/session.json", flat);
		check(plat_read_file(p, &json, NULL) && (NULL != strstr(json, "\"version\": 2")) && (NULL != strstr(json, "\"updated\": \"2026-12-01 10:00:00\"")),
			"its session.json says so, and not that it was used");
		free(json);

		// Once: what is in the session's directory after that is where someone put it.
		snprintf(p, sizeof(p), "%s/studio-live.json", flat);
		check(plat_write_file_atomic(p, "{}", 2) && studio_session_load(flat, &old) && plat_file_exists(p), "a session in order is left as it is");
		check(studio_session_delete(&old) && !plat_dir_exists(flat), "delete it");
	}

	// The agent's id for the conversation: the one studio chose, unless the agent told the MCP server its own.
	char id[128], uuid[37], uuid2[37];
	check(!studio_session_native_id(&a, id, sizeof(id)) && (0 == id[0]), "no id before there is one");
	studio_session_new_uuid(uuid);
	studio_session_new_uuid(uuid2);
	check((36 == strlen(uuid)) && ('-' == uuid[8]) && ('-' == uuid[13]) && ('-' == uuid[18]) && ('-' == uuid[23]) && ('4' == uuid[14])
		&& (NULL != strchr("89ab", uuid[19])) && (0 != strcmp(uuid, uuid2)), "a version 4 UUID, another each time");
	snprintf(a.native_id, sizeof(a.native_id), "%s", uuid);
	check(studio_session_save(&a) && studio_session_load(a.dir, &b) && studio_session_native_id(&b, id, sizeof(id)) && (0 == strcmp(id, uuid)), "the id studio chose");
	snprintf(p, sizeof(p), "%s/studio-agent.json", a.dir);
	const char *agent_json = "{\"session_id\": \"01a2860b-afac-7742-9296-e556008819b4\", \"updated_at\": 1.5}";
	check(plat_write_file_atomic(p, agent_json, strlen(agent_json)) && studio_session_native_id(&b, id, sizeof(id))
		&& (0 == strcmp(id, "01a2860b-afac-7742-9296-e556008819b4")), "the id the agent gave the MCP server");
	studio_session_forget_native_id(&b);
	check(!plat_file_exists(p) && !studio_session_native_id(&b, id, sizeof(id)), "an id forgotten");

	// Most recently used first. `a` is made the one: saving gives the time of now, which the other has too.
	snprintf(p, sizeof(p), "%s/session.json", a.dir);
	char *raw = NULL;
	size_t raw_len = 0;
	check(plat_read_file(p, &raw, &raw_len), "read session.json");
	char *upd = raw ? strstr(raw, "\"updated\": \"") : NULL;
	check(NULL != upd, "session.json has its time of last use");
	if(upd)
	{
		memcpy(upd + 12, "2099-01-01 00:00:00", 19);
		plat_write_file_atomic(p, raw, raw_len);
	}
	free(raw);
	studio_session_path(c.dir, SESSION_FINDINGS, "findings.json", p, sizeof(p));
	plat_write_file_atomic(p, "{}", 2);
	snprintf(p, sizeof(p), "%s/not-a-session", root);
	plat_mkdir_p(p);
	const int listed = studio_session_list(root, &list);
	check((2 == listed) && (0 == strcmp(list[0].id, a.id)) && (0 == strcmp(list[1].id, c.id)), "listed, most recently used first");
	check((2 == listed) && !list[0].has_findings && list[1].has_findings, "with whether there are findings");
	free(list);

	studio_session_t bogus;
	memset(&bogus, 0, sizeof(bogus));
	check(!studio_session_delete(&bogus), "nothing is deleted for a session with no directory");
	snprintf(bogus.dir, sizeof(bogus.dir), "%.1200s", p);
	check(!studio_session_delete(&bogus) && plat_dir_exists(p), "nor a directory that is not a session");
	check(studio_session_delete(&c) && !plat_dir_exists(c.dir) && (1 == studio_session_list(root, &list)) && (0 == strcmp(list[0].id, a.id)), "delete a session");
	free(list);

	// One studio at a time.
	snprintf(p, sizeof(p), "%s/studio.lock", save);
	check(plat_instance_lock(p), "the instance lock");
	check(!plat_instance_lock(p), "is not given twice");

	// A new conversation and one carried on, for each agent.
	agent_info_t infos[AGENT_COUNT];
	agent_detect_all(infos);
	const char *argv[32];
	char storage[32][512];
	const agent_launch_t fresh = { .session_uuid = uuid };
	const agent_launch_t resume = { .session_uuid = uuid2, .resume_id = uuid };

	int ac = agent_build_argv(&infos[AGENT_CLAUDE], save, "", NULL, "go", &fresh, argv, storage);
	check(arg_is(argv, ac, "--session-id", uuid) && (arg_at(argv, ac, "--resume") < 0) && (0 == strcmp(argv[ac - 1], "go")) && (NULL == argv[ac]), "claude: a new conversation with the id studio chose");
	ac = agent_build_argv(&infos[AGENT_CLAUDE], save, "opus", NULL, "", &resume, argv, storage);
	check(arg_is(argv, ac, "--resume", uuid) && (arg_at(argv, ac, "--session-id") < 0) && arg_is(argv, ac, "--model", "opus") && (arg_at(argv, ac, "--strict-mcp-config") > 0),
		"claude: carried on, with the flags of a new one");

	ac = agent_build_argv(&infos[AGENT_AGY], save, "", NULL, "go", &fresh, argv, storage);
	check((arg_at(argv, ac, "--conversation") < 0) && arg_is(argv, ac, "-i", "go"), "agy: a new conversation is given no id");
	ac = agent_build_argv(&infos[AGENT_AGY], save, "", NULL, "", &resume, argv, storage);
	check(arg_is(argv, ac, "--conversation", uuid) && (arg_at(argv, ac, "-i") < 0) && (arg_at(argv, ac, "--no-server") > 0), "agy: --conversation <id>");

	plat_rmdir_rf(save);
}

#ifndef _WIN32
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>

// Reads the PTY until `want` lines of digits have come, each a process id.
static int read_pids(plat_pty_t *pty, long *pids, int want)
{
	char text[256];
	int len = 0;
	int got = 0;
	const u64 until = plat_get_ms() + 5000;
	while((got < want) && (plat_get_ms() < until))
	{
		u8 buf[128];
		const int n = plat_pty_read(pty, buf, (int)sizeof(buf));
		for(int i = 0; (i < n) && (len < ((int)sizeof(text) - 1)); ++i)
		{
			text[len++] = (char)buf[i];
		}
		text[len] = 0;
		got = 0;
		for(char *p = text; (got < want) && *p;)
		{
			char *end = NULL;
			const long v = strtol(p, &end, 10);
			if((end != p) && (('\r' == *end) || ('\n' == *end)))
			{
				pids[got++] = v;
			}
			p = strchr(p, '\n');
			if(!p)
			{
				break;
			}
			++p;
		}
	}
	return got;
}

// A process that was killed is there until whoever it was left to has reaped it: that is given a moment.
static bool process_gone(long pid)
{
	const u64 until = plat_get_ms() + 2000;
	while(0 == kill((pid_t)pid, 0))
	{
		if(plat_get_ms() >= until)
		{
			return false;
		}
		usleep(10000);
	}
	return true;
}

// Closing the PTY of an agent ends the agent and what it started: its MCP server, and the engine of that.
static void test_pty_close(void)
{
	printf("=== Closing a PTY ===\n");
	long pids[2] = { 0, 0 };

	// A child that goes when it is told to, with one of its own behind it.
	const char *polite[] = { "/bin/sh", "-c", "sleep 300 & echo $!; echo $$; wait", NULL };
	plat_pty_t *pty = plat_pty_spawn(polite, "/", NULL, 80, 24);
	check(NULL != pty, "spawn a shell with a child of its own");
	if(pty)
	{
		const bool got = (2 == read_pids(pty, pids, 2));
		check(got && (0 == kill((pid_t)pids[0], 0)) && (0 == kill((pid_t)pids[1], 0)), "both are running");
		const u64 began = plat_get_ms();
		plat_pty_close(pty);
		check((plat_get_ms() - began) < 1000, "one that goes when told to is not waited for");
		check(got && process_gone(pids[0]) && process_gone(pids[1]), "and what it started went with it");
	}

	// One that does not: it is given the time, and then is not asked.
	const char *deaf[] = { "/bin/sh", "-c", "trap '' TERM HUP; sleep 300 & echo $!; echo $$; wait", NULL };
	pty = plat_pty_spawn(deaf, "/", NULL, 80, 24);
	check(NULL != pty, "spawn a shell that ignores being told to go");
	if(pty)
	{
		const bool got = (2 == read_pids(pty, pids, 2));
		const u64 began = plat_get_ms();
		plat_pty_close(pty);
		const u64 took = plat_get_ms() - began;
		check((took >= (PLAT_PTY_CLOSE_GRACE_MS - 100)) && (took < (PLAT_PTY_CLOSE_GRACE_MS + 1500)), "it is given the time it has, and no more");
		check(got && process_gone(pids[0]) && process_gone(pids[1]), "and is gone, with what it started");
	}
}
#endif

int main(void)
{
	test_terminal();
	test_bookmarks_and_agent();
	test_sessions();
	test_tasks();
	test_text_edit(&g_checks, &g_failed);
	test_text_field(&g_checks, &g_failed);
#ifndef _WIN32
	test_pty_close();
#endif
	printf("\n%d checks, %d failed\n", g_checks, g_failed);
	printf("%s\n", g_failed ? "=== STUDIO TESTS FAILED ===" : "=== STUDIO TESTS PASSED ===");
	return g_failed ? 1 : 0;
}
