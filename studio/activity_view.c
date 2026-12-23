#include "activity_view.h"
#include "plat.h"
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// How many pictures are held as textures when not all of them are in sight.
#define THUMBS_LOADED_MAX	64

// What a text in a box is scrolled by: which kind of box it is.
#define BOX_SUMMARY	1
#define BOX_FINDING	2
#define BOX_UPDATE	3
#define BOX_POPUP	4
#define BOX_REPLAY	5
// How high a text is shown in a card before it is scrolled inside it, and the room its bar takes beside it.
#define BOX_TEXT_MAX_H	230.0f
#define BOX_BAR_W		10.0f

static void unload_thumbs(activity_view_t *av)
{
	for(int i = 0; i < av->num_thumbs; ++i)
	{
		if(av->thumbs[i].loaded)
		{
			UnloadTexture(av->thumbs[i].tex);
		}
	}
	av->num_thumbs = 0;
	av->loaded_thumbs = 0;
}

static const char *text_of(const char *text)
{
	return text ? text : "";
}

// A text of its own, in place of the one that was there.
static void set_text(char **to, const char *text)
{
	const size_t size = strlen(text_of(text)) + 1;
	char *copy = (char *)malloc(size);
	if(!copy)
	{
		abort();
	}
	memcpy(copy, text_of(text), size);
	free(*to);
	*to = copy;
}

// How long before and after a difference the two movies are played.
#define DIFF_SECONDS	2.0

// On a thread: both movies are loaded, and for their differences run to every place they differ at.
static void prepare_diff(void *arg)
{
	activity_view_t *av = (activity_view_t *)arg;
	const char *movies[2] = { av->diff_made_old, av->diff_made_new };
	av->diff_same = false;
	av->diff_ok = emu_view_init_replays(&av->diff_emu, av->diff_rom, movies, 2, true, false, !av->diff_made_whole, DIFF_SECONDS, &av->diff_same, av->diff_err, sizeof(av->diff_err));
}

// Whether what the thread makes, or made, is what is asked for.
static bool diff_is_asked(const activity_view_t *av)
{
	return (av->diff_made_whole == av->diff_whole) && (0 == strcmp(av->diff_made_old, av->diff_old)) && (0 == strcmp(av->diff_made_new, av->diff_new));
}

static void start_diff(activity_view_t *av)
{
	av->diff_made_whole = av->diff_whole;
	snprintf(av->diff_made_old, sizeof(av->diff_made_old), "%s", av->diff_old);
	snprintf(av->diff_made_new, sizeof(av->diff_made_new), "%s", av->diff_new);
	av->diff_err[0] = 0;
	if(NULL == (av->diff_task = plat_task_start(prepare_diff, av)))
	{
		snprintf(av->replay_err, sizeof(av->replay_err), "Unable to start going through the movies.");
		av->diff_open = false;
	}
}

// What the thread made is taken: to be played, or dropped when no one is waiting for it any more.
static void settle_diff(activity_view_t *av)
{
	if(!av->diff_task || !plat_task_done(av->diff_task))
	{
		return;
	}
	av->diff_task = NULL;
	av->diff_ready = av->diff_ok && !av->diff_same;
	// Something else was asked for while it was being made: that is made now.
	if(av->diff_open && !diff_is_asked(av))
	{
		if(av->diff_ready)
		{
			emu_view_shutdown(&av->diff_emu);
			av->diff_ready = false;
		}
		start_diff(av);
		return;
	}
	if(!av->diff_ok)
	{
		snprintf(av->replay_err, sizeof(av->replay_err), "Unable to play the movies side by side: %.180s", av->diff_err);
		av->diff_open = false;
	}
	if(av->diff_ready && !av->diff_open)
	{
		emu_view_shutdown(&av->diff_emu);
		av->diff_ready = false;
	}
}

// Closed: at once when it is there to be closed. One that is still being made is left to be, and dropped when it is.
static void close_diff(activity_view_t *av)
{
	av->diff_open = false;
	if(av->diff_ready)
	{
		emu_view_shutdown(&av->diff_emu);
		av->diff_ready = false;
	}
}

static void stop_replay(activity_view_t *av)
{
	if(av->replay_open)
	{
		emu_view_shutdown(&av->replay_emu);
		av->replay_open = false;
	}
}

// Everything that plays is ended, and what is being made is waited for: nothing of it is left behind.
static void stop_all(activity_view_t *av)
{
	stop_replay(av);
	if(av->diff_task)
	{
		plat_task_join(av->diff_task);
		av->diff_task = NULL;
		av->diff_ready = av->diff_ok && !av->diff_same;
	}
	close_diff(av);
}

bool activity_view_busy(const activity_view_t *av)
{
	return NULL != av->diff_task;
}

void activity_view_init(activity_view_t *av, const char *dir)
{
	memset(av, 0, sizeof(*av));
	activity_data_init(&av->data, dir);
	av->active_pane = 1;
}

void activity_view_reset(activity_view_t *av)
{
	stop_all(av);
	unload_thumbs(av);
	activity_data_reset_files(&av->data);
	av->findings_scroll = 0.0f;
	av->findings_max_scroll = 0.0f;
	av->progress_scroll = 0.0f;
	av->progress_max_scroll = 0.0f;
	av->active_pane = 1;
	av->sb_drag_pane = 0;
	av->img_popup_open = false;
	av->dir_shown = false;
	av->replay_err[0] = 0;
	av->num_folds = 0;
	av->box_kind = 0;
	av->hov_kind = 0;
}

void activity_view_shutdown(activity_view_t *av)
{
	stop_all(av);
	unload_thumbs(av);
	activity_data_free(&av->data);
	free(av->thumbs);
	free(av->fold_ids);
	free(av->fold_shut);
	free(av->img_popup_title);
	free(av->img_popup_text);
	free(av->replay_title);
	free(av->replay_desc);
	av->thumbs = NULL;
	av->cap_thumbs = 0;
	av->fold_ids = NULL;
	av->fold_shut = NULL;
	av->num_folds = 0;
	av->cap_folds = 0;
	av->img_popup_title = NULL;
	av->img_popup_text = NULL;
	av->replay_title = NULL;
	av->replay_desc = NULL;
	av->img_popup_open = false;
}

void activity_view_poll(activity_view_t *av)
{
	activity_data_poll(&av->data);
	settle_diff(av);
}

// The picture at a path: which of the pictures it is, from 1, and -1 when there is no such file.
static int find_thumb(activity_view_t *av, const char *path)
{
	u32 hash = 2166136261u;
	if(!path || !*path)
	{
		return -1;
	}
	for(const char *p = path; *p; ++p)
	{
		hash = (hash ^ (unsigned char)*p) * 16777619u;
	}
	for(int i = 0; i < av->num_thumbs; ++i)
	{
		if((av->thumbs[i].hash == hash) && (0 == strcmp(av->thumbs[i].path, path)))
		{
			return i + 1;
		}
	}
	if(!plat_file_exists(path))
	{
		return -1;
	}
	if(av->num_thumbs == av->cap_thumbs)
	{
		av->cap_thumbs = av->cap_thumbs ? (av->cap_thumbs * 2) : 64;
		av->thumbs = (activity_thumb_t *)realloc(av->thumbs, (size_t)av->cap_thumbs * sizeof(*av->thumbs));
		if(!av->thumbs)
		{
			abort();
		}
	}
	activity_thumb_t *th = av->thumbs + av->num_thumbs++;
	memset(th, 0, sizeof(*th));
	snprintf(th->path, sizeof(th->path), "%s", path);
	th->hash = hash;
	return av->num_thumbs;
}

// The same, looked for once: *thumb is 0 until it was.
static int item_thumb(activity_view_t *av, const char *path, int *thumb)
{
	if(0 == *thumb)
	{
		*thumb = find_thumb(av, path);
	}
	return *thumb;
}

// Whether there is a picture to leave room for: one that could not be loaded is none.
static bool thumb_there(const activity_view_t *av, int thumb)
{
	return (thumb > 0) && !av->thumbs[thumb - 1].bad;
}

// Its texture, to draw it now: loaded if it is not, and NULL if it cannot be. Where many are loaded, the one
// that was not drawn for longest is let go of for it, unless that one is in sight as well.
static Texture2D *thumb_tex(activity_view_t *av, int thumb)
{
	if(thumb <= 0)
	{
		return NULL;
	}
	activity_thumb_t *th = av->thumbs + thumb - 1;
	th->used = av->frame_no;
	if(th->bad || th->loaded)
	{
		return th->bad ? NULL : &th->tex;
	}
	if(av->loaded_thumbs >= THUMBS_LOADED_MAX)
	{
		activity_thumb_t *old = NULL;
		for(int i = 0; i < av->num_thumbs; ++i)
		{
			if(av->thumbs[i].loaded && (!old || (av->thumbs[i].used < old->used)))
			{
				old = av->thumbs + i;
			}
		}
		if(old && ((old->used + 1) < av->frame_no))
		{
			UnloadTexture(old->tex);
			old->loaded = false;
			--av->loaded_thumbs;
		}
	}
	Image img = LoadImage(th->path);
	if(img.data)
	{
		th->tex = LoadTextureFromImage(img);
		UnloadImage(img);
		th->loaded = (0 != th->tex.id);
	}
	th->bad = !th->loaded;
	if(th->loaded)
	{
		++av->loaded_thumbs;
	}
	return th->loaded ? &th->tex : NULL;
}

