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
	ad->num_items = 0;
	const char *p = strstr(json, "\"items\"");
	if(!p) return;
	p = strchr(p, '[');
	if(!p) return;
	++p;
	while(*p && (']' != *p) && (ad->num_items < ACTIVITY_MAX_ITEMS))
	{
		while(*p && ('{' != *p) && (']' != *p)) ++p;
		if('{' != *p) break;
		const char *cb = find_obj_end(p);
		if(!cb) break;

		activity_item_t *it = ad->items + ad->num_items;
		memset(it, 0, sizeof(*it));
		s64 id = 0, fr = 0;
		if(jfind_int_in(p, cb, "id", &id)) it->id = (int)id;
		if(jfind_int_in(p, cb, "frame", &fr)) it->frame = (int)fr;
		jfind_str_in(p, cb, "time", it->time, sizeof(it->time));
		jfind_str_in(p, cb, "kind", it->kind, sizeof(it->kind));
		jfind_str_in(p, cb, "message", it->message, sizeof(it->message));
		jfind_str_in(p, cb, "screenshot", it->screenshot, sizeof(it->screenshot));
		find_media(ad, it->screenshot, sizeof(it->screenshot));
		++ad->num_items;
		p = cb + 1;
	}
}

static void parse_findings_json(activity_data_t *ad, const char *json)
{
	const char *end = json + strlen(json);
	const char *arr = strstr(json, "\"findings\"");
	const char *hdr_end = arr ? arr : end;

	ad->has_findings = true;
	ad->findings_time[0] = 0;
	ad->findings_rom[0] = 0;
	ad->findings_summary[0] = 0;
	jfind_str_in(json, hdr_end, "time", ad->findings_time, sizeof(ad->findings_time));
	jfind_str_in(json, hdr_end, "rom", ad->findings_rom, sizeof(ad->findings_rom));
	jfind_str_in(json, hdr_end, "summary", ad->findings_summary, sizeof(ad->findings_summary));

	s64 frames = 0;
	ad->movie[0] = 0;
	ad->original[0] = 0;
	jfind_str_in(json, hdr_end, "movie", ad->movie, sizeof(ad->movie));
	jfind_str_in(json, hdr_end, "original", ad->original, sizeof(ad->original));
	ad->movie_frames = jfind_int_in(json, hdr_end, "movie_frames", &frames) ? (int)frames : 0;
	ad->original_frames = jfind_int_in(json, hdr_end, "original_frames", &frames) ? (int)frames : 0;
	find_media(ad, ad->movie, sizeof(ad->movie));

	ad->num_findings = 0;
	if(!arr) return;
	const char *p = strchr(arr, '[');
	if(!p) return;
	++p;
	while(*p && (']' != *p) && (ad->num_findings < ACTIVITY_MAX_FINDINGS))
	{
		while(*p && ('{' != *p) && (']' != *p)) ++p;
		if('{' != *p) break;
		const char *cb = find_obj_end(p);
		if(!cb) break;

		finding_item_t *f = ad->findings + ad->num_findings;
		memset(f, 0, sizeof(*f));
		f->start_frame = -1;
		f->hit_frame = -1;
		f->verified = true;

		s64 v = 0;
		if(jfind_int_in(p, cb, "id", &v)) f->id = (int)v;
		if(jfind_int_in(p, cb, "start_frame", &v)) f->start_frame = (int)v;
		if(jfind_int_in(p, cb, "hit_frame", &v)) f->hit_frame = (int)v;
		if(jfind_int_in(p, cb, "frames_saved", &v)) f->frames_saved = (int)v;
		jfind_bool_in(p, cb, "verified", &f->verified);
		jfind_str_in(p, cb, "type", f->type, sizeof(f->type));
		jfind_str_in(p, cb, "title", f->title, sizeof(f->title));
		jfind_str_in(p, cb, "description", f->description, sizeof(f->description));
		jfind_str_in(p, cb, "fm2", f->fm2, sizeof(f->fm2));
		jfind_str_in(p, cb, "screenshot", f->screenshot, sizeof(f->screenshot));
		find_media(ad, f->fm2, sizeof(f->fm2));
		find_media(ad, f->screenshot, sizeof(f->screenshot));
		++ad->num_findings;
		p = cb + 1;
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

void activity_data_reset_files(activity_data_t *ad)
{
	plat_remove_file(ad->activity_path);
	plat_remove_file(ad->findings_path);
	plat_rmdir_rf(ad->media_dir);
	ad->activity_mtime = 0;
	ad->findings_mtime = 0;
	ad->last_poll_ms = 0;
	ad->num_items = 0;
	ad->has_findings = false;
	ad->num_findings = 0;
	ad->findings_summary[0] = 0;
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

void activity_data_badge(const activity_data_t *ad, char *out, size_t out_size, bool *has_findings)
{
	if(has_findings)
	{
		*has_findings = ad->has_findings;
	}
	if(ad->has_findings)
	{
		snprintf(out, out_size, "DONE: %d", ad->num_findings);
	}
	else if(ad->num_items > 0)
	{
		snprintf(out, out_size, "%d log%s", ad->num_items, (1 == ad->num_items) ? "" : "s");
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
