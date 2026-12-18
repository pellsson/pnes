#include "session.h"

#include <recording.h>
#include <savestate.h>
#include <emulator.h>
#include <sha1.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef PNES_WIN
#include <corecrt_io.h> // <io.h> would find libpnes/io.h
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <dirent.h>
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0777)
#endif

const char *session_dir = "save";

typedef struct snap_entry
{
	u32 lag;
	u32 replay_frame;
	pnes_snapshot_t snap;
}
snap_entry_t;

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

	if(NULL == (n = realloc(s->log2, cap)))
	{
		return false;
	}
	s->log2 = n;
	memset(s->log2 + s->log_cap, 0, cap - s->log_cap);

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
			pnes_set_input(1, s->log2[s->frame]);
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

// A state of this ROM as a file: the snapshot, and the inputs up to its frame.
static bool state_write(const char *path, u32 frame, u32 lag, const pnes_snapshot_t *snap, const u8 *log, const u8 *log2, const u8 *cmd, const char *title, const char *note)
{
	pnes_savestate_t st;

	memset(&st, 0, sizeof(st));
	st.frame = frame;
	st.lag = lag;
	memcpy(st.rom_sha1, pnes->rom_sha1, sizeof(st.rom_sha1));
	snprintf(st.title, sizeof(st.title), "%s", title ? title : "");
	snprintf(st.note, sizeof(st.note), "%s", note ? note : "");
	st.snap_size = snap->size;
	st.snap = (u8 *)snap->data;
	st.log = (u8 *)log;
	st.log2 = (u8 *)log2;
	st.cmd = (u8 *)cmd;
	return pnes_savestate_write(path, &st);
}

static const char *file_name(const char *path)
{
	const char *name = path;
	for(const char *p = path; *p; ++p)
	{
		if(('/' == *p) || ('\\' == *p))
		{
			name = p + 1;
		}
	}
	return name;
}

// A file as a slot. Only one of this ROM: a file says which it is of, and one from before they did has to be
// named for it, as the files of the slots are. Its snapshot is taken if it is one of this build's. Else it is
// stale, and reached by its inputs.
static bool state_read(const session_t *s, const char *path, session_slot_t *sl)
{
	pnes_savestate_t *st = pnes_savestate_read(path);
	pnes_snapshot_t *snap = st ? pnes_snapshot_create() : NULL;

	const bool ours = snap && (st->has_rom ? (0 == memcmp(st->rom_sha1, pnes->rom_sha1, sizeof(st->rom_sha1)))
		: (0 == strncmp(file_name(path), s->rom_id, strlen(s->rom_id))));
	if(!ours)
	{
		pnes_savestate_free(st);
		free(snap);
		return false;
	}

	memset(sl, 0, sizeof(*sl));
	sl->used = true;
	sl->stale = (st->snap_size != snap->size);
	if(!sl->stale)
	{
		memcpy(snap->data, st->snap, snap->size);
	}
	sl->frame = st->frame;
	sl->lag = st->lag;
	sl->snap = snap;
	sl->log = st->log;
	sl->log2 = st->log2;
	sl->cmd = st->cmd;
	st->log = NULL;
	st->log2 = NULL;
	st->cmd = NULL;
	pnes_savestate_free(st);
	return true;
}

static bool slot_write(const session_t *s, int slot)
{
	const session_slot_t *sl = &s->slots[slot - 1];
	char path[1536];

	make_dir(session_dir);
	slot_path(s, slot, path, sizeof(path));
	return state_write(path, sl->frame, sl->lag, sl->snap, sl->log, sl->log2, sl->cmd, NULL, NULL);
}

