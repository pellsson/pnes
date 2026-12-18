#include "emu_view.h"
#include "text_field.h"

#include <ppu.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef PNES_LNX
#include <sys/time.h>
#include <unistd.h>

static u64 ev_get_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return ((u64)tv.tv_sec * 1000) + ((u64)tv.tv_usec / 1000);
}

#define ev_sleep_ms(ms) usleep((useconds_t)(ms) * 1000)

#elif defined(PNES_WIN)

__declspec(dllimport) u64 GetTickCount64(void);
__declspec(dllimport) void Sleep(uint32_t ms);

static u64 ev_get_ms(void)
{
	return GetTickCount64();
}

#define ev_sleep_ms(ms) Sleep((uint32_t)(ms))

#endif

#define BACK_WIDTH	PNES_NES_WIDTH
#define BACK_HEIGHT	PNES_NES_HEIGHT
#define DIFF_MAX_EDITS 2048
#define BOOKMARK_TITLE_MAX 79
#define BOOKMARK_NOTE_MAX 255

static void set_err(char *err, size_t err_size, const char *fmt, ...)
{
	if(!err || (0 == err_size))
	{
		return;
	}
	va_list args;
	va_start(args, fmt);
	vsnprintf(err, err_size, fmt, args);
	va_end(args);
}

static void on_frame(pnes_state_t *inst, void *context)
{
	pnes_render_frame(inst, (u32 *)context);
}

static u32 diff_frame(const emu_view_t *v, int i)
{
	const u32 f = v->diff_now->start[i] + v->diff_t;
	return (f < v->diff_now->end[i]) ? f : v->diff_now->end[i];
}

static void play_frame(emu_view_t *v, u8 pad, u8 pad2)
{
	if(v->diff_mode)
	{
		++v->diff_t;
	}
	for(int i = 0; i < v->num_consoles; ++i)
	{
		if(v->diff_mode && (v->consoles[i].session.frame >= diff_frame(v, i)))
		{
			continue;
		}
		pnes = v->consoles[i].inst;
		session_run_frame(&v->consoles[i].session, pad, pad2);
	}
	++v->nes_fps;
}

static u32 *movie_frames(const pnes_recording_t *rec)
{
	u32 *out = malloc(sizeof(*out) * ((size_t)rec->num_frames + 1));
	if(!out)
	{
		return NULL;
	}
	for(u32 f = 0; f < rec->num_frames; ++f)
	{
		u32 val = 0;
		for(int c = 0; c < 2; ++c)
		{
			const pnes_input_stream_t *st = rec->controllers[c];
			if(st && (f < st->num_input_frames))
			{
				val |= (u32)st->input_frame[f] << (8 * c);
			}
		}
		if(rec->commands && (f < rec->commands->num_input_frames))
		{
			val |= (u32)rec->commands->input_frame[f] << 16;
		}
		out[f] = val;
	}
	return out;
}

typedef struct diff_edit
{
	u32 a, b;
	bool insert;
}
diff_edit_t;

static void diff_add(emu_view_t *v, u32 a, u32 b, u32 a_end, u32 b_end, u32 merge)
{
	emu_diff_hunk_t *h = v->num_diffs ? (v->diffs + v->num_diffs - 1) : NULL;
	if(h && (a <= (h->to[0] + merge)))
	{
		h->to[0] = a_end;
		h->to[1] = b_end;
		return;
	}
	h = v->diffs + v->num_diffs++;
	h->from[0] = a;
	h->from[1] = b;
	h->to[0] = a_end;
	h->to[1] = b_end;
}

static bool find_diffs(emu_view_t *ev, const u32 *a, int n, const u32 *b, int m, u32 merge)
{
	const int max = DIFF_MAX_EDITS;
	const size_t width = ((size_t)max * 2) + 3;
	int *v = malloc(sizeof(*v) * width);
	int **rows = calloc((size_t)max + 1, sizeof(*rows));
	diff_edit_t *edits = malloc(sizeof(*edits) * (size_t)max);
	int x = 0, y = 0, last = -1;
	bool done = false;
	bool ok = true;

	if(!v || !rows || !edits || (NULL == (ev->diffs = calloc((size_t)max + 1, sizeof(*ev->diffs)))))
	{
		ok = false;
		goto cleanup;
	}
	for(size_t i = 0; i < width; ++i)
	{
		v[i] = -1;
	}
	#define V(k) v[(k) + max + 1]

	for(int d = 0; (d <= max) && !done; ++d)
	{
		for(int k = -d; (k <= d) && !done; k += 2)
		{
			if(d > 0)
			{
				const int xd = (k < d) ? V(k + 1) : -1;
				const int xr = (k > -d) ? V(k - 1) : -1;
				const bool down = (xd >= 0) && ((xd - k) <= m);
				const bool right = (xr >= 0) && (xr < n);
				if(down && (!right || (xr < xd)))
				{
					x = xd;
				}
				else if(right)
				{
					x = xr + 1;
				}
				else
				{
					V(k) = -1;
					continue;
				}
			}
			y = x - k;
			while((x < n) && (y < m) && (a[x] == b[y]))
			{
				++x;
				++y;
			}
			V(k) = x;
			done = (x >= n) && (y >= m);
		}

		if(NULL == (rows[d] = malloc(sizeof(int) * (((size_t)d * 2) + 1))))
		{
			ok = false;
			goto cleanup;
		}
		memcpy(rows[d], &V(-d), sizeof(int) * (((size_t)d * 2) + 1));
		last = d;
	}

	if(!done)
	{
		int best = -1;
		for(int k = -max; k <= max; k += 2)
		{
			const int xk = rows[max][k + max];
			if((xk >= 0) && ((xk + (xk - k)) > best))
			{
				best = xk + (xk - k);
				x = xk;
				y = xk - k;
			}
		}
	}
	{
		const int end_x = x, end_y = y;

		for(int d = last; d > 0; --d)
		{
			const int k = x - y;
			const int *prev = rows[d - 1];
			#define P(kk) ((((kk) < -(d - 1)) || ((kk) > (d - 1))) ? -1 : prev[(kk) + d - 1])
			const int xd = (k < d) ? P(k + 1) : -1;
			const int xr = (k > -d) ? P(k - 1) : -1;
			const bool down = (xd >= 0) && ((xd - k) <= m);
			const bool right = (xr >= 0) && (xr < n);
			#undef P
			if(down && (!right || (xr < xd)))
			{
				x = xd;
				y = xd - (k + 1);
				edits[d - 1] = (diff_edit_t){ (u32)x, (u32)y, true };
			}
			else
			{
				x = xr;
				y = xr - (k - 1);
				edits[d - 1] = (diff_edit_t){ (u32)x, (u32)y, false };
			}
		}
		#undef V

		ev->num_diffs = 0;
		for(int i = 0; i < last; ++i)
		{
			const diff_edit_t *e = edits + i;
			diff_add(ev, e->a, e->b, e->a + (e->insert ? 0 : 1), e->b + (e->insert ? 1 : 0), merge);
		}
		if(!done && ((end_x < n) || (end_y < m)))
		{
			diff_add(ev, (u32)end_x, (u32)end_y, (u32)n, (u32)m, merge);
		}
	}

cleanup:
	if(rows)
	{
		for(int d = 0; d <= last; ++d)
		{
			free(rows[d]);
		}
	}
	free(rows);
	free(edits);
	free(v);
	return ok;
}

