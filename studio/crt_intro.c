#include "crt_intro.h"

#include "plat.h"

#include <string.h>

#define CRT_INTRO_DURATION_SEC 1.10f

static const char k_crt_frag_330[] =
	"#version 330\n"
	"in vec2 fragTexCoord;\n"
	"in vec4 fragColor;\n"
	"uniform sampler2D texture0;\n"
	"uniform vec4 colDiffuse;\n"
	"uniform float u_time;\n"
	"uniform vec2 u_resolution;\n"
	"out vec4 finalColor;\n"
	"\n"
	"float hash11(float p)\n"
	"{\n"
	"\tp = fract(p * 0.1031);\n"
	"\tp *= p + 33.33;\n"
	"\tp *= p + p;\n"
	"\treturn fract(p);\n"
	"}\n"
	"\n"
	"float hash21(vec2 p)\n"
	"{\n"
	"\tvec3 p3 = fract(vec3(p.xyx) * 0.1031);\n"
	"\tp3 += dot(p3, p3.yzx + 33.33);\n"
	"\treturn fract((p3.x + p3.y) * p3.z);\n"
	"}\n"
	"\n"
	"void main()\n"
	"{\n"
	"\tfloat t = max(u_time, 0.0);\n"
	"\tvec2 uv = fragTexCoord;\n"
	"\tvec2 p = uv - 0.5;\n"
	"\n"
	"\tfloat fade = 1.0 - smoothstep(0.45, 1.02, t);\n"
	"\tfloat glitch_fade = 1.0 - smoothstep(0.30, 0.80, t);\n"
	"\n"
	"\tfloat hx_t = clamp((t - 0.03) / 0.17, 0.0, 1.0);\n"
	"\tfloat hx_inv = 1.0 - hx_t;\n"
	"\tfloat hx = mix(0.010, 1.0, 1.0 - hx_inv * hx_inv * hx_inv);\n"
	"\n"
	"\tfloat hy_t = clamp((t - 0.18) / 0.26, 0.0, 1.0);\n"
	"\tfloat hy_inv = 1.0 - hy_t;\n"
	"\tfloat hy_ease = 1.0 - hy_inv * hy_inv * hy_inv * hy_inv;\n"
	"\tfloat hy_bump = sin(hy_t * 3.14159265) * 0.022 * (1.0 - hy_t);\n"
	"\tfloat hy = clamp(mix(0.007, 1.0, hy_ease) + hy_bump, 0.007, 1.02);\n"
	"\n"
	"\tfloat r2 = dot(p, p);\n"
	"\tvec2 cp = p * (1.0 + 0.055 * fade * r2);\n"
	"\tvec2 beam_p = vec2(cp.x / hx, cp.y / hy);\n"
	"\tvec2 src_uv = beam_p + 0.5;\n"
	"\n"
	"\tfloat roll1_d = abs(fract(uv.y - t * 0.52) - 0.5);\n"
	"\tfloat wide1 = 1.0 - smoothstep(0.0, 0.14, roll1_d);\n"
	"\n"
	"\tfloat roll2_d = abs(fract(uv.y + t * 1.18 + 0.37) - 0.5);\n"
	"\tfloat roll2_pulse = 0.55 + 0.45 * hash11(floor(t * 28.0) + 11.0);\n"
	"\tfloat wide2 = (1.0 - smoothstep(0.0, 0.065, roll2_d)) * roll2_pulse;\n"
	"\n"
	"\tfloat burst_tick = floor(t * 20.0);\n"
	"\tfloat burst_rnd = hash11(burst_tick * 1.37 + 3.1);\n"
	"\tfloat burst_on = step(0.56, burst_rnd);\n"
	"\tfloat burst_y = hash11(burst_tick * 7.13 + 0.5);\n"
	"\tfloat burst_h = mix(0.025, 0.095, hash11(burst_tick * 3.91 + 9.2));\n"
	"\tfloat wide3 = burst_on * (1.0 - smoothstep(0.0, burst_h, abs(uv.y - burst_y)));\n"
	"\n"
	"\tfloat wide_band = (wide1 * 0.45 + wide2 * 0.55 + wide3 * 0.90) * fade;\n"
	"\n"
	"\tfloat slice_y = floor(uv.y * 44.0);\n"
	"\tfloat slice_t = floor(t * 22.0);\n"
	"\tfloat slice_r = hash21(vec2(slice_y, slice_t));\n"
	"\tfloat slice_thr = mix(0.975, 0.87, glitch_fade);\n"
	"\tfloat slice_on = step(slice_thr, slice_r);\n"
	"\tfloat slice_dx = slice_on * (hash21(vec2(slice_y + 17.0, slice_t)) - 0.5) * 0.032 * glitch_fade;\n"
	"\n"
	"\tfloat band_dx = (wide3 * (hash11(burst_tick * 5.7) - 0.5) * 0.014 + wide2 * 0.0022 * sin(t * 53.0)) * fade;\n"
	"\tfloat total_dx = slice_dx + band_dx;\n"
	"\n"
	"\tvec2 samp_uv = vec2(src_uv.x + total_dx, src_uv.y);\n"
	"\n"
	"\tvec2 edge = abs(beam_p);\n"
	"\tfloat edge_soft = mix(0.0, 0.008, max(fade, 1.0 - min(hy, 1.0)));\n"
	"\tfloat in_x = 1.0 - smoothstep(0.500, 0.500 + max(edge_soft, 0.0001), edge.x);\n"
	"\tfloat in_y = 1.0 - smoothstep(0.500, 0.500 + max(edge_soft, 0.0001), edge.y);\n"
	"\tfloat mask = in_x * in_y;\n"
	"\n"
	"\tfloat chroma = 0.0020 * fade + abs(total_dx) * 0.55;\n"
	"\tvec3 col;\n"
	"\tcol.r = texture(texture0, vec2(samp_uv.x + chroma, samp_uv.y)).r;\n"
	"\tcol.g = texture(texture0, samp_uv).g;\n"
	"\tcol.b = texture(texture0, vec2(samp_uv.x - chroma, samp_uv.y)).b;\n"
	"\n"
	"\tfloat scan = 0.5 + 0.5 * sin(uv.y * u_resolution.y * 3.14159265);\n"
	"\tcol *= 1.0 - fade * 0.24 * scan;\n"
	"\n"
	"\tcol += vec3(0.11, 0.15, 0.18) * wide_band;\n"
	"\tcol *= 1.0 + 0.16 * wide_band;\n"
	"\n"
	"\tfloat flick = sin(t * 97.0) * 0.5 + (hash11(floor(t * 36.0) + 2.0) - 0.5);\n"
	"\tcol *= 1.0 + fade * 0.048 * flick;\n"
	"\tfloat grain = (hash21(uv * u_resolution + fract(t) * 197.0) - 0.5) * 0.042 * fade;\n"
	"\tcol += vec3(grain);\n"
	"\n"
	"\tfloat vig = 1.0 - fade * 0.26 * smoothstep(0.32, 0.92, length(p * vec2(1.08, 1.0)));\n"
	"\tcol *= vig;\n"
	"\n"
	"\tfloat flash = (1.0 - smoothstep(0.16, 0.62, t)) * smoothstep(0.01, 0.10, t);\n"
	"\tcol += vec3(0.42, 0.54, 0.60) * flash;\n"
	"\n"
	"\tvec3 glass = vec3(0.008, 0.012, 0.016) * fade;\n"
	"\tvec3 out_col = mix(glass, col, mask);\n"
	"\n"
	"\tfloat dot_env = (1.0 - smoothstep(0.06, 0.24, t)) * (0.35 + 0.65 * smoothstep(0.0, 0.025, t));\n"
	"\tfloat aspect = u_resolution.x / max(u_resolution.y, 1.0);\n"
	"\tfloat dot_dist = length(p * vec2(aspect, 1.0));\n"
	"\tfloat dot_glow = exp(-dot_dist * 26.0) * dot_env * 1.65;\n"
	"\n"
	"\tfloat line_env = (1.0 - smoothstep(0.18, 0.38, t)) * smoothstep(0.03, 0.12, t);\n"
	"\tfloat line_x = 1.0 - smoothstep(hx * 0.48, hx * 0.54 + 0.01, abs(p.x));\n"
	"\tfloat line_glow = exp(-abs(p.y) * 90.0) * line_x * line_env * 1.35;\n"
	"\n"
	"\tout_col += vec3(0.75, 0.95, 1.0) * (dot_glow + line_glow);\n"
	"\tfinalColor = vec4(clamp(out_col, 0.0, 1.0), 1.0);\n"
	"}\n";

