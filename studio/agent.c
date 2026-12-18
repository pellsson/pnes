#include "agent.h"
#include "plat.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOURCE_DIR ".no-agent-access"

static void set_err(char *err, size_t size, const char *fmt, ...)
{
	if(!err || (0 == size))
	{
		return;
	}
	va_list args;
	va_start(args, fmt);
	vsnprintf(err, size, fmt, args);
	va_end(args);
}

static const agent_info_t k_agents[AGENT_COUNT] = {
	{ AGENT_CLAUDE, "claude", "Claude Code", "Claude", "claude", "Install via: npm i -g @anthropic-ai/claude-code", false, { 0 } },
	{ AGENT_AGY, "agy", "Antigravity", "Antigravity", "agy", "Install Antigravity CLI (`agy`) and ensure it is on PATH", false, { 0 } },
	{ AGENT_CODEX, "codex", "OpenAI Codex", "Codex", "codex", "Install via: npm i -g @openai/codex", false, { 0 } },
};

void agent_detect_all(agent_info_t out[AGENT_COUNT])
{
	for(int i = 0; i < AGENT_COUNT; ++i)
	{
		out[i] = k_agents[i];
		out[i].found = plat_find_exe(out[i].exe_name, out[i].exe_path, sizeof(out[i].exe_path));
	}
}

bool agent_parse_id(const char *id, agent_kind_t *out)
{
	if(!id)
	{
		return false;
	}
	for(int i = 0; i < AGENT_COUNT; ++i)
	{
		if(0 == strcmp(id, k_agents[i].id))
		{
			*out = k_agents[i].kind;
			return true;
		}
	}
	return false;
}

bool agent_clean_all(const char *repo_root)
{
	static const char *const files[] = { "CLAUDE.md", "AGENTS.md", "GEMINI.md", ".mcp.json" };
	static const char *const dirs[] = { ".claude", ".agents", ".codex" };
	bool ok = true;

	for(size_t i = 0; i < (sizeof(files) / sizeof(files[0])); ++i)
	{
		char p[1024];
		snprintf(p, sizeof(p), "%s/%s", repo_root, files[i]);
		ok = plat_remove_file(p) && ok;
	}
	for(size_t i = 0; i < (sizeof(dirs) / sizeof(dirs[0])); ++i)
	{
		char p[1024];
		snprintf(p, sizeof(p), "%s/%s", repo_root, dirs[i]);
		ok = plat_rmdir_rf(p) && ok;
	}
	return ok;
}

//
// Minimal MCP servers.json parser (handles "servers": [ { "name": ..., "command": ..., "args": [...] } ])
//

#define MAX_MCP_SERVERS 8
#define MAX_MCP_ARGS 16

typedef struct mcp_server
{
	char name[64];
	char command[128];
	char args[MAX_MCP_ARGS][256];
	int num_args;
}
mcp_server_t;

static void skip_ws(const char **p)
{
	while(**p && ((' ' == **p) || ('\t' == **p) || ('\r' == **p) || ('\n' == **p)))
	{
		++(*p);
	}
}

static bool parse_json_str(const char **p, char *out, size_t cap)
{
	skip_ws(p);
	if('"' != **p)
	{
		return false;
	}
	++(*p);
	size_t n = 0;
	while(**p && ('"' != **p))
	{
		if(('\\' == **p) && (*p)[1])
		{
			++(*p);
		}
		if((n + 1) < cap)
		{
			out[n++] = **p;
		}
		++(*p);
	}
	if('"' != **p)
	{
		return false;
	}
	++(*p);
	out[n] = 0;
	return true;
}

static void skip_json_val(const char **p)
{
	skip_ws(p);
	if('"' == **p)
	{
		char dummy[16];
		parse_json_str(p, dummy, sizeof(dummy));
	}
	else if(('{' == **p) || ('[' == **p))
	{
		const char open = **p;
		const char close = ('{' == open) ? '}' : ']';
		int depth = 1;
		++(*p);
		while(**p && (depth > 0))
		{
			if('"' == **p)
			{
				char dummy[16];
				parse_json_str(p, dummy, sizeof(dummy));
				continue;
			}
			if(**p == open) ++depth;
			else if(**p == close) --depth;
			++(*p);
		}
	}
	else
	{
		while(**p && (',' != **p) && ('}' != **p) && (']' != **p))
		{
			++(*p);
		}
	}
}

