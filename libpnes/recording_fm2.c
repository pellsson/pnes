#include "pnes.h"
#include "recording_fm2.h"
#include "emulator.h"
#include "ppu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//
// FM2 is FCEUX's text movie format: a run of "key value" header lines followed by one
// "|cmd|port0|port1|...|" line per frame. Button columns are "RLDUTSBA" (leftmost = Right),
// a non-'.' character meaning pressed, which maps to the NES button byte the controller
// returns (bit0=A .. bit7=Right). romChecksum is "base64:" + the MD5 of the ROM excluding
// the 16-byte iNES header, i.e. pnes->rom_md5.
//

static int b64_val(char c)
{
	if(c >= 'A' && c <= 'Z') return c - 'A';
	if(c >= 'a' && c <= 'z') return c - 'a' + 26;
	if(c >= '0' && c <= '9') return c - '0' + 52;
	if(c == '+') return 62;
	if(c == '/') return 63;
	return -1;
}

static int b64_decode(const char *in, u8 *out, int out_max)
{
	int n = 0, bits = 0, acc = 0;
	for(; *in && *in != '\n' && *in != '\r'; ++in)
	{
		int v;
		if(*in == '=') break;
		if((v = b64_val(*in)) < 0) continue; // skip whitespace / unknown
		acc = (acc << 6) | v;
		if((bits += 6) >= 8)
		{
			bits -= 8;
			if(n >= out_max) return -1;
			out[n++] = (u8)((acc >> bits) & 0xFF);
		}
	}
	return n;
}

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
	data[size] = 0; // NUL terminate so we can scan line by line.
	if(out_size)
	{
		*out_size = size;
	}
	return data;
}

// Button column -> NES byte: column i is bit (7 - i); any non-'.'/' ' char is pressed.
static u8 parse_buttons(const char *f, int len)
{
	u8 b = 0;
	for(int i = 0; (i < 8) && (i < len); ++i)
	{
		if((f[i] != '.') && (f[i] != ' '))
		{
			b |= (u8)(1 << (7 - i));
		}
	}
	return b;
}

static u32 parse_uint(const char *f, int len)
{
	u32 v = 0;
	for(int i = 0; i < len; ++i)
	{
		if((f[i] >= '0') && (f[i] <= '9'))
		{
			v = (v * 10) + (u32)(f[i] - '0');
		}
	}
	return v;
}

// Split one input line "|cmd|p0|p1|..." into fields (pointer + length), skipping the
// leading '|'. Returns the field count.
#define FM2_MAX_FIELDS 6
static int split_fields(const char *line, const char **fields, int *lengths)
{
	int nf = 0;
	const char *p = line;
	const char *start;

	if(*p == '|')
	{
		++p;
	}
	start = p;
	for(;;)
	{
		if((*p == '|') || (*p == '\0') || (*p == '\n') || (*p == '\r'))
		{
			if(nf < FM2_MAX_FIELDS)
			{
				fields[nf] = start;
				lengths[nf] = (int)(p - start);
				++nf;
			}
			if(*p != '|')
			{
				break;
			}
			start = ++p;
		}
		else
		{
			++p;
		}
	}
	return nf;
}

// Header "key value": key is the first token, value the rest (leading spaces stripped).
static int header_match(const char *line, const char *key, const char **value)
{
	size_t klen = strlen(key);
	if(0 != strncmp(line, key, klen))
	{
		return 0;
	}
	if((line[klen] != ' ') && (line[klen] != '\t'))
	{
		return 0;
	}
	const char *v = line + klen;
	while((*v == ' ') || (*v == '\t'))
	{
		++v;
	}
	*value = v;
	return 1;
}

