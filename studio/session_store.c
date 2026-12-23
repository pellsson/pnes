#include "session_store.h"
#include "activity_data.h"
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SESSION_FILE	"session.json"
#define SESSION_VERSION	2						// 1: everything was in the one directory
#define AGENT_FILE		"studio-agent.json"		// mcp/server.py writes it
#define FINDINGS_FILE	"findings.json"

// What a workflow is called in session.json, by studio_workflow_t.
static const char *const workflow_ids[] = { "search", "improve", "playground" };

void studio_sessions_root(const char *config_dir, char *out, size_t out_size)
{
	snprintf(out, out_size, "%s/session", config_dir);
}

static void session_path(const studio_session_t *s, const char *name, char *out, size_t out_size)
{
	snprintf(out, out_size, "%s/%s", s->dir, name);
}

void studio_session_path(const char *dir, const char *sub, const char *name, char *out, size_t out_size)
{
	if(name && *name)
	{
		snprintf(out, out_size, "%s/%s/%s", dir, sub, name);
	}
	else
	{
		snprintf(out, out_size, "%s/%s", dir, sub);
	}
}

bool studio_session_make_dirs(const char *dir)
{
	static const char *const subs[] = { SESSION_FINDINGS, SESSION_BOOKMARKS, SESSION_LOGS, SESSION_ACTIVITY, SESSION_TEMP };
	bool ok = (0 != dir[0]);
	for(size_t i = 0; ok && (i < (sizeof(subs) / sizeof(subs[0]))); ++i)
	{
		char path[1700];
		studio_session_path(dir, subs[i], NULL, path, sizeof(path));
		ok = plat_mkdir_p(path) && ok;
	}
	return ok;
}

static void stamp_now(char *out, size_t out_size, const char *fmt)
{
	const time_t now = time(NULL);
	strftime(out, out_size, fmt, localtime(&now));
}

// Appends "key": "value" as JSON. What jfind_str_in reads back is what went in, less the control characters
// it has no escape for.
static void put_str(char *buf, size_t cap, size_t *len, const char *key, const char *val, bool last)
{
	size_t n = *len;
	n += (size_t)snprintf(buf + n, cap - n, "\t\"%s\": \"", key);
	for(const char *p = val; *p && ((n + 8) < cap); ++p)
	{
		const unsigned char c = (unsigned char)*p;
		if(('"' == c) || ('\\' == c))
		{
			buf[n++] = '\\';
			buf[n++] = (char)c;
		}
		else if('\n' == c)
		{
			buf[n++] = '\\';
			buf[n++] = 'n';
		}
		else if('\t' == c)
		{
			buf[n++] = '\\';
			buf[n++] = 't';
		}
		else if(c >= 0x20)
		{
			buf[n++] = (char)c;
		}
	}
	n += (size_t)snprintf(buf + n, cap - n, "\"%s\n", last ? "" : ",");
	*len = n;
}

static bool write_session(const studio_session_t *s)
{
	// Every string could be all escapes, so twice its size, and the name and the goal are last: text someone
	// typed is what could hold what looks like a key.
	static char buf[16384 + (2 * SESSION_GOAL_MAX)];
	size_t len = (size_t)snprintf(buf, sizeof(buf), "{\n\t\"version\": %d,\n", SESSION_VERSION);
	put_str(buf, sizeof(buf), &len, "id", s->id, false);
	put_str(buf, sizeof(buf), &len, "created", s->created, false);
	put_str(buf, sizeof(buf), &len, "updated", s->updated, false);
	put_str(buf, sizeof(buf), &len, "agent", s->agent, false);
	put_str(buf, sizeof(buf), &len, "model", s->model, false);
	put_str(buf, sizeof(buf), &len, "effort", s->effort, false);
	put_str(buf, sizeof(buf), &len, "effort_name", s->effort_name, false);
	put_str(buf, sizeof(buf), &len, "state", s->setup ? "setup" : "started", false);
	put_str(buf, sizeof(buf), &len, "workflow", workflow_ids[s->workflow], false);
	put_str(buf, sizeof(buf), &len, "native_id", s->native_id, false);
	put_str(buf, sizeof(buf), &len, "rom_id", s->rom_id, false);
	put_str(buf, sizeof(buf), &len, "rom_path", s->rom_path, false);
	put_str(buf, sizeof(buf), &len, "rom_rel", s->rom_rel, false);
	put_str(buf, sizeof(buf), &len, "replay_path", s->replay_path, false);
	put_str(buf, sizeof(buf), &len, "replay_rel", s->replay_rel, false);
	put_str(buf, sizeof(buf), &len, "name", s->name, false);
	put_str(buf, sizeof(buf), &len, "goal", s->goal, true);
	len += (size_t)snprintf(buf + len, sizeof(buf) - len, "}\n");

	char path[1400];
	session_path(s, SESSION_FILE, path, sizeof(path));
	return plat_write_file_atomic(path, buf, len);
}

