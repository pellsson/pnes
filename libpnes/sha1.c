#include "sha1.h"

#include <string.h>

//
// SHA-1 (FIPS 180-1), only used to tell which ROM a BizHawk movie was made for.
//

typedef struct sha1_ctx
{
	u32 h[5];
	u8 block[64];
	u32 used;	// bytes waiting in block
	u64 size;	// bytes hashed so far
}
sha1_ctx_t;

static u32 rol(u32 v, u32 n)
{
	return (v << n) | (v >> (32 - n));
}

static void sha1_block(u32 h[5], const u8 *p)
{
	u32 w[80];
	u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];

	for(u32 i = 0; i < 16; ++i)
	{
		w[i] = ((u32)p[i * 4] << 24) | ((u32)p[(i * 4) + 1] << 16) | ((u32)p[(i * 4) + 2] << 8) | (u32)p[(i * 4) + 3];
	}
	for(u32 i = 16; i < 80; ++i)
	{
		w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	}

	for(u32 i = 0; i < 80; ++i)
	{
		u32 f, k;
		if(i < 20)
		{
			f = (b & c) | (~b & d);
			k = 0x5A827999;
		}
		else if(i < 40)
		{
			f = b ^ c ^ d;
			k = 0x6ED9EBA1;
		}
		else if(i < 60)
		{
			f = (b & c) | (b & d) | (c & d);
			k = 0x8F1BBCDC;
		}
		else
		{
			f = b ^ c ^ d;
			k = 0xCA62C1D6;
		}

		const u32 t = rol(a, 5) + f + e + k + w[i];
		e = d;
		d = c;
		c = rol(b, 30);
		b = a;
		a = t;
	}

	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
}

static void sha1_update(sha1_ctx_t *ctx, const u8 *p, size_t n)
{
	ctx->size += n;
	while(n)
	{
		size_t take = sizeof(ctx->block) - ctx->used;
		if(take > n)
		{
			take = n;
		}
		memcpy(ctx->block + ctx->used, p, take);
		ctx->used += (u32)take;
		p += take;
		n -= take;

		if(sizeof(ctx->block) == ctx->used)
		{
			sha1_block(ctx->h, ctx->block);
			ctx->used = 0;
		}
	}
}

void sha1(const void *head, size_t head_size, const void *data, size_t size, u8 out[20])
{
	sha1_ctx_t ctx = { { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 }, { 0 }, 0, 0 };
	static const u8 pad[64] = { 0x80 };
	u8 bits[8];

	sha1_update(&ctx, head, head_size);
	sha1_update(&ctx, data, size);

	// 0x80, zeros up to 56 mod 64, then the message length in bits, big endian.
	const u64 length = ctx.size * 8;
	for(u32 i = 0; i < 8; ++i)
	{
		bits[i] = (u8)(length >> (56 - (i * 8)));
	}
	sha1_update(&ctx, pad, (ctx.used < 56) ? (56 - ctx.used) : (120 - ctx.used));
	sha1_update(&ctx, bits, sizeof(bits));

	for(u32 i = 0; i < 5; ++i)
	{
		out[i * 4] = (u8)(ctx.h[i] >> 24);
		out[(i * 4) + 1] = (u8)(ctx.h[i] >> 16);
		out[(i * 4) + 2] = (u8)(ctx.h[i] >> 8);
		out[(i * 4) + 3] = (u8)ctx.h[i];
	}
}