static Color kind_color(const char *kind)
{
	if(0 == strcmp(kind, "research")) return TUI_CYAN;
	if(0 == strcmp(kind, "searching")) return TUI_AMBER;
	if(0 == strcmp(kind, "progress")) return TUI_GREEN;
	if(0 == strcmp(kind, "dead_end")) return TUI_RED;
	if(0 == strcmp(kind, "verifying")) return TUI_MAUVE;
	return TUI_TEXT;
}

static Color finding_color(const char *type)
{
	if(0 == strcmp(type, "input_sequence")) return TUI_GREEN;
	if(0 == strcmp(type, "improvement")) return TUI_CYAN;
	if(0 == strcmp(type, "glitch")) return TUI_MAUVE;
	if(0 == strcmp(type, "mechanic")) return TUI_AMBER;
	if(0 == strcmp(type, "dead_end")) return TUI_RED;
	return TUI_TEXT;
}

static const char *finding_label(const char *type)
{
	if(0 == strcmp(type, "input_sequence")) return "INPUT SEQ";
	if(0 == strcmp(type, "improvement")) return "IMPROVEMENT";
	if(0 == strcmp(type, "glitch")) return "GLITCH";
	if(0 == strcmp(type, "mechanic")) return "MECHANIC";
	if(0 == strcmp(type, "dead_end")) return "DEAD END";
	return type;
}

static const char *kind_label(const char *kind)
{
	if(0 == strcmp(kind, "research")) return "RESEARCH";
	if(0 == strcmp(kind, "searching")) return "SEARCHING";
	if(0 == strcmp(kind, "progress")) return "PROGRESS";
	if(0 == strcmp(kind, "dead_end")) return "DEAD END";
	if(0 == strcmp(kind, "verifying")) return "VERIFYING";
	return kind;
}

static float badge_width(Font font_bold, const char *text)
{
	return MeasureTextEx(font_bold, text, 13.0f, 0.0f).x + 14.0f;
}

static size_t utf8_step(const char *s, size_t max_len)
{
	if(0 == max_len) return 0;
	const unsigned char c = (unsigned char)s[0];
	size_t n = 1;
	if((c & 0xE0) == 0xC0) n = 2;
	else if((c & 0xF0) == 0xE0) n = 3;
	else if((c & 0xF8) == 0xF0) n = 4;
	return (n <= max_len) ? n : max_len;
}

static void draw_text_ellipsized(Font font, const char *text, float x, float y, float max_w, float font_size, Color col)
{
	if(!text || !*text || (max_w < 8.0f))
	{
		return;
	}
	if(MeasureTextEx(font, text, font_size, 0.0f).x <= max_w)
	{
		DrawTextEx(font, text, (Vector2){ x, y }, font_size, 0.0f, col);
		return;
	}
	char buf[512];
	const size_t total = strlen(text);
	size_t n = 0;
	const float ell_w = MeasureTextEx(font, "...", font_size, 0.0f).x;
	while((n < total) && (n < (sizeof(buf) - 5)))
	{
		const size_t step = utf8_step(text + n, total - n);
		if((n + step) >= (sizeof(buf) - 4))
		{
			break;
		}
		memcpy(buf + n, text + n, step);
		buf[n + step] = 0;
		if((MeasureTextEx(font, buf, font_size, 0.0f).x + ell_w) > max_w)
		{
			buf[n] = 0;
			break;
		}
		n += step;
	}
	memcpy(buf + n, "...", 4);
	DrawTextEx(font, buf, (Vector2){ x, y }, font_size, 0.0f, col);
}

// Measure (draw=false) or render (draw=true) wrapped text strictly inside max_w, breaking long tokens if needed.
static float layout_wrapped_text(Font font, const char *text, float max_w, float font_size, bool draw, float x, float y, float max_y, Color col)
{
	if(!text || !*text)
	{
		return 0.0f;
	}
	if(max_w < 24.0f) max_w = 24.0f;
	const float line_h = font_size * 1.32f;
	float cx = x;
	float cy = y;
	const char *p = text;

	while(*p)
	{
		if(draw && ((cy + font_size) > max_y))
		{
			break;
		}
		if('\n' == *p)
		{
			cx = x;
			cy += line_h;
			++p;
			continue;
		}

		// Grab next word + single trailing space if present
		const char *wstart = p;
		while(*p && (' ' != *p) && ('\n' != *p)) ++p;
		const char *wend = p;
		bool had_space = false;
		if(' ' == *p)
		{
			had_space = true;
			++p;
		}

		const size_t raw_len = (size_t)(wend - wstart);
		char tok[384];
		size_t copy_len = raw_len;
		if(copy_len > (sizeof(tok) - 2))
		{
			// More than there is room for at once: the rest of it is the next word, from a whole character.
			copy_len = sizeof(tok) - 2;
			while((copy_len > 1) && (0x80 == ((unsigned char)wstart[copy_len] & 0xC0)))
			{
				--copy_len;
			}
			p = wstart + copy_len;
			had_space = false;
		}
		memcpy(tok, wstart, copy_len);
		tok[copy_len] = 0;

		const float word_w = MeasureTextEx(font, tok, font_size, 0.0f).x;
		const float sp_w = had_space ? MeasureTextEx(font, " ", font_size, 0.0f).x : 0.0f;

		if((cx > x) && ((cx + word_w) > (x + max_w)))
		{
			cx = x;
			cy += line_h;
			if(draw && ((cy + font_size) > max_y))
			{
				break;
			}
		}

		if(word_w <= max_w)
		{
			if(draw && (copy_len > 0))
			{
				DrawTextEx(font, tok, (Vector2){ cx, cy }, font_size, 0.0f, col);
			}
			cx += word_w;
			if(had_space && ((cx + sp_w) <= (x + max_w)))
			{
				cx += sp_w;
			}
			else if(had_space)
			{
				// Trailing space pushes next word to next line cleanly
				cx = x + max_w + 1.0f;
			}
		}
		else
		{
			// Single token is wider than max_w: break cleanly by UTF-8 characters
			size_t pos = 0;
			while(pos < copy_len)
			{
				if(draw && ((cy + font_size) > max_y))
				{
					break;
				}
				char chunk[384];
				size_t clen = 0;
				while((pos + clen) < copy_len)
				{
					const size_t step = utf8_step(tok + pos + clen, copy_len - (pos + clen));
					memcpy(chunk + clen, tok + pos + clen, step);
					chunk[clen + step] = 0;
					const float cw = MeasureTextEx(font, chunk, font_size, 0.0f).x;
					if((clen > 0) && ((cx + cw) > (x + max_w)))
					{
						chunk[clen] = 0;
						break;
					}
					clen += step;
					if((cx + cw) > (x + max_w))
					{
						break;
					}
				}
				if(0 == clen)
				{
					const size_t step = utf8_step(tok + pos, copy_len - pos);
					memcpy(chunk, tok + pos, step);
					chunk[step] = 0;
					clen = step;
				}
				if(draw)
				{
					DrawTextEx(font, chunk, (Vector2){ cx, cy }, font_size, 0.0f, col);
				}
				cx += MeasureTextEx(font, chunk, font_size, 0.0f).x;
				pos += clen;
				if(pos < copy_len)
				{
					cx = x;
					cy += line_h;
				}
			}
			if(had_space)
			{
				if((cx + sp_w) <= (x + max_w)) cx += sp_w;
				else cx = x + max_w + 1.0f;
			}
		}
	}
	return (cy - y) + line_h;
}

// How high a text is, at the width it is laid out to in a box that shows at most max_h of it: all of w, or with
// room for a bar beside it when it is higher than that.
static float box_text_full_h(Font font, const char *text, float w, float size, float max_h)
{
	const float full_h = layout_wrapped_text(font, text, w, size, false, 0.0f, 0.0f, 0.0f, WHITE);
	return (full_h > max_h) ? layout_wrapped_text(font, text, w - BOX_BAR_W, size, false, 0.0f, 0.0f, 0.0f, WHITE) : full_h;
}

// The wheel of this frame: for the text the mouse is over when that is scrolled inside its box and has further
// to go that way, and for the panes otherwise.
static void take_wheel(activity_view_t *av, bool allow_input)
{
	av->wheel = allow_input ? GetMouseWheelMove() : 0.0f;
	if((0.0f != av->wheel) && av->hov_kind)
	{
		if((av->box_kind != av->hov_kind) || (av->box_a != av->hov_a) || (av->box_b != av->hov_b))
		{
			av->box_kind = av->hov_kind;
			av->box_a = av->hov_a;
			av->box_b = av->hov_b;
			av->box_scroll = 0.0f;
		}
		float to = av->box_scroll - (av->wheel * 40.0f);
		if(to < 0.0f) to = 0.0f;
		if(to > av->hov_max) to = av->hov_max;
		if(to != av->box_scroll)
		{
			av->box_scroll = to;
			av->wheel = 0.0f;
		}
	}
	av->hov_kind = 0;
}