static int parse_mcp_servers(const char *json, mcp_server_t out[MAX_MCP_SERVERS])
{
	const char *p = strstr(json, "\"servers\"");
	if(!p)
	{
		return 0;
	}
	p = strchr(p, '[');
	if(!p)
	{
		return 0;
	}
	++p;
	int count = 0;
	for(;;)
	{
		skip_ws(&p);
		if((']' == *p) || (0 == *p) || (count >= MAX_MCP_SERVERS))
		{
			break;
		}
		if(',' == *p)
		{
			++p;
			continue;
		}
		if('{' != *p)
		{
			break;
		}
		++p;
		mcp_server_t *s = out + count;
		memset(s, 0, sizeof(*s));
		for(;;)
		{
			skip_ws(&p);
			if(('}' == *p) || (0 == *p))
			{
				if('}' == *p) ++p;
				break;
			}
			if(',' == *p)
			{
				++p;
				continue;
			}
			char key[64];
			if(!parse_json_str(&p, key, sizeof(key)))
			{
				break;
			}
			skip_ws(&p);
			if(':' != *p)
			{
				break;
			}
			++p;
			skip_ws(&p);
			if(0 == strcmp(key, "name"))
			{
				parse_json_str(&p, s->name, sizeof(s->name));
			}
			else if(0 == strcmp(key, "command"))
			{
				parse_json_str(&p, s->command, sizeof(s->command));
			}
			else if((0 == strcmp(key, "args")) && ('[' == *p))
			{
				++p;
				for(;;)
				{
					skip_ws(&p);
					if((']' == *p) || (0 == *p))
					{
						if(']' == *p) ++p;
						break;
					}
					if(',' == *p)
					{
						++p;
						continue;
					}
					if(s->num_args < MAX_MCP_ARGS)
					{
						parse_json_str(&p, s->args[s->num_args], sizeof(s->args[0]));
						++s->num_args;
					}
					else
					{
						skip_json_val(&p);
					}
				}
			}
			else
			{
				skip_json_val(&p);
			}
		}
		if(s->name[0] && s->command[0])
		{
			// On Linux, fall back to python3 if "python" is not on PATH.
			if(0 == strcmp(s->command, "python"))
			{
				char probe[512];
				if(!plat_find_exe("python", probe, sizeof(probe)) && plat_find_exe("python3", probe, sizeof(probe)))
				{
					snprintf(s->command, sizeof(s->command), "python3");
				}
			}
			++count;
		}
	}
	return count;
}

typedef struct sbuf
{
	char *data;
	size_t len;
	size_t cap;
}
sbuf_t;

static bool sb_append(sbuf_t *b, const char *s, size_t n)
{
	if(n > (size_t)(1u << 28))
	{
		return false;
	}
	if(!b->data || ((b->len + n + 1) > b->cap))
	{
		size_t ncap = b->cap ? (b->cap * 2) : 4096;
		while(ncap < (b->len + n + 1))
		{
			ncap *= 2;
		}
		char *nd = realloc(b->data, ncap);
		if(!nd)
		{
			return false;
		}
		b->data = nd;
		b->cap = ncap;
	}
	if(n > 0)
	{
		memcpy(b->data + b->len, s, n);
		b->len += n;
	}
	b->data[b->len] = 0;
	return true;
}

static bool sb_str(sbuf_t *b, const char *s)
{
	return sb_append(b, s, strlen(s));
}

static bool sb_json_str(sbuf_t *b, const char *s)
{
	if(!sb_str(b, "\""))
	{
		return false;
	}
	for(; *s; ++s)
	{
		if(('"' == *s) || ('\\' == *s))
		{
			char esc[2] = { '\\', *s };
			if(!sb_append(b, esc, 2))
			{
				return false;
			}
		}
		else if(!sb_append(b, s, 1))
		{
			return false;
		}
	}
	return sb_str(b, "\"");
}