static bool crt_intro_alloc_rt(crt_intro_t *c, int width, int height)
{
	if((width <= 0) || (height <= 0))
	{
		return false;
	}
	if(c->has_rt)
	{
		UnloadRenderTexture(c->rt);
		c->has_rt = false;
	}
	c->rt = LoadRenderTexture(width, height);
	if((0 == c->rt.id) || (0 == c->rt.texture.id))
	{
		return false;
	}
	SetTextureFilter(c->rt.texture, TEXTURE_FILTER_BILINEAR);
	SetTextureWrap(c->rt.texture, TEXTURE_WRAP_CLAMP);
	c->rt_w = width;
	c->rt_h = height;
	c->has_rt = true;
	return true;
}

void crt_intro_init(crt_intro_t *c, int width, int height)
{
	memset(c, 0, sizeof(*c));
	c->loc_time = -1;
	c->loc_res = -1;

	c->shader = LoadShaderFromMemory(NULL, k_crt_frag_330);
	if((0 == c->shader.id) || (NULL == c->shader.locs))
	{
		return;
	}
	c->has_shader = true;

	c->loc_time = GetShaderLocation(c->shader, "u_time");
	c->loc_res = GetShaderLocation(c->shader, "u_resolution");
	if(c->loc_time < 0)
	{
		crt_intro_shutdown(c);
		return;
	}

	if(!crt_intro_alloc_rt(c, width, height))
	{
		crt_intro_shutdown(c);
		return;
	}

	c->active = true;
}