// A text of full_h (see box_text_full_h) at (x, y), in a box that shows at most max_h of it: one higher than that
// is scrolled inside it with the wheel, and has a bar beside it. What is drawn around it is drawn in clip, if
// it is in any, and so is what comes after.
static void draw_box_text(activity_view_t *av, int kind, int a, int b, Font font, const char *text, float full_h, float x, float y, float w,
	float size, float max_h, Color col, const Rectangle *clip, bool hover_ok)
{
	if(full_h <= max_h)
	{
		layout_wrapped_text(font, text, w, size, true, x, y, y + full_h + 2.0f, col);
		return;
	}
	const bool mine = (av->box_kind == kind) && (av->box_a == a) && (av->box_b == b);
	const float max_scroll = full_h - max_h;
	float scroll = mine ? av->box_scroll : 0.0f;
	if(scroll > max_scroll)
	{
		scroll = max_scroll;
		av->box_scroll = scroll;
	}
	Rectangle view = { x, y, w, max_h };
	if(clip)
	{
		const float top = (view.y > clip->y) ? view.y : clip->y;
		const float bottom = ((view.y + view.height) < (clip->y + clip->height)) ? (view.y + view.height) : (clip->y + clip->height);
		view.y = top;
		view.height = bottom - top;
	}
	if(view.height > 0.0f)
	{
		BeginScissorMode((int)view.x, (int)view.y, (int)view.width, (int)view.height);
		layout_wrapped_text(font, text, w - BOX_BAR_W, size, true, x, y - scroll, y + max_h + size, col);
		float thumb_h = max_h * (max_h / full_h);
		if(thumb_h < 18.0f) thumb_h = 18.0f;
		DrawRectangle((int)(x + w - 4.0f), (int)y, 4, (int)max_h, (Color){ 16, 20, 30, 255 });
		DrawRectangle((int)(x + w - 4.0f), (int)(y + ((max_h - thumb_h) * (scroll / max_scroll))), 4, (int)thumb_h, mine ? TUI_CYAN : (Color){ 100, 116, 139, 200 });
		if(clip)
		{
			BeginScissorMode((int)clip->x, (int)clip->y, (int)clip->width, (int)clip->height);
		}
		else
		{
			EndScissorMode();
		}
		if(hover_ok && CheckCollisionPointRec(GetMousePosition(), view))
		{
			av->hov_kind = kind;
			av->hov_a = a;
			av->hov_b = b;
			av->hov_max = max_scroll;
		}
	}
}

static void open_image_popup(activity_view_t *av, const char *path, const char *type, const char *title, const char *text, const char *meta, Color accent)
{
	snprintf(av->img_popup_path, sizeof(av->img_popup_path), "%s", path ? path : "");
	snprintf(av->img_popup_type, sizeof(av->img_popup_type), "%s", type ? type : "");
	set_text(&av->img_popup_title, title);
	set_text(&av->img_popup_text, text);
	snprintf(av->img_popup_meta, sizeof(av->img_popup_meta), "%s", meta ? meta : "");
	av->img_popup_accent = accent;
	av->img_popup_open = true;
}

static Rectangle fit_aspect(Rectangle bounds, float src_w, float src_h)
{
	if((src_w <= 0.0f) || (src_h <= 0.0f) || (bounds.width <= 0.0f) || (bounds.height <= 0.0f))
	{
		return bounds;
	}
	const float sx = bounds.width / src_w;
	const float sy = bounds.height / src_h;
	const float s = (sx < sy) ? sx : sy;
	const float dw = src_w * s;
	const float dh = src_h * s;
	return (Rectangle){
		bounds.x + ((bounds.width - dw) * 0.5f),
		bounds.y + ((bounds.height - dh) * 0.5f),
		dw,
		dh
	};
}

static bool draw_clickable_thumb(Texture2D *tex, Rectangle box, Rectangle clip_rect, bool allow_input, Color accent, Font font_bold)
{
	const Rectangle dst = fit_aspect(box, (float)tex->width, (float)tex->height);
	const Vector2 mp = GetMousePosition();
	const bool hov = allow_input && CheckCollisionPointRec(mp, clip_rect) && CheckCollisionPointRec(mp, dst);

	SetTextureFilter(*tex, TEXTURE_FILTER_BILINEAR);
	DrawRectangleRec(dst, BLACK);
	DrawTexturePro(*tex,
		(Rectangle){ 0.0f, 0.0f, (float)tex->width, (float)tex->height },
		dst, (Vector2){ 0.0f, 0.0f }, 0.0f, WHITE);
	DrawRectangleLines((int)dst.x, (int)dst.y, (int)dst.width, (int)dst.height, hov ? accent : TUI_BORDER);
	if(hov)
	{
		DrawRectangle((int)(dst.x + dst.width - 24.0f), (int)(dst.y + dst.height - 18.0f), 22, 16, (Color){ 13, 16, 23, 220 });
		DrawTextEx(font_bold, "+", (Vector2){ dst.x + dst.width - 17.0f, dst.y + dst.height - 17.0f }, 13.0f, 0.0f, accent);
		if(IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			return true;
		}
	}
	return false;
}

