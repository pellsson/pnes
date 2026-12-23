#include "activity_data.h"
#include "plat.h"
#include "session_store.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

bool jfind_int_in(const char *s, const char *end, const char *key, s64 *out)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(s, pat);
	if(!p || (p >= end)) return false;
	p += strlen(pat);
	while((p < end) && ((' ' == *p) || ('\t' == *p))) ++p;
	char *e = NULL;
	const s64 v = strtoll(p, &e, 10);
	if(e == p) return false;
	*out = v;
	return true;
}

static bool jfind_bool_in(const char *s, const char *end, const char *key, bool *out)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(s, pat);
	if(!p || (p >= end)) return false;
	p += strlen(pat);
	while((p < end) && ((' ' == *p) || ('\t' == *p))) ++p;
	if(((p + 4) <= end) && (0 == strncmp(p, "true", 4))) { *out = true; return true; }
	if(((p + 5) <= end) && (0 == strncmp(p, "false", 5))) { *out = false; return true; }
	return false;
}

bool jfind_str_in(const char *s, const char *end, const char *key, char *out, size_t cap)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(s, pat);
	if(!p || (p >= end)) return false;
	p += strlen(pat);
	while((p < end) && ((' ' == *p) || ('\t' == *p))) ++p;
	if((p >= end) || ('"' != *p)) return false;
	++p;
	size_t n = 0;
	while((p < end) && *p && ('"' != *p))
	{
		if(('\\' == *p) && ((p + 1) < end))
		{
			++p;
			char c = *p;
			if('n' == c) c = '\n';
			else if('t' == c) c = '\t';
			else if('r' == c) c = '\r';
			if((n + 1) < cap) out[n++] = c;
		}
		else
		{
			if((n + 1) < cap) out[n++] = *p;
		}
		++p;
	}
	out[n] = 0;
	return true;
}

// The same, whole, however long it is: to be freed. Empty when there is none.
static char *jfind_str_dup(const char *s, const char *end, const char *key)
{
	const size_t cap = (size_t)(end - s) + 1;
	char *out = (char *)malloc(cap);
	if(!out)
	{
		abort();
	}
	if(!jfind_str_in(s, end, key, out, cap))
	{
		out[0] = 0;
	}
	char *fit = (char *)realloc(out, strlen(out) + 1);
	return fit ? fit : out;
}

// Room for one more of what an array holds.
static void *one_more(void *arr, int num, int *cap, size_t size)
{
	if(num < *cap)
	{
		return arr;
	}
	*cap = *cap ? (*cap * 2) : 32;
	arr = realloc(arr, (size_t)*cap * size);
	if(!arr)
	{
		abort();
	}
	return arr;
}

static void drop_items(activity_data_t *ad)
{
	for(int i = 0; i < ad->num_items; ++i)
	{
		free(ad->items[i].message);
	}
	ad->num_items = 0;
}

static void drop_findings(activity_data_t *ad)
{
	for(int i = 0; i < ad->num_findings; ++i)
	{
		free(ad->findings[i].title);
		free(ad->findings[i].description);
	}
	for(int i = 0; i < ad->num_passes; ++i)
	{
		free(ad->passes[i].summary);
	}
	ad->num_findings = 0;
	ad->num_passes = 0;
}

// Find matching '}' for an object starting at `ob` (respecting quoted strings).
static const char *find_obj_end(const char *ob)
{
	int depth = 0;
	bool in_str = false;
	for(const char *p = ob; *p; ++p)
	{
		if(in_str)
		{
			if(('\\' == *p) && p[1]) { ++p; continue; }
			if('"' == *p) in_str = false;
			continue;
		}
		if('"' == *p) { in_str = true; continue; }
		if('{' == *p) ++depth;
		else if('}' == *p)
		{
			if(0 == --depth) return p;
		}
	}
	return NULL;
}