static char *expand_skill_template(const char *src, const char *agent_short, const char *shared_rel_dir, size_t *out_len)
{
	sbuf_t b = { 0 };
	const char *p = src;
	while(*p)
	{
		if(0 == strncmp(p, "{{agent}}", 9))
		{
			if(!sb_str(&b, agent_short))
			{
				free(b.data);
				return NULL;
			}
			p += 9;
		}
		else if(0 == strncmp(p, "{{shared:", 9))
		{
			const char *end = strstr(p + 9, "}}");
			if(end)
			{
				if(!sb_str(&b, shared_rel_dir) || !sb_str(&b, "/") || !sb_append(&b, p + 9, (size_t)(end - (p + 9))))
				{
					free(b.data);
					return NULL;
				}
				p = end + 2;
			}
			else
			{
				if(!sb_append(&b, p, 1))
				{
					free(b.data);
					return NULL;
				}
				++p;
			}
		}
		else
		{
			if(!sb_append(&b, p, 1))
			{
				free(b.data);
				return NULL;
			}
			++p;
		}
	}
	if(out_len)
	{
		*out_len = b.len;
	}
	return b.data;
}

static void join_path(char *out, size_t cap, const char *a, const char *b)
{
	const size_t la = strlen(a);
	const size_t lb = strlen(b);
	if((la + 1 + lb + 1) > cap)
	{
		out[0] = 0;
		return;
	}
	memcpy(out, a, la);
	out[la] = '/';
	memcpy(out + la + 1, b, lb + 1);
}

static bool copy_dir_recursive(const char *src_dir, const char *dst_dir)
{
	if(!plat_dir_exists(src_dir))
	{
		return true;
	}
	if(!plat_mkdir_p(dst_dir))
	{
		return false;
	}
	plat_dirent_t entries[128];
	const int n = plat_list_dir(src_dir, entries, 128);
	for(int i = 0; i < n; ++i)
	{
		char s[1024], d[1024];
		join_path(s, sizeof(s), src_dir, entries[i].name);
		join_path(d, sizeof(d), dst_dir, entries[i].name);
		if(!s[0] || !d[0])
		{
			return false;
		}
		if(entries[i].is_dir)
		{
			if(!copy_dir_recursive(s, d))
			{
				return false;
			}
		}
		else
		{
			if(!plat_copy_file(s, d))
			{
				return false;
			}
		}
	}
	return true;
}

static bool write_mcp_json(const char *dst_path, const mcp_server_t *servers, int count)
{
	sbuf_t b = { 0 };
	sb_str(&b, "{\n  \"mcpServers\": {\n");
	for(int i = 0; i < count; ++i)
	{
		sb_str(&b, "    ");
		sb_json_str(&b, servers[i].name);
		sb_str(&b, ": {\n      \"command\": ");
		sb_json_str(&b, servers[i].command);
		sb_str(&b, ",\n      \"args\": [");
		for(int j = 0; j < servers[i].num_args; ++j)
		{
			if(j > 0) sb_str(&b, ", ");
			sb_json_str(&b, servers[i].args[j]);
		}
		sb_str(&b, "]\n    }");
		sb_str(&b, ((i + 1) < count) ? ",\n" : "\n");
	}
	sb_str(&b, "  }\n}\n");
	const bool ok = b.data && plat_write_file_atomic(dst_path, b.data, b.len);
	free(b.data);
	return ok;
}

// What studio puts in the agent's environment for the MCP server (main.c, start_workspace): where the session
// that is open keeps its files. Claude Code and Antigravity start a server with all of their own environment.
// Codex starts it with a handful of variables of its choosing, and of the rest only those it is told to pass on.
static const char *const k_mcp_env_vars[] = {
	"PNES_TAS_SESSION_DIR", "PNES_TAS_SAVE", "PNES_TAS_DATA", "PNES_TAS_STATS_FILE", "PNES_TAS_LIVE_STATS",
	"PNES_TAS_ACTIVITY_FILE", "PNES_TAS_FINDINGS_FILE", "PNES_TAS_MEDIA_DIR", "PNES_STUDIO_PLAYGROUND"
};

// The names above as a TOML array, which is how a JSON one is written too.
static void mcp_env_vars_list(char *out, size_t cap)
{
	size_t pos = (size_t)snprintf(out, cap, "[");
	for(size_t i = 0; (i < (sizeof(k_mcp_env_vars) / sizeof(k_mcp_env_vars[0]))) && ((pos + 40) < cap); ++i)
	{
		pos += (size_t)snprintf(out + pos, cap - pos, "%s\"%s\"", i ? ", " : "", k_mcp_env_vars[i]);
	}
	snprintf(out + pos, cap - pos, "]");
}

