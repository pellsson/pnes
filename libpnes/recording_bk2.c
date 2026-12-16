#include "pnes.h"
#include "recording_private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//
// BK2 is BizHawk's movie format: a zip archive. Two of its files matter here:
//
//   Header.txt     "Key Value" lines. Platform must be NES, SHA1 names the ROM: the hash of
//                  the whole ROM file, iNES header included (pnes->rom_sha1 has the candidates).
//   Input Log.txt  "[Input]", a "LogKey:" line naming the columns, one line per frame, "[/Input]":
//
//                  LogKey:#Power|Reset|#P1 Up|P1 Down|P1 Left|P1 Right|P1 Start|P1 Select|P1 B|P1 A|
//                  |..|.......A|
//
//                  '#' starts a group, groups are the '|' separated parts of a frame line. A
//                  button is one character, '.' when it is not pressed. An axis (not used by a
//                  NES pad) is a number followed by a comma.
//
// A movie that starts from a savestate cannot be played.
//
// A recording counts frames the way FCEUX does, whose power-on pnes follows, and that takes
// one frame more than BizHawk's before the same input is read: the movie's frames are put one
// frame later, behind an empty one. (Found with a full-length NesHawk movie, which only stays
// in sync that way.)
//
#define BK2_LEAD_FRAMES 1


// ---------------------------------------------------------------------------------------
// Inflate (RFC 1951), the only compression a BK2 uses. Decodes into a buffer of known size.
// ---------------------------------------------------------------------------------------

#define HUFF_MAX_BITS 15
#define HUFF_MAX_SYMBOLS 288

typedef struct inflate
{
	const u8 *in;
	size_t in_size;
	size_t in_pos;
	u8 *out;
	size_t out_size;
	size_t out_pos;
	u32 bits;		// not yet consumed, lowest bit first
	u32 num_bits;
	bool failed;	// ran out of input
}
inflate_t;

// Canonical Huffman code: how many codes of each length, and the symbols ordered by code.
typedef struct huffman
{
	u16 count[HUFF_MAX_BITS + 1];
	u16 symbol[HUFF_MAX_SYMBOLS];
}
huffman_t;

static u32 take_bits(inflate_t *s, u32 n) // n <= 16
{
	while(s->num_bits < n)
	{
		if(s->in_pos >= s->in_size)
		{
			s->failed = true;
			return 0;
		}
		s->bits |= (u32)s->in[s->in_pos++] << s->num_bits;
		s->num_bits += 8;
	}

	const u32 v = s->bits & ((1u << n) - 1);
	s->bits >>= n;
	s->num_bits -= n;
	return v;
}

// Returns 0 for a complete code, > 0 for an incomplete one, < 0 for an impossible one.
static int huffman_build(huffman_t *h, const u8 *lengths, u32 n)
{
	u16 offset[HUFF_MAX_BITS + 1];
	int left = 1;

	memset(h->count, 0, sizeof(h->count));
	for(u32 i = 0; i < n; ++i)
	{
		h->count[lengths[i]]++;
	}
	if(h->count[0] == n)
	{
		return 0; // no codes at all: fine as long as none is ever decoded
	}

	for(u32 len = 1; len <= HUFF_MAX_BITS; ++len)
	{
		left = (left << 1) - (int)h->count[len];
		if(left < 0)
		{
			return left;
		}
	}

	offset[1] = 0;
	for(u32 len = 1; len < HUFF_MAX_BITS; ++len)
	{
		offset[len + 1] = (u16)(offset[len] + h->count[len]);
	}
	for(u32 i = 0; i < n; ++i)
	{
		if(lengths[i])
		{
			h->symbol[offset[lengths[i]]++] = (u16)i;
		}
	}
	return left;
}