static void diff_window(const emu_view_t *ev, const emu_diff_hunk_t *h, emu_diff_view_t *v)
{
	const u32 around = (u32)((ev->diff_seconds * 60.0) + 0.5);
	u32 back = around;
	for(int i = 0; i < 2; ++i)
	{
		if(h->from[i] < back)
		{
			back = h->from[i];
		}
	}
	for(int i = 0; i < 2; ++i)
	{
		const u32 frames = ev->consoles[i].rec->num_frames;
		v->start[i] = h->from[i] - back;
		v->end[i] = ((h->to[i] + around) < frames) ? (h->to[i] + around) : frames;
	}
}

static void diff_ending(const emu_view_t *ev, emu_diff_view_t *v)
{
	const u32 around = (u32)((ev->diff_seconds * 60.0) + 0.5);
	const u32 a = ev->consoles[0].rec->num_frames, b = ev->consoles[1].rec->num_frames;
	const u32 first = (a < b) ? a : b, last = (a < b) ? b : a;
	for(int i = 0; i < 2; ++i)
	{
		v->start[i] = (first > (2 * around)) ? (first - (2 * around)) : 0;
		v->end[i] = last + around;
	}
}

static bool diff_prepare(emu_view_t *ev, char *err, size_t err_size)
{
	const int count = ev->num_diffs + 1;
	int *order = malloc(sizeof(*order) * (size_t)count);

	if(!order || (NULL == (ev->diff_views = calloc((size_t)count, sizeof(*ev->diff_views)))))
	{
		free(order);
		set_err(err, err_size, "Out of memory");
		return false;
	}
	for(int k = 0; k < ev->num_diffs; ++k)
	{
		diff_window(ev, ev->diffs + k, ev->diff_views + k);
	}
	diff_ending(ev, ev->diff_views + ev->num_diffs);

	for(int i = 0; i < 2; ++i)
	{
		emu_console_t *c = ev->consoles + i;
		pnes = c->inst;

		for(int k = 0; k < count; ++k)
		{
			int at = k;
			for(; (at > 0) && (ev->diff_views[order[at - 1]].start[i] > ev->diff_views[k].start[i]); --at)
			{
				order[at] = order[at - 1];
			}
			order[at] = k;
		}

		pnes_set_end_of_frame_callback(NULL, NULL);
		for(int k = 0; k < count; ++k)
		{
			emu_diff_view_t *v = ev->diff_views + order[k];
			session_skip_to(&c->session, v->start[i] ? (v->start[i] - 1) : 0);
			if(!session_mark(&c->session, v->mark + i))
			{
				const int diff_num = order[k] + 1;
				free(order);
				set_err(err, err_size, "Out of memory for the state of diff %d", diff_num);
				return false;
			}
		}
		pnes_set_end_of_frame_callback(on_frame, c->back);
	}
	free(order);
	return true;
}

static void diff_back(emu_console_t *c, u32 frame)
{
	pnes = c->inst;
	if(!session_rewind(&c->session, frame))
	{
		pnes_fatal("Unable to go back to frame %u of %s\n", frame, c->name);
	}
	if(0 == frame)
	{
		memset(c->back, 0, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back));
	}
}

static void diff_rewind(emu_view_t *v, u32 frames)
{
	v->diff_t = (v->diff_t > frames) ? (v->diff_t - frames) : 0;
	for(int i = 0; i < 2; ++i)
	{
		if(v->consoles[i].session.frame > diff_frame(v, i))
		{
			diff_back(v->consoles + i, diff_frame(v, i));
		}
	}
}

static void diff_goto(emu_view_t *v, int at)
{
	v->diff_now = v->diff_views + at;
	v->diff_t = 0;
	for(int i = 0; i < 2; ++i)
	{
		emu_console_t *c = v->consoles + i;
		pnes = c->inst;
		if(!session_goto_mark(&c->session, v->diff_now->mark + i))
		{
			pnes_fatal("Unable to go to frame %u of %s\n", v->diff_now->start[i], c->name);
		}
		memset(c->back, 0, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back));
		session_skip_to(&c->session, v->diff_now->start[i]);
	}
}

static bool diff_played(const emu_view_t *v)
{
	for(int i = 0; i < 2; ++i)
	{
		if(v->consoles[i].session.frame < v->diff_now->end[i])
		{
			return false;
		}
	}
	return true;
}

// How far a stick is pushed before it is a button that is down.
#define STICK_DOWN	0.5f

static bool stick_pushed(int pad, s32 button, float at_least)
{
	const float v = GetGamepadAxisMovement(pad, (button - EMU_STICK) / 2);
	return (0 != ((button - EMU_STICK) & 1)) ? (v > at_least) : (v < -at_least);
}

static bool binding_down(const emu_binding_t *b)
{
	if(b->key && IsKeyDown(b->key))
	{
		return true;
	}
	if((0 == b->button) || !IsGamepadAvailable(b->pad))
	{
		return false;
	}
	return (b->button >= EMU_STICK) ? stick_pushed(b->pad, b->button, STICK_DOWN) : IsGamepadButtonDown(b->pad, b->button);
}

