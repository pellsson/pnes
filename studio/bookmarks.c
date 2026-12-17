#include "bookmarks.h"
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool json_find_int(const char *line, const char *key, s64 *out)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(line, pat);
	if(!p)
	{
		return false;
	}
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p))
	{
		++p;
	}
	char *end = NULL;
	const s64 v = strtoll(p, &end, 10);
	if(end == p)
	{
		return false;
	}
	*out = v;
	return true;
}

static bool json_find_str(const char *line, const char *key, char *out, size_t cap)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(line, pat);
	if(!p)
	{
		return false;
	}
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p))
	{
		++p;
	}
	if('"' != *p)
	{
		return false;
	}
	++p;
	size_t n = 0;
	while(*p && ('"' != *p))
	{
		if(('\\' == *p) && p[1])
		{
			++p;
		}
		if((n + 1) < cap)
		{
			out[n++] = *p;
		}
		++p;
	}
	out[n] = 0;
	return true;
}

bool bookmarks_load(studio_bookmark_list_t *out, const char *save_dir, const char *rom_id)
{
	memset(out, 0, sizeof(*out));
	snprintf(out->rom_id, sizeof(out->rom_id), "%s", rom_id ? rom_id : "");
	if(!rom_id || !*rom_id)
	{
		return false;
	}

	char path[1024];
	snprintf(path, sizeof(path), "%s/%s-bookmarks.jsonl", save_dir, rom_id);
	FILE *fp = fopen(path, "rb");
	if(!fp)
	{
		return true; // no bookmarks yet is valid
	}

	char line[1024];
	while((out->count < STUDIO_MAX_BOOKMARKS) && fgets(line, sizeof(line), fp))
	{
		s64 id = 0, frame = 0, lag = 0;
		if(!json_find_int(line, "id", &id) || !json_find_int(line, "frame", &frame))
		{
			continue;
		}
		json_find_int(line, "lag", &lag);

		studio_bookmark_t *bm = out->items + out->count;
		memset(bm, 0, sizeof(*bm));
		bm->id = (int)id;
		bm->frame = (u32)frame;
		bm->lag = (u32)lag;
		json_find_str(line, "time", bm->time, sizeof(bm->time));
		json_find_str(line, "text", bm->text, sizeof(bm->text));
		json_find_str(line, "note", bm->note, sizeof(bm->note));
		++out->count;
	}
	fclose(fp);
	return true;
}

static bool write_bookmarks_file(const char *save_dir, const studio_bookmark_list_t *list)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s/%s-bookmarks.jsonl", save_dir, list->rom_id);

	size_t cap = 4096;
	size_t len = 0;
	char *buf = malloc(cap);
	if(!buf)
	{
		return false;
	}

	for(int i = 0; i < list->count; ++i)
	{
		const studio_bookmark_t *bm = list->items + i;
		if((len + 1024) > cap)
		{
			cap *= 2;
			char *nb = realloc(buf, cap);
			if(!nb)
			{
				free(buf);
				return false;
			}
			buf = nb;
		}
		len += (size_t)snprintf(buf + len, cap - len,
			"{\"id\":%d,\"frame\":%u,\"lag\":%u,\"time\":\"%s\",\"fm2\":\"%s-bm-%d.fm2\",\"text\":\"",
			bm->id, bm->frame, bm->lag, bm->time, list->rom_id, bm->id);
		for(const char *p = bm->text; *p; ++p)
		{
			const unsigned char c = (unsigned char)*p;
			if(('"' == c) || ('\\' == c))
			{
				buf[len++] = '\\';
				buf[len++] = (char)c;
			}
			else if((c >= 0x20) && (c < 0x7F))
			{
				buf[len++] = (char)c;
			}
		}
		if(bm->note[0])
		{
			len += (size_t)snprintf(buf + len, cap - len, "\",\"note\":\"");
			for(const char *p = bm->note; *p; ++p)
			{
				const unsigned char c = (unsigned char)*p;
				if(('"' == c) || ('\\' == c))
				{
					buf[len++] = '\\';
					buf[len++] = (char)c;
				}
				else if((c >= 0x20) && (c < 0x7F))
				{
					buf[len++] = (char)c;
				}
			}
		}
		len += (size_t)snprintf(buf + len, cap - len, "\"}\n");
	}

	const bool ok = plat_write_file_atomic(path, buf, len);
	free(buf);
	return ok;
}

bool bookmarks_delete_id(const char *save_dir, const char *rom_id, int id)
{
	studio_bookmark_list_t list;
	if(!bookmarks_load(&list, save_dir, rom_id))
	{
		return false;
	}
	int w = 0;
	bool found = false;
	for(int i = 0; i < list.count; ++i)
	{
		if(list.items[i].id == id)
		{
			found = true;
			continue;
		}
		list.items[w++] = list.items[i];
	}
	list.count = w;
	if(!found)
	{
		return false;
	}
	if(!write_bookmarks_file(save_dir, &list))
	{
		return false;
	}
	char fm2[1024];
	snprintf(fm2, sizeof(fm2), "%s/%s-bm-%d.fm2", save_dir, rom_id, id);
	plat_remove_file(fm2);
	return true;
}

bool bookmarks_delete_all(const char *save_dir, const char *rom_id)
{
	studio_bookmark_list_t list;
	if(!bookmarks_load(&list, save_dir, rom_id))
	{
		return false;
	}
	for(int i = 0; i < list.count; ++i)
	{
		char fm2[1024];
		snprintf(fm2, sizeof(fm2), "%s/%s-bm-%d.fm2", save_dir, rom_id, list.items[i].id);
		plat_remove_file(fm2);
	}
	list.count = 0;
	return write_bookmarks_file(save_dir, &list);
}
