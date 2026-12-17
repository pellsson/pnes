#include "activity_data.h"
#include "plat.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool jfind_int_in(const char *s, const char *end, const char *key, s64 *out)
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

static bool jfind_str_in(const char *s, const char *end, const char *key, char *out, size_t cap)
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
		++ad->num_findings;
		p = cb + 1;
	}
}

void activity_data_init(activity_data_t *ad, const char *repo_root, const char *save_dir)
{
	memset(ad, 0, sizeof(*ad));
	snprintf(ad->repo_root, sizeof(ad->repo_root), "%s", repo_root);
	snprintf(ad->activity_path, sizeof(ad->activity_path), "%.1024s/studio-activity.json", save_dir);
	snprintf(ad->findings_path, sizeof(ad->findings_path), "%.1024s/studio-findings.json", save_dir);
	snprintf(ad->media_dir, sizeof(ad->media_dir), "%.1024s/studio-media", save_dir);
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

static void make_slug(const char *src, char *out, size_t cap)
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

static const char *base_of(const char *p)
{
	const char *b = p;
	for(; p && *p; ++p)
	{
		if(('/' == *p) || ('\\' == *p)) b = p + 1;
	}
	return b ? b : "";
}

bool activity_save_result(const activity_data_t *ad, const char *rom_path, const char *chat_log_path, const char *stats_json_path, char *out_dir, size_t out_dir_size)
{
	char rom_stem[96];
	const char *rb = base_of(rom_path && *rom_path ? rom_path : ad->findings_rom);
	char rb_copy[260];
	snprintf(rb_copy, sizeof(rb_copy), "%.255s", rb);
	char *dot = strrchr(rb_copy, '.');
	if(dot) *dot = 0;
	make_slug(rb_copy[0] ? rb_copy : "pnes-run", rom_stem, sizeof(rom_stem));

	char stamp[32];
	const time_t now = time(NULL);
	strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));

	char dir[1200], shots_dir[1280];
	snprintf(dir, sizeof(dir), "%.960s/results/%s-%s", ad->repo_root, rom_stem, stamp);
	snprintf(shots_dir, sizeof(shots_dir), "%.1200s/screenshots", dir);
	if(!plat_mkdir_p(shots_dir))
	{
		return false;
	}

	// Copy raw JSONs & chat log if present
	char dst[1400];
	if(plat_file_exists(ad->findings_path))
	{
		snprintf(dst, sizeof(dst), "%.1200s/findings.json", dir);
		plat_copy_file(ad->findings_path, dst);
	}
	if(plat_file_exists(ad->activity_path))
	{
		snprintf(dst, sizeof(dst), "%.1200s/activity.json", dir);
		plat_copy_file(ad->activity_path, dst);
	}
	if(stats_json_path && plat_file_exists(stats_json_path))
	{
		snprintf(dst, sizeof(dst), "%.1200s/stats.json", dir);
		plat_copy_file(stats_json_path, dst);
	}
	if(chat_log_path && plat_file_exists(chat_log_path))
	{
		snprintf(dst, sizeof(dst), "%.1200s/chat.log", dir);
		plat_copy_file(chat_log_path, dst);
	}

	// Build report.md and copy every finding's .fm2 and screenshots
	size_t cap = 16384;
	size_t len = 0;
	char *md = malloc(cap);
	if(!md)
	{
		return false;
	}
	#define MD_FMT(...) do { \
		if((len + 2048) > cap) { cap *= 2; char *nb = realloc(md, cap); if(!nb) { free(md); return false; } md = nb; } \
		len += (size_t)snprintf(md + len, cap - len, __VA_ARGS__); \
	} while(0)

	MD_FMT("# TAS Research Report — %s\n\n", rb[0] ? rb : "NES ROM");
	MD_FMT("- **Saved:** %s\n", stamp);
	if(ad->findings_time[0]) MD_FMT("- **Completed:** %s\n", ad->findings_time);
	MD_FMT("\n## Summary\n\n%s\n\n", ad->findings_summary[0] ? ad->findings_summary : "(No final summary reported yet.)");

	if(ad->num_findings > 0)
	{
		MD_FMT("## Findings (%d)\n\n", ad->num_findings);
		for(int i = 0; i < ad->num_findings; ++i)
		{
			const finding_item_t *f = ad->findings + i;
			char slug[64];
			make_slug(f->title, slug, sizeof(slug));

			MD_FMT("### %d. [%s] %s\n\n", i + 1, f->type, f->title);
			if(f->start_frame >= 0) MD_FMT("- **Start frame:** %d\n", f->start_frame);
			if(f->hit_frame >= 0) MD_FMT("- **Hit frame:** %d\n", f->hit_frame);
			if(f->frames_saved != 0) MD_FMT("- **Frames saved:** %d\n", f->frames_saved);
			MD_FMT("- **Interpreter verified:** %s\n", f->verified ? "yes" : "no");

			if(f->fm2[0] && plat_file_exists(f->fm2))
			{
				char fname[128];
				snprintf(fname, sizeof(fname), "finding-%d-%s.fm2", i + 1, slug);
				snprintf(dst, sizeof(dst), "%.1200s/%s", dir, fname);
				if(plat_copy_file(f->fm2, dst))
				{
					MD_FMT("- **Movie:** `%s`\n", fname);
				}
			}
			if(f->screenshot[0] && plat_file_exists(f->screenshot))
			{
				char sname[128];
				snprintf(sname, sizeof(sname), "finding-%d-%s.png", i + 1, slug);
				snprintf(dst, sizeof(dst), "%.1200s/%s", shots_dir, sname);
				if(plat_copy_file(f->screenshot, dst))
				{
					MD_FMT("- **Screenshot:** `screenshots/%s`\n", sname);
				}
			}
			MD_FMT("\n%s\n\n", f->description);
		}
	}

	if(ad->num_items > 0)
	{
		MD_FMT("## Activity Log (%d)\n\n", ad->num_items);
		for(int i = 0; i < ad->num_items; ++i)
		{
			const activity_item_t *it = ad->items + i;
			if(it->screenshot[0] && plat_file_exists(it->screenshot))
			{
				char sname[64];
				snprintf(sname, sizeof(sname), "progress-%d.png", it->id);
				snprintf(dst, sizeof(dst), "%.1200s/%s", shots_dir, sname);
				plat_copy_file(it->screenshot, dst);
				MD_FMT("- `[%s]` **%s** (f%d): %s (`screenshots/%s`)\n", it->time, it->kind, it->frame, it->message, sname);
			}
			else
			{
				MD_FMT("- `[%s]` **%s** (f%d): %s\n", it->time, it->kind, it->frame, it->message);
			}
		}
		MD_FMT("\n");
	}
	#undef MD_FMT

	snprintf(dst, sizeof(dst), "%.1200s/report.md", dir);
	const bool ok = plat_write_file_atomic(dst, md, len);
	free(md);
	if(ok && out_dir && (out_dir_size > 0))
	{
		snprintf(out_dir, out_dir_size, "%s", dir);
	}
	return ok;
}