// One symbol, or -1 if the bits are not a code (or the input ended).
static int huffman_decode(inflate_t *s, const huffman_t *h)
{
	int code = 0;	// the bits so far
	int first = 0;	// first code of this length
	int index = 0;	// of that code's symbol

	for(u32 len = 1; len <= HUFF_MAX_BITS; ++len)
	{
		code |= (int)take_bits(s, 1);
		if(s->failed)
		{
			return -1;
		}

		const int count = h->count[len];
		if((code - count) < first)
		{
			return h->symbol[index + (code - first)];
		}
		index += count;
		first = (first + count) << 1;
		code <<= 1;
	}
	return -1;
}

static bool inflate_stored(inflate_t *s)
{
	// Starts at the next byte: the length and its complement, then the bytes.
	s->bits = 0;
	s->num_bits = 0;
	if((s->in_size - s->in_pos) < 4)
	{
		return false;
	}

	const u32 len = (u32)s->in[s->in_pos] | ((u32)s->in[s->in_pos + 1] << 8);
	const u32 inv = (u32)s->in[s->in_pos + 2] | ((u32)s->in[s->in_pos + 3] << 8);
	s->in_pos += 4;
	if((len != (~inv & 0xFFFF)) || (len > (s->in_size - s->in_pos)) || (len > (s->out_size - s->out_pos)))
	{
		return false;
	}

	memcpy(s->out + s->out_pos, s->in + s->in_pos, len);
	s->in_pos += len;
	s->out_pos += len;
	return true;
}

static bool inflate_codes(inflate_t *s, const huffman_t *lit, const huffman_t *dist)
{
	static const u16 len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const u8 len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const u16 dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const u8 dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

	for(;;)
	{
		int sym = huffman_decode(s, lit);
		if(sym < 0)
		{
			return false;
		}

		if(sym < 256)
		{
			if(s->out_pos >= s->out_size)
			{
				return false;
			}
			s->out[s->out_pos++] = (u8)sym;
			continue;
		}
		if(256 == sym)
		{
			return true;
		}

		// A copy of len bytes from d bytes back (it may overlap what it writes).
		sym -= 257;
		if(sym >= 29)
		{
			return false;
		}
		const u32 len = len_base[sym] + take_bits(s, len_extra[sym]);

		const int dsym = huffman_decode(s, dist);
		if((dsym < 0) || (dsym >= 30))
		{
			return false;
		}
		const u32 d = dist_base[dsym] + take_bits(s, dist_extra[dsym]);

		if(s->failed || (d > s->out_pos) || (len > (s->out_size - s->out_pos)))
		{
			return false;
		}
		for(u32 i = 0; i < len; ++i, ++s->out_pos)
		{
			s->out[s->out_pos] = s->out[s->out_pos - d];
		}
	}
}

static bool inflate_fixed(inflate_t *s)
{
	u8 lengths[HUFF_MAX_SYMBOLS];
	huffman_t lit, dist;

	for(u32 i = 0; i < 288; ++i)
	{
		lengths[i] = (u8)((i < 144) ? 8 : (i < 256) ? 9 : (i < 280) ? 7 : 8);
	}
	huffman_build(&lit, lengths, 288);

	memset(lengths, 5, 30);
	huffman_build(&dist, lengths, 30);

	return inflate_codes(s, &lit, &dist);
}