bool studio_session_save(studio_session_t *s)
{
	stamp_now(s->updated, sizeof(s->updated), "%Y-%m-%d %H:%M:%S");
	return write_session(s);
}

static bool starts_with(const char *s, const char *with)
{
	return 0 == strncmp(s, with, strlen(with));
}

static bool ends_with(const char *s, const char *with)
{
	const size_t n = strlen(s), w = strlen(with);
	return (n >= w) && (0 == strcmp(s + n - w, with));
}

// To <dir>/<sub>/<as>. A file that cannot be moved stays where it was: nothing is lost by that.
static void move_to(const char *dir, const char *from, const char *sub, const char *as)
{
	char src[1700], dst[1700];
	snprintf(src, sizeof(src), "%s/%s", dir, from);
	studio_session_path(dir, sub, as, dst, sizeof(dst));
	plat_move_file(src, dst);
}

// A session of before its directory had directories of its own: everything was in the one. What is known by
// its name goes where it now belongs. Anything else stays where it is.
static void tidy_flat(const char *dir)
{
	enum { MAX_ENTRIES = 4096 };
	static const struct
	{
		const char *name;
		const char *sub;
		const char *as;
	}
	known[] = {
		{ "studio-activity.json", SESSION_LOGS, "activity.json" },
		{ "studio-stats.json", SESSION_LOGS, "stats.json" },
		{ "studio-live.json", SESSION_TEMP, "live.json" },
		{ "studio-findings.json", SESSION_FINDINGS, FINDINGS_FILE },
		{ "report.md", SESSION_FINDINGS, "report.md" },
		{ "playground.pnessave", SESSION_TEMP, "playground.pnessave" }
	};
	plat_dirent_t *entries = malloc(MAX_ENTRIES * sizeof(*entries));
	char media[1700], from[300];

	if(!entries || !studio_session_make_dirs(dir))
	{
		free(entries);
		return;
	}

	// The movies and pictures of the findings were with the pictures of the activity.
	snprintf(media, sizeof(media), "%s/studio-media", dir);
	int n = plat_list_dir(media, entries, MAX_ENTRIES);
	for(int i = 0; i < n; ++i)
	{
		if(!entries[i].is_dir)
		{
			snprintf(from, sizeof(from), "studio-media/%s", entries[i].name);
			move_to(dir, from, starts_with(entries[i].name, "finding-") ? SESSION_FINDINGS : SESSION_ACTIVITY, entries[i].name);
		}
	}
	if(0 == plat_list_dir(media, entries, MAX_ENTRIES))
	{
		plat_rmdir_rf(media);
	}

	n = plat_list_dir(dir, entries, MAX_ENTRIES);
	for(int i = 0; i < n; ++i)
	{
		const char *name = entries[i].name;
		bool is_known = false;
		for(size_t k = 0; !entries[i].is_dir && (k < (sizeof(known) / sizeof(known[0]))); ++k)
		{
			if(0 == strcmp(name, known[k].name))
			{
				move_to(dir, name, known[k].sub, known[k].as);
				is_known = true;
			}
		}
		if(entries[i].is_dir || is_known)
		{
			continue;
		}
		if(starts_with(name, "studio-chat-"))
		{
			move_to(dir, name, SESSION_LOGS, name + strlen("studio-"));
		}
		else if(ends_with(name, ".pnessave"))
		{
			move_to(dir, name, SESSION_BOOKMARKS, name);
		}
		else if(ends_with(name, ".fm2") && (starts_with(name, "gui-branch") || starts_with(name, "play-branch")))
		{
			move_to(dir, name, SESSION_TEMP, name);
		}
	}
	free(entries);
}

