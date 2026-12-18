#include "bookmarks.h"
#include "plat.h"

#include <savestate.h>
#include <session.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int by_id(const void *a, const void *b)
{
	return ((const studio_bookmark_t *)a)->id - ((const studio_bookmark_t *)b)->id;
}

bool bookmarks_load(studio_bookmark_list_t *out, const char *dir, const char *rom_id)
{
	enum { MAX_ENTRIES = 4096 };

	memset(out, 0, sizeof(*out));
	snprintf(out->rom_id, sizeof(out->rom_id), "%s", rom_id ? rom_id : "");
	if(!rom_id || !*rom_id)
	{
		return false;
	}

	plat_dirent_t *entries = malloc(MAX_ENTRIES * sizeof(*entries));
	if(!entries)
	{
		return false;
	}
	const int n = plat_list_dir(dir, entries, MAX_ENTRIES);
	for(int i = 0; (i < n) && (out->count < STUDIO_MAX_BOOKMARKS); ++i)
	{
		const int id = entries[i].is_dir ? 0 : session_bookmark_id(entries[i].name, rom_id);
		pnes_savestate_t st;
		char path[1536];

		// A file with the name of a bookmark that is not a save state is not one.
		session_bookmark_path(dir, rom_id, id, path, sizeof(path));
		if((0 == id) || !pnes_savestate_info(path, &st))
		{
			continue;
		}

		studio_bookmark_t *bm = out->items + out->count++;
		const time_t at = (time_t)st.saved_at;
		const struct tm *when = localtime(&at);
		bm->id = id;
		bm->frame = st.frame;
		bm->lag = st.lag;
		if(when)
		{
			strftime(bm->time, sizeof(bm->time), "%Y-%m-%d %H:%M", when);
		}
		snprintf(bm->text, sizeof(bm->text), "%s", st.title);
		snprintf(bm->note, sizeof(bm->note), "%s", st.note);
	}
	free(entries);

	qsort(out->items, (size_t)out->count, sizeof(out->items[0]), by_id);
	return true;
}

bool bookmarks_delete_id(const char *dir, const char *rom_id, int id)
{
	char path[1536];
	session_bookmark_path(dir, rom_id, id, path, sizeof(path));
	return (id > 0) && plat_file_exists(path) && plat_remove_file(path);
}

bool bookmarks_delete_all(const char *dir, const char *rom_id)
{
	// A list is a hundred kilobytes: not for the stack of whoever asks.
	studio_bookmark_list_t *list = malloc(sizeof(*list));
	bool ok = list && bookmarks_load(list, dir, rom_id);
	for(int i = 0; ok && (i < list->count); ++i)
	{
		ok = bookmarks_delete_id(dir, rom_id, list->items[i].id);
	}
	free(list);
	return ok;
}