// What is down of what the keys and the controllers are bound to, and what of it was not a moment ago. Nothing
// is, while the keyboard is someone else's.
static void read_actions(emu_view_t *v, bool accept, bool down[EMU_ACTION_COUNT], bool pressed[EMU_ACTION_COUNT])
{
	for(int a = 0; a < EMU_ACTION_COUNT; ++a)
	{
		down[a] = accept && binding_down(emu_bindings + a);
		pressed[a] = down[a] && !v->held[a];
		v->held[a] = down[a];
	}
}

// The byte of a controller: its eight buttons are bound in the order of its bits.
static u8 pad_byte(const bool down[EMU_ACTION_COUNT], emu_action_t first)
{
	u8 pad = 0;
	for(int i = 0; i < 8; ++i)
	{
		pad |= (u8)(down[first + i] ? (1u << i) : 0);
	}
	return pad;
}

// A key that is bound is its binding's: it is not also what it is without one.
static bool key_is_bound(int key)
{
	for(int a = 0; a < EMU_ACTION_COUNT; ++a)
	{
		if(key == emu_bindings[a].key)
		{
			return true;
		}
	}
	return false;
}

bool emu_view_capture_binding(emu_binding_t *out)
{
	static bool pushed[EMU_GAMEPADS][EMU_STICK_END - EMU_STICK];
	emu_binding_t got = { 0, 0, 0 };

	// The first of what went down: a key before a button.
	for(int key = GetKeyPressed(); key; key = GetKeyPressed())
	{
		got.key = got.key ? got.key : key;
	}
	for(int pad = 0; pad < EMU_GAMEPADS; ++pad)
	{
		if(!IsGamepadAvailable(pad))
		{
			continue;
		}
		for(int button = GAMEPAD_BUTTON_LEFT_FACE_UP; button <= GAMEPAD_BUTTON_RIGHT_THUMB; ++button)
		{
			if(IsGamepadButtonPressed(pad, button) && (0 == got.key) && (0 == got.button))
			{
				got.pad = pad;
				got.button = button;
			}
		}
		// A stick is chosen by pushing it further than it takes to hold it: one that only leans chooses nothing.
		for(s32 way = EMU_STICK; way < EMU_STICK_END; ++way)
		{
			const bool is_pushed = stick_pushed(pad, way, 0.7f);
			if(is_pushed && !pushed[pad][way - EMU_STICK] && (0 == got.key) && (0 == got.button))
			{
				got.pad = pad;
				got.button = way;
			}
			pushed[pad][way - EMU_STICK] = is_pushed;
		}
	}
	if(!out || ((0 == got.key) && (0 == got.button)))
	{
		return false;
	}
	*out = got;
	return true;
}

static text_field_style_t name_style(const emu_view_t *v)
{
	const Font font = v->font_reg.texture.id ? v->font_reg : GetFontDefault();
	return (text_field_style_t){ font, 14.5f, WHITE, (Color){ 46, 84, 138, 255 }, (Color){ 125, 211, 252, 255 } };
}

// Something held goes on: once, then after a wait again and again.
static bool repeats(bool pressed, bool down, u64 now, u64 *next)
{
	if(pressed)
	{
		*next = now + 300;
		return true;
	}
	if(down && (now >= *next))
	{
		*next = now + 16;
		return true;
	}
	return false;
}

static void init_common(emu_view_t *v, int num_consoles, bool live, bool emulate)
{
	memset(v, 0, sizeof(*v));
	v->num_consoles = num_consoles;
	v->live = live;
	v->emulate = emulate;
	v->grid_cols = (num_consoles <= 3) ? num_consoles : 2;
	while((v->grid_cols * v->grid_cols) < num_consoles)
	{
		++v->grid_cols;
	}
	v->grid_rows = (num_consoles + v->grid_cols - 1) / v->grid_cols;
	v->slot = 1;
	v->next_fps = ev_get_ms();
	v->last_time_at = (double)v->next_fps;
}

bool emu_view_init_live(emu_view_t *v, const char *rom, bool emulate, const char *resume_path, s64 resume_at, char *err, size_t err_size)
{
	init_common(v, 1, true, emulate);
	if(NULL == (v->consoles = calloc(1, sizeof(*v->consoles))))
	{
		set_err(err, err_size, "Out of memory");
		return false;
	}

	emu_console_t *c = v->consoles;
	pnes = NULL;
	if(!pnes_initialize(NULL, NULL))
	{
		set_err(err, err_size, "Unable to initialize libpnes");
		emu_view_shutdown(v);
		return false;
	}
	c->inst = pnes;

	if(!pnes_load_rom(rom))
	{
		set_err(err, err_size, "Unable to load ROM: %s", rom);
		emu_view_shutdown(v);
		return false;
	}

	if(NULL == (c->back = calloc(BACK_WIDTH * BACK_HEIGHT, sizeof(*c->back))))
	{
		set_err(err, err_size, "Out of memory for framebuffer");
		emu_view_shutdown(v);
		return false;
	}
	pnes_set_end_of_frame_callback(on_frame, c->back);

	if(!emulate)
	{
		pnes_jit_set_exact_timing(true);
	}
	if(!session_init(&c->session, true, emulate))
	{
		set_err(err, err_size, "Unable to initialize session");
		emu_view_shutdown(v);
		return false;
	}
	c->session.can_rewind = true;

	if(resume_path && !session_resume(&c->session, resume_path, resume_at))
	{
		set_err(err, err_size, "Unable to resume from %s (a movie of this ROM)", resume_path);
		emu_view_shutdown(v);
		return false;
	}

	return true;
}

