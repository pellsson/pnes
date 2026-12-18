#include "session_store.h"
#include "activity_data.h"
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SESSION_FILE	"session.json"
#define AGENT_FILE		"studio-agent.json"		// mcp/server.py writes it
#define FINDINGS_FILE	"studio-findings.json"

void studio_sessions_root(const char *save_dir, char *out, size_t out_size)
{
	snprintf(out, out_size, "%s/sessions", save_dir);
}

static void session_path(const studio_session_t *s, const char *name, char *out, size_t out_size)
{
	snprintf(out, out_size, "%s/%s", s->dir, name);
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

bool studio_session_save(studio_session_t *s)
{
	stamp_now(s->updated, sizeof(s->updated), "%Y-%m-%d %H:%M:%S");

	// Every string could be all escapes, so twice its size, and the name and the goal are last: text someone
	// typed is what could hold what looks like a key.
	static char buf[16384];
	size_t len = (size_t)snprintf(buf, sizeof(buf), "{\n\t\"version\": 1,\n");
	put_str(buf, sizeof(buf), &len, "id", s->id, false);
	put_str(buf, sizeof(buf), &len, "created", s->created, false);
	put_str(buf, sizeof(buf), &len, "updated", s->updated, false);
	put_str(buf, sizeof(buf), &len, "agent", s->agent, false);
	put_str(buf, sizeof(buf), &len, "model", s->model, false);
	put_str(buf, sizeof(buf), &len, "effort", s->effort, false);
	put_str(buf, sizeof(buf), &len, "effort_name", s->effort_name, false);
	put_str(buf, sizeof(buf), &len, "state", s->setup ? "setup" : "started", false);
	put_str(buf, sizeof(buf), &len, "workflow", (WORKFLOW_IMPROVE == s->workflow) ? "improve" : "search", false);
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

bool studio_session_create(const char *root, studio_session_t *s)
{
	char stamp[32];
	stamp_now(stamp, sizeof(stamp), "%Y%m%d-%H%M%S");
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

	// Two sessions of one name in one second: the later one is numbered.
	for(int n = 1; n < 100; ++n)
	{
		if(1 == n)
		{
			snprintf(s->id, sizeof(s->id), "%s-%s", stamp, slug);
		}
		else
		{
			snprintf(s->id, sizeof(s->id), "%s-%s-%d", stamp, slug, n);
		}
		snprintf(s->dir, sizeof(s->dir), "%.1100s/%s", root, s->id);
		if(!plat_dir_exists(s->dir))
		{
			break;
		}
	}
	return plat_mkdir_p(s->dir) && studio_session_save(s);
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

	out->workflow = (0 == strcmp(workflow, "improve")) ? WORKFLOW_IMPROVE : WORKFLOW_SEARCH;
	out->setup = (0 == strcmp(state, "setup"));
	session_path(out, FINDINGS_FILE, path, sizeof(path));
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
