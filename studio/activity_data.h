#ifndef __STUDIO_ACTIVITY_DATA_H_DEF__
#define __STUDIO_ACTIVITY_DATA_H_DEF__

#include <types.h>

#include <stdbool.h>
#include <stddef.h>

#define ACTIVITY_MAX_ITEMS		200
#define ACTIVITY_MAX_FINDINGS	128
#define ACTIVITY_MAX_PASSES		16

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

// A pass: what was found from one request of the user to the end of it, and the movie that came of it. Its
// findings are findings[first] and the count - 1 after it.
typedef struct finding_pass
{
	int id;
	char started[32];
	char ended[32];			// empty while it is still going on
	char summary[1024];
	char movie[1024];		// the whole movie the pass made, and the one it was made from: empty where there is none
	char original[1024];
	int movie_frames;
	int original_frames;
	int first;
	int count;
}
finding_pass_t;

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

	// The passes, oldest first. When there are more of them or of their findings than there is room for, the
	// oldest passes are the ones left out.
	bool has_findings;
	char findings_rom[256];
	finding_pass_t passes[ACTIVITY_MAX_PASSES];
	int num_passes;
	finding_item_t findings[ACTIVITY_MAX_FINDINGS];
	int num_findings;

	// What was there when the tab was last looked at: its badge says what came since.
	int seen_item;			// the id of the last update
	int seen_pass;			// the id of the last pass, how many findings it had, and whether it was ended
	int seen_count;
	bool seen_ended;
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
// What is there now has been seen.
void activity_data_seen(activity_data_t *ad);
// What came since it was last seen, in a few letters: nothing when nothing did. `good` when that is a finding
// or the end of a pass, and not only what was done.
void activity_data_badge(const activity_data_t *ad, char *out, size_t out_size, bool *good);

#endif