bool emu_view_init_replays(emu_view_t *v, const char *rom, const char *const *replays, int num_replays, bool emulate, bool repeat, bool diff_mode, double diff_seconds, bool *same_movies, char *err, size_t err_size)
{
	if(same_movies)
	{
		*same_movies = false;
	}
	init_common(v, num_replays, false, emulate);
	v->diff_mode = diff_mode;
	v->diff_seconds = diff_seconds;

	if(NULL == (v->consoles = calloc((size_t)num_replays, sizeof(*v->consoles))))
	{
		set_err(err, err_size, "Out of memory");
		return false;
	}

	for(int i = 0; i < num_replays; ++i)
	{
		emu_console_t *c = v->consoles + i;
		pnes = NULL;
		if(!pnes_initialize(NULL, NULL))
		{
			set_err(err, err_size, "Unable to initialize libpnes");
			emu_view_shutdown(v);
			return false;
		}
		c->inst = pnes;

		if(!pnes_load_rom(rom))
		{
			set_err(err, err_size, "Unable to load ROM: %s", rom);
			emu_view_shutdown(v);
			return false;
		}

		const char *path = replays[i];
		if(NULL == (c->rec = pnes_recording_load(path)))
		{
			set_err(err, err_size, "Unable to load replay: %s", path);
			emu_view_shutdown(v);
			return false;
		}

		c->name = path;
		for(const char *p = path; *p; ++p)
		{
			if(('/' == *p) || ('\\' == *p))
			{
				c->name = p + 1;
			}
		}

		pnes_jit_set_exact_timing(true);
		pnes_play_recording(c->rec);

		if(NULL == (c->back = calloc(BACK_WIDTH * BACK_HEIGHT, sizeof(*c->back))))
		{
			set_err(err, err_size, "Out of memory for framebuffer");
			emu_view_shutdown(v);
			return false;
		}
		pnes_set_end_of_frame_callback(on_frame, c->back);
	}

	if(repeat)
	{
		u32 longest = 0;
		for(int i = 0; i < num_replays; ++i)
		{
			if(v->consoles[i].rec->num_frames > longest)
			{
				longest = v->consoles[i].rec->num_frames;
			}
		}
		for(int i = 0; i < num_replays; ++i)
		{
			v->consoles[i].rec->num_frames = longest;
			v->consoles[i].rec->repeat = true;
		}
	}

	if(diff_mode)
	{
		const pnes_recording_t *ra = v->consoles[0].rec, *rb = v->consoles[1].rec;
		const u32 around = (u32)((diff_seconds * 60.0) + 0.5);
		u32 *a = movie_frames(ra), *b = movie_frames(rb);
		const bool ok = a && b && find_diffs(v, a, (int)ra->num_frames, b, (int)rb->num_frames, (around > 30) ? around : 30);
		free(a);
		free(b);
		if(!ok)
		{
			set_err(err, err_size, "Out of memory computing movie diff");
			emu_view_shutdown(v);
			return false;
		}
		if(0 == v->num_diffs)
		{
			printf("%s and %s are the same: %u frames\n", v->consoles[0].name, v->consoles[1].name, ra->num_frames);
			if(same_movies)
			{
				*same_movies = true;
			}
			emu_view_shutdown(v);
			return true;
		}
		printf("%d difference%s between %s (%u frames) and %s (%u frames):\n", v->num_diffs, (1 == v->num_diffs) ? "" : "s",
			v->consoles[0].name, ra->num_frames, v->consoles[1].name, rb->num_frames);
		for(int i = 0; i < v->num_diffs; ++i)
		{
			const emu_diff_hunk_t *h = v->diffs + i;
			printf("  #%d: frames %u-%u (%u) against frames %u-%u (%u)\n", i + 1, h->from[0], h->to[0], h->to[0] - h->from[0],
				h->from[1], h->to[1], h->to[1] - h->from[1]);
		}
		{
			const u32 first = (ra->num_frames < rb->num_frames) ? ra->num_frames : rb->num_frames;
			printf("  end: both from frame %u, not in step\n", (first > (2 * around)) ? (first - (2 * around)) : 0);
		}
		fflush(stdout);
	}

	for(int i = 0; i < num_replays; ++i)
	{
		pnes = v->consoles[i].inst;
		if(!session_init(&v->consoles[i].session, false, emulate))
		{
			set_err(err, err_size, "Out of memory for session %d", i);
			emu_view_shutdown(v);
			return false;
		}
		v->consoles[i].session.can_rewind = !repeat;
	}

	if(diff_mode)
	{
		if(!diff_prepare(v, err, err_size))
		{
			emu_view_shutdown(v);
			return false;
		}
		diff_goto(v, 0);
		v->diff_state = EMU_DIFF_WAIT;
		v->diff_at = 0;
	}

	return true;
}

void emu_view_set_fonts(emu_view_t *v, Font reg, Font bold)
{
	v->font_reg = reg;
	v->font_bold = bold;
	v->owns_fonts = false;
}

static bool ev_file_exists(const char *path)
{
	FILE *fp = fopen(path, "rb");
	if(fp)
	{
		fclose(fp);
		return true;
	}
	return false;
}

static void ev_load_default_fonts(emu_view_t *v)
{
	if(0 != v->font_reg.texture.id)
	{
		return;
	}
	static const char *const reg_paths[] = {
		"studio/assets/DejaVuSansMono.ttf",
		"../studio/assets/DejaVuSansMono.ttf"
	};
	static const char *const bold_paths[] = {
		"studio/assets/DejaVuSansMono-Bold.ttf",
		"../studio/assets/DejaVuSansMono-Bold.ttf"
	};
	for(size_t i = 0; i < (sizeof(reg_paths) / sizeof(reg_paths[0])); ++i)
	{
		if(ev_file_exists(reg_paths[i]))
		{
			v->font_reg = LoadFontEx(reg_paths[i], 20, NULL, 256);
			SetTextureFilter(v->font_reg.texture, TEXTURE_FILTER_BILINEAR);
			if(ev_file_exists(bold_paths[i]))
			{
				v->font_bold = LoadFontEx(bold_paths[i], 20, NULL, 256);
				SetTextureFilter(v->font_bold.texture, TEXTURE_FILTER_BILINEAR);
			}
			else
			{
				v->font_bold = v->font_reg;
			}
			v->owns_fonts = true;
			return;
		}
	}
	v->font_reg = GetFontDefault();
	v->font_bold = v->font_reg;
	v->owns_fonts = false;
}