static bool write_codex_toml(const char *dst_path, const mcp_server_t *servers, int count)
{
	char env_vars[400];
	mcp_env_vars_list(env_vars, sizeof(env_vars));
	sbuf_t b = { 0 };
	for(int i = 0; i < count; ++i)
	{
		sb_str(&b, "[mcp_servers.");
		sb_json_str(&b, servers[i].name);
		sb_str(&b, "]\ncommand = ");
		sb_json_str(&b, servers[i].command);
		sb_str(&b, "\nargs = [");
		for(int j = 0; j < servers[i].num_args; ++j)
		{
			if(j > 0) sb_str(&b, ", ");
			sb_json_str(&b, servers[i].args[j]);
		}
		sb_str(&b, "]\nenv_vars = ");
		sb_str(&b, env_vars);
		sb_str(&b, "\n\n");
	}
	const bool ok = b.data && plat_write_file_atomic(dst_path, b.data, b.len);
	free(b.data);
	return ok;
}

bool agent_install(const char *repo_root, agent_kind_t kind, char *err, size_t err_size)
{
	if((kind < 0) || (kind >= AGENT_COUNT))
	{
		set_err(err, err_size, "Unknown agent target");
		return false;
	}

	const agent_info_t *info = &k_agents[kind];
	char src_root[1024];
	snprintf(src_root, sizeof(src_root), "%s/%s", repo_root, SOURCE_DIR);
	if(!plat_dir_exists(src_root))
	{
		set_err(err, err_size, "Missing %s directory in %s", SOURCE_DIR, repo_root);
		return false;
	}

	if(!agent_clean_all(repo_root))
	{
		set_err(err, err_size, "Unable to clean previous agent configuration");
		return false;
	}

	// 1. Base instructions file (BASE.md + optional <agent>/BASE.append.md)
	{
		char base_src[1200], append_src[1200], base_dst[1200];
		join_path(base_src, sizeof(base_src), src_root, "BASE.md");
		snprintf(append_src, sizeof(append_src), "%.900s/%.32s/BASE.append.md", src_root, info->id);
		const char *base_name = (AGENT_CLAUDE == kind) ? "CLAUDE.md" : "AGENTS.md";
		join_path(base_dst, sizeof(base_dst), repo_root, base_name);

		char *base_txt = NULL;
		size_t base_len = 0;
		if(!plat_read_file(base_src, &base_txt, &base_len))
		{
			set_err(err, err_size, "Unable to read %s", base_src);
			return false;
		}
		sbuf_t out = { 0 };
		sb_append(&out, base_txt, base_len);
		free(base_txt);

		char *extra_txt = NULL;
		size_t extra_len = 0;
		if(plat_read_file(append_src, &extra_txt, &extra_len))
		{
			sb_str(&out, "\n");
			sb_append(&out, extra_txt, extra_len);
			free(extra_txt);
		}
		const bool ok = out.data && plat_write_file_atomic(base_dst, out.data, out.len);
		free(out.data);
		if(!ok)
		{
			set_err(err, err_size, "Unable to write %s", base_dst);
			return false;
		}
	}

	// 2. Skills + shared reference docs
	{
		const char *skills_rel = (AGENT_CLAUDE == kind) ? ".claude/skills" : ".agents/skills";
		char skills_src[1200], shared_src[1200], shared_dst[1200], shared_rel[128];
		join_path(skills_src, sizeof(skills_src), src_root, "skills");
		join_path(shared_src, sizeof(shared_src), src_root, "skills/shared");
		snprintf(shared_dst, sizeof(shared_dst), "%.900s/%.64s/shared", repo_root, skills_rel);
		snprintf(shared_rel, sizeof(shared_rel), "%.64s/shared", skills_rel);

		if(!copy_dir_recursive(shared_src, shared_dst))
		{
			set_err(err, err_size, "Unable to install shared skill references");
			return false;
		}

		plat_dirent_t entries[128];
		const int n = plat_list_dir(skills_src, entries, 128);
		for(int i = 0; i < n; ++i)
		{
			if(entries[i].is_dir)
			{
				continue;
			}
			const size_t nlen = strlen(entries[i].name);
			if((nlen <= 3) || (0 != strcmp(entries[i].name + nlen - 3, ".md")))
			{
				continue;
			}
			char stem[260];
			memcpy(stem, entries[i].name, nlen - 3);
			stem[nlen - 3] = 0;

			char src_file[1400], dst_dir[1400], dst_file[1500];
			join_path(src_file, sizeof(src_file), skills_src, entries[i].name);
			snprintf(dst_dir, sizeof(dst_dir), "%.900s/%.64s/%.260s", repo_root, skills_rel, stem);
			join_path(dst_file, sizeof(dst_file), dst_dir, "SKILL.md");

			char *raw = NULL;
			size_t raw_len = 0;
			if(!plat_read_file(src_file, &raw, &raw_len))
			{
				set_err(err, err_size, "Unable to read skill %s", src_file);
				return false;
			}
			size_t exp_len = 0;
			char *expanded = expand_skill_template(raw, info->short_name, shared_rel, &exp_len);
			free(raw);
			if(!expanded || !plat_mkdir_p(dst_dir) || !plat_write_file_atomic(dst_file, expanded, exp_len))
			{
				free(expanded);
				set_err(err, err_size, "Unable to install skill %s", stem);
				return false;
			}
			free(expanded);
		}
	}

	// 3. MCP configuration
	{
		char mcp_src[1200];
		join_path(mcp_src, sizeof(mcp_src), src_root, "mcp/servers.json");
		char *mcp_txt = NULL;
		size_t mcp_len = 0;
		if(!plat_read_file(mcp_src, &mcp_txt, &mcp_len))
		{
			set_err(err, err_size, "Unable to read %s", mcp_src);
			return false;
		}
		mcp_server_t servers[MAX_MCP_SERVERS];
		const int nservers = parse_mcp_servers(mcp_txt, servers);
		free(mcp_txt);
		if(nservers <= 0)
		{
			set_err(err, err_size, "No MCP servers parsed from %s", mcp_src);
			return false;
		}

		if(AGENT_CLAUDE == kind)
		{
			char dst[1200];
			join_path(dst, sizeof(dst), repo_root, ".mcp.json");
			if(!write_mcp_json(dst, servers, nservers))
			{
				set_err(err, err_size, "Unable to write .mcp.json");
				return false;
			}
		}
		else if(AGENT_AGY == kind)
		{
			char pdir[1200], pjson[1300], mjson[1300];
			join_path(pdir, sizeof(pdir), repo_root, ".agents/plugins/pnes");
			join_path(pjson, sizeof(pjson), pdir, "plugin.json");
			join_path(mjson, sizeof(mjson), pdir, "mcp_config.json");
			const char *manifest = "{\n  \"name\": \"pnes\"\n}\n";
			if(!plat_mkdir_p(pdir) || !plat_write_file_atomic(pjson, manifest, strlen(manifest)) || !write_mcp_json(mjson, servers, nservers))
			{
				set_err(err, err_size, "Unable to write Antigravity plugin MCP config");
				return false;
			}
		}
		else if(AGENT_CODEX == kind)
		{
			char cdir[1200], ctoml[1300];
			join_path(cdir, sizeof(cdir), repo_root, ".codex");
			join_path(ctoml, sizeof(ctoml), cdir, "config.toml");
			if(!plat_mkdir_p(cdir) || !write_codex_toml(ctoml, servers, nservers))
			{
				set_err(err, err_size, "Unable to write .codex/config.toml");
				return false;
			}
		}
	}

	// 4. Optional agent-specific file overlays
	{
		char extra_files[1200];
		snprintf(extra_files, sizeof(extra_files), "%.900s/%.32s/files", src_root, info->id);
		if(!copy_dir_recursive(extra_files, repo_root))
		{
			set_err(err, err_size, "Unable to copy agent-specific files from %s", extra_files);
			return false;
		}
	}

	return true;
}