// A movie or a picture is written down by its whole path. One that is not there (the session's directory was
// moved, or was put in order since) is looked for by its name, where such files are now.
static void find_media(const activity_data_t *ad, char *path, size_t size)
{
	const char *dirs[2] = { ad->findings_dir, ad->media_dir };
	const char *name = path;
	if((0 == path[0]) || plat_file_exists(path))
	{
		return;
	}
	for(const char *p = path; *p; ++p)
	{
		if(('/' == *p) || ('\\' == *p))
		{
			name = p + 1;
		}
	}
	for(int i = 0; i < 2; ++i)
	{
		char at[1400];
		snprintf(at, sizeof(at), "%s/%s", dirs[i], name);
		if(plat_file_exists(at))
		{
			snprintf(path, size, "%s", at);
			return;
		}
	}
}

static void parse_activity_json(activity_data_t *ad, const char *json)
{
	drop_items(ad);
	const char *p = strstr(json, "\"items\"");
	if(!p) return;
	p = strchr(p, '[');
	if(!p) return;
	++p;
	while(*p && (']' != *p))
	{
		while(*p && ('{' != *p) && (']' != *p)) ++p;
		if('{' != *p) break;
		const char *cb = find_obj_end(p);
		if(!cb) break;

		ad->items = (activity_item_t *)one_more(ad->items, ad->num_items, &ad->cap_items, sizeof(*ad->items));
		activity_item_t *it = ad->items + ad->num_items;
		memset(it, 0, sizeof(*it));
		s64 id = 0, fr = 0;
		if(jfind_int_in(p, cb, "id", &id)) it->id = (int)id;
		if(jfind_int_in(p, cb, "frame", &fr)) it->frame = (int)fr;
		jfind_str_in(p, cb, "time", it->time, sizeof(it->time));
		jfind_str_in(p, cb, "kind", it->kind, sizeof(it->kind));
		it->message = jfind_str_dup(p, cb, "message");
		jfind_str_in(p, cb, "screenshot", it->screenshot, sizeof(it->screenshot));
		find_media(ad, it->screenshot, sizeof(it->screenshot));
		++ad->num_items;
		p = cb + 1;
	}
}

// The object an array has next, from inside the array: NULL when it has no more.
static const char *next_obj(const char *p, const char *end)
{
	while((p < end) && *p && ('{' != *p) && (']' != *p))
	{
		++p;
	}
	return ((p < end) && ('{' == *p)) ? p : NULL;
}