static void draw_tui_scrollbar(activity_view_t *av, int pane_id, Rectangle track, float content_h, float view_h, float *scroll, bool allow_input)
{
	const float max_sc = (content_h > view_h) ? (content_h - view_h) : 0.0f;
	if(*scroll < 0.0f) *scroll = 0.0f;
	if(*scroll > max_sc) *scroll = max_sc;
	if(max_sc <= 0.5f)
	{
		if(av->sb_drag_pane == pane_id) av->sb_drag_pane = 0;
		return;
	}

	DrawLine((int)(track.x - 2.0f), (int)track.y, (int)(track.x - 2.0f), (int)(track.y + track.height), (Color){ 36, 44, 62, 255 });
	DrawRectangleRec(track, (Color){ 16, 20, 30, 255 });

	float thumb_h = track.height * (view_h / content_h);
	if(thumb_h < 28.0f) thumb_h = 28.0f;
	if(thumb_h > track.height) thumb_h = track.height;

	const float travel = track.height - thumb_h;
	const float frac = (travel > 0.0f) ? (*scroll / max_sc) : 0.0f;
	const float thumb_y = track.y + (travel * frac);
	const Rectangle thumb = { track.x + 1.0f, thumb_y, track.width - 2.0f, thumb_h };

	const Vector2 mp = GetMousePosition();
	const bool hov_track = allow_input && CheckCollisionPointRec(mp, track);
	const bool hov_thumb = allow_input && CheckCollisionPointRec(mp, thumb);

	if(allow_input && (0 == av->sb_drag_pane) && hov_track && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
	{
		av->sb_drag_pane = pane_id;
		av->active_pane = (1 == pane_id) ? 0 : 1;
		if(hov_thumb)
		{
			av->sb_drag_offset = mp.y - thumb_y;
		}
		else
		{
			av->sb_drag_offset = thumb_h * 0.5f;
			if(travel > 0.0f)
			{
				float nf = (mp.y - track.y - av->sb_drag_offset) / travel;
				if(nf < 0.0f) nf = 0.0f;
				if(nf > 1.0f) nf = 1.0f;
				*scroll = nf * max_sc;
			}
		}
	}

	if(av->sb_drag_pane == pane_id)
	{
		if(allow_input && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
		{
			if(travel > 0.0f)
			{
				float nf = (mp.y - track.y - av->sb_drag_offset) / travel;
				if(nf < 0.0f) nf = 0.0f;
				if(nf > 1.0f) nf = 1.0f;
				*scroll = nf * max_sc;
			}
		}
		else
		{
			av->sb_drag_pane = 0;
		}
	}

	const bool dragging = (av->sb_drag_pane == pane_id);
	const Color tcol = dragging ? TUI_CYAN : (hov_thumb ? TUI_TEXT : (Color){ 100, 116, 139, 200 });
	const float draw_ty = track.y + ((travel > 0.0f) ? (travel * (*scroll / max_sc)) : 0.0f);
	DrawRectangle((int)thumb.x, (int)draw_ty, (int)thumb.width, (int)thumb.height, tcol);
}

static void draw_image_popup(activity_view_t *av, Rectangle rect, Font font_reg, Font font_bold, bool allow_input)
{
	DrawRectangleRec(rect, (Color){ 6, 8, 12, 212 });

	float mw = rect.width * 0.84f;
	float mh = rect.height * 0.88f;
	if(mw > 920.0f) mw = 920.0f;
	if(mw < 460.0f) mw = (rect.width > 40.0f) ? (rect.width - 40.0f) : rect.width;
	if(mh > 760.0f) mh = 760.0f;
	if(mh < 380.0f) mh = (rect.height > 32.0f) ? (rect.height - 32.0f) : rect.height;

	const Rectangle mr = {
		rect.x + ((rect.width - mw) * 0.5f),
		rect.y + ((rect.height - mh) * 0.5f),
		mw,
		mh
	};

	const char *pop_title = text_of(av->img_popup_title);
	const char *pop_text = text_of(av->img_popup_text);
	char dialog_title[128];
	if(av->img_popup_type[0] && pop_title[0])
	{
		snprintf(dialog_title, sizeof(dialog_title), "%s: %.56s%s",
			av->img_popup_type, pop_title, (strlen(pop_title) > 56) ? "..." : "");
	}
	else if(av->img_popup_type[0])
	{
		snprintf(dialog_title, sizeof(dialog_title), "%s", av->img_popup_type);
	}
	else
	{
		snprintf(dialog_title, sizeof(dialog_title), "SCREENSHOT");
	}
	tui_box(mr, dialog_title, av->img_popup_meta[0] ? av->img_popup_meta : NULL, av->img_popup_accent, av->img_popup_accent, TUI_PANEL, font_bold);

	const float pad = 18.0f;
	float cur_y = mr.y + 22.0f;
	const float inner_w = mr.width - (pad * 2.0f);

	// Header strip: type badge + title/description text (wrapped safely, capped so image stays large)
	const bool title_same_as_text = (0 == strcmp(pop_title, pop_text));
	if(av->img_popup_type[0] && pop_title[0] && !title_same_as_text)
	{
		tui_badge(mr.x + pad, cur_y, av->img_popup_type, TUI_SEL_BG, av->img_popup_accent, font_bold);
		const float bw = badge_width(font_bold, av->img_popup_type) + 8.0f;
		draw_text_ellipsized(font_bold, pop_title, mr.x + pad + bw, cur_y + 2.0f, inner_w - bw, 15.0f, TUI_BRIGHT);
		cur_y += 28.0f;
	}
	else if(av->img_popup_type[0])
	{
		tui_badge(mr.x + pad, cur_y, av->img_popup_type, TUI_SEL_BG, av->img_popup_accent, font_bold);
		const float bw = badge_width(font_bold, av->img_popup_type) + 8.0f;
		if(av->img_popup_meta[0])
		{
			draw_text_ellipsized(font_reg, av->img_popup_meta, mr.x + pad + bw, cur_y + 3.0f, inner_w - bw, 13.0f, TUI_TEAL);
		}
		cur_y += 26.0f;
	}

	if(pop_text[0])
	{
		// No higher than leaves the picture large: the rest of it is scrolled to.
		const float cap_max = 92.0f;
		const float text_h = box_text_full_h(font_reg, pop_text, inner_w, 13.5f, cap_max);
		const float cap_h = (text_h > cap_max) ? cap_max : text_h;
		draw_box_text(av, BOX_POPUP, 0, 0, font_reg, pop_text, text_h, mr.x + pad, cur_y, inner_w, 13.5f, cap_max, TUI_TEXT, NULL, allow_input);
		cur_y += cap_h + 12.0f;
	}

	// Bottom [Enter] Close button
	const float btn_w = 210.0f;
	const float btn_h = 36.0f;
	const Rectangle close_r = { mr.x + ((mr.width - btn_w) * 0.5f), mr.y + mr.height - btn_h - 14.0f, btn_w, btn_h };

	// Centered large pixel-crisp screenshot in the middle area
	const Rectangle img_frame = { mr.x + pad, cur_y, inner_w, (close_r.y - 14.0f) - cur_y };
	if((img_frame.width > 20.0f) && (img_frame.height > 20.0f))
	{
		DrawRectangleRec(img_frame, TUI_BG);
		DrawRectangleLines((int)img_frame.x, (int)img_frame.y, (int)img_frame.width, (int)img_frame.height, TUI_BORDER);
		Texture2D *tex = thumb_tex(av, find_thumb(av, av->img_popup_path));
		if(tex)
		{
			const Rectangle pad_frame = { img_frame.x + 8.0f, img_frame.y + 8.0f, img_frame.width - 16.0f, img_frame.height - 16.0f };
			const Rectangle dst = fit_aspect(pad_frame, (float)tex->width, (float)tex->height);
			SetTextureFilter(*tex, TEXTURE_FILTER_POINT);
			DrawTexturePro(*tex,
				(Rectangle){ 0.0f, 0.0f, (float)tex->width, (float)tex->height },
				dst, (Vector2){ 0.0f, 0.0f }, 0.0f, WHITE);
			DrawRectangleLines((int)dst.x, (int)dst.y, (int)dst.width, (int)dst.height, TUI_BORDER_HI);
		}
		else
		{
			DrawTextEx(font_reg, "Screenshot image unavailable.", (Vector2){ img_frame.x + 16.0f, img_frame.y + 16.0f }, 14.0f, 0.0f, TUI_MUTED);
		}
	}

	const bool btn_close = tui_action(close_r, "Enter", "Close", font_reg, font_bold, TUI_CYAN, true, allow_input);
	const bool outside_click = allow_input && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !CheckCollisionPointRec(GetMousePosition(), mr);
	const bool key_close = allow_input && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_ESCAPE));
	if(btn_close || outside_click || key_close)
	{
		av->img_popup_open = false;
	}
}