void agent_build_prompt(studio_workflow_t wf, const char *rom_rel, const char *replay_rel, const char *goal, const studio_bookmark_list_t *bms, char *out, size_t out_size)
{
	if(WORKFLOW_PLAYGROUND == wf)
	{
		out[0] = 0;
		return;
	}
	if(WORKFLOW_IMPROVE == wf)
	{
		size_t n = (size_t)snprintf(out, out_size,
			"Use the pnes-improve-tas skill on ROM \"%s\" and movie \"%s\".",
			rom_rel ? rom_rel : "", replay_rel ? replay_rel : "");
		if(goal && *goal && ((n + 64) < out_size))
		{
			n += (size_t)snprintf(out + n, out_size - n, " User goal/constraints: %s.", goal);
		}
		if((n + 140) < out_size)
		{
			snprintf(out + n, out_size - n,
				" Load them with pnes-tas, map the game, build the baseline split table, "
				"triage where frames can be saved, and start looking for improvements.");
		}
		return;
	}

	size_t n = (size_t)snprintf(out, out_size,
		"Use the pnes-search skill on ROM \"%s\".",
		rom_rel ? rom_rel : "");

	if(goal && *goal && ((n + 64) < out_size))
	{
		n += (size_t)snprintf(out + n, out_size - n, " Goal: %s.", goal);
	}

	if(bms && (bms->count > 0) && ((n + 64) < out_size))
	{
		n += (size_t)snprintf(out + n, out_size - n, " Available bookmarks:");
		for(int i = 0; (i < bms->count) && ((n + 260) < out_size); ++i)
		{
			const studio_bookmark_t *bm = bms->items + i;
			if(bm->note[0])
			{
				n += (size_t)snprintf(out + n, out_size - n, " #%d (frame %u, title: \"%s\", AI message: \"%s\")%s",
					bm->id, bm->frame, bm->text[0] ? bm->text : "untitled", bm->note,
					((i + 1) < bms->count) ? ";" : ".");
			}
			else
			{
				n += (size_t)snprintf(out + n, out_size - n, " #%d (frame %u, title: \"%s\")%s",
					bm->id, bm->frame, bm->text[0] ? bm->text : "untitled",
					((i + 1) < bms->count) ? ";" : ".");
			}
		}
	}
	else if((n + 64) < out_size)
	{
		n += (size_t)snprintf(out + n, out_size - n, " Use bookmark_list to inspect saved bookmarks.");
	}

	if((n + 180) < out_size)
	{
		snprintf(out + n, out_size - n,
			" Load the ROM, map the game, import these bookmarks, and search each of them according to the goal and bookmark messages.");
	}
}

