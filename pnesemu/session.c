#include "session.h"

#include <recording.h>
#include <emulator.h>
#include <sha1.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef PNES_WIN
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0777)
#endif

#define SAVE_MAGIC	"PNESSAVE"
#define SAVE_VERSION 2 // 1 had no commands after the inputs

const char *session_dir = "save";
const char *session_bookmark_dir = NULL;

typedef struct snap_entry
{
	u32 lag;
	u32 replay_frame;
	pnes_snapshot_t snap;
}
snap_entry_t;

typedef struct save_header
{
	char magic[8];
	u32 version;
	u32 frame;
	u32 lag;
	u32 snap_size;
}
save_header_t;

static snap_entry_t *snap_at(session_t *s, u32 idx)
{
	const u32 c = idx / s->per_chunk;

	if(c >= SESSION_MAX_CHUNKS)
	{
		return NULL;
	}
	if(!s->chunks[c] && (NULL == (s->chunks[c] = malloc(SESSION_CHUNK_BYTES))))
	{
		return NULL;
	}
	return (snap_entry_t *)(s->chunks[c] + ((size_t)(idx % s->per_chunk) * s->entry_size));
}

static void take_snap(session_t *s)
{
	snap_entry_t *e;

	if((s->frame < s->origin) || ((s->frame - s->origin) % SESSION_SNAP_INTERVAL)
		|| (((s->frame - s->origin) / SESSION_SNAP_INTERVAL) != s->num_snaps) || (NULL == (e = snap_at(s, s->num_snaps))))
	{
		return;
	}
	e->lag = pnes->lag_frames;
	e->replay_frame = pnes->replay_frame;
	pnes_snapshot_save(&e->snap);
	++s->num_snaps;
}

static bool log_reserve(session_t *s, u32 frames)
{
	if(frames <= s->log_cap)
	{
		return true;
	}

	u32 cap = s->log_cap ? s->log_cap : (1u << 16);
	while(cap < frames)
	{
		cap *= 2;
	}

	u8 *n = realloc(s->log, cap);
	if(!n)
	{
		return false;
	}
	s->log = n;

	if(NULL == (n = realloc(s->cmd, cap)))
	{
		return false;
	}
	s->cmd = n;
	memset(s->cmd + s->log_cap, 0, cap - s->log_cap);

	s->log_cap = cap;
	return true;
}

// What the TAS engine does at the start of a frame: it is where the movie of a bookmark is played.
static void apply_cmd(u8 cmd)
{
	if(cmd & SESSION_CMD_POWER)
	{
		pnes_power_on();
		pnes->lag_frames = 0;
	}
	else if(cmd & SESSION_CMD_RESET)
	{
		pnes_reset();
	}
}

static void run(session_t *s)
{
	if(s->emulate)
	{
		pnes_emu_run_frame();
	}
	else
	{
		pnes_jit_run_frame();
	}
	++s->frame;
	take_snap(s);
}

static void run_to(session_t *s, u32 frame)
{
	while(s->frame < frame)
	{
		if(s->live)
		{
			apply_cmd(s->cmd[s->frame]);
			pnes_set_input(0, s->log[s->frame]);
		}
		run(s);
	}
}

static bool load_snap(session_t *s, u32 frame)
{
	u32 idx = (frame - s->origin) / SESSION_SNAP_INTERVAL;

	if(idx >= s->num_snaps)
	{
		idx = s->num_snaps - 1;
	}

	snap_entry_t *e = snap_at(s, idx);
	if(!e || !pnes_snapshot_load(&e->snap))
	{
		return false;
	}
	pnes->lag_frames = e->lag;
	pnes->replay_frame = e->replay_frame;
	s->frame = s->origin + (idx * SESSION_SNAP_INTERVAL);
	return true;
}

static void drop_snaps_after(session_t *s, u32 frame)
{
	const u32 keep = (frame < s->origin) ? 0 : (((frame - s->origin) / SESSION_SNAP_INTERVAL) + 1);
	if(s->num_snaps > keep)
	{
		s->num_snaps = keep;
	}
}

static void slot_path(const session_t *s, int slot, char *out, size_t size)
{
	snprintf(out, size, "%s/%s-%d.pnessave", session_dir, s->rom_id, slot);
}