static bool inflate_dynamic(inflate_t *s)
{
	static const u8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	u8 lengths[HUFF_MAX_SYMBOLS + 32];
	huffman_t lit, dist;

	const u32 num_lit = take_bits(s, 5) + 257;
	const u32 num_dist = take_bits(s, 5) + 1;
	const u32 num_code = take_bits(s, 4) + 4;
	if(s->failed || (num_lit > 286) || (num_dist > 30))
	{
		return false;
	}

	// The code the two tables' lengths are written in.
	memset(lengths, 0, 19);
	for(u32 i = 0; i < num_code; ++i)
	{
		lengths[order[i]] = (u8)take_bits(s, 3);
	}
	if(s->failed || (0 != huffman_build(&lit, lengths, 19)))
	{
		return false;
	}

	for(u32 i = 0; i < (num_lit + num_dist); )
	{
		const int sym = huffman_decode(s, &lit);
		if(sym < 0)
		{
			return false;
		}
		if(sym < 16)
		{
			lengths[i++] = (u8)sym;
			continue;
		}

		u8 value = 0;
		u32 repeat;
		if(16 == sym)
		{
			if(0 == i)
			{
				return false;
			}
			value = lengths[i - 1];
			repeat = 3 + take_bits(s, 2);
		}
		else if(17 == sym)
		{
			repeat = 3 + take_bits(s, 3);
		}
		else
		{
			repeat = 11 + take_bits(s, 7);
		}
		if(s->failed || ((i + repeat) > (num_lit + num_dist)))
		{
			return false;
		}
		memset(lengths + i, value, repeat);
		i += repeat;
	}

	// There has to be an end-of-block code. A table may be incomplete only with a single code.
	if(0 == lengths[256])
	{
		return false;
	}
	int left = huffman_build(&lit, lengths, num_lit);
	if((left < 0) || ((left > 0) && ((num_lit - lit.count[0]) != 1)))
	{
		return false;
	}
	left = huffman_build(&dist, lengths + num_lit, num_dist);
	if((left < 0) || ((left > 0) && ((num_dist - dist.count[0]) != 1)))
	{
		return false;
	}

	return inflate_codes(s, &lit, &dist);
}

// True if in inflates to exactly out_size bytes.
static bool inflate(const u8 *in, size_t in_size, u8 *out, size_t out_size)
{
	inflate_t s = { in, in_size, 0, out, out_size, 0, 0, 0, false };

	for(;;)
	{
		const u32 last = take_bits(&s, 1);
		const u32 type = take_bits(&s, 2);
		if(s.failed)
		{
			return false;
		}

		const bool ok = (0 == type) ? inflate_stored(&s)
			: (1 == type) ? inflate_fixed(&s)
			: (2 == type) ? inflate_dynamic(&s)
			: false;
		if(!ok)
		{
			return false;
		}
		if(last)
		{
			return s.out_pos == s.out_size;
		}
	}
}

// ---------------------------------------------------------------------------------------
// Zip: one named file out of the archive.
// ---------------------------------------------------------------------------------------

static u32 rd16(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8);
}

static u32 rd32(const u8 *p)
{
	return rd16(p) | (rd16(p + 2) << 16);
}

static u32 crc32(const u8 *p, size_t n)
{
	u32 crc = 0xFFFFFFFF;
	for(size_t i = 0; i < n; ++i)
	{
		crc ^= p[i];
		for(u32 bit = 0; bit < 8; ++bit)
		{
			crc = (crc >> 1) ^ (0xEDB88320 & (0u - (crc & 1)));
		}
	}
	return ~crc;
}

static bool name_is(const u8 *name, u32 len, const char *want)
{
	if(len != strlen(want))
	{
		return false;
	}
	for(u32 i = 0; i < len; ++i)
	{
		const u8 a = name[i], b = (u8)want[i];
		if(((a >= 'A') && (a <= 'Z') ? (a + 32) : a) != ((b >= 'A') && (b <= 'Z') ? (b + 32) : b))
		{
			return false;
		}
	}
	return true;
}

