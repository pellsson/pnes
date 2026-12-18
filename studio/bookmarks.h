#ifndef __STUDIO_BOOKMARKS_H_DEF__
#define __STUDIO_BOOKMARKS_H_DEF__

#include <types.h>

#include <stdbool.h>
#include <stddef.h>

#define STUDIO_MAX_BOOKMARKS 256

// A bookmark is a save state with a title and a note: what the game writes for B (session_bookmark_note). It
// is called a bookmark for what it is used for: a place the AI is pointed at.
typedef struct studio_bookmark
{
	int id;
	u32 frame;
	u32 lag;
	char time[32];
	char text[128]; // title
	char note[256]; // message for AI
}
studio_bookmark_t;

typedef struct studio_bookmark_list
{
	char rom_id[41];
	studio_bookmark_t items[STUDIO_MAX_BOOKMARKS];
	int count;
}
studio_bookmark_list_t;

// The bookmarks of a ROM that are kept in `dir`, a session's directory, by their id.
bool bookmarks_load(studio_bookmark_list_t *out, const char *dir, const char *rom_id);
bool bookmarks_delete_id(const char *dir, const char *rom_id, int id);
bool bookmarks_delete_all(const char *dir, const char *rom_id);

#endif