static bool slot_write(const session_t *s, int slot)
{
	const session_slot_t *sl = &s->slots[slot - 1];
	save_header_t h = { {0}, SAVE_VERSION, sl->frame, sl->lag, sl->snap->size };
	char path[512], tmp[520];

	memcpy(h.magic, SAVE_MAGIC, sizeof(h.magic));
	make_dir(session_dir);
	slot_path(s, slot, path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);

	FILE *fp = fopen(tmp, "wb");
	if(!fp)
	{
		return false;
	}

	bool ok = (1 == fwrite(&h, sizeof(h), 1, fp)) && (1 == fwrite(sl->snap->data, sl->snap->size, 1, fp));
	ok = ok && ((0 == sl->frame) || ((1 == fwrite(sl->log, sl->frame, 1, fp)) && (1 == fwrite(sl->cmd, sl->frame, 1, fp))));
	ok = (0 == fclose(fp)) && ok;

	if(!ok)
	{
		remove(tmp);
		return false;
	}
	remove(path); // rename does not replace a file on Windows
	return 0 == rename(tmp, path);
}

static void slot_read(session_t *s, int slot)
{
	session_slot_t *sl = &s->slots[slot - 1];
	save_header_t h = { {0}, 0, 0, 0, 0 };
	char path[512];

	slot_path(s, slot, path, sizeof(path));

	FILE *fp = fopen(path, "rb");
	if(!fp)
	{
		return;
	}

	pnes_snapshot_t *snap = pnes_snapshot_create();
	u8 *log = NULL, *cmd = NULL;
	bool ok = snap && (1 == fread(&h, sizeof(h), 1, fp)) && (0 == memcmp(h.magic, SAVE_MAGIC, sizeof(h.magic)))
		&& ((1 == h.version) || (SAVE_VERSION == h.version)) && (h.snap_size <= (64u << 20)) && (h.frame <= 100000000);

	if(ok)
	{
		const bool stale = (h.snap_size != snap->size);
		if(stale)
		{
			ok = (0 == fseek(fp, (long)h.snap_size, SEEK_CUR));
		}
		else
		{
			ok = (1 == fread(snap->data, snap->size, 1, fp));
		}

		ok = ok && (NULL != (log = malloc(h.frame ? h.frame : 1))) && (NULL != (cmd = calloc(h.frame ? h.frame : 1, 1)))
			&& ((0 == h.frame) || (1 == fread(log, h.frame, 1, fp)))
			&& ((0 == h.frame) || (1 == h.version) || (1 == fread(cmd, h.frame, 1, fp)));
		if(ok)
		{
			sl->used = true;
			sl->stale = stale;
			sl->frame = h.frame;
			sl->lag = h.lag;
			sl->replay_frame = 0;
			sl->snap = snap;
			sl->log = log;
			sl->cmd = cmd;
		}
	}
	fclose(fp);

	if(!ok)
	{
		free(snap);
		free(log);
		free(cmd);
	}
}

bool session_init(session_t *s, bool live, bool emulate)
{
	static const char hex[] = "0123456789abcdef";
	pnes_snapshot_t *probe = pnes_snapshot_create();

	if(!probe)
	{
		return false;
	}

	memset(s, 0, sizeof(*s));
	s->live = live;
	s->emulate = emulate;
	s->can_rewind = true;
	s->entry_size = (u32)((pnes_offsetof(snap_entry_t, snap) + sizeof(u32) + probe->size + 7) & ~(size_t)7);
	s->per_chunk = SESSION_CHUNK_BYTES / s->entry_size;
	free(probe);

	for(u32 i = 0; i < 20; ++i)
	{
		s->rom_id[i * 2] = hex[pnes->rom_sha1[i] >> 4];
		s->rom_id[(i * 2) + 1] = hex[pnes->rom_sha1[i] & 15];
	}

	if((0 == s->per_chunk) || (NULL == (s->power_on = pnes_snapshot_create())) || (live && !log_reserve(s, 1)))
	{
		return false;
	}
	pnes_snapshot_save(s->power_on);
	s->power_on_lag = pnes->lag_frames;

	take_snap(s);
	if(1 != s->num_snaps)
	{
		return false;
	}

	for(int slot = 1; live && (slot <= SESSION_SLOTS); ++slot)
	{
		slot_read(s, slot);
	}
	return true;
}

void session_free(session_t *s)
{
	if(!s)
	{
		return;
	}
	free(s->log);
	free(s->cmd);
	free(s->power_on);
	for(u32 i = 0; i < SESSION_MAX_CHUNKS; ++i)
	{
		free(s->chunks[i]);
	}
	for(int i = 0; i < SESSION_SLOTS; ++i)
	{
		free(s->slots[i].snap);
		free(s->slots[i].log);
		free(s->slots[i].cmd);
	}
	memset(s, 0, sizeof(*s));
}