void emu_view_init_textures(emu_view_t *v)
{
	ev_load_default_fonts(v);
	if(v->textures_ready)
	{
		return;
	}
	for(int i = 0; i < v->num_consoles; ++i)
	{
		const Image image = { (void *)v->consoles[i].back, BACK_WIDTH, BACK_HEIGHT, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
		v->consoles[i].texture = LoadTextureFromImage(image);
	}
	v->textures_ready = true;
}

bool emu_view_seek_replay(emu_view_t *v, u32 start_frame)
{
	if(!v || v->live || (v->num_consoles < 1))
	{
		return false;
	}
	emu_console_t *c = v->consoles;
	pnes = c->inst;
	const u32 target = (c->rec && (start_frame > c->rec->num_frames)) ? c->rec->num_frames : start_frame;

	pnes_set_end_of_frame_callback(NULL, NULL);
	session_skip_to(&c->session, target ? (target - 1) : 0);
	free(v->replay_mark.snap);
	memset(&v->replay_mark, 0, sizeof(v->replay_mark));
	v->has_replay_mark = session_mark(&c->session, &v->replay_mark);
	v->replay_start_frame = target;
	pnes_set_end_of_frame_callback(on_frame, c->back);

	if(target > 0)
	{
		memset(c->back, 0, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back));
		session_skip_to(&c->session, target);
	}
	return v->has_replay_mark;
}

bool emu_view_restart_replay(emu_view_t *v)
{
	if(!v || v->live || !v->has_replay_mark || (v->num_consoles < 1))
	{
		return false;
	}
	emu_console_t *c = v->consoles;
	pnes = c->inst;
	if(!session_goto_mark(&c->session, &v->replay_mark))
	{
		return false;
	}
	memset(c->back, 0, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back));
	session_skip_to(&c->session, v->replay_start_frame);
	v->paused = false;
	return true;
}

void emu_view_pause(emu_view_t *v)
{
	v->paused = true;
	v->lock = (input_lock_t){ 0 };
	v->lock2 = (input_lock_t){ 0 };
}

// A picture for a state that was loaded. Only a frame that runs draws one, so the frame after the state is run,
// with no button held, and taken back: the console (the one in `pnes`) is where the state is, and what is shown
// is a frame ahead.
static void show_loaded(const emu_view_t *v)
{
	pnes_snapshot_t *snap = pnes_snapshot_create();
	if(!snap)
	{
		return;
	}
	const u32 lag = pnes->lag_frames;
	const u32 replay_frame = pnes->replay_frame;

	pnes_snapshot_save(snap);
	pnes_set_input(0, 0);
	if(v->emulate)
	{
		pnes_emu_run_frame();
	}
	else
	{
		pnes_jit_run_frame();
	}
	pnes_snapshot_load(snap);
	pnes->lag_frames = lag;
	pnes->replay_frame = replay_frame;
	free(snap);
}

bool emu_view_save_state(emu_view_t *v, const char *path)
{
	if(!v->live || !v->consoles)
	{
		return false;
	}
	pnes = v->consoles[0].inst;
	return session_save_file(&v->consoles[0].session, path, NULL, NULL);
}

bool emu_view_load_state(emu_view_t *v, const char *path)
{
	if(!v->live || !v->consoles || v->naming)
	{
		return false;
	}
	emu_console_t *c = v->consoles;
	pnes = c->inst;

	const bool ok = session_load_file(&c->session, path);
	if(ok)
	{
		v->lock = (input_lock_t){ 0 };
		v->lock2 = (input_lock_t){ 0 };
		show_loaded(v);
		snprintf(v->message, sizeof(v->message), "Loaded: frame %u", c->session.frame);
	}
	else
	{
		snprintf(v->message, sizeof(v->message), "Not a save state of this game");
	}
	v->message_until = ev_get_ms() + 3000;
	return ok;
}

// A save state of the slots, made or gone to, and said.
static void use_slot(emu_view_t *v, int slot, bool save, u64 now)
{
	bool ok = true;
	v->message_until = now + 2000;
	if(v->diff_mode)
	{
		snprintf(v->message, sizeof(v->message), "No save states in a diff");
		return;
	}
	for(int i = 0; i < v->num_consoles; ++i)
	{
		pnes = v->consoles[i].inst;
		ok = (save ? session_save_slot(&v->consoles[i].session, slot) : session_load_slot(&v->consoles[i].session, slot)) && ok;
		if(ok && !save && v->live)
		{
			show_loaded(v);
		}
	}
	snprintf(v->message, sizeof(v->message), save ? (ok ? "Saved slot %d" : "Unable to save slot %d") : (ok ? "Loaded slot %d" : "Slot %d is empty"), slot);
}