//
// The file called name (case does not matter), NUL terminated, or NULL: not a zip, not in
// it, damaged, or stored in a way that is not handled (encrypted, zip64, a compression other
// than deflate). The sizes come from the central directory: a local header may not have them.
//
static u8 *zip_extract(const u8 *zip, size_t size, const char *name, size_t *out_size)
{
	// The end record is the last thing in the file, only an archive comment may follow it.
	if(size < 22)
	{
		return NULL;
	}
	size_t end = size - 22;
	for(size_t tries = 0; rd32(zip + end) != 0x06054B50; ++tries)
	{
		if((0 == end) || (tries >= 0xFFFF))
		{
			return NULL;
		}
		--end;
	}

	const u32 num_entries = rd16(zip + end + 10);
	size_t at = rd32(zip + end + 16);

	for(u32 e = 0; e < num_entries; ++e)
	{
		if((at > size) || ((size - at) < 46) || (rd32(zip + at) != 0x02014B50))
		{
			return NULL;
		}

		const u32 flags = rd16(zip + at + 8);
		const u32 method = rd16(zip + at + 10);
		const u32 crc = rd32(zip + at + 16);
		const u32 packed = rd32(zip + at + 20);
		const u32 unpacked = rd32(zip + at + 24);
		const u32 name_len = rd16(zip + at + 28);
		const size_t next = at + 46 + name_len + rd16(zip + at + 30) + rd16(zip + at + 32);
		const size_t local = rd32(zip + at + 42);

		if((next > size) || !name_is(zip + at + 46, name_len, name))
		{
			if(next > size)
			{
				return NULL;
			}
			at = next;
			continue;
		}

		if((flags & 1) || ((0 != method) && (8 != method)) || (0xFFFFFFFF == packed) || (0xFFFFFFFF == unpacked)
		|| (unpacked > 0x40000000) || (local > size) || ((size - local) < 30) || (rd32(zip + local) != 0x04034B50))
		{
			return NULL;
		}
		const size_t data = local + 30 + rd16(zip + local + 26) + rd16(zip + local + 28);
		if((data > size) || (packed > (size - data)))
		{
			return NULL;
		}

		u8 *out = malloc((size_t)unpacked + 1);
		if(!out)
		{
			return NULL;
		}
		if(0 == method)
		{
			if(packed != unpacked)
			{
				free(out);
				return NULL;
			}
			memcpy(out, zip + data, unpacked);
		}
		else if(!inflate(zip + data, packed, out, unpacked))
		{
			free(out);
			return NULL;
		}
		if(crc32(out, unpacked) != crc)
		{
			free(out);
			return NULL;
		}

		out[unpacked] = 0;
		*out_size = unpacked;
		return (u8 *)out;
	}
	return NULL;
}

// ---------------------------------------------------------------------------------------
// The movie.
// ---------------------------------------------------------------------------------------

// What a column of the input log drives: a bit of one of the three streams, or nothing.
enum { stream_none, stream_pad0, stream_pad1, stream_cmd };

typedef struct bk2_column
{
	u8 group;	// which '|' separated part of a frame line it is in
	u8 stream;
	u8 bit;
}
bk2_column_t;

#define BK2_MAX_COLUMNS 96

// The log key BizHawk writes for a NES with two standard pads, for a movie that has none.
static const char default_log_key[] =
	"#Power|Reset|#P1 Up|P1 Down|P1 Left|P1 Right|P1 Start|P1 Select|P1 B|P1 A|"
	"#P2 Up|P2 Down|P2 Left|P2 Right|P2 Start|P2 Select|P2 B|P2 A|";

static const char *line_end(const char *p)
{
	while(*p && (*p != '\n') && (*p != '\r'))
	{
		++p;
	}
	return p;
}

static const char *next_line(const char *eol)
{
	while((*eol == '\n') || (*eol == '\r'))
	{
		++eol;
	}
	return eol;
}

static bool text_is(const char *p, size_t len, const char *want)
{
	return (len == strlen(want)) && (0 == memcmp(p, want, len));
}

// Header "Key Value": true (and the value, up to the end of the line) if the line has that key.
static bool header_value(const char *line, const char *eol, const char *key, const char **value, size_t *value_len)
{
	const size_t klen = strlen(key);
	if(((size_t)(eol - line) <= klen) || (0 != memcmp(line, key, klen)) || (line[klen] != ' '))
	{
		return false;
	}
	*value = line + klen + 1;
	*value_len = (size_t)(eol - *value);
	return true;
}

static int hex_digit(char c)
{
	if((c >= '0') && (c <= '9')) return c - '0';
	if((c >= 'a') && (c <= 'f')) return c - 'a' + 10;
	if((c >= 'A') && (c <= 'F')) return c - 'A' + 10;
	return -1;
}

static bool header_is_true(const char *value, size_t len)
{
	return text_is(value, len, "True") || text_is(value, len, "true") || text_is(value, len, "1");
}

