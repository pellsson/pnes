#include "savestate.h"

#include <time.h>

#define SAVE_MAGIC			"PNESSAVE"
#define SAVE_HEAD_SIZE		24
#define SAVE_EXT_SIZE		36

// What a file may say at most. Anything above is not a save state, whatever else it looks like.
#define SAVE_MAX_FRAMES		100000000u
#define SAVE_MAX_SNAP		(64u << 20)
#define SAVE_MAX_TEXT		4096u
#define SAVE_CMD_MASK		0x03
#define SAVE_ONE_PAD		3			// the version of a state with one controller

static u32 get_u32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void put_u32(u8 *p, u32 v)
{
	p[0] = (u8)v;
	p[1] = (u8)(v >> 8);
	p[2] = (u8)(v >> 16);
	p[3] = (u8)(v >> 24);
}

// A text of the file into a buffer of ours: as much as fits, the rest skipped, and nothing in it but what
// prints. The length is the file's word, so it is the file that is not believed, not the buffer that is grown.
static bool read_text(FILE *fp, u32 len, char *out, size_t out_size)
{
	const u32 keep = (len < (u32)(out_size - 1)) ? len : (u32)(out_size - 1);

	if((len > SAVE_MAX_TEXT) || ((0 != keep) && (1 != fread(out, keep, 1, fp))))
	{
		return false;
	}
	for(u32 i = 0; i < keep; ++i)
	{
		const u8 c = (u8)out[i];
		out[i] = ((c >= 0x20) && (c < 0x7F)) ? (char)c : '?';
	}
	out[keep] = 0;
	return (len == keep) || (0 == fseek(fp, (long)(len - keep), SEEK_CUR));
}

// The header and the texts. The file is left at the snapshot.
static bool read_head(FILE *fp, pnes_savestate_t *st)
{
	u8 head[SAVE_HEAD_SIZE];
	u8 ext[SAVE_EXT_SIZE];

	memset(st, 0, sizeof(*st));
	if((1 != fread(head, sizeof(head), 1, fp)) || (0 != memcmp(head, SAVE_MAGIC, 8)))
	{
		return false;
	}
	st->version = get_u32(head + 8);
	st->frame = get_u32(head + 12);
	st->lag = get_u32(head + 16);
	st->snap_size = get_u32(head + 20);
	if((st->version < 1) || (st->version > PNES_SAVESTATE_VERSION) || (st->frame > SAVE_MAX_FRAMES)
		|| (0 == st->snap_size) || (st->snap_size > SAVE_MAX_SNAP))
	{
		return false;
	}
	if(st->version < 3)
	{
		return true;
	}

	if(1 != fread(ext, sizeof(ext), 1, fp))
	{
		return false;
	}
	st->saved_at = (u64)get_u32(ext) | ((u64)get_u32(ext + 4) << 32);
	memcpy(st->rom_sha1, ext + 8, sizeof(st->rom_sha1));
	st->has_rom = true;
	return read_text(fp, get_u32(ext + 28), st->title, sizeof(st->title))
		&& read_text(fp, get_u32(ext + 32), st->note, sizeof(st->note));
}

bool pnes_savestate_info(const char *path, pnes_savestate_t *out)
{
	FILE *fp = fopen(path, "rb");
	if(!fp)
	{
		memset(out, 0, sizeof(*out));
		return false;
	}
	const bool ok = read_head(fp, out);
	fclose(fp);
	return ok;
}

void pnes_savestate_free(pnes_savestate_t *st)
{
	if(st)
	{
		free(st->snap);
		free(st->log);
		free(st->log2);
		free(st->cmd);
		free(st);
	}
}

pnes_savestate_t *pnes_savestate_read(const char *path)
{
	pnes_savestate_t *st = calloc(1, sizeof(*st));
	FILE *fp = st ? fopen(path, "rb") : NULL;
	bool ok = (NULL != fp) && read_head(fp, st);

	if(ok)
	{
		// Sizes the header vouched for, each read in full or not at all. A frame count of zero still gets a byte.
		const size_t frames = st->frame ? st->frame : 1;
		st->snap = malloc(st->snap_size);
		st->log = calloc(frames, 1);
		st->log2 = calloc(frames, 1);
		st->cmd = calloc(frames, 1);
		ok = st->snap && st->log && st->log2 && st->cmd
			&& (1 == fread(st->snap, st->snap_size, 1, fp))
			&& ((0 == st->frame) || (1 == fread(st->log, st->frame, 1, fp)))
			&& ((0 == st->frame) || (1 == st->version) || (1 == fread(st->cmd, st->frame, 1, fp)))
			&& ((0 == st->frame) || (st->version <= SAVE_ONE_PAD) || (1 == fread(st->log2, st->frame, 1, fp)));

		for(u32 f = 0; ok && (f < st->frame); ++f)
		{
			ok = (0 == (st->cmd[f] & ~SAVE_CMD_MASK));
		}
	}
	if(fp)
	{
		fclose(fp);
	}
	if(!ok)
	{
		pnes_savestate_free(st);
		return NULL;
	}
	return st;
}

static bool any_input(const u8 *log, u32 frames)
{
	for(u32 f = 0; log && (f < frames); ++f)
	{
		if(log[f])
		{
			return true;
		}
	}
	return false;
}

bool pnes_savestate_write(const char *path, const pnes_savestate_t *st)
{
	const bool two_pads = any_input(st->log2, st->frame);
	const u32 title_len = (u32)strlen(st->title);
	const u32 note_len = (u32)strlen(st->note);
	const u64 saved_at = st->saved_at ? st->saved_at : (u64)time(NULL);
	u8 head[SAVE_HEAD_SIZE + SAVE_EXT_SIZE];
	char tmp[1600];

	if(!st->snap || (0 == st->snap_size) || (st->snap_size > SAVE_MAX_SNAP) || (st->frame > SAVE_MAX_FRAMES)
		|| (st->frame && (!st->log || !st->cmd)) || ((size_t)snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= sizeof(tmp)))
	{
		return false;
	}

	memcpy(head, SAVE_MAGIC, 8);
	put_u32(head + 8, two_pads ? PNES_SAVESTATE_VERSION : SAVE_ONE_PAD);
	put_u32(head + 12, st->frame);
	put_u32(head + 16, st->lag);
	put_u32(head + 20, st->snap_size);
	put_u32(head + 24, (u32)saved_at);
	put_u32(head + 28, (u32)(saved_at >> 32));
	memcpy(head + 32, st->rom_sha1, sizeof(st->rom_sha1));
	put_u32(head + 52, title_len);
	put_u32(head + 56, note_len);

	FILE *fp = fopen(tmp, "wb");
	if(!fp)
	{
		return false;
	}

	bool ok = (1 == fwrite(head, sizeof(head), 1, fp))
		&& ((0 == title_len) || (1 == fwrite(st->title, title_len, 1, fp)))
		&& ((0 == note_len) || (1 == fwrite(st->note, note_len, 1, fp)))
		&& (1 == fwrite(st->snap, st->snap_size, 1, fp))
		&& ((0 == st->frame) || ((1 == fwrite(st->log, st->frame, 1, fp)) && (1 == fwrite(st->cmd, st->frame, 1, fp))))
		&& (!two_pads || (1 == fwrite(st->log2, st->frame, 1, fp)));
	ok = (0 == fclose(fp)) && ok;

	if(!ok)
	{
		remove(tmp);
		return false;
	}
	remove(path); // rename does not replace a file on Windows
	return 0 == rename(tmp, path);
}