void emu_view_update(emu_view_t *v, bool accept_input, bool own_sleep)
{
	const u64 now = ev_get_ms();
	const double frame_time = (1000.0 / 60.0);
	const bool shift = accept_input && (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT));
	bool down[EMU_ACTION_COUNT], pressed[EMU_ACTION_COUNT];
	read_actions(v, accept_input && !v->naming, down, pressed);
	const u8 held = v->live ? pad_byte(down, EMU_P1_A) : 0;
	const u8 held2 = v->live ? pad_byte(down, EMU_P2_A) : 0;
	bool do_step = false;
	bool rewinding = false;
	bool diff_space = false;

	v->last_bookmark_id = 0;

	if(accept_input && v->diff_mode && (IsKeyPressed(KEY_N) || IsKeyPressed(KEY_B)))
	{
		const int count = v->num_diffs + 1;
		if(IsKeyPressed(KEY_N))
		{
			v->diff_at = (v->diff_at >= count) ? 0 : ((v->diff_at + 1) % count);
		}
		else
		{
			v->diff_at = (v->diff_at >= count) ? (count - 1) : ((v->diff_at + count - 1) % count);
		}
		diff_goto(v, v->diff_at);
		v->diff_state = EMU_DIFF_WAIT;
		v->paused = false;
	}

	if(accept_input && v->diff_mode && (EMU_DIFF_PLAY != v->diff_state) && IsKeyPressed(KEY_SPACE))
	{
		if(EMU_DIFF_OVER == v->diff_state)
		{
			v->diff_at = 0;
			diff_goto(v, 0);
			v->diff_state = EMU_DIFF_WAIT;
		}
		else
		{
			v->diff_state = EMU_DIFF_PLAY;
			v->paused = false;
		}
		diff_space = true;
	}
	const bool diff_hold = v->diff_mode && (EMU_DIFF_PLAY != v->diff_state);

	v->name_input = accept_input;
	if(accept_input && v->naming)
	{
		const text_field_style_t st = name_style(v);
		v->name_wait = v->name_wait && binding_down(emu_bindings + EMU_BOOKMARK);
		if(IsKeyPressed(KEY_TAB))
		{
			v->name_field ^= 1;
		}
		// The key that asked for the bookmark types nothing for as long as it is held.
		while(v->name_wait && GetCharPressed())
		{
		}
		text_field_keys((0 == v->name_field) ? &v->name : &v->note, &st);

		if(IsKeyPressed(KEY_ENTER))
		{
			pnes = v->consoles[0].inst;
			const int id = session_bookmark_note(&v->consoles[0].session, v->name.text, v->note.text);
			if(id > 0)
			{
				snprintf(v->message, sizeof(v->message), "Bookmark %d at frame %u", id, v->consoles[0].session.frame);
				v->last_bookmark_id = id;
			}
			else
			{
				snprintf(v->message, sizeof(v->message), "Unable to write the bookmark");
			}
			v->message_until = now + 2000;
			v->naming = false;
		}
		else if(IsKeyPressed(KEY_ESCAPE))
		{
			v->naming = false;
		}
	}
	else if(accept_input)
	{
		if(pressed[EMU_PAUSE] && !diff_space && !diff_hold)
		{
			v->paused = !v->paused;
			v->lock = (input_lock_t){ 0 };
			v->lock2 = (input_lock_t){ 0 };
		}

		if((IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)) && IsKeyPressed(KEY_R))
		{
			if(v->live)
			{
				session_command(&v->consoles[0].session, shift ? SESSION_CMD_POWER : SESSION_CMD_RESET);
				snprintf(v->message, sizeof(v->message), "%s%s", shift ? "Power off, power on" : "Reset", v->paused ? ": with the next frame" : "");
			}
			else
			{
				snprintf(v->message, sizeof(v->message), "No reset in a movie");
			}
			v->message_until = now + 2000;
		}

		// F1 to F10 are the slots, each its own. What is bound to saving and loading is of the one used last.
		for(int slot = 1; slot <= SESSION_SLOTS; ++slot)
		{
			if(IsKeyPressed(KEY_F1 + slot - 1) && !key_is_bound(KEY_F1 + slot - 1))
			{
				v->slot = slot;
				use_slot(v, slot, shift, now);
			}
		}
		if(pressed[EMU_SAVE_STATE] || pressed[EMU_LOAD_STATE])
		{
			use_slot(v, v->slot, pressed[EMU_SAVE_STATE], now);
		}

		rewinding = !diff_hold && v->consoles[0].session.can_rewind && down[EMU_REWIND];
		if(!diff_hold && repeats(pressed[EMU_REWIND], down[EMU_REWIND], now, &v->rewind_next))
		{
			const u32 back = shift ? 60 : 1;
			for(int i = 0; !v->diff_mode && (i < v->num_consoles); ++i)
			{
				session_t *se = &v->consoles[i].session;
				pnes = v->consoles[i].inst;
				session_rewind(se, (se->frame > back) ? (se->frame - back) : 0);
			}
			if(v->diff_mode)
			{
				diff_rewind(v, back);
			}
		}

		if(v->paused)
		{
			if(v->live)
			{
				input_lock_poll(&v->lock, held);
				input_lock_poll(&v->lock2, held2);
				if(IsKeyPressed(KEY_ESCAPE))
				{
					input_lock_clear(&v->lock, held);
					input_lock_clear(&v->lock2, held2);
					if(v->consoles[0].session.pending_cmd)
					{
						session_command(&v->consoles[0].session, 0);
						v->message_until = 0;
					}
				}
			}
			do_step = repeats(pressed[EMU_STEP], down[EMU_STEP], now, &v->step_next);
		}

		if(v->live && pressed[EMU_BOOKMARK])
		{
			v->naming = true;
			v->name_wait = true;
			v->name_field = 0;
			text_edit_init(&v->name, BOOKMARK_TITLE_MAX, TEXT_EDIT_ASCII);
			text_edit_init(&v->note, BOOKMARK_NOTE_MAX, TEXT_EDIT_ASCII);
			while(GetCharPressed())
			{
			}
		}
	}

	u32 frames_to_run = 0;
	if(v->naming || rewinding || v->paused || diff_hold)
	{
		if(do_step && !v->naming && !rewinding && !diff_hold)
		{
			play_frame(v, input_lock_take(&v->lock), input_lock_take(&v->lock2));
		}
		v->last_time_at = (double)now;
		v->time_acc = 0.0;
		if(own_sleep)
		{
			ev_sleep_ms(1);
		}
	}
	else if(down[EMU_FAST_FORWARD])
	{
		do
		{
			play_frame(v, held, held2);
		}
		while((ev_get_ms() - now) < 12);
		v->last_time_at = (double)ev_get_ms();
		v->time_acc = 0.0;
	}
	else if(v->emulate && !v->ffwd)
	{
		v->time_acc += (double)now - v->last_time_at;
		v->last_time_at = (double)now;
		while(v->time_acc >= frame_time)
		{
			++frames_to_run;
			v->time_acc -= frame_time;
		}
		if(frames_to_run > 4)
		{
			frames_to_run = 4;
			v->time_acc = 0.0;
		}
		if((0 == frames_to_run) && own_sleep)
		{
			ev_sleep_ms(1);
		}
	}
	else
	{
		frames_to_run = 1;
	}

	for(u32 f = 0; f < frames_to_run; ++f)
	{
		play_frame(v, held, held2);
	}

	if(v->diff_mode && (EMU_DIFF_PLAY == v->diff_state) && diff_played(v))
	{
		if(++v->diff_at <= v->num_diffs)
		{
			diff_goto(v, v->diff_at);
			v->diff_state = EMU_DIFF_WAIT;
		}
		else
		{
			v->diff_state = EMU_DIFF_OVER;
		}
	}

	if(now > v->next_fps)
	{
		snprintf(v->fps_text, sizeof(v->fps_text), "FPS: %lld", (long long)v->nes_fps);
		v->nes_fps = 0;
		v->next_fps = now + 1000;
	}
}