// Platform and ROM checks. Messages name what is wrong.
static bool check_header(const char *text)
{
	bool have_sha1 = false;
	bool rom_ok = false;

	for(const char *line = text; *line; )
	{
		const char *eol = line_end(line);
		const char *v;
		size_t len;

		if(header_value(line, eol, "Platform", &v, &len) && !text_is(v, len, "NES"))
		{
			pnes_errorf("BK2 is not a NES movie (Platform %.*s).\n", (int)len, v);
			return false;
		}
		if((header_value(line, eol, "StartsFromSavestate", &v, &len) || header_value(line, eol, "StartsFromSaveRam", &v, &len))
		&& header_is_true(v, len))
		{
			pnes_errorf("BK2 starts from a savestate or save RAM, only movies from power-on can be played.\n");
			return false;
		}
		if(header_value(line, eol, "SHA1", &v, &len) && (40 == len))
		{
			u8 want[20];
			bool valid = true;
			for(u32 i = 0; i < 20; ++i)
			{
				const int hi = hex_digit(v[i * 2]), lo = hex_digit(v[(i * 2) + 1]);
				valid = valid && (hi >= 0) && (lo >= 0);
				want[i] = (u8)((hi << 4) | lo);
			}
			if(valid)
			{
				have_sha1 = true;
				for(u32 i = 0; i < (sizeof(pnes->rom_sha1) / 20); ++i)
				{
					rom_ok = rom_ok || (0 == memcmp(want, pnes->rom_sha1 + (i * 20), 20));
				}
			}
		}

		line = next_line(eol);
	}

	if(!have_sha1)
	{
		pnes_warnf("BK2 has no (valid) SHA1 of its ROM.\n");
	}
	else if(!rom_ok)
	{
		pnes_errorf("BK2 ROM checksum does not match the loaded ROM.\n");
		return false;
	}
	return true;
}

// "P1 Up" and the like to a stream and bit. Anything else (other devices, FDS, ...) is ignored.
static void map_column(bk2_column_t *col, const char *name, size_t len)
{
	static const struct { const char *name; u8 bit; } buttons[] =
	{
		{ "A", 0 }, { "B", 1 }, { "Select", 2 }, { "Start", 3 }, { "Up", 4 }, { "Down", 5 }, { "Left", 6 }, { "Right", 7 }
	};

	col->stream = stream_none;
	col->bit = 0;

	if(text_is(name, len, "Reset") || text_is(name, len, "Power"))
	{
		col->stream = stream_cmd;
		col->bit = ('P' == name[0]) ? 1 : 0;
		return;
	}
	if((len > 3) && ('P' == name[0]) && (('1' == name[1]) || ('2' == name[1])) && (' ' == name[2]))
	{
		for(u32 i = 0; i < pnes_countof(buttons); ++i)
		{
			if(text_is(name + 3, len - 3, buttons[i].name))
			{
				col->stream = ('1' == name[1]) ? stream_pad0 : stream_pad1;
				col->bit = buttons[i].bit;
				return;
			}
		}
	}
}

// The columns of a log key ("#Power|Reset|#P1 Up|..."), in order. Returns how many.
static u32 parse_log_key(const char *key, const char *end, bk2_column_t *cols)
{
	u32 n = 0;
	int group = -1;

	for(const char *p = key; p < end; )
	{
		const char *bar = p;
		while((bar < end) && (*bar != '|'))
		{
			++bar;
		}
		if('#' == *p)
		{
			++group;
			++p;
		}
		if((bar > p) && (n < BK2_MAX_COLUMNS))
		{
			cols[n].group = (u8)((group < 0) ? 0 : group);
			map_column(cols + n, p, (size_t)(bar - p));
			++n;
		}
		p = (bar < end) ? (bar + 1) : end;
	}
	return n;
}