static void push_arg(int *argc, const char *argv_out[32], char storage[32][512], const char *val)
{
	if(*argc >= 30)
	{
		return;
	}
	snprintf(storage[*argc], 512, "%s", val);
	argv_out[*argc] = storage[*argc];
	++(*argc);
}

int agent_build_argv(const agent_info_t *info, const char *repo_root, const char *model, const char *effort, const char *prompt, const agent_launch_t *launch, const char *argv_out[32], char storage[32][512])
{
	const char *resume_id = (launch && launch->resume_id && *launch->resume_id) ? launch->resume_id : NULL;
	const char *session_uuid = (launch && launch->session_uuid && *launch->session_uuid) ? launch->session_uuid : NULL;

	int argc = 0;
	push_arg(&argc, argv_out, storage, info->exe_path[0] ? info->exe_path : info->exe_name);

	if(AGENT_CLAUDE == info->kind)
	{
		// Isolated project-only settings & MCP config, auto-memory disabled (preserves OAuth login)
		char mcp_path[512];
		snprintf(mcp_path, sizeof(mcp_path), "%.490s/.mcp.json", repo_root);
		push_arg(&argc, argv_out, storage, "--setting-sources");
		push_arg(&argc, argv_out, storage, "project");
		push_arg(&argc, argv_out, storage, "--strict-mcp-config");
		push_arg(&argc, argv_out, storage, "--mcp-config");
		push_arg(&argc, argv_out, storage, mcp_path);
		push_arg(&argc, argv_out, storage, "--no-chrome");
		push_arg(&argc, argv_out, storage, "--settings");
		push_arg(&argc, argv_out, storage, "{\"autoMemoryEnabled\":false}");
		if(resume_id)
		{
			push_arg(&argc, argv_out, storage, "--resume");
			push_arg(&argc, argv_out, storage, resume_id);
		}
		else if(session_uuid)
		{
			// Not with --resume: on an id that already has a conversation, Claude Code refuses it as in use.
			push_arg(&argc, argv_out, storage, "--session-id");
			push_arg(&argc, argv_out, storage, session_uuid);
		}
		if(model && *model)
		{
			push_arg(&argc, argv_out, storage, "--model");
			push_arg(&argc, argv_out, storage, model);
		}
		if(effort && *effort)
		{
			push_arg(&argc, argv_out, storage, "--effort");
			push_arg(&argc, argv_out, storage, effort);
		}
		if(prompt && *prompt)
		{
			argv_out[argc++] = prompt;
		}
	}
	else if(AGENT_AGY == info->kind)
	{
		// Isolated embedded language server (no shared global daemon)
		push_arg(&argc, argv_out, storage, "--no-server");
		if(resume_id)
		{
			push_arg(&argc, argv_out, storage, "--conversation");
			push_arg(&argc, argv_out, storage, resume_id);
		}
		if(model && *model)
		{
			push_arg(&argc, argv_out, storage, "--model");
			push_arg(&argc, argv_out, storage, model);
		}
		if(effort && *effort)
		{
			push_arg(&argc, argv_out, storage, "--effort");
			push_arg(&argc, argv_out, storage, effort);
		}
		if(prompt && *prompt)
		{
			push_arg(&argc, argv_out, storage, "-i");
			argv_out[argc++] = prompt;
		}
	}
	else if(AGENT_CODEX == info->kind)
	{
		// `codex resume <options> <id> [prompt]`. Every option goes after the subcommand: Codex has dropped
		// the -c overrides in front of one when there were more behind it.
		if(resume_id)
		{
			push_arg(&argc, argv_out, storage, "resume");
			// Its "update available" picker would sit in front of the conversation.
			push_arg(&argc, argv_out, storage, "-c");
			push_arg(&argc, argv_out, storage, "check_for_update_on_startup=false");
		}

		// Clean inline TUI (preserves native scrollback), no daemon, memories disabled
		push_arg(&argc, argv_out, storage, "--no-daemon");
		push_arg(&argc, argv_out, storage, "--no-alt-screen");
		push_arg(&argc, argv_out, storage, "--disable");
		push_arg(&argc, argv_out, storage, "memories");
		push_arg(&argc, argv_out, storage, "--disable");
		push_arg(&argc, argv_out, storage, "external_agent_memory_import");
		if(model && *model)
		{
			push_arg(&argc, argv_out, storage, "--model");
			push_arg(&argc, argv_out, storage, model);
		}
		if(effort && *effort)
		{
			char ekv[64];
			snprintf(ekv, sizeof(ekv), "model_reasoning_effort=\"%.31s\"", effort);
			push_arg(&argc, argv_out, storage, "-c");
			push_arg(&argc, argv_out, storage, ekv);
		}

		// Also pass MCP server via -c so it works even before the folder is marked trusted in ~/.codex/config.toml
		char mcp_src[1024];
		snprintf(mcp_src, sizeof(mcp_src), "%.980s/%s/mcp/servers.json", repo_root, SOURCE_DIR);
		char *mcp_txt = NULL;
		if(plat_read_file(mcp_src, &mcp_txt, NULL))
		{
			mcp_server_t servers[MAX_MCP_SERVERS];
			const int ns = parse_mcp_servers(mcp_txt, servers);
			free(mcp_txt);
			char env_vars[400];
			mcp_env_vars_list(env_vars, sizeof(env_vars));
			for(int i = 0; (i < ns) && ((argc + 6) < 30); ++i)
			{
				char kv[512];
				push_arg(&argc, argv_out, storage, "-c");
				snprintf(kv, sizeof(kv), "mcp_servers.%.63s.command=\"%.127s\"", servers[i].name, servers[i].command);
				push_arg(&argc, argv_out, storage, kv);

				push_arg(&argc, argv_out, storage, "-c");
				size_t pos = (size_t)snprintf(kv, sizeof(kv), "mcp_servers.%.63s.args=[", servers[i].name);
				for(int j = 0; (j < servers[i].num_args) && ((pos + 16) < sizeof(kv)); ++j)
				{
					pos += (size_t)snprintf(kv + pos, sizeof(kv) - pos, "%s\"%.120s\"", j ? "," : "", servers[i].args[j]);
				}
				snprintf(kv + pos, sizeof(kv) - pos, "]");
				push_arg(&argc, argv_out, storage, kv);

				push_arg(&argc, argv_out, storage, "-c");
				snprintf(kv, sizeof(kv), "mcp_servers.%.63s.env_vars=%s", servers[i].name, env_vars);
				push_arg(&argc, argv_out, storage, kv);
			}
		}

		if(resume_id)
		{
			push_arg(&argc, argv_out, storage, resume_id);
		}
		if(prompt && *prompt)
		{
			argv_out[argc++] = prompt;
		}
	}

	argv_out[argc] = NULL;
	return argc;
}