void emu_view_draw(emu_view_t *v, Rectangle viewport, bool show_hud)
{
	const u64 now = ev_get_ms();
	const int hud_h = show_hud ? EMU_VIEW_HUD_H : 0;
	const float cell_w = viewport.width / (float)v->grid_cols;
	const float cell_h = viewport.height / (float)v->grid_rows;
	const float avail_h = (cell_h > (float)hud_h) ? (cell_h - (float)hud_h) : cell_h;

	float pic_w = cell_w;
	float pic_h = avail_h;
	if(1 == v->num_consoles)
	{
		const float sx = cell_w / (float)BACK_WIDTH;
		const float sy = avail_h / (float)BACK_HEIGHT;
		const float s = (sx < sy) ? sx : sy;
		pic_w = (float)BACK_WIDTH * s;
		pic_h = (float)BACK_HEIGHT * s;
	}

	const bool diff_hold = v->diff_mode && (EMU_DIFF_PLAY != v->diff_state);
	const bool rewinding = !diff_hold && v->consoles[0].session.can_rewind && v->held[EMU_REWIND];

	for(int ci = 0; ci < v->num_consoles; ++ci)
	{
		emu_console_t *c = v->consoles + ci;
		const pnes_state_t *s = c->inst;
		const int gx = ci % v->grid_cols;
		const int gy = ci / v->grid_cols;
		const float cx = viewport.x + ((float)gx * cell_w);
		const float cy = viewport.y + ((float)gy * cell_h);
		const float px = cx + ((cell_w - pic_w) * 0.5f);
		const float py = cy + ((avail_h - pic_h) * 0.5f);

		UpdateTexture(c->texture, c->back);

		DrawTexturePro(c->texture,
			(Rectangle){ 0.0f, 0.0f, (float)c->texture.width, (float)c->texture.height },
			(Rectangle){ px, py, pic_w, pic_h },
			(Vector2){ 0.0f, 0.0f },
			0.0f,
			WHITE);

		// Paused: said in the picture, where the eyes are.
		if(v->paused && !diff_hold)
		{
			const float u = (pic_h < 360.0f) ? 2.0f : 3.0f;
			DrawRectangleRec((Rectangle){ px + (4.0f * u), py + (4.0f * u), 13.0f * u, 13.0f * u }, (Color){ 13, 16, 23, 210 });
			DrawRectangleRec((Rectangle){ px + (8.0f * u), py + (7.0f * u), 2.0f * u, 7.0f * u }, WHITE);
			DrawRectangleRec((Rectangle){ px + (11.0f * u), py + (7.0f * u), 2.0f * u, 7.0f * u }, WHITE);
		}

		if(show_hud)
		{
			const float fs = 17.0f;
			const int lh = 22;
			const int hx = (int)cx + 12;
			const int hy = (int)(cy + avail_h) + 10;
			const Font f_reg = v->font_reg.texture.id ? v->font_reg : GetFontDefault();
			const Font f_bold = v->font_bold.texture.id ? v->font_bold : f_reg;
			char frame_text[64], lag_text[64], input_text[48], one[9], two[9];
			const char *lines[8];
			Color colors[8];
			int n = 0;

			if(v->num_consoles > 1)
			{
				const bool differs = 0 != memcmp(c->back, v->consoles[0].back, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back));
				lines[n] = c->name;
				colors[n++] = differs ? RED : WHITE;
			}

			snprintf(frame_text, sizeof(frame_text), "Frame: %u%s",
				v->live ? c->session.frame : s->replay_frame, rewinding ? "  REWIND" : (v->paused ? "  PAUSED" : ""));
			snprintf(lag_text, sizeof(lag_text), "Lag: %u", s->lag_frames);

			lines[n] = frame_text;
			colors[n++] = (rewinding || v->paused) ? (Color){ 243, 139, 168, 255 } : (Color){ 249, 226, 175, 255 };
			lines[n] = v->fps_text;
			colors[n++] = (Color){ 166, 227, 161, 255 };
			lines[n] = lag_text;
			colors[n++] = (Color){ 250, 179, 135, 255 };

			// The buttons of the frame, while paused those of the next one: the second controller's when it has any.
			const bool next = v->live && v->paused;
			const u8 cmd = next ? c->session.pending_cmd : 0;
			const u8 pad2 = next ? v->lock2.locked : s->pad_input_1;
			pnes_recording_buttons(one, next ? v->lock.locked : s->pad_input_0);
			pnes_recording_buttons(two, pad2);
			snprintf(input_text, sizeof(input_text), "%s%s%s%s%s", next ? "Next: " : "", one, pad2 ? "  2P " : "", pad2 ? two : "",
				(0 == cmd) ? "" : ((cmd & SESSION_CMD_POWER) ? " +POWER" : " +RESET"));
			lines[n] = input_text;
			colors[n++] = (Color){ 125, 211, 252, 255 };

			if(now < v->message_until)
			{
				lines[n] = v->message;
				colors[n++] = WHITE;
			}

			DrawRectangle((int)cx, (int)(cy + avail_h), (int)cell_w, hud_h, (Color){ 13, 16, 23, 255 });
			DrawLine((int)cx, (int)(cy + avail_h), (int)(cx + cell_w), (int)(cy + avail_h), (Color){ 54, 66, 90, 255 });
			BeginScissorMode((int)cx, (int)(cy + avail_h), (int)cell_w, hud_h);
			for(int i = 0; i < n; ++i)
			{
				DrawTextEx((0 == i) ? f_bold : f_reg, lines[i], (Vector2){ (float)hx, (float)(hy + (i * lh)) }, fs, 0.0f, colors[i]);
			}
			EndScissorMode();
		}
	}

	const Font f_reg = v->font_reg.texture.id ? v->font_reg : GetFontDefault();
	const Font f_bold = v->font_bold.texture.id ? v->font_bold : f_reg;

	if(diff_hold)
	{
		char title[64];
		const char *below = "Press space to play.";
		const int width = (int)viewport.width, height = 88;
		const int top = (int)viewport.y + (((int)avail_h - height) / 2), edge = 16;
		const int left = (int)viewport.x;
		Color tint = (Color){ 249, 226, 175, 255 };

		snprintf(title, sizeof(title), "Playing diff #%d", v->diff_at + 1);
		if(EMU_DIFF_OVER == v->diff_state)
		{
			snprintf(title, sizeof(title), "That was all.");
			below = "Press space to start over.";
		}
		else if(v->diff_at >= v->num_diffs)
		{
			snprintf(title, sizeof(title), "Playing the end");
			below = "Unsynchronized ending. Press space to play.";
			tint = (Color){ 166, 227, 161, 255 };
		}
		DrawRectangle(left, top, width, height, (Color){ 13, 16, 23, 240 });
		DrawRectangleLines(left, top, width, height, tint);
		const Vector2 tsz = MeasureTextEx(f_bold, title, 26.0f, 0.0f);
		const Vector2 bsz = MeasureTextEx(f_reg, below, 17.0f, 0.0f);
		const Vector2 nsz = MeasureTextEx(f_reg, "N: next", 15.0f, 0.0f);
		DrawTextEx(f_bold, title, (Vector2){ (float)left + (((float)width - tsz.x) * 0.5f), (float)(top + 12) }, 26.0f, 0.0f, WHITE);
		DrawTextEx(f_reg, below, (Vector2){ (float)left + (((float)width - bsz.x) * 0.5f), (float)(top + 52) }, 17.0f, 0.0f, tint);
		DrawTextEx(f_reg, "B: previous", (Vector2){ (float)(left + edge), (float)(top + ((height - 15) / 2)) }, 15.0f, 0.0f, GRAY);
		DrawTextEx(f_reg, "N: next", (Vector2){ (float)(left + width - edge) - nsz.x, (float)(top + ((height - 15) / 2)) }, 15.0f, 0.0f, GRAY);
	}

	if(v->naming)
	{
		char hdr[96];
		const text_field_style_t st = name_style(v);
		const int bh = 132;
		const int bx = (int)viewport.x + 8;
		const int bw = (int)viewport.width - 16;
		const int by = (int)(viewport.y + avail_h) - bh - 6;

		const Rectangle title_r = { (float)(bx + 164), (float)(by + 29), (float)(bw - 184), 24.0f };
		const Rectangle note_r = { (float)(bx + 164), (float)(by + 63), (float)(bw - 184), 32.0f };

		// A click in a field gives it the keyboard.
		if(v->name_input && text_field_mouse(&v->name, title_r, &st))
		{
			v->name_field = 0;
		}
		if(v->name_input && text_field_mouse(&v->note, note_r, &st))
		{
			v->name_field = 1;
		}
		snprintf(hdr, sizeof(hdr), "ADD BOOKMARK @ FRAME %u", v->consoles[0].session.frame);

		DrawRectangle(bx, by, bw, bh, (Color){ 13, 16, 23, 245 });
		DrawRectangleLines(bx, by, bw, bh, (Color){ 125, 211, 252, 255 });
		DrawTextEx(f_bold, hdr, (Vector2){ (float)(bx + 12), (float)(by + 8) }, 15.0f, 0.0f, (Color){ 249, 226, 175, 255 });

		// Field 0: Title
		const Color f0_col = (0 == v->name_field) ? (Color){ 125, 211, 252, 255 } : (Color){ 108, 122, 148, 255 };
		DrawTextEx(f_bold, "Title:", (Vector2){ (float)(bx + 12), (float)(by + 33) }, 14.5f, 0.0f, f0_col);
		DrawRectangle(bx + 158, by + 28, bw - 172, 26, (Color){ 21, 25, 35, 255 });
		DrawRectangleLines(bx + 158, by + 28, bw - 172, 26, f0_col);
		text_field_draw(&v->name, title_r, &st, 0 == v->name_field);

		// Field 1: Message for AI
		const Color f1_col = (1 == v->name_field) ? (Color){ 125, 211, 252, 255 } : (Color){ 108, 122, 148, 255 };
		DrawTextEx(f_bold, "Message for AI:", (Vector2){ (float)(bx + 12), (float)(by + 68) }, 14.5f, 0.0f, f1_col);
		DrawRectangle(bx + 158, by + 62, bw - 172, 34, (Color){ 21, 25, 35, 255 });
		DrawRectangleLines(bx + 158, by + 62, bw - 172, 34, f1_col);
		text_field_draw(&v->note, note_r, &st, 1 == v->name_field);

		DrawTextEx(f_reg, "Tab: switch field   Enter: save bookmark   Esc: cancel", (Vector2){ (float)(bx + 12), (float)(by + 106) }, 13.5f, 0.0f, (Color){ 148, 163, 184, 255 });
	}
}