bool crt_intro_begin(crt_intro_t *c)
{
	if(!c->active)
	{
		return false;
	}

	const u64 now = plat_get_ms();
	if(0 == c->start_ms)
	{
		c->start_ms = now;
	}

	const float elapsed = (now >= c->start_ms) ? ((float)(now - c->start_ms) * 0.001f) : 0.0f;
	if(elapsed >= CRT_INTRO_DURATION_SEC)
	{
		crt_intro_shutdown(c);
		return false;
	}

	// The texture has the pixels of the display, which on a scaled one are more than the layout has.
	const int sw = GetRenderWidth();
	const int sh = GetRenderHeight();
	if((sw <= 0) || (sh <= 0))
	{
		return false;
	}
	if((sw != c->rt_w) || (sh != c->rt_h))
	{
		if(!crt_intro_alloc_rt(c, sw, sh))
		{
			crt_intro_shutdown(c);
			return false;
		}
	}

	c->cur_time = elapsed;
	BeginTextureMode(c->rt);
	// A texture is drawn to without the scale of the display. A camera that changes nothing brings it back.
	BeginMode2D((Camera2D){ { 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 1.0f });
	return true;
}

void crt_intro_end(crt_intro_t *c)
{
	EndMode2D();
	EndTextureMode();

	const float res[2] = { (float)GetScreenWidth(), (float)GetScreenHeight() };
	if(c->loc_time >= 0)
	{
		SetShaderValue(c->shader, c->loc_time, &c->cur_time, SHADER_UNIFORM_FLOAT);
	}
	if(c->loc_res >= 0)
	{
		SetShaderValue(c->shader, c->loc_res, res, SHADER_UNIFORM_VEC2);
	}

	const Rectangle src = { 0.0f, 0.0f, (float)c->rt.texture.width, -(float)c->rt.texture.height };

	BeginDrawing();
	ClearBackground(BLACK);
	BeginShaderMode(c->shader);
	DrawTexturePro(c->rt.texture, src, (Rectangle){ 0.0f, 0.0f, res[0], res[1] }, (Vector2){ 0.0f, 0.0f }, 0.0f, WHITE);
	EndShaderMode();
	EndDrawing();
}

void crt_intro_shutdown(crt_intro_t *c)
{
	if(c->has_rt)
	{
		UnloadRenderTexture(c->rt);
		c->has_rt = false;
	}
	if(c->has_shader)
	{
		UnloadShader(c->shader);
		c->has_shader = false;
	}
	c->active = false;
	c->rt_w = 0;
	c->rt_h = 0;
}
