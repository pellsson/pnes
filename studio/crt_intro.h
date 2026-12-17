#ifndef __STUDIO_CRT_INTRO_H_DEF__
#define __STUDIO_CRT_INTRO_H_DEF__

#include <raylib.h>
#include <types.h>

#include <stdbool.h>

typedef struct crt_intro
{
	Shader shader;
	RenderTexture2D rt;
	int loc_time;
	int loc_res;
	int rt_w;
	int rt_h;
	u64 start_ms;
	float cur_time;
	bool active;
	bool has_shader;
	bool has_rt;
}
crt_intro_t;

void crt_intro_init(crt_intro_t *c, int width, int height);
bool crt_intro_begin(crt_intro_t *c);
void crt_intro_end(crt_intro_t *c);
void crt_intro_shutdown(crt_intro_t *c);

#endif