void emu_view_shutdown(emu_view_t *v)
{
	if(!v)
	{
		return;
	}
	free(v->replay_mark.snap);
	if(v->owns_fonts)
	{
		if(v->font_bold.texture.id && (v->font_bold.texture.id != v->font_reg.texture.id))
		{
			UnloadFont(v->font_bold);
		}
		if(v->font_reg.texture.id)
		{
			UnloadFont(v->font_reg);
		}
	}
	if(v->diff_views)
	{
		const int count = v->num_diffs + 1;
		for(int k = 0; k < count; ++k)
		{
			free(v->diff_views[k].mark[0].snap);
			free(v->diff_views[k].mark[1].snap);
		}
		free(v->diff_views);
	}
	free(v->diffs);

	if(v->consoles)
	{
		for(int i = 0; i < v->num_consoles; ++i)
		{
			emu_console_t *c = v->consoles + i;
			if(v->textures_ready && c->texture.id)
			{
				UnloadTexture(c->texture);
			}
			session_free(&c->session);
			if(c->rec)
			{
				pnes_recording_free(c->rec);
			}
			free(c->back);
			if(c->inst)
			{
				pnes = c->inst;
				pnes_shutdown();
			}
		}
		free(v->consoles);
	}
	memset(v, 0, sizeof(*v));
}