bool session_rom_id(const char *rom_path, char out_hex[41])
{
	static const char hex[] = "0123456789abcdef";
	FILE *fp = fopen(rom_path, "rb");
	if(!fp)
	{
		return false;
	}
	if((0 != fseek(fp, 0, SEEK_END)))
	{
		fclose(fp);
		return false;
	}
	const long sz = ftell(fp);
	if((sz <= 0) || (0 != fseek(fp, 0, SEEK_SET)))
	{
		fclose(fp);
		return false;
	}
	u8 *buf = malloc((size_t)sz);
	if(!buf)
	{
		fclose(fp);
		return false;
	}
	const bool ok = (1 == fread(buf, (size_t)sz, 1, fp));
	fclose(fp);
	if(!ok)
	{
		free(buf);
		return false;
	}

	u8 digest[20];
	sha1(NULL, 0, buf, (size_t)sz, digest);
	free(buf);

	for(u32 i = 0; i < 20; ++i)
	{
		out_hex[i * 2] = hex[digest[i] >> 4];
		out_hex[(i * 2) + 1] = hex[digest[i] & 15];
	}
	out_hex[40] = 0;
	return true;
}

void session_run_frame(session_t *s, u8 pad)
{
	if(s->live)
	{
		if(!log_reserve(s, s->frame + 1))
		{
			pnes_fatal("Out of memory for the input log\n");
		}
		s->log[s->frame] = pad;
		s->cmd[s->frame] = s->pending_cmd;
		s->pending_cmd = 0;
		apply_cmd(s->cmd[s->frame]);
		pnes_set_input(0, pad);
	}
	run(s);
}

void session_command(session_t *s, u8 cmd)
{
	if(s->live)
	{
		s->pending_cmd = cmd & (SESSION_CMD_RESET | SESSION_CMD_POWER);
	}
}

bool session_rewind(session_t *s, u32 frame)
{
	if(frame < s->origin)
	{
		frame = s->origin;
	}
	if(!s->can_rewind || (frame >= s->frame))
	{
		return false;
	}
	s->pending_cmd = 0;

	// The snapshot before the frame: a frame has to run for a picture.
	if(!load_snap(s, (frame > s->origin) ? (frame - 1) : frame))
	{
		return false;
	}
	run_to(s, frame);

	if(s->live)
	{
		drop_snaps_after(s, frame);
	}
	return true;
}

void session_skip_to(session_t *s, u32 frame)
{
	if(s->live || (frame <= s->frame))
	{
		return;
	}
	while(s->frame < frame)
	{
		pnes_jit_run_frame();
		++s->frame;
	}
	emu_sync_to_status(); // the interpreter keeps the flags packed

	s->origin = s->frame;
	s->num_snaps = 0;
	take_snap(s);
}

bool session_mark(const session_t *s, session_mark_t *m)
{
	if(NULL == (m->snap = pnes_snapshot_create()))
	{
		return false;
	}
	pnes_snapshot_save(m->snap);
	m->frame = s->frame;
	m->lag = pnes->lag_frames;
	m->replay_frame = pnes->replay_frame;
	return true;
}

bool session_goto_mark(session_t *s, const session_mark_t *m)
{
	if(s->live || !m->snap || !pnes_snapshot_load(m->snap))
	{
		return false;
	}
	pnes->lag_frames = m->lag;
	pnes->replay_frame = m->replay_frame;
	s->frame = m->frame;
	s->origin = m->frame;
	s->num_snaps = 0;
	take_snap(s);
	return true;
}

bool session_save_slot(session_t *s, int slot)
{
	if((slot < 1) || (slot > SESSION_SLOTS))
	{
		return false;
	}

	session_slot_t *sl = &s->slots[slot - 1];
	u8 *log = NULL, *cmd = NULL;

	if(!sl->snap && (NULL == (sl->snap = pnes_snapshot_create())))
	{
		return false;
	}
	if(s->live)
	{
		log = malloc(s->frame ? s->frame : 1);
		cmd = malloc(s->frame ? s->frame : 1);
		if(!log || !cmd)
		{
			free(log);
			free(cmd);
			return false;
		}
		memcpy(log, s->log, s->frame);
		memcpy(cmd, s->cmd, s->frame);
	}

	free(sl->log);
	free(sl->cmd);
	sl->log = log;
	sl->cmd = cmd;
	sl->used = true;
	sl->stale = false;
	sl->frame = s->frame;
	sl->lag = pnes->lag_frames;
	sl->replay_frame = pnes->replay_frame;
	pnes_snapshot_save(sl->snap);

	return s->live ? slot_write(s, slot) : true;
}

