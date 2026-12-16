#include "pnes.h"
#include "recording_private.h"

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

pnes_recording_t *recording_parse_fm2(const char *data)
{
	pnes_recording_t *rec = NULL;
	u8 *c0 = NULL, *c1 = NULL, *cmd = NULL;

	int port_enabled[2] = { 0, 0 };
	int have_checksum = 0;
	u8 want_md5[16] = { 0 };
	u32 num_frames = 0;

	//
	// Pass 1: parse the header and count input lines.
	//
	for(const char *line = data; *line; )
	{
		const char *eol = line;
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

	u32 f = 0;
	for(const char *line = data; *line && (f < num_frames); )
	{
		const char *eol = line;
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

			// Fixed columns: field[1] = port0, field[2] = port1.
			c0[f] = (port_enabled[0] && (nf > 1)) ? parse_buttons(fields[1], lengths[1]) : 0;
			c1[f] = (port_enabled[1] && (nf > 2)) ? parse_buttons(fields[2], lengths[2]) : 0;
			++f;
		}

		line = (*eol == 0) ? eol : (eol + 1);
	}
	num_frames = f; // in case the second pass saw fewer (shouldn't happen)

	rec = recording_build(c0, c1, cmd, num_frames, 0 != port_enabled[0], 0 != port_enabled[1]);

fail:
	free(c0);
	free(c1);
	free(cmd);
	return rec;
}

static void fm2_buttons(char *out, u8 v)
{
	static const char names[] = "RLDUTSBA";
	for(int i = 0; i < 8; ++i)
	{
		out[i] = (v & (1 << (7 - i))) ? names[i] : '.';
	}
	out[8] = 0;
}

bool pnes_recording_save_fm2(const char *path, const u8 *pad0, const u8 *pad1, const u8 *cmd, u32 num_frames)
{
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char sum[32];
	u32 n = 0;

	FILE *fp = fopen(path, "wb");
	if(!fp)
	{
		return false;
	}

	for(u32 i = 0; i < 16; i += 3)
	{
		const u32 left = 16 - i;
		const u32 v = ((u32)pnes->rom_md5[i] << 16)
			| ((left > 1) ? ((u32)pnes->rom_md5[i + 1] << 8) : 0)
			| ((left > 2) ? (u32)pnes->rom_md5[i + 2] : 0);
		sum[n++] = b64[(v >> 18) & 63];
		sum[n++] = b64[(v >> 12) & 63];
		sum[n++] = (left > 1) ? b64[(v >> 6) & 63] : '=';
		sum[n++] = (left > 2) ? b64[v & 63] : '=';
	}
	sum[n] = 0;

	fprintf(fp, "version 3\nemuVersion 20600\nrerecordCount 0\npalFlag 0\nromFilename pnes\n"
		"romChecksum base64:%s\nguid 00000000-0000-0000-0000-000000000000\nfourscore 0\n"
		"microphone 0\nport0 1\nport1 1\nport2 0\nFDS 0\nNewPPU 0\n", sum);

	for(u32 f = 0; f < num_frames; ++f)
	{
		char p0[9], p1[9];
		fm2_buttons(p0, pad0 ? pad0[f] : 0);
		fm2_buttons(p1, pad1 ? pad1[f] : 0);
		fprintf(fp, "|%u|%s|%s||\n", cmd ? cmd[f] : 0, p0, p1);
	}

	return 0 == fclose(fp);
}
