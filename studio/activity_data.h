#ifndef __STUDIO_ACTIVITY_DATA_H_DEF__
#define __STUDIO_ACTIVITY_DATA_H_DEF__

#include <types.h>

#include <stdbool.h>
#include <stddef.h>

#define ACTIVITY_MAX_ITEMS		200
#define ACTIVITY_MAX_FINDINGS	64

typedef struct activity_item
{
	int id;
	char time[16];
	char kind[24];
	char message[256];
	int frame;
	char screenshot[1024];
}
activity_item_t;

typedef struct finding_item
{
	int id;
	char type[32];
	char title[160];
	char description[1024];
	int start_frame;
	int hit_frame;
	int frames_saved;
	bool verified;
	char fm2[1024];
	char screenshot[1024];
}
finding_item_t;

typedef struct activity_data
{
	char dir[1088];			// the session's directory: all of this is in it
	char activity_path[1088];
	char findings_path[1088];
	char media_dir[1088];	// the pictures of the activity
	char findings_dir[1088];	// the findings, with their movies and pictures, and the report

	u64 last_poll_ms;
	u64 activity_mtime;
	u64 findings_mtime;

	activity_item_t items[ACTIVITY_MAX_ITEMS];
	int num_items;

	bool has_findings;
	char findings_time[32];
	char findings_rom[256];
	char findings_summary[1024];
	char movie[1024];		// the whole movie the run made, and the one it was made from: empty where there is none
	char original[1024];
	int movie_frames;
	int original_frames;
	finding_item_t findings[ACTIVITY_MAX_FINDINGS];
	int num_findings;
}
activity_data_t;

// The value of the first "key": in [s, end) of a JSON text, for the flat objects studio reads.
bool jfind_int_in(const char *s, const char *end, const char *key, s64 *out);
bool jfind_str_in(const char *s, const char *end, const char *key, char *out, size_t cap);
// Lower case letters and digits with single dashes between them: "item" if nothing is left.
void studio_make_slug(const char *src, char *out, size_t cap);

void activity_data_init(activity_data_t *ad, const char *dir);
void activity_data_reset_files(activity_data_t *ad);
// Returns true if either activity or findings changed on disk.
bool activity_data_poll(activity_data_t *ad);
void activity_data_badge(const activity_data_t *ad, char *out, size_t out_size, bool *has_findings);

#endif