static void slot_read(session_t *s, int slot)
{
	char path[1536];

	slot_path(s, slot, path, sizeof(path));
	state_read(s, path, &s->slots[slot - 1]);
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
	free(s->log2);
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
		free(s->slots[i].log2);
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

void session_run_frame(session_t *s, u8 pad, u8 pad2)
{
	if(s->live)
	{
		if(!log_reserve(s, s->frame + 1))
		{
			pnes_fatal("Out of memory for the input log\n");
		}
		s->log[s->frame] = pad;
		s->log2[s->frame] = pad2;
		s->cmd[s->frame] = s->pending_cmd;
		s->pending_cmd = 0;
		apply_cmd(s->cmd[s->frame]);
		pnes_set_input(0, pad);
		pnes_set_input(1, pad2);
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
	u8 *log = NULL, *log2 = NULL, *cmd = NULL;

	if(!sl->snap && (NULL == (sl->snap = pnes_snapshot_create())))
	{
		return false;
	}
	if(s->live)
	{
		log = malloc(s->frame ? s->frame : 1);
		log2 = malloc(s->frame ? s->frame : 1);
		cmd = malloc(s->frame ? s->frame : 1);
		if(!log || !log2 || !cmd)
		{
			free(log);
			free(log2);
			free(cmd);
			return false;
		}
		memcpy(log, s->log, s->frame);
		memcpy(log2, s->log2, s->frame);
		memcpy(cmd, s->cmd, s->frame);
	}

	free(sl->log);
	free(sl->log2);
	free(sl->cmd);
	sl->log = log;
	sl->log2 = log2;
	sl->cmd = cmd;
	sl->used = true;
	sl->stale = false;
	sl->frame = s->frame;
	sl->lag = pnes->lag_frames;
	sl->replay_frame = pnes->replay_frame;
	pnes_snapshot_save(sl->snap);

	return s->live ? slot_write(s, slot) : true;
}

static bool load_state(session_t *s, const session_slot_t *sl)
{
	if(s->live)
	{
		if(!log_reserve(s, sl->frame + 1))
		{
			return false;
		}

		u32 same = 0;
		const u32 n = (sl->frame < s->frame) ? sl->frame : s->frame;
		while((same < n) && (s->log[same] == sl->log[same]) && (s->log2[same] == sl->log2[same]) && (s->cmd[same] == sl->cmd[same]))
		{
			++same;
		}
		drop_snaps_after(s, same);
		memcpy(s->log, sl->log, sl->frame);
		memcpy(s->log2, sl->log2, sl->frame);
		memcpy(s->cmd, sl->cmd, sl->frame);
		s->pending_cmd = 0;
	}

	// A snapshot that is not this build's, or that the console does not take: the inputs lead to the same place.
	if(sl->stale || !pnes_snapshot_load(sl->snap))
	{
		if(!s->live || !pnes_snapshot_load(s->power_on))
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

bool session_load_slot(session_t *s, int slot)
{
	return (slot >= 1) && (slot <= SESSION_SLOTS) && s->slots[slot - 1].used && load_state(s, &s->slots[slot - 1]);
}

bool session_save_file(const session_t *s, const char *path, const char *title, const char *note)
{
	pnes_snapshot_t *snap = s->live ? pnes_snapshot_create() : NULL;
	if(!snap)
	{
		return false;
	}
	pnes_snapshot_save(snap);
	const bool ok = state_write(path, s->frame, pnes->lag_frames, snap, s->log, s->log2, s->cmd, title, note);
	free(snap);
	return ok;
}

bool session_load_file(session_t *s, const char *path)
{
	session_slot_t sl;

	if(!s->live || !state_read(s, path, &sl))
	{
		return false;
	}
	const bool ok = load_state(s, &sl);
	free(sl.snap);
	free(sl.log);
	free(sl.log2);
	free(sl.cmd);
	return ok;
}

void session_bookmark_path(const char *dir, const char *rom_id, int id, char *out, size_t size)
{
	snprintf(out, size, "%s/%s-bm-%d.pnessave", dir, rom_id, id);
}

int session_bookmark_id(const char *file_name, const char *rom_id)
{
	const size_t n = strlen(rom_id);
	char *end = NULL;

	if((0 != strncmp(file_name, rom_id, n)) || (0 != strncmp(file_name + n, "-bm-", 4)))
	{
		return 0;
	}
	const long id = strtol(file_name + n + 4, &end, 10);
	return ((id > 0) && (id < 1000000) && (0 == strcmp(end, ".pnessave"))) ? (int)id : 0;
}

// The highest id a bookmark of the ROM has in session_dir. A new one is the next: an id that was given is not
// given again while a later one is there, so that what was told about #2 stays about #2.
static int last_bookmark(const char *rom_id)
{
	int last = 0;
#ifdef PNES_WIN
	char pattern[1536];
	struct _finddata_t fd;

	snprintf(pattern, sizeof(pattern), "%s/%s-bm-*.pnessave", session_dir, rom_id);
	const intptr_t h = _findfirst(pattern, &fd);
	if(-1 != h)
	{
		do
		{
			const int id = session_bookmark_id(fd.name, rom_id);
			last = (id > last) ? id : last;
		}
		while(0 == _findnext(h, &fd));
		_findclose(h);
	}
#else
	DIR *d = opendir(session_dir);
	if(d)
	{
		for(const struct dirent *e = readdir(d); e; e = readdir(d))
		{
			const int id = session_bookmark_id(e->d_name, rom_id);
			last = (id > last) ? id : last;
		}
		closedir(d);
	}
#endif
	return last;
}

int session_bookmark_note(session_t *s, const char *title, const char *note)
{
	char path[1536];

	// The movie of a bookmark has at least one frame.
	if(!s->live || (0 == s->frame))
	{
		return -1;
	}

	make_dir(session_dir);
	const int id = last_bookmark(s->rom_id) + 1;
	session_bookmark_path(session_dir, s->rom_id, id, path, sizeof(path));
	return session_save_file(s, path, title, note) ? id : -1;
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
		ok = (0 == (cmd & ~(SESSION_CMD_RESET | SESSION_CMD_POWER)));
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
		if(rec->controllers[1])
		{
			memcpy(s->log2, rec->controllers[1]->input_frame, n);
		}
		else
		{
			memset(s->log2, 0, n);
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
