#include "pnes.h"
#include "recording_private.h"
#include "savestate.h"
#include "emulator.h"
#include "ppu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static u8 *read_whole_file(const char *path, size_t *out_size)
{
	u8 *data = NULL;
	size_t size;
	FILE *fp = fopen(path, "rb");
	if(!fp)
	{
		return NULL;
	}
	fseek(fp, 0, SEEK_END);
	size = (size_t)ftell(fp);
	fseek(fp, 0, SEEK_SET);

	if(NULL == (data = malloc(size + 1)))
	{
		fclose(fp);
		return NULL;
	}
	if(size != fread(data, 1, size, fp))
	{
		free(data);
		fclose(fp);
		return NULL;
	}
	fclose(fp);
	data[size] = 0;
	*out_size = size;
	return data;
}

pnes_recording_t *recording_build(const u8 *pad0, const u8 *pad1, const u8 *cmd, u32 num_frames, bool has_pad0, bool has_pad1)
{
	const u8 *src[3] = { has_pad0 ? pad0 : NULL, has_pad1 ? pad1 : NULL, NULL };
	size_t offset[3] = { 0, 0, 0 };
	size_t size = sizeof(pnes_recording_t);
	pnes_recording_t *rec;

	for(u32 f = 0; f < num_frames; ++f)
	{
		if(cmd[f])
		{
			src[2] = cmd;
			break;
		}
	}

	for(u32 i = 0; i < 3; ++i)
	{
		if(src[i])
		{
			size = (size + 3u) & ~(size_t)3u;
			offset[i] = size;
			size += sizeof(pnes_input_stream_t) + num_frames;
		}
	}

	if(NULL == (rec = malloc(size)))
	{
		pnes_errorf("Out of memory building recording.\n");
		return NULL;
	}

	pnes_input_stream_t *stream[3] = { NULL, NULL, NULL };
	for(u32 i = 0; i < 3; ++i)
	{
		if(src[i])
		{
			stream[i] = (pnes_input_stream_t *)((u8 *)rec + offset[i]);
			stream[i]->num_input_frames = num_frames;
			memcpy(stream[i]->input_frame, src[i], num_frames);
		}
	}

	rec->controllers[0] = stream[0];
	rec->controllers[1] = stream[1];
	rec->commands = stream[2];
	rec->num_frames = num_frames;
	rec->start_command = src[2] ? (cmd[0] & 0x03) : 0;
	rec->repeat = false;
	rec->fceux = false;
	return rec;
}

// A save state as the movie that leads to it.
static pnes_recording_t *recording_of_savestate(const char *path)
{
	pnes_savestate_t *st = pnes_savestate_read(path);
	pnes_recording_t *rec = NULL;

	if(!st || (0 == st->frame) || (st->has_rom && (0 != memcmp(st->rom_sha1, pnes->rom_sha1, sizeof(st->rom_sha1)))))
	{
		pnes_errorf("Not a save state of this ROM with inputs to play: %s\n", path);
	}
	else
	{
		rec = recording_build(st->log, st->log2, st->cmd, st->frame, true, PNES_SAVESTATE_VERSION == st->version);
	}
	pnes_savestate_free(st);
	return rec;
}

pnes_recording_t *pnes_recording_load(const char *path)
{
	pnes_recording_t *rec;
	size_t size;
	u8 *data;

	if(!pnes || !pnes->is_powered)
	{
		pnes_errorf("Cant load a movie: no ROM loaded.\n");
		return NULL;
	}

	if(NULL == (data = read_whole_file(path, &size)))
	{
		pnes_errorf("Unable to read movie file: %s\n", path);
		return NULL;
	}

	if((size >= 8) && (0 == memcmp(data, "PNESSAVE", 8)))
	{
		rec = recording_of_savestate(path);
	}
	else if((size >= 4) && (0 == memcmp(data, "PK\x03\x04", 4)))
	{
		rec = recording_parse_bk2(data, size);
	}
	else
	{
		rec = recording_parse_fm2((const char *)data);
		if(rec)
		{
			rec->fceux = true;
		}
	}

	free(data);
	return rec;
}

void pnes_recording_free(pnes_recording_t *rec)
{
	free(rec);
}

static void replay_start_of_frame(pnes_state_t *s, void *ctx)
{
	const pnes_recording_t *rec = (const pnes_recording_t *)ctx;
	u32 f = s->replay_frame;

	if(rec->repeat && (f >= rec->num_frames))
	{
		// A movie without a frame 0 command began at power-on.
		if(0 == rec->start_command)
		{
			pnes_power_on();
		}
		s->replay_frame = f = 0;
	}

	if(rec->commands && (f < rec->commands->num_input_frames))
	{
		const u8 c = rec->commands->input_frame[f];
		if(c & 0x02)
		{
			pnes_power_on();
		}
		else if(c & 0x01)
		{
			emu_reset();
			ppu_reset();
		}
	}

	for(u8 c = 0; c < 2; ++c)
	{
		const pnes_input_stream_t *st = rec->controllers[c];
		const u8 v = (st && (f < st->num_input_frames)) ? st->input_frame[f] : 0;
		pnes_set_input(c, v);
	}

	++s->replay_frame;
}

bool pnes_play_recording(const pnes_recording_t *rec)
{
	if(!pnes || !pnes->is_powered)
	{
		pnes_errorf("Cant replay: no ROM loaded.\n");
		return false;
	}
	pnes->replay_frame = 0;
	pnes_set_fceux_quirks(rec->fceux);
	pnes_set_start_of_frame_callback(replay_start_of_frame, (void *)rec);
	return true;
}