pnes_recording_t *pnes_recording_load_fm2(const char *path)
{
	u8 *data;
	pnes_recording_t *rec = NULL;
	u8 *c0 = NULL, *c1 = NULL, *cmd = NULL;

	if(!pnes || !pnes->is_powered)
	{
		pnes_errorf("Cant load FM2: no ROM loaded.\n");
		return NULL;
	}

	if(NULL == (data = read_whole_file(path, NULL)))
	{
		pnes_errorf("Unable to read FM2 file: %s\n", path);
		return NULL;
	}

	int port_enabled[2] = { 0, 0 };
	int have_checksum = 0;
	u8 want_md5[16] = { 0 };
	u32 num_frames = 0;

	//
	// Pass 1: parse the header and count input lines.
	//
	for(char *line = (char *)data; *line; )
	{
		char *eol = line;
		while((*eol != '\n') && (*eol != 0))
		{
			++eol;
		}

		if(*line == '|')
		{
			++num_frames;
		}
		else
		{
			const char *v;
			if(header_match(line, "port0", &v))      port_enabled[0] = (parse_uint(v, (int)(eol - v)) != 0);
			else if(header_match(line, "port1", &v)) port_enabled[1] = (parse_uint(v, (int)(eol - v)) != 0);
			else if(header_match(line, "romChecksum", &v))
			{
				const char *b64 = v;
				if(0 == strncmp(b64, "base64:", 7))
				{
					b64 += 7;
				}
				have_checksum = (16 == b64_decode(b64, want_md5, sizeof(want_md5)));
			}
		}

		line = (*eol == 0) ? eol : (eol + 1);
	}

	if(!have_checksum)
	{
		pnes_errorf("FM2 has no (valid) romChecksum.\n");
		goto fail;
	}
	if(0 != memcmp(want_md5, pnes->rom_md5, sizeof(want_md5)))
	{
		pnes_errorf("FM2 ROM checksum does not match the loaded ROM.\n");
		goto fail;
	}
	if(0 == num_frames)
	{
		pnes_errorf("FM2 has no input frames.\n");
		goto fail;
	}

	//
	// Pass 2: fill per-frame temp arrays.
	//
	c0 = malloc(num_frames);
	c1 = malloc(num_frames);
	cmd = malloc(num_frames);
	if(!c0 || !c1 || !cmd)
	{
		pnes_errorf("Out of memory parsing FM2.\n");
		goto fail;
	}

	int any_cmd = 0;
	u32 f = 0;
	for(char *line = (char *)data; *line && (f < num_frames); )
	{
		char *eol = line;
		while((*eol != '\n') && (*eol != 0))
		{
			++eol;
		}

		if(*line == '|')
		{
			const char *fields[FM2_MAX_FIELDS];
			int lengths[FM2_MAX_FIELDS];
			int nf = split_fields(line, fields, lengths);

			u8 command = (nf > 0) ? (u8)parse_uint(fields[0], lengths[0]) : 0;
			cmd[f] = command;
			any_cmd |= (command != 0);

			// Fixed columns: field[1] = port0, field[2] = port1.
			c0[f] = (port_enabled[0] && (nf > 1)) ? parse_buttons(fields[1], lengths[1]) : 0;
			c1[f] = (port_enabled[1] && (nf > 2)) ? parse_buttons(fields[2], lengths[2]) : 0;
			++f;
		}

		line = (*eol == 0) ? eol : (eol + 1);
	}
	num_frames = f; // in case the second pass saw fewer (shouldn't happen)

	//
	// Build the single allocation: the recording header, then each used stream, laid out
	// contiguously and 4-byte aligned.
	//
	{
		const int use_c0 = port_enabled[0];
		const int use_c1 = port_enabled[1];
		const int use_cmd = any_cmd;

		size_t off = sizeof(pnes_recording_t);
		size_t off_c0 = 0, off_c1 = 0, off_cmd = 0;

		#define RESERVE_STREAM(use, off_var) \
			do { \
				if(use) { \
					off = (off + 3u) & ~(size_t)3u; \
					off_var = off; \
					off += sizeof(pnes_input_stream_t) + num_frames; \
				} \
			} while(0)

		RESERVE_STREAM(use_c0, off_c0);
		RESERVE_STREAM(use_c1, off_c1);
		RESERVE_STREAM(use_cmd, off_cmd);
		#undef RESERVE_STREAM

		if(NULL == (rec = malloc(off)))
		{
			pnes_errorf("Out of memory building recording.\n");
			goto fail;
		}

		rec->controllers[0] = NULL;
		rec->controllers[1] = NULL;
		rec->commands = NULL;

		#define FILL_STREAM(use, off_var, dst_ptr, src) \
			do { \
				if(use) { \
					pnes_input_stream_t *st = (pnes_input_stream_t *)((u8 *)rec + off_var); \
					st->num_input_frames = num_frames; \
					memcpy(st->input_frame, src, num_frames); \
					dst_ptr = st; \
				} \
			} while(0)

		FILL_STREAM(use_c0, off_c0, rec->controllers[0], c0);
		FILL_STREAM(use_c1, off_c1, rec->controllers[1], c1);
		FILL_STREAM(use_cmd, off_cmd, rec->commands, cmd);
		#undef FILL_STREAM

		rec->num_frames = num_frames;
		rec->start_command = use_cmd ? (cmd[0] & 0x03) : 0;
		rec->repeat = false;
	}

	pnes_logf("Loaded FM2: %u frames, controllers %d/%d%s.\n",
		num_frames, port_enabled[0], port_enabled[1], any_cmd ? ", with commands" : "");

fail:
	free(c0);
	free(c1);
	free(cmd);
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
		//
		// Start over. The movie's own frame 0 command (applied below) restarts the console
		// the way the movie expects; a movie without one began at power-on, so power cycle.
		//
		if(0 == rec->start_command)
		{
			pnes_power_on();
		}
		s->replay_frame = f = 0;
	}

	if(rec->commands && (f < rec->commands->num_input_frames))
	{
		const u8 c = rec->commands->input_frame[f];
		// CPU and PPU both restart, like FCEUX's PowerNES / ResetNES.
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
	pnes_set_start_of_frame_callback(replay_start_of_frame, (void *)rec);
	return true;
}