static bool open_finding_replay(activity_view_t *av, const finding_item_t *f, const char *rom_path, Font font_reg, Font font_bold)
{
	stop_replay(av);
	av->replay_err[0] = 0;
	const char *use_rom = (rom_path && *rom_path) ? rom_path : av->data.findings_rom;
	const char *replays[1] = { f->fm2 };
	bool same = false;
	char err[256] = { 0 };
	if(!emu_view_init_replays(&av->replay_emu, use_rom, replays, 1, true, false, false, 0.0, &same, err, sizeof(err)))
	{
		snprintf(av->replay_err, sizeof(av->replay_err), "Replay error: %.220s", err);
		return false;
	}
	emu_view_set_fonts(&av->replay_emu, font_reg, font_bold);
	emu_view_init_textures(&av->replay_emu);
	const u32 sf = (f->start_frame >= 0) ? (u32)f->start_frame : 0;
	emu_view_seek_replay(&av->replay_emu, sf);
	av->replay_start_frame = sf;
	av->replay_hit_frame = f->hit_frame;
	set_text(&av->replay_title, f->title);
	set_text(&av->replay_desc, f->description);
	if(BOX_REPLAY == av->box_kind)
	{
		av->box_kind = 0;
	}
	av->replay_open = true;
	return true;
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

// The whole movie a pass made, on its own: from its first frame.
static void open_movie_replay(activity_view_t *av, const finding_pass_t *ps, const char *rom_path, Font font_reg, Font font_bold)
{
	finding_item_t whole;
	char title[160], description[128];
	memset(&whole, 0, sizeof(whole));
	snprintf(whole.fm2, sizeof(whole.fm2), "%s", ps->movie);
	snprintf(title, sizeof(title), "%.150s", file_name(ps->movie));
	snprintf(description, sizeof(description), "The whole movie as pass %d left it: %d frames.", ps->id, ps->movie_frames);
	whole.title = title;
	whole.description = description;
	whole.start_frame = 0;
	whole.hit_frame = -1;
	open_finding_replay(av, &whole, rom_path, font_reg, font_bold);
}

// The movie a pass made beside the one it was made from: whole, or at the places they differ. For those both
// are gone through first, to every place they differ at: on a thread, as that takes a while for a long movie.
// Asked for while another is still being made, it is made when that one is done: see settle_diff.
static void open_movie_diff(activity_view_t *av, const finding_pass_t *ps, const char *rom_path, bool whole)
{
	stop_replay(av);
	av->replay_err[0] = 0;
	av->diff_open = true;
	av->diff_whole = whole;
	snprintf(av->diff_old, sizeof(av->diff_old), "%s", ps->original);
	snprintf(av->diff_new, sizeof(av->diff_new), "%s", ps->movie);
	if(av->diff_task)
	{
		return;
	}
	if(av->diff_ready)
	{
		if(diff_is_asked(av))
		{
			return;
		}
		emu_view_shutdown(&av->diff_emu);
		av->diff_ready = false;
	}
	snprintf(av->diff_rom, sizeof(av->diff_rom), "%s", (rom_path && *rom_path) ? rom_path : av->data.findings_rom);
	start_diff(av);
}

// Over the tab: the two movies side by side. Whole, or at the places they differ, as pnes --diff plays them.
static void draw_movie_diff(activity_view_t *av, Rectangle rect, Font font_reg, Font font_bold, bool allow_input)
{
	const Rectangle box = { rect.x + 20.0f, rect.y + 16.0f, rect.width - 40.0f, rect.height - 32.0f };
	const Rectangle close_r = { box.x + box.width - 172.0f, box.y + box.height - 44.0f, 160.0f, 32.0f };
	char names[300];

	DrawRectangleRec(rect, (Color){ 6, 8, 12, 215 });
	snprintf(names, sizeof(names), "%.120s  |  %.120s", file_name(av->diff_old), file_name(av->diff_new));
	tui_box(box, av->diff_whole ? "OLD AND NEW" : "OLD AGAINST NEW", names, TUI_BORDER_HI, TUI_GREEN, TUI_PANEL, font_bold);

	const bool close_clicked = tui_action(close_r, "Esc", "Close", font_reg, font_bold, TUI_AMBER, false, allow_input);
	if(close_clicked || (allow_input && IsKeyPressed(KEY_ESCAPE)))
	{
		close_diff(av);
		return;
	}

	if(av->diff_ready)
	{
		const Rectangle emu_r = { box.x + 8.0f, box.y + 18.0f, box.width - 16.0f, box.height - 18.0f - 54.0f };
		if(!av->diff_emu.textures_ready)
		{
			emu_view_set_fonts(&av->diff_emu, font_reg, font_bold);
			emu_view_init_textures(&av->diff_emu);
		}
		emu_view_update(&av->diff_emu, allow_input, false);
		DrawRectangleRec(emu_r, BLACK);
		emu_view_draw(&av->diff_emu, emu_r, true);
		draw_text_ellipsized(font_reg, av->diff_whole ? "Space: pause    Step, rewind and fast forward as in the game"
			: "Space: play this difference    N: the next    B: the one before    Rewind and fast forward as in the game",
			box.x + 14.0f, close_r.y + 9.0f, box.width - 200.0f, 13.0f, TUI_MUTED);
		return;
	}

	const Vector2 mid = { box.x + (box.width * 0.5f), box.y + (box.height * 0.5f) };
	if(av->diff_task)
	{
		const char *text = av->diff_whole ? "Loading both movies..." : "Going through both movies, to every place they differ at...";
		const Vector2 size = MeasureTextEx(font_bold, text, 15.0f, 0.0f);
		tui_spinner((Vector2){ mid.x, mid.y - 34.0f }, 22.0f, TUI_GREEN);
		DrawTextEx(font_bold, text, (Vector2){ mid.x - (size.x * 0.5f), mid.y + 6.0f }, 15.0f, 0.0f, TUI_BRIGHT);
	}
	else
	{
		const char *text = "The two movies are the same, input for input: there is nothing to play.";
		const Vector2 size = MeasureTextEx(font_bold, text, 15.0f, 0.0f);
		DrawTextEx(font_bold, text, (Vector2){ mid.x - (size.x * 0.5f), mid.y - 8.0f }, 15.0f, 0.0f, TUI_AMBER);
	}
}

static void draw_inline_replay(activity_view_t *av, Rectangle rect, Font font_reg, Font font_bold, bool allow_input)
{
	DrawRectangleRec(rect, TUI_BG);
	const float side_w = 340.0f;
	const Rectangle emu_r = { rect.x, rect.y, rect.width - side_w, rect.height };
	const Rectangle side_r = { rect.x + rect.width - side_w, rect.y, side_w, rect.height };

	if(allow_input && IsKeyPressed(KEY_ESCAPE))
	{
		stop_replay(av);
		return;
	}
	if(allow_input && IsKeyPressed(KEY_R))
	{
		emu_view_restart_replay(&av->replay_emu);
	}

	emu_view_update(&av->replay_emu, allow_input, false);
	DrawRectangleRec(emu_r, BLACK);
	emu_view_draw(&av->replay_emu, emu_r, true);

	DrawRectangleRec(side_r, TUI_BG);
	DrawLine((int)side_r.x, (int)side_r.y, (int)side_r.x, (int)(side_r.y + side_r.height), TUI_BORDER_HI);

	const float px = side_r.x + 14.0f;
	const float pw = side_r.width - 28.0f;
	float y = side_r.y + 16.0f;

	tui_badge(px, y, "FINDING REPLAY", TUI_GREEN, TUI_BAR_BG, font_bold);
	y += 30.0f;
	const float title_h = layout_wrapped_text(font_bold, text_of(av->replay_title), pw, 15.0f, true, px, y, y + 48.0f, TUI_BRIGHT);
	y += ((title_h > 48.0f) ? 48.0f : title_h) + 6.0f;

	char fmeta[128];
	if(av->replay_hit_frame >= 0)
	{
		snprintf(fmeta, sizeof(fmeta), "Start: f%u  ->  Hit: f%d", av->replay_start_frame, av->replay_hit_frame);
	}
	else
	{
		snprintf(fmeta, sizeof(fmeta), "Start: f%u", av->replay_start_frame);
	}
	draw_text_ellipsized(font_reg, fmeta, px, y, pw, 13.0f, TUI_CYAN);
	y += 24.0f;

	// As high as there is room for above the keys and the buttons: what is over that is scrolled to.
	float desc_max = (side_r.y + side_r.height - 94.0f - 16.0f - 150.0f - 16.0f - 28.0f) - y;
	if(desc_max < 132.0f) desc_max = 132.0f;
	const float desc_full = box_text_full_h(font_reg, text_of(av->replay_desc), pw - 20.0f, 13.0f, desc_max);
	const float desc_h = (desc_full > desc_max) ? desc_max : ((desc_full < 132.0f) ? 132.0f : desc_full);
	const Rectangle dbox = { px, y, pw, desc_h + 28.0f };
	tui_box(dbox, "DESCRIPTION", NULL, TUI_BORDER, TUI_TEAL, TUI_PANEL, font_bold);
	draw_box_text(av, BOX_REPLAY, 0, 0, font_reg, text_of(av->replay_desc), desc_full, dbox.x + 10.0f, dbox.y + 18.0f, dbox.width - 20.0f, 13.0f, desc_max, TUI_TEXT, NULL, allow_input);
	y += dbox.height + 16.0f;

	const Rectangle cbox = { px, y, pw, 150.0f };
	tui_box(cbox, "PLAYBACK KEYS", NULL, TUI_BORDER, TUI_AMBER, TUI_PANEL, font_bold);
	static const char *const keys[] = {
		"R          Restart from start frame",
		"Space      Pause / Resume",
		".  (dot)   Step 1 frame (paused)",
		",  (comma) Rewind (Shift = 1 sec)",
		"F (hold)   Fast forward",
		"Esc        Close replay player"
	};
	float ky = cbox.y + 18.0f;
	for(size_t i = 0; i < (sizeof(keys) / sizeof(keys[0])); ++i)
	{
		draw_text_ellipsized(font_reg, keys[i], cbox.x + 10.0f, ky, cbox.width - 20.0f, 12.5f, (0 == i) ? TUI_GREEN : TUI_TEXT);
		ky += 20.0f;
	}

	if(tui_action((Rectangle){ px, side_r.y + side_r.height - 94.0f, pw, 36.0f }, "R", "Restart from Start Frame", font_reg, font_bold, TUI_CYAN, false, allow_input))
	{
		emu_view_restart_replay(&av->replay_emu);
	}
	if(tui_action((Rectangle){ px, side_r.y + side_r.height - 48.0f, pw, 36.0f }, "Esc", "Close Replay", font_reg, font_bold, TUI_AMBER, true, allow_input))
	{
		stop_replay(av);
	}
}

// How the movie of a pass is played: on its own, beside the one it was made from, or the two where they differ.
#define MOVIE_ALONE	1
#define MOVIE_BOTH	2
#define MOVIE_DIFF	3

// Whether a pass is folded: as it was left by hand, and otherwise all are but the newest.
static bool pass_shut(const activity_view_t *av, const finding_pass_t *ps, bool newest)
{
	for(int i = 0; i < av->num_folds; ++i)
	{
		if(av->fold_ids[i] == ps->id)
		{
			return av->fold_shut[i];
		}
	}
	return !newest;
}

static void set_pass_shut(activity_view_t *av, int id, bool shut)
{
	int i = 0;
	while((i < av->num_folds) && (av->fold_ids[i] != id))
	{
		++i;
	}
	if((i == av->num_folds) && (i == av->cap_folds))
	{
		av->cap_folds = av->cap_folds ? (av->cap_folds * 2) : 16;
		av->fold_ids = (int *)realloc(av->fold_ids, (size_t)av->cap_folds * sizeof(*av->fold_ids));
		av->fold_shut = (bool *)realloc(av->fold_shut, (size_t)av->cap_folds * sizeof(*av->fold_shut));
		if(!av->fold_ids || !av->fold_shut)
		{
			abort();
		}
	}
	if(i == av->num_folds)
	{
		++av->num_folds;
	}
	av->fold_ids[i] = id;
	av->fold_shut[i] = shut;
}

// The line a pass begins with: which it is, from when, how much is in it, and whether it is over. A click on it
// folds the pass, and unfolds it. Returns the height of it.
static float draw_pass_header(activity_view_t *av, const finding_pass_t *ps, bool shut, Rectangle inner, float fy, Font font_reg, Font font_bold, bool can_click)
{
	const Rectangle hr = { inner.x, fy, inner.width, 30.0f };
	if(((hr.y + hr.height) < inner.y) || (hr.y > (inner.y + inner.height)))
	{
		return hr.height;
	}
	const bool over = 0 != ps->ended[0];
	const Color col = over ? TUI_GREEN : TUI_AMBER;
	const char *state = over ? "DONE" : "IN PROGRESS";
	const bool hov = can_click && CheckCollisionPointRec(GetMousePosition(), hr);
	const float state_w = badge_width(font_bold, state);
	char name[48], rest[96];

	snprintf(name, sizeof(name), "[%c] PASS %d", shut ? '+' : '-', ps->id);
	snprintf(rest, sizeof(rest), "%.31s   %d item%s", ps->started, ps->count, (1 == ps->count) ? "" : "s");
	const float name_w = MeasureTextEx(font_bold, name, 14.0f, 0.0f).x;
	DrawRectangleRec(hr, hov ? TUI_HOV_BG : TUI_SEL_BG);
	DrawRectangle((int)hr.x, (int)hr.y, 4, (int)hr.height, col);
	DrawTextEx(font_bold, name, (Vector2){ hr.x + 12.0f, hr.y + 8.0f }, 14.0f, 0.0f, hov ? TUI_BRIGHT : col);
	draw_text_ellipsized(font_reg, rest, hr.x + 26.0f + name_w, hr.y + 9.0f, hr.width - 46.0f - name_w - state_w, 12.5f, TUI_MUTED);
	tui_badge(hr.x + hr.width - state_w - 8.0f, hr.y + 5.0f, state, TUI_BAR_BG, col, font_bold);
	if(hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
	{
		set_pass_shut(av, ps->id, !shut);
	}
	return hr.height;
}

// The whole movie of a pass, in `mr`. Returns how it was asked to be played, 0 when it was not.
static int draw_movie_card(const finding_pass_t *ps, Rectangle mr, Rectangle inner, Font font_reg, Font font_bold, bool can_click)
{
	if(((mr.y + mr.height) < inner.y) || (mr.y > (inner.y + inner.height)))
	{
		return 0;
	}
	const bool has_old = ps->original[0] && plat_file_exists(ps->original);
	const float badge_w = badge_width(font_bold, "THE MOVIE");
	const int fewer = ps->original_frames - ps->movie_frames;
	int how = 0;
	char line[400];

	if(has_old && (0 != fewer))
	{
		snprintf(line, sizeof(line), "%d frames: %d %s than %.200s (%d).", ps->movie_frames, (fewer > 0) ? fewer : -fewer,
			(fewer > 0) ? "fewer" : "more", file_name(ps->original), ps->original_frames);
	}
	else if(has_old)
	{
		snprintf(line, sizeof(line), "%d frames, as many as %.200s.", ps->movie_frames, file_name(ps->original));
	}
	else
	{
		snprintf(line, sizeof(line), "%d frames.", ps->movie_frames);
	}
	DrawRectangleRec(mr, TUI_BG);
	DrawRectangleLines((int)mr.x, (int)mr.y, (int)mr.width, (int)mr.height, TUI_GREEN);
	DrawRectangle((int)mr.x, (int)mr.y, 4, (int)mr.height, TUI_GREEN);
	tui_badge(mr.x + 12.0f, mr.y + 10.0f, "THE MOVIE", TUI_SEL_BG, TUI_GREEN, font_bold);
	draw_text_ellipsized(font_bold, file_name(ps->movie), mr.x + 20.0f + badge_w, mr.y + 11.0f, mr.width - 32.0f - badge_w, 14.5f, TUI_BRIGHT);
	draw_text_ellipsized(font_reg, line, mr.x + 12.0f, mr.y + 38.0f, mr.width - 24.0f, 12.5f, TUI_TEAL);

	// Three in a row, as wide as there is room for.
	const float gap_w = 10.0f;
	const float room_w = (mr.width - 24.0f - (2.0f * gap_w)) / 3.0f;
	const float btn_w = (room_w < 210.0f) ? room_w : 210.0f;
	const Rectangle btn = { mr.x + 12.0f, mr.y + 62.0f, btn_w, 28.0f };
	if(tui_action(btn, "DIFF", "New and Old", font_reg, font_bold, TUI_GREEN, has_old, can_click && has_old))
	{
		how = MOVIE_DIFF;
	}
	if(tui_action((Rectangle){ btn.x + btn_w + gap_w, btn.y, btn_w, btn.height }, "PLAY", "New and Old", font_reg, font_bold, TUI_GREEN, false, can_click && has_old))
	{
		how = MOVIE_BOTH;
	}
	if(tui_action((Rectangle){ btn.x + (2.0f * (btn_w + gap_w)), btn.y, btn_w, btn.height }, "PLAY", "On its own", font_reg, font_bold, TUI_CYAN, false, can_click))
	{
		how = MOVIE_ALONE;
	}
	return how;
}

// A finding at `fy`: what it is, with its picture and its movie when it has them, as high as its text needs. A
// description that is higher than BOX_TEXT_MAX_H is scrolled inside the card. Returns the height of it.
static float draw_finding_card(activity_view_t *av, int pass_id, finding_item_t *f, Rectangle inner, float fy, Font font_reg, Font font_bold, bool bg_input, bool *play, bool *popup)
{
	const int thumb = item_thumb(av, f->screenshot, &f->thumb);
	const bool has_thumb = thumb_there(av, thumb);
	const bool playable = (0 != f->fm2[0]) && plat_file_exists(f->fm2);
	const char *flabel = finding_label(f->type);
	const float badge_w = badge_width(font_bold, flabel);

	const float thumb_w = has_thumb ? 128.0f : 0.0f;
	const float thumb_h = has_thumb ? 120.0f : 0.0f;
	const float text_w = inner.width - 24.0f - (has_thumb ? (thumb_w + 14.0f) : 0.0f);

	const bool title_inline = (text_w - badge_w - 8.0f) >= 140.0f;
	const float title_w = title_inline ? (text_w - badge_w - 8.0f) : text_w;
	const float title_h = layout_wrapped_text(font_bold, f->title, title_w, 14.5f, false, 0.0f, 0.0f, 0.0f, TUI_BRIGHT);
	const float hdr_h = title_inline ? ((title_h > 22.0f) ? title_h : 22.0f) : (26.0f + title_h);

	char meta[160] = { 0 };
	size_t mp_len = 0;
	if(f->start_frame >= 0) mp_len += (size_t)snprintf(meta + mp_len, sizeof(meta) - mp_len, "start f%d  ", f->start_frame);
	if(f->hit_frame >= 0) mp_len += (size_t)snprintf(meta + mp_len, sizeof(meta) - mp_len, "hit f%d  ", f->hit_frame);
	if(f->frames_saved != 0) mp_len += (size_t)snprintf(meta + mp_len, sizeof(meta) - mp_len, "(%d frames saved)  ", f->frames_saved);
	if(playable) snprintf(meta + mp_len, sizeof(meta) - mp_len, "%s", f->verified ? "[verified]" : "[unverified]");

	const float meta_h = meta[0] ? (layout_wrapped_text(font_reg, meta, text_w, 12.5f, false, 0.0f, 0.0f, 0.0f, TUI_TEAL) + 4.0f) : 0.0f;
	const float desc_full = box_text_full_h(font_reg, f->description, text_w, 13.0f, BOX_TEXT_MAX_H);
	const float desc_h = (desc_full > BOX_TEXT_MAX_H) ? BOX_TEXT_MAX_H : desc_full;

	float card_h = 12.0f + hdr_h + 6.0f + meta_h + desc_h + (playable ? 44.0f : 12.0f);
	const float min_h = has_thumb ? (thumb_h + 24.0f) : 92.0f;
	if(card_h < min_h) card_h = min_h;

	const Rectangle cr = { inner.x, fy, inner.width, card_h };

	if(((cr.y + cr.height) >= inner.y) && (cr.y <= (inner.y + inner.height)))
	{
		const Color fc = finding_color(f->type);
		DrawRectangleRec(cr, TUI_BG);
		DrawRectangleLines((int)cr.x, (int)cr.y, (int)cr.width, (int)cr.height, fc);
		DrawRectangle((int)cr.x, (int)cr.y, 4, (int)cr.height, fc);

		float ty = cr.y + 10.0f;
		tui_badge(cr.x + 12.0f, ty, flabel, TUI_SEL_BG, fc, font_bold);
		if(title_inline)
		{
			layout_wrapped_text(font_bold, f->title, title_w, 14.5f, true, cr.x + 12.0f + badge_w + 8.0f, ty + 1.0f, cr.y + card_h - 8.0f, TUI_BRIGHT);
		}
		else
		{
			layout_wrapped_text(font_bold, f->title, text_w, 14.5f, true, cr.x + 12.0f, ty + 26.0f, cr.y + card_h - 8.0f, TUI_BRIGHT);
		}
		ty += hdr_h + 6.0f;

		if(meta[0])
		{
			layout_wrapped_text(font_reg, meta, text_w, 12.5f, true, cr.x + 12.0f, ty, cr.y + card_h - 8.0f, TUI_TEAL);
			ty += meta_h;
		}

		draw_box_text(av, BOX_FINDING, pass_id, (int)(f - av->data.findings), font_reg, f->description, desc_full, cr.x + 12.0f, ty, text_w, 13.0f, BOX_TEXT_MAX_H, TUI_TEXT,
			&inner, bg_input && (0 == av->sb_drag_pane));

		Texture2D *tex = has_thumb ? thumb_tex(av, thumb) : NULL;
		if(tex)
		{
			const Rectangle tbox = { cr.x + cr.width - thumb_w - 10.0f, cr.y + 12.0f, thumb_w, thumb_h };
			if(draw_clickable_thumb(tex, tbox, inner, bg_input && (0 == av->sb_drag_pane), fc, font_bold))
			{
				open_image_popup(av, f->screenshot, flabel, f->title, f->description, meta, fc);
				*popup = true;
			}
		}

		if(playable)
		{
			char plabel[64];
			if(f->start_frame >= 0) snprintf(plabel, sizeof(plabel), "Play from frame %d", f->start_frame);
			else snprintf(plabel, sizeof(plabel), "Play Replay");
			const Rectangle pbtn = { cr.x + 12.0f, cr.y + card_h - 36.0f, 224.0f, 28.0f };
			const bool pbtn_visible = CheckCollisionPointRec(GetMousePosition(), inner);
			if(tui_action(pbtn, "PLAY", plabel, font_reg, font_bold, TUI_GREEN, false, bg_input && pbtn_visible && (0 == av->sb_drag_pane)))
			{
				*play = true;
			}
		}
	}
	return card_h;
}

// A path that is too long loses its start: the end of it is what tells one from another.
static void draw_path_tail(Font font, const char *path, float x, float y, float max_w, float font_size, Color col)
{
	const char *p = path;
	char buf[1100];

	snprintf(buf, sizeof(buf), "%s", p);
	while(*p && (MeasureTextEx(font, buf, font_size, 0.0f).x > max_w))
	{
		++p;
		snprintf(buf, sizeof(buf), "...%s", p);
	}
	DrawTextEx(font, buf, (Vector2){ x, y }, font_size, 0.0f, col);
}

void activity_view_draw(activity_view_t *av, Rectangle rect, const char *rom_path, Font font_reg, Font font_bold, bool allow_input)
{
	++av->frame_no;
	take_wheel(av, allow_input);
	if(av->replay_open)
	{
		draw_inline_replay(av, rect, font_reg, font_bold, allow_input);
		return;
	}

	DrawRectangleRec(rect, TUI_BG);

	const bool bg_input = allow_input && !av->img_popup_open && !av->diff_open;
	bool opened_popup_this_frame = false;
	const float pad = 16.0f;
	const float w = rect.width - (pad * 2.0f);
	float y = rect.y + pad + 4.0f;

	if(av->replay_err[0])
	{
		const Rectangle er = { rect.x + pad, y, w, 32.0f };
		DrawRectangleRec(er, (Color){ 46, 18, 28, 255 });
		DrawRectangleLines((int)er.x, (int)er.y, (int)er.width, (int)er.height, TUI_RED);
		draw_text_ellipsized(font_bold, av->replay_err, er.x + 12.0f, er.y + 8.0f, er.width - 24.0f, 13.0f, TUI_RED);
		y += 40.0f;
	}

	const float body_h = (rect.y + rect.height - TUI_FOOTER_H - 10.0f) - y;
	const float gap = 16.0f;

	// Left/Right split: Left = Final Findings, Right = Live Activity Feed
	const float left_w = av->data.has_findings ? (w * 0.56f) : (w * 0.36f);
	const float right_w = w - left_w - gap;
	const Rectangle left_r = { rect.x + pad, y, left_w, body_h };
	const Rectangle right_r = { rect.x + pad + left_w + gap, y, right_w, body_h };

	// Focus tracking + keyboard scrolling (PgUp/PgDn, Up/Down, Home/End, Tab)
	if(!av->data.has_findings)
	{
		av->active_pane = 1;
	}
	if(bg_input)
	{
		const Vector2 mp = GetMousePosition();
		if(tui_mouse_moved() || IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
		{
			if(av->data.has_findings && CheckCollisionPointRec(mp, left_r)) av->active_pane = 0;
			else if(CheckCollisionPointRec(mp, right_r)) av->active_pane = 1;
		}
		if(av->data.has_findings && IsKeyPressed(KEY_TAB))
		{
			av->active_pane = 1 - av->active_pane;
		}

		// Pick target pane for keyboard scrolling (prefer active pane, fall back to whichever pane actually overflows)
		int kpane = av->active_pane;
		if((0 == kpane) && (av->findings_max_scroll <= 0.5f) && (av->progress_max_scroll > 0.5f)) kpane = 1;
		else if((1 == kpane) && (av->progress_max_scroll <= 0.5f) && (av->findings_max_scroll > 0.5f)) kpane = 0;

		float *kscroll = (0 == kpane) ? &av->findings_scroll : &av->progress_scroll;
		const float kmax = (0 == kpane) ? av->findings_max_scroll : av->progress_max_scroll;
		const float page_step = ((body_h - 80.0f) > 120.0f) ? ((body_h - 80.0f) * 0.85f) : 120.0f;

		if(tui_key_repeat(KEY_PAGE_DOWN, &av->key_repeat_ms)) *kscroll += page_step;
		else if(tui_key_repeat(KEY_PAGE_UP, &av->key_repeat_ms)) *kscroll -= page_step;
		else if(tui_key_repeat(KEY_DOWN, &av->key_repeat_ms)) *kscroll += 48.0f;
		else if(tui_key_repeat(KEY_UP, &av->key_repeat_ms)) *kscroll -= 48.0f;
		else if(IsKeyPressed(KEY_HOME)) *kscroll = 0.0f;
		else if(IsKeyPressed(KEY_END)) *kscroll = kmax;

		if(*kscroll < 0.0f) *kscroll = 0.0f;
		if(*kscroll > kmax) *kscroll = kmax;
	}

	//
	// LEFT PANEL: FINDINGS
	//
	{
		char rtag[64];
		if(av->data.num_passes > 1) snprintf(rtag, sizeof(rtag), "%d items in %d passes", av->data.num_findings, av->data.num_passes);
		else if(av->data.has_findings) snprintf(rtag, sizeof(rtag), "%d item%s", av->data.num_findings, (1 == av->data.num_findings) ? "" : "s");
		else snprintf(rtag, sizeof(rtag), "as they are proven");

		const Color left_border = av->data.has_findings ? ((0 == av->active_pane) ? TUI_GREEN : TUI_BORDER_HI) : TUI_BORDER;
		tui_box(left_r, "FINDINGS", rtag, left_border, av->data.has_findings ? TUI_GREEN : TUI_MUTED, TUI_PANEL, font_bold);

		// Under the findings: their directory, in the session's. The findings, the report, the movies and the
		// pictures are written there as they come, so there is nothing to save, only somewhere to look.
		const float foot_h = av->dir_shown ? 62.0f : 42.0f;
		const Rectangle open_r = { left_r.x + 12.0f, left_r.y + left_r.height - foot_h, left_r.width - 24.0f, 30.0f };
		if(tui_action(open_r, "O", "Open Findings Dir", font_reg, font_bold, TUI_GREEN, av->data.has_findings, bg_input)
			|| (bg_input && IsKeyPressed(KEY_O)))
		{
			plat_mkdir_p(av->data.findings_dir);
			plat_open_dir(av->data.findings_dir);
			av->dir_shown = true;
		}
		if(av->dir_shown)
		{
			draw_path_tail(font_reg, av->data.findings_dir, open_r.x + 2.0f, open_r.y + 36.0f, open_r.width - 4.0f, 12.5f, TUI_TEAL);
		}

		if(!av->data.has_findings)
		{
			av->findings_max_scroll = 0.0f;
			const Rectangle eclip = { left_r.x + 12.0f, left_r.y + 22.0f, left_r.width - 24.0f, left_r.height - 30.0f - foot_h };
			BeginScissorMode((int)eclip.x, (int)eclip.y, (int)eclip.width, (int)eclip.height);
			layout_wrapped_text(font_reg,
				"Findings appear here as the AI proves them, one group for every pass it makes.\n\nWatch live progress updates on the right, or switch to TAS Research (Alt+2) to chat.",
				eclip.width - 8.0f, 13.5f, true, eclip.x + 4.0f, eclip.y + 6.0f, eclip.y + eclip.height, TUI_MUTED);
			EndScissorMode();
		}
		else
		{
			const float sb_w = 12.0f;
			const Rectangle inner = { left_r.x + 12.0f, left_r.y + 22.0f, left_r.width - 24.0f - sb_w - 4.0f, left_r.height - 30.0f - foot_h };
			const Rectangle sb_track = { inner.x + inner.width + 6.0f, inner.y, sb_w, inner.height };

			if(bg_input && CheckCollisionPointRec(GetMousePosition(), left_r))
			{
				const float wh = av->wheel;
				if(0.0f != wh) av->findings_scroll -= wh * 48.0f;
			}
			if(av->findings_scroll < 0.0f) av->findings_scroll = 0.0f;
			if(av->findings_scroll > av->findings_max_scroll) av->findings_scroll = av->findings_max_scroll;

			BeginScissorMode((int)inner.x, (int)inner.y, (int)inner.width, (int)inner.height);
			float fy = inner.y - av->findings_scroll;
			const bool can_click = bg_input && CheckCollisionPointRec(GetMousePosition(), inner) && (0 == av->sb_drag_pane);
			const finding_item_t *play = NULL;
			const finding_pass_t *movie = NULL;
			int how = 0;

			// The passes, the newest first: each under its header, with its summary, its movie and its findings.
			for(int pi = av->data.num_passes - 1; pi >= 0; --pi)
			{
				finding_pass_t *ps = av->data.passes + pi;
				const bool shut = pass_shut(av, ps, pi == (av->data.num_passes - 1));
				fy += draw_pass_header(av, ps, shut, inner, fy, font_reg, font_bold, can_click) + 8.0f;
				if(shut)
				{
					continue;
				}

				if(ps->summary[0])
				{
					const float sum_full_h = box_text_full_h(font_reg, ps->summary, inner.width - 20.0f, 13.0f, BOX_TEXT_MAX_H);
					const float sum_text_h = (sum_full_h > BOX_TEXT_MAX_H) ? BOX_TEXT_MAX_H : sum_full_h;
					const float sbox_h = ((28.0f + sum_text_h + 10.0f) > 64.0f) ? (28.0f + sum_text_h + 10.0f) : 64.0f;
					const Rectangle sbox = { inner.x, fy, inner.width, sbox_h };
					if(((sbox.y + sbox.height) >= inner.y) && (sbox.y <= (inner.y + inner.height)))
					{
						DrawRectangleRec(sbox, TUI_BG);
						DrawRectangleLines((int)sbox.x, (int)sbox.y, (int)sbox.width, (int)sbox.height, TUI_BORDER);
						DrawTextEx(font_bold, "SUMMARY", (Vector2){ sbox.x + 10.0f, sbox.y + 6.0f }, 12.0f, 0.0f, TUI_CYAN);
						draw_box_text(av, BOX_SUMMARY, ps->id, 0, font_reg, ps->summary, sum_full_h, sbox.x + 10.0f, sbox.y + 24.0f, sbox.width - 20.0f, 13.0f,
							BOX_TEXT_MAX_H, TUI_BRIGHT, &inner, can_click);
					}
					fy += sbox_h + 10.0f;
				}

				if(ps->movie[0] && plat_file_exists(ps->movie))
				{
					const Rectangle mr = { inner.x, fy, inner.width, 100.0f };
					const int asked = draw_movie_card(ps, mr, inner, font_reg, font_bold, can_click);
					if(asked)
					{
						movie = ps;
						how = asked;
					}
					fy += mr.height + 10.0f;
				}

				for(int i = 0; i < ps->count; ++i)
				{
					finding_item_t *f = av->data.findings + ps->first + i;
					bool asked = false;
					fy += draw_finding_card(av, ps->id, f, inner, fy, font_reg, font_bold, bg_input, &asked, &opened_popup_this_frame) + 10.0f;
					if(asked)
					{
						play = f;
					}
				}
				fy += 6.0f;
			}
			const float total_h = (fy + av->findings_scroll) - inner.y;
			av->findings_max_scroll = (total_h > inner.height) ? (total_h - inner.height) : 0.0f;
			EndScissorMode();

			draw_tui_scrollbar(av, 1, sb_track, total_h, inner.height, &av->findings_scroll, bg_input);

			if(play)
			{
				open_finding_replay(av, play, rom_path, font_reg, font_bold);
			}
			else if(MOVIE_ALONE == how)
			{
				open_movie_replay(av, movie, rom_path, font_reg, font_bold);
			}
			else if(how)
			{
				open_movie_diff(av, movie, rom_path, MOVIE_BOTH == how);
			}
		}
	}

	//
	// RIGHT PANEL: LIVE ACTIVITY FEED (newest first, with NES frame thumbnails)
	//
	{
		char atag[48];
		snprintf(atag, sizeof(atag), "%d update%s", av->data.num_items, (1 == av->data.num_items) ? "" : "s");
		const Color right_border = (1 == av->active_pane) ? TUI_BORDER_HI : TUI_BORDER;
		tui_box(right_r, "LIVE ACTIVITY", atag, right_border, TUI_CYAN, TUI_PANEL, font_bold);

		const float sb_w = 12.0f;
		const Rectangle inner = { right_r.x + 12.0f, right_r.y + 20.0f, right_r.width - 24.0f - sb_w - 4.0f, right_r.height - 32.0f };
		const Rectangle sb_track = { inner.x + inner.width + 6.0f, inner.y, sb_w, inner.height };

		if(bg_input && CheckCollisionPointRec(GetMousePosition(), right_r))
		{
			const float wh = av->wheel;
			if(0.0f != wh) av->progress_scroll -= wh * 48.0f;
		}
		if(av->progress_scroll < 0.0f) av->progress_scroll = 0.0f;
		if(av->progress_scroll > av->progress_max_scroll) av->progress_scroll = av->progress_max_scroll;

		float total_h = 0.0f;
		BeginScissorMode((int)inner.x, (int)inner.y, (int)inner.width, (int)inner.height);
		if(0 == av->data.num_items)
		{
			layout_wrapped_text(font_reg,
				"No progress updates yet.\n\nAs the AI maps the game, tests ideas, and runs searches, live updates and NES frame snapshots will stream here.",
				inner.width - 12.0f, 13.5f, true, inner.x + 6.0f, inner.y + 10.0f, inner.y + inner.height, TUI_MUTED);
		}
		else
		{
			float py = inner.y - av->progress_scroll;
			for(int i = av->data.num_items - 1; i >= 0; --i)
			{
				activity_item_t *it = av->data.items + i;
				const int thumb = item_thumb(av, it->screenshot, &it->thumb);
				const bool has_thumb = thumb_there(av, thumb);
				const float tw = has_thumb ? 96.0f : 0.0f;
				const float th = has_thumb ? 84.0f : 0.0f;
				const float max_tw = inner.width - 20.0f - (has_thumb ? (tw + 12.0f) : 0.0f);
				// Every update is laid out for its height, in sight or not: once for a width.
				if((it->text_w != max_tw) || (it->text_h <= 0.0f))
				{
					it->text_w = max_tw;
					it->text_h = box_text_full_h(font_reg, it->message, max_tw, 13.0f, BOX_TEXT_MAX_H);
				}
				const float msg_h = (it->text_h > BOX_TEXT_MAX_H) ? BOX_TEXT_MAX_H : it->text_h;
				float card_h = 34.0f + msg_h + 10.0f;
				const float min_h = has_thumb ? (th + 14.0f) : 58.0f;
				if(card_h < min_h) card_h = min_h;

				const Rectangle cr = { inner.x, py, inner.width, card_h };

				if(((cr.y + cr.height) >= inner.y) && (cr.y <= (inner.y + inner.height)))
				{
					const Color kc = kind_color(it->kind);
					DrawRectangleRec(cr, TUI_BG);
					DrawRectangleLines((int)cr.x, (int)cr.y, (int)cr.width, (int)cr.height, TUI_BORDER);
					DrawRectangle((int)cr.x, (int)cr.y, 3, (int)cr.height, kc);

					char hdr[64];
					snprintf(hdr, sizeof(hdr), "%s  f%d", it->time, it->frame);
					tui_badge(cr.x + 10.0f, cr.y + 8.0f, it->kind, TUI_SEL_BG, kc, font_bold);
					const float bw = badge_width(font_bold, it->kind);
					draw_text_ellipsized(font_reg, hdr, cr.x + 10.0f + bw + 6.0f, cr.y + 11.0f, max_tw - bw - 6.0f, 12.0f, TUI_MUTED);

					draw_box_text(av, BOX_UPDATE, it->id, 0, font_reg, it->message, it->text_h, cr.x + 10.0f, cr.y + 34.0f, max_tw, 13.0f, BOX_TEXT_MAX_H, TUI_TEXT,
						&inner, bg_input && (0 == av->sb_drag_pane));

					Texture2D *tex = has_thumb ? thumb_tex(av, thumb) : NULL;
					if(tex)
					{
						const Rectangle tbox = { cr.x + cr.width - tw - 8.0f, cr.y + 7.0f, tw, th };
						if(draw_clickable_thumb(tex, tbox, inner, bg_input && (0 == av->sb_drag_pane), kc, font_bold))
						{
							open_image_popup(av, it->screenshot, kind_label(it->kind), it->message, it->message, hdr, kc);
							opened_popup_this_frame = true;
						}
					}
				}
				py += card_h + 8.0f;
			}
			total_h = (py + av->progress_scroll) - inner.y;
		}
		av->progress_max_scroll = (total_h > inner.height) ? (total_h - inner.height) : 0.0f;
		EndScissorMode();

		draw_tui_scrollbar(av, 2, sb_track, total_h, inner.height, &av->progress_scroll, bg_input);
	}

	// Bottom TUI shortcut bar
	if(av->data.has_findings)
	{
		static const tui_hint_t hints[] = {
			{ "PgUp/PgDn", "Scroll" },
			{ "Tab", "Switch Pane" },
			{ "Click Image", "Enlarge" },
			{ "Click Pass", "Fold" },
			{ "O", "Open Findings Dir" }
		};
		tui_footer(hints, 5, font_reg, font_bold);
	}
	else
	{
		static const tui_hint_t hints[] = {
			{ "PgUp/PgDn", "Scroll" },
			{ "Click Image", "Enlarge" },
			{ "O", "Open Findings Dir" }
		};
		tui_footer(hints, 3, font_reg, font_bold);
	}

	// Image lightbox modal on top of everything in the Activity tab
	if(av->img_popup_open)
	{
		draw_image_popup(av, rect, font_reg, font_bold, allow_input && !opened_popup_this_frame);
	}
	if(av->diff_open)
	{
		draw_movie_diff(av, rect, font_reg, font_bold, allow_input);
	}
}