// One pass, in [json, end): what is said of it comes before its findings.
static void parse_pass(activity_data_t *ad, const char *json, const char *end)
{
	const char *arr = strstr(json, "\"findings\"");
	const char *hdr_end = (arr && (arr < end)) ? arr : end;
	s64 v = 0;

	ad->passes = (finding_pass_t *)one_more(ad->passes, ad->num_passes, &ad->cap_passes, sizeof(*ad->passes));
	finding_pass_t *ps = ad->passes + ad->num_passes;
	memset(ps, 0, sizeof(*ps));
	ps->id = ad->num_passes ? (ps[-1].id + 1) : 1;
	if(jfind_int_in(json, hdr_end, "pass", &v)) ps->id = (int)v;
	jfind_str_in(json, hdr_end, "started", ps->started, sizeof(ps->started));
	jfind_str_in(json, hdr_end, "ended", ps->ended, sizeof(ps->ended));
	ps->summary = jfind_str_dup(json, hdr_end, "summary");
	jfind_str_in(json, hdr_end, "movie", ps->movie, sizeof(ps->movie));
	jfind_str_in(json, hdr_end, "original", ps->original, sizeof(ps->original));
	ps->movie_frames = jfind_int_in(json, hdr_end, "movie_frames", &v) ? (int)v : 0;
	ps->original_frames = jfind_int_in(json, hdr_end, "original_frames", &v) ? (int)v : 0;
	find_media(ad, ps->movie, sizeof(ps->movie));
	ps->first = ad->num_findings;
	++ad->num_passes;

	const char *p = (hdr_end < end) ? strchr(arr, '[') : NULL;
	if(!p || (p >= end)) return;
	while(NULL != (p = next_obj(p + 1, end)))
	{
		const char *cb = find_obj_end(p);
		if(!cb || (cb >= end)) break;
		ad->findings = (finding_item_t *)one_more(ad->findings, ad->num_findings, &ad->cap_findings, sizeof(*ad->findings));
		finding_item_t *f = ad->findings + ad->num_findings;
		memset(f, 0, sizeof(*f));
		f->start_frame = -1;
		f->hit_frame = -1;
		f->verified = true;

		if(jfind_int_in(p, cb, "id", &v)) f->id = (int)v;
		if(jfind_int_in(p, cb, "start_frame", &v)) f->start_frame = (int)v;
		if(jfind_int_in(p, cb, "hit_frame", &v)) f->hit_frame = (int)v;
		if(jfind_int_in(p, cb, "frames_saved", &v)) f->frames_saved = (int)v;
		jfind_bool_in(p, cb, "verified", &f->verified);
		jfind_str_in(p, cb, "type", f->type, sizeof(f->type));
		f->title = jfind_str_dup(p, cb, "title");
		f->description = jfind_str_dup(p, cb, "description");
		jfind_str_in(p, cb, "fm2", f->fm2, sizeof(f->fm2));
		jfind_str_in(p, cb, "screenshot", f->screenshot, sizeof(f->screenshot));
		find_media(ad, f->fm2, sizeof(f->fm2));
		find_media(ad, f->screenshot, sizeof(f->screenshot));
		++ad->num_findings;
		++ps->count;
		p = cb;
	}
}

// The findings are passes, each with its own. A file of before there were passes is one pass, and ended.
static void parse_findings_json(activity_data_t *ad, const char *json)
{
	const char *end = json + strlen(json);
	const char *arr = strstr(json, "\"passes\"");
	const char *old = strstr(json, "\"findings\"");
	const char *hdr_end = arr ? arr : (old ? old : end);

	ad->has_findings = true;
	ad->findings_rom[0] = 0;
	drop_findings(ad);
	jfind_str_in(json, hdr_end, "rom", ad->findings_rom, sizeof(ad->findings_rom));

	if(!arr)
	{
		parse_pass(ad, json, end);
		jfind_str_in(json, hdr_end, "time", ad->passes[0].ended, sizeof(ad->passes[0].ended));
		snprintf(ad->passes[0].started, sizeof(ad->passes[0].started), "%s", ad->passes[0].ended);
		return;
	}
	const char *p = strchr(arr, '[');
	if(!p) return;
	while(NULL != (p = next_obj(p + 1, end)))
	{
		const char *cb = find_obj_end(p);
		if(!cb) break;
		parse_pass(ad, p, cb);
		p = cb;
	}
}

void activity_data_init(activity_data_t *ad, const char *dir)
{
	memset(ad, 0, sizeof(*ad));
	snprintf(ad->dir, sizeof(ad->dir), "%.1024s", dir);
	studio_session_path(ad->dir, SESSION_LOGS, "activity.json", ad->activity_path, sizeof(ad->activity_path));
	studio_session_path(ad->dir, SESSION_FINDINGS, "findings.json", ad->findings_path, sizeof(ad->findings_path));
	studio_session_path(ad->dir, SESSION_ACTIVITY, NULL, ad->media_dir, sizeof(ad->media_dir));
	studio_session_path(ad->dir, SESSION_FINDINGS, NULL, ad->findings_dir, sizeof(ad->findings_dir));
}

void activity_data_free(activity_data_t *ad)
{
	drop_items(ad);
	drop_findings(ad);
	free(ad->items);
	free(ad->passes);
	free(ad->findings);
	ad->items = NULL;
	ad->passes = NULL;
	ad->findings = NULL;
	ad->cap_items = 0;
	ad->cap_passes = 0;
	ad->cap_findings = 0;
	ad->has_findings = false;
}