bool studio_session_create(const char *root, studio_session_t *s)
{
	stamp_now(s->created, sizeof(s->created), "%Y-%m-%d %H:%M:%S");

	// Called what the session is called. Without a name: the ROM's file name without its extension.
	const char *base = s->rom_path;
	for(const char *p = s->rom_path; *p; ++p)
	{
		if(('/' == *p) || ('\\' == *p))
		{
			base = p + 1;
		}
	}
	char stem[256];
	snprintf(stem, sizeof(stem), "%.255s", base);
	char *dot = strrchr(stem, '.');
	if(dot)
	{
		*dot = 0;
	}
	char slug[64];
	studio_make_slug(s->name[0] ? s->name : (stem[0] ? stem : "session"), slug, sizeof(slug));

	// A name that is taken is numbered. The directory of another session is never this one's.
	for(int n = 1; n < 10000; ++n)
	{
		if(1 == n)
		{
			snprintf(s->id, sizeof(s->id), "%s", slug);
		}
		else
		{
			snprintf(s->id, sizeof(s->id), "%s-%d", slug, n);
		}
		snprintf(s->dir, sizeof(s->dir), "%.1100s/%s", root, s->id);
		if(!plat_dir_exists(s->dir) && !plat_file_exists(s->dir))
		{
			return studio_session_make_dirs(s->dir) && studio_session_save(s);
		}
	}
	return false;
}

bool studio_session_load(const char *dir, studio_session_t *out)
{
	char path[1400];
	snprintf(path, sizeof(path), "%s/%s", dir, SESSION_FILE);
	char *buf = NULL;
	size_t len = 0;
	if(!plat_read_file(path, &buf, &len))
	{
		return false;
	}
	const char *end = buf + len;
	memset(out, 0, sizeof(*out));
	snprintf(out->dir, sizeof(out->dir), "%s", dir);

	char workflow[16] = { 0 }, state[16] = { 0 };
	s64 version = 1;
	jfind_int_in(buf, end, "version", &version);
	const bool ok = jfind_str_in(buf, end, "id", out->id, sizeof(out->id))
		&& jfind_str_in(buf, end, "agent", out->agent, sizeof(out->agent))
		&& jfind_str_in(buf, end, "rom_path", out->rom_path, sizeof(out->rom_path));
	jfind_str_in(buf, end, "created", out->created, sizeof(out->created));
	jfind_str_in(buf, end, "updated", out->updated, sizeof(out->updated));
	jfind_str_in(buf, end, "model", out->model, sizeof(out->model));
	jfind_str_in(buf, end, "effort", out->effort, sizeof(out->effort));
	jfind_str_in(buf, end, "effort_name", out->effort_name, sizeof(out->effort_name));
	jfind_str_in(buf, end, "state", state, sizeof(state));
	jfind_str_in(buf, end, "name", out->name, sizeof(out->name));
	jfind_str_in(buf, end, "workflow", workflow, sizeof(workflow));
	jfind_str_in(buf, end, "native_id", out->native_id, sizeof(out->native_id));
	jfind_str_in(buf, end, "rom_id", out->rom_id, sizeof(out->rom_id));
	jfind_str_in(buf, end, "rom_rel", out->rom_rel, sizeof(out->rom_rel));
	jfind_str_in(buf, end, "replay_path", out->replay_path, sizeof(out->replay_path));
	jfind_str_in(buf, end, "replay_rel", out->replay_rel, sizeof(out->replay_rel));
	jfind_str_in(buf, end, "goal", out->goal, sizeof(out->goal));
	free(buf);

	out->workflow = WORKFLOW_SEARCH;
	for(int i = 0; i < (int)(sizeof(workflow_ids) / sizeof(workflow_ids[0])); ++i)
	{
		if(0 == strcmp(workflow, workflow_ids[i]))
		{
			out->workflow = (studio_workflow_t)i;
		}
	}
	out->setup = (0 == strcmp(state, "setup"));
	if(ok && (version < SESSION_VERSION))
	{
		// Written as it was but for its version: putting it in order is not using it.
		tidy_flat(dir);
		write_session(out);
	}
	studio_session_path(dir, SESSION_FINDINGS, FINDINGS_FILE, path, sizeof(path));
	out->has_findings = plat_file_exists(path);
	return ok;
}