// One frame line ("|..|.......A|") into the three bytes of the frame.
static void parse_frame(const char *line, const char *eol, const bk2_column_t *cols, u32 num_cols, u8 out[4])
{
	const char *p = line + 1; // after the leading '|'
	u32 c = 0;

	for(u32 group = 0; (p < eol) && (c < num_cols); ++group)
	{
		const char *bar = p;
		while((bar < eol) && (*bar != '|'))
		{
			++bar;
		}

		for(; (c < num_cols) && (cols[c].group == group); ++c)
		{
			if(p >= bar)
			{
				continue; // the line has fewer columns than the key
			}

			// An axis is a number and a comma, a button a single character.
			const char *comma = p;
			while((comma < bar) && ((' ' == *comma) || ('-' == *comma) || ((*comma >= '0') && (*comma <= '9'))))
			{
				++comma;
			}
			if((comma < bar) && (',' == *comma))
			{
				p = comma + 1;
				continue;
			}

			if('.' != *p)
			{
				out[cols[c].stream] |= (u8)(1 << cols[c].bit);
			}
			++p;
		}

		p = (bar < eol) ? (bar + 1) : eol;
	}
}

pnes_recording_t *recording_parse_bk2(const u8 *zip, size_t size)
{
	pnes_recording_t *rec = NULL;
	u8 *pad0 = NULL, *pad1 = NULL, *cmd = NULL;
	bk2_column_t cols[BK2_MAX_COLUMNS];
	size_t header_size, log_size;

	char *header = (char *)zip_extract(zip, size, "Header.txt", &header_size);
	char *log = (char *)zip_extract(zip, size, "Input Log.txt", &log_size);
	if(!header || !log)
	{
		pnes_errorf("BK2 is damaged or has no Header.txt / Input Log.txt.\n");
		goto done;
	}
	if(!check_header(header))
	{
		goto done;
	}

	//
	// Pass 1: the log key and the number of frames.
	//
	u32 num_cols = parse_log_key(default_log_key, default_log_key + strlen(default_log_key), cols);
	u32 num_frames = BK2_LEAD_FRAMES;
	for(const char *line = log; *line; )
	{
		const char *eol = line_end(line);
		if('|' == *line)
		{
			++num_frames;
		}
		else if(((size_t)(eol - line) > 7) && (0 == memcmp(line, "LogKey:", 7)))
		{
			num_cols = parse_log_key(line + 7, eol, cols);
		}
		line = next_line(eol);
	}

	if(BK2_LEAD_FRAMES == num_frames)
	{
		pnes_errorf("BK2 has no input frames.\n");
		goto done;
	}

	bool has_pad[2] = { false, false };
	for(u32 c = 0; c < num_cols; ++c)
	{
		has_pad[0] = has_pad[0] || (stream_pad0 == cols[c].stream);
		has_pad[1] = has_pad[1] || (stream_pad1 == cols[c].stream);
	}

	//
	// Pass 2: the frames.
	//
	pad0 = malloc(num_frames);
	pad1 = malloc(num_frames);
	cmd = malloc(num_frames);
	if(!pad0 || !pad1 || !cmd)
	{
		pnes_errorf("Out of memory parsing BK2.\n");
		goto done;
	}

	memset(pad0, 0, BK2_LEAD_FRAMES);
	memset(pad1, 0, BK2_LEAD_FRAMES);
	memset(cmd, 0, BK2_LEAD_FRAMES);

	u32 f = BK2_LEAD_FRAMES;
	for(const char *line = log; *line && (f < num_frames); )
	{
		const char *eol = line_end(line);
		if('|' == *line)
		{
			u8 frame[4] = { 0, 0, 0, 0 }; // indexed by stream
			parse_frame(line, eol, cols, num_cols, frame);
			pad0[f] = frame[stream_pad0];
			pad1[f] = frame[stream_pad1];
			cmd[f] = frame[stream_cmd];
			++f;
		}
		line = next_line(eol);
	}

	rec = recording_build(pad0, pad1, cmd, num_frames, has_pad[0], has_pad[1]);

done:
	free(pad0);
	free(pad1);
	free(cmd);
	free(header);
	free(log);
	return rec;
}