void activity_data_reset_files(activity_data_t *ad)
{
	plat_remove_file(ad->activity_path);
	plat_remove_file(ad->findings_path);
	plat_rmdir_rf(ad->media_dir);
	ad->activity_mtime = 0;
	ad->findings_mtime = 0;
	ad->last_poll_ms = 0;
	drop_items(ad);
	drop_findings(ad);
	ad->has_findings = false;
	activity_data_seen(ad);
}

bool activity_data_poll(activity_data_t *ad)
{
	const u64 now = plat_get_ms();
	if((ad->last_poll_ms > 0) && ((now - ad->last_poll_ms) < 200))
	{
		return false;
	}
	ad->last_poll_ms = now;
	bool changed = false;

	const u64 am = plat_file_mtime_ms(ad->activity_path);
	if(am && (am != ad->activity_mtime))
	{
		char *buf = NULL;
		if(plat_read_file(ad->activity_path, &buf, NULL))
		{
			ad->activity_mtime = am;
			parse_activity_json(ad, buf);
			free(buf);
			changed = true;
		}
	}

	const u64 fm = plat_file_mtime_ms(ad->findings_path);
	if(fm && (fm != ad->findings_mtime))
	{
		char *buf = NULL;
		if(plat_read_file(ad->findings_path, &buf, NULL))
		{
			ad->findings_mtime = fm;
			parse_findings_json(ad, buf);
			free(buf);
			changed = true;
		}
	}
	return changed;
}

void activity_data_seen(activity_data_t *ad)
{
	const finding_pass_t *last = ad->num_passes ? (ad->passes + ad->num_passes - 1) : NULL;
	ad->seen_item = ad->num_items ? ad->items[ad->num_items - 1].id : 0;
	ad->seen_pass = last ? last->id : 0;
	ad->seen_count = last ? last->count : 0;
	ad->seen_ended = last && (0 != last->ended[0]);
}

void activity_data_badge(const activity_data_t *ad, char *out, size_t out_size, bool *good)
{
	int found = 0, logs = 0;
	bool done = false;

	for(int i = 0; i < ad->num_passes; ++i)
	{
		const finding_pass_t *ps = ad->passes + i;
		const bool later = ps->id > ad->seen_pass;
		const bool same = ps->id == ad->seen_pass;
		if(later)
		{
			found += ps->count;
		}
		else if(same && (ps->count > ad->seen_count))
		{
			found += ps->count - ad->seen_count;
		}
		done = done || (ps->ended[0] && (later || (same && !ad->seen_ended)));
	}
	for(int i = 0; i < ad->num_items; ++i)
	{
		if(ad->items[i].id > ad->seen_item)
		{
			++logs;
		}
	}

	if(good)
	{
		*good = done || (found > 0);
	}
	if(done && (found > 0))
	{
		snprintf(out, out_size, "DONE: %d", found);
	}
	else if(done)
	{
		snprintf(out, out_size, "DONE");
	}
	else if(found > 0)
	{
		snprintf(out, out_size, "FOUND: %d", found);
	}
	else if(logs > 0)
	{
		snprintf(out, out_size, "%d log%s", logs, (1 == logs) ? "" : "s");
	}
	else
	{
		out[0] = 0;
	}
}

void studio_make_slug(const char *src, char *out, size_t cap)
{
	size_t n = 0;
	bool prev_dash = true;
	for(const char *p = src ? src : ""; *p && ((n + 1) < cap); ++p)
	{
		const unsigned char c = (unsigned char)*p;
		if(isalnum(c))
		{
			out[n++] = (char)tolower(c);
			prev_dash = false;
		}
		else if(!prev_dash)
		{
			out[n++] = '-';
			prev_dash = true;
		}
	}
	while((n > 0) && ('-' == out[n - 1]))
	{
		--n;
	}
	if(0 == n)
	{
		snprintf(out, cap, "item");
	}
	else
	{
		out[n] = 0;
	}
}