static int cmp_recent_first(const void *a, const void *b)
{
	const studio_session_t *sa = (const studio_session_t *)a;
	const studio_session_t *sb = (const studio_session_t *)b;
	const int by_use = strcmp(sb->updated, sa->updated);
	return by_use ? by_use : strcmp(sb->id, sa->id);
}

int studio_session_list(const char *root, studio_session_t **out)
{
	enum { MAX_ENTRIES = 4096 };
	*out = NULL;
	plat_dirent_t *entries = malloc(MAX_ENTRIES * sizeof(*entries));
	if(!entries)
	{
		return 0;
	}
	const int n = plat_list_dir(root, entries, MAX_ENTRIES);
	int dirs = 0;
	for(int i = 0; i < n; ++i)
	{
		dirs += entries[i].is_dir ? 1 : 0;
	}
	studio_session_t *list = dirs ? malloc((size_t)dirs * sizeof(*list)) : NULL;
	int count = 0;
	for(int i = 0; list && (i < n); ++i)
	{
		if(!entries[i].is_dir)
		{
			continue;
		}
		char dir[1400];
		snprintf(dir, sizeof(dir), "%.1100s/%s", root, entries[i].name);
		if(studio_session_load(dir, list + count))
		{
			++count;
		}
	}
	free(entries);
	if(0 == count)
	{
		free(list);
		return 0;
	}
	qsort(list, (size_t)count, sizeof(*list), cmp_recent_first);
	*out = list;
	return count;
}

bool studio_session_delete(const studio_session_t *s)
{
	// Only a directory that holds a session: a record with a wrong or empty dir must not take anything else.
	char path[1400];
	session_path(s, SESSION_FILE, path, sizeof(path));
	return s->dir[0] && plat_file_exists(path) && plat_rmdir_rf(s->dir);
}

bool studio_session_native_id(const studio_session_t *s, char *out, size_t out_size)
{
	out[0] = 0;
	char path[1400];
	session_path(s, AGENT_FILE, path, sizeof(path));
	char *buf = NULL;
	size_t len = 0;
	if(plat_read_file(path, &buf, &len))
	{
		jfind_str_in(buf, buf + len, "session_id", out, out_size);
		free(buf);
	}
	if(0 == out[0])
	{
		snprintf(out, out_size, "%s", s->native_id);
	}
	return 0 != out[0];
}

void studio_session_forget_native_id(studio_session_t *s)
{
	char path[1400];
	session_path(s, AGENT_FILE, path, sizeof(path));
	plat_remove_file(path);
	s->native_id[0] = 0;
}

void studio_session_new_uuid(char out[37])
{
	u8 b[16];
	if(!plat_random_bytes(b, sizeof(b)))
	{
		// No random source: the clock, which is still not an id anyone else was given.
		u64 seed = plat_get_ms() ^ ((u64)time(NULL) << 20);
		for(size_t i = 0; i < sizeof(b); ++i)
		{
			seed = (seed * 6364136223846793005ULL) + 1442695040888963407ULL;
			b[i] = (u8)(seed >> 56);
		}
	}
	b[6] = (u8)((b[6] & 0x0F) | 0x40); // version 4
	b[8] = (u8)((b[8] & 0x3F) | 0x80); // RFC 4122 variant
	snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}