bool session_load_slot(session_t *s, int slot)
{
	if((slot < 1) || (slot > SESSION_SLOTS) || !s->slots[slot - 1].used)
	{
		return false;
	}

	const session_slot_t *sl = &s->slots[slot - 1];

	if(s->live)
	{
		if(!log_reserve(s, sl->frame + 1))
		{
			return false;
		}

		u32 same = 0;
		const u32 n = (sl->frame < s->frame) ? sl->frame : s->frame;
		while((same < n) && (s->log[same] == sl->log[same]) && (s->cmd[same] == sl->cmd[same]))
		{
			++same;
		}
		drop_snaps_after(s, same);
		memcpy(s->log, sl->log, sl->frame);
		memcpy(s->cmd, sl->cmd, sl->frame);
		s->pending_cmd = 0;
	}

	if(sl->stale)
	{
		if(!pnes_snapshot_load(s->power_on))
		{
			return false;
		}
		pnes->lag_frames = s->power_on_lag;
		pnes->replay_frame = 0;
		s->frame = s->origin = s->num_snaps = 0;
		take_snap(s);
		run_to(s, sl->frame);
		return true;
	}

	if(!pnes_snapshot_load(sl->snap))
	{
		return false;
	}
	pnes->lag_frames = sl->lag;
	pnes->replay_frame = sl->replay_frame;
	s->frame = sl->frame;

	if((sl->frame < s->origin) || (((sl->frame - s->origin) / SESSION_SNAP_INTERVAL) >= s->num_snaps))
	{
		s->origin = sl->frame;
		s->num_snaps = 0;
		take_snap(s);
	}
	return true;
}

static void write_json_escaped(FILE *fp, const char *s)
{
	for(const char *p = s ? s : ""; *p; ++p)
	{
		const unsigned char c = (unsigned char)*p;
		if(('"' == c) || ('\\' == c))
		{
			fprintf(fp, "\\%c", c);
		}
		else if((c >= 0x20) && (c < 0x7F))
		{
			fputc(c, fp);
		}
	}
}

int session_bookmark_note(session_t *s, const char *title, const char *note)
{
	char list[1536], movie[1536], line[1024], when[32];
	int id = 1;

	// A movie has at least one frame.
	if(!s->live || (0 == s->frame))
	{
		return -1;
	}

	const char *dir = session_bookmark_dir ? session_bookmark_dir : session_dir;
	make_dir(dir);
	snprintf(list, sizeof(list), "%s/%s-bookmarks.jsonl", dir, s->rom_id);

	FILE *fp = fopen(list, "rb");
	if(fp)
	{
		while(fgets(line, sizeof(line), fp))
		{
			int have;
			if((1 == sscanf(line, "{\"id\":%d", &have)) && (have >= id))
			{
				id = have + 1;
			}
		}
		fclose(fp);
	}

	snprintf(movie, sizeof(movie), "%s/%s-bm-%d.fm2", dir, s->rom_id, id);
	if(!pnes_recording_save_fm2(movie, s->log, NULL, s->cmd, s->frame))
	{
		return -1;
	}

	if(NULL == (fp = fopen(list, "ab")))
	{
		return -1;
	}

	const time_t now = time(NULL);
	strftime(when, sizeof(when), "%Y-%m-%d %H:%M", localtime(&now));

	fprintf(fp, "{\"id\":%d,\"frame\":%u,\"lag\":%u,\"time\":\"%s\",\"fm2\":\"%s-bm-%d.fm2\",\"text\":\"", id, s->frame, pnes->lag_frames, when, s->rom_id, id);
	write_json_escaped(fp, title);
	if(note && *note)
	{
		fprintf(fp, "\",\"note\":\"");
		write_json_escaped(fp, note);
	}
	fprintf(fp, "\"}\n");

	return (0 == fclose(fp)) ? id : -1;
}

int session_bookmark(session_t *s, const char *text)
{
	return session_bookmark_note(s, text, NULL);
}

bool session_resume(session_t *s, const char *movie, s64 frames)
{
	if(!s->live || s->frame)
	{
		return false;
	}

	pnes_recording_t *rec = pnes_recording_load(movie);
	if(!rec)
	{
		return false;
	}

	const u32 n = ((frames < 0) || (frames > (s64)rec->num_frames)) ? rec->num_frames : (u32)frames;
	bool ok = log_reserve(s, n + 1);

	for(u32 f = 0; ok && (f < n); ++f)
	{
		const u8 cmd = rec->commands ? rec->commands->input_frame[f] : 0;
		ok = (0 == (cmd & ~(SESSION_CMD_RESET | SESSION_CMD_POWER))) && !(rec->controllers[1] && rec->controllers[1]->input_frame[f]);
	}

	if(ok)
	{
		if(rec->controllers[0])
		{
			memcpy(s->log, rec->controllers[0]->input_frame, n);
		}
		else
		{
			memset(s->log, 0, n);
		}
		if(rec->commands)
		{
			memcpy(s->cmd, rec->commands->input_frame, n);
		}
		else
		{
			memset(s->cmd, 0, n);
		}
		// The session is at power-on already.
		if(n && (s->cmd[0] & SESSION_CMD_POWER))
		{
			s->cmd[0] = 0;
		}
		run_to(s, n);
	}

	pnes_recording_free(rec);
	return ok;
}
