#include "activity_view.h"
#include "plat.h"
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void unload_thumbs(activity_view_t *av)
{
	for(int i = 0; i < av->num_thumbs; ++i)
	{
		if(av->thumbs[i].valid && av->thumbs[i].tex.id)
		{
			UnloadTexture(av->thumbs[i].tex);
		}
	}
	av->num_thumbs = 0;
}

static void stop_replay(activity_view_t *av)
{
	if(av->replay_open)
	{
		emu_view_shutdown(&av->replay_emu);
		av->replay_open = false;
	}
}

void activity_view_init(activity_view_t *av, const char *repo_root, const char *save_dir)
{
	memset(av, 0, sizeof(*av));
	activity_data_init(&av->data, repo_root, save_dir);
}

void activity_view_reset(activity_view_t *av)
{
	stop_replay(av);
	unload_thumbs(av);
	activity_data_reset_files(&av->data);
	av->findings_scroll = 0.0f;
	av->progress_scroll = 0.0f;
	av->saved_msg[0] = 0;
	av->saved_until = 0;
	av->replay_err[0] = 0;
}

void activity_view_shutdown(activity_view_t *av)
{
	stop_replay(av);
	unload_thumbs(av);
}

void activity_view_poll(activity_view_t *av)
{
	activity_data_poll(&av->data);
}

static Texture2D *get_thumb(activity_view_t *av, const char *path)
{
	if(!path || !*path)
	{
		return NULL;
	}
	for(int i = 0; i < av->num_thumbs; ++i)
	{
		if(0 == strcmp(av->thumbs[i].path, path))
		{
			return av->thumbs[i].valid ? &av->thumbs[i].tex : NULL;
		}
	}
	if((av->num_thumbs >= ACTIVITY_MAX_THUMBS) || !plat_file_exists(path))
	{
		return NULL;
	}
	activity_thumb_t *th = av->thumbs + av->num_thumbs++;
	memset(th, 0, sizeof(*th));
	snprintf(th->path, sizeof(th->path), "%s", path);
	Image img = LoadImage(path);
	if(img.data)
	{
		th->tex = LoadTextureFromImage(img);
		UnloadImage(img);
		th->valid = (0 != th->tex.id);
	}
	return th->valid ? &th->tex : NULL;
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

static float draw_wrapped_block(Font font, const char *text, float x, float y, float max_w, float max_y, float font_size, Color col)
{
	const float line_h = font_size * 1.32f;
	float cx = x, cy = y;
	const char *p = text;
	while(*p && (cy <= max_y))
	{
		if('\n' == *p)
		{
			cx = x;
			cy += line_h;
			++p;
			continue;
		}
		// Grab next word + following space
		const char *wstart = p;
		while(*p && (' ' != *p) && ('\n' != *p)) ++p;
		if(' ' == *p) ++p;
		char word[256];
		const size_t wl = (size_t)(p - wstart);
		const size_t copy_l = (wl < (sizeof(word) - 1)) ? wl : (sizeof(word) - 1);
		memcpy(word, wstart, copy_l);
		word[copy_l] = 0;

		const Vector2 sz = MeasureTextEx(font, word, font_size, 0.0f);
		if((cx > x) && ((cx + sz.x) > (x + max_w)))
		{
			cx = x;
			cy += line_h;
			if(cy > max_y) break;
		}
		DrawTextEx(font, word, (Vector2){ cx, cy }, font_size, 0.0f, col);
		cx += sz.x;
	}
	return (cy - y) + line_h;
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
	snprintf(av->replay_title, sizeof(av->replay_title), "%s", f->title);
	snprintf(av->replay_desc, sizeof(av->replay_desc), "%.511s", f->description);
	av->replay_open = true;
	return true;
}

static void draw_inline_replay(activity_view_t *av, Rectangle rect, Font font_reg, Font font_bold)
{
	DrawRectangleRec(rect, TUI_BG);
	const float side_w = 340.0f;
	const Rectangle emu_r = { rect.x, rect.y, rect.width - side_w, rect.height };
	const Rectangle side_r = { rect.x + rect.width - side_w, rect.y, side_w, rect.height };

	if(IsKeyPressed(KEY_ESCAPE))
	{
		stop_replay(av);
		return;
	}
	if(IsKeyPressed(KEY_R))
	{
		emu_view_restart_replay(&av->replay_emu);
	}

	emu_view_update(&av->replay_emu, true, false);
	DrawRectangleRec(emu_r, BLACK);
	emu_view_draw(&av->replay_emu, emu_r, true);

	DrawRectangleRec(side_r, TUI_BG);
	DrawLine((int)side_r.x, (int)side_r.y, (int)side_r.x, (int)(side_r.y + side_r.height), TUI_BORDER_HI);

	const float px = side_r.x + 14.0f;
	const float pw = side_r.width - 28.0f;
	float y = side_r.y + 16.0f;

	tui_badge(px, y, "FINDING REPLAY", TUI_GREEN, TUI_BAR_BG, font_bold);
	y += 30.0f;
	DrawTextEx(font_bold, av->replay_title, (Vector2){ px, y }, 15.0f, 0.0f, TUI_BRIGHT);
	y += 24.0f;

	char fmeta[128];
	if(av->replay_hit_frame >= 0)
	{
		snprintf(fmeta, sizeof(fmeta), "Start: f%u  ->  Hit: f%d", av->replay_start_frame, av->replay_hit_frame);
	}
	else
	{
		snprintf(fmeta, sizeof(fmeta), "Start: f%u", av->replay_start_frame);
	}
	DrawTextEx(font_reg, fmeta, (Vector2){ px, y }, 13.0f, 0.0f, TUI_CYAN);
	y += 26.0f;

	const Rectangle dbox = { px, y, pw, 160.0f };
	tui_box(dbox, "DESCRIPTION", NULL, TUI_BORDER, TUI_TEAL, TUI_PANEL, font_bold);
	draw_wrapped_block(font_reg, av->replay_desc, dbox.x + 10.0f, dbox.y + 18.0f, dbox.width - 20.0f, dbox.y + dbox.height - 16.0f, 13.0f, TUI_TEXT);
	y += dbox.height + 18.0f;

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
		DrawTextEx(font_reg, keys[i], (Vector2){ cbox.x + 10.0f, ky }, 12.5f, 0.0f, (0 == i) ? TUI_GREEN : TUI_TEXT);
		ky += 20.0f;
	}

	if(tui_action((Rectangle){ px, side_r.y + side_r.height - 94.0f, pw, 36.0f }, "R", "Restart from Start Frame", font_reg, font_bold, TUI_CYAN, false, true))
	{
		emu_view_restart_replay(&av->replay_emu);
	}
	if(tui_action((Rectangle){ px, side_r.y + side_r.height - 48.0f, pw, 36.0f }, "Esc", "Close Replay", font_reg, font_bold, TUI_AMBER, true, true))
	{
		stop_replay(av);
	}
}

void activity_view_draw(activity_view_t *av, Rectangle rect, const char *rom_path, const char *chat_log_path, const char *stats_json_path, Font font_reg, Font font_bold)
{
	if(av->replay_open)
	{
		draw_inline_replay(av, rect, font_reg, font_bold);
		return;
	}

	DrawRectangleRec(rect, TUI_BG);

	const float pad = 16.0f;
	const float w = rect.width - (pad * 2.0f);
	float y = rect.y + pad + 4.0f;

	if(av->replay_err[0])
	{
		const Rectangle er = { rect.x + pad, y, w, 32.0f };
		DrawRectangleRec(er, (Color){ 46, 18, 28, 255 });
		DrawRectangleLines((int)er.x, (int)er.y, (int)er.width, (int)er.height, TUI_RED);
		DrawTextEx(font_bold, av->replay_err, (Vector2){ er.x + 12.0f, er.y + 8.0f }, 13.0f, 0.0f, TUI_RED);
		y += 40.0f;
	}

	if(plat_get_ms() < av->saved_until)
	{
		const Rectangle sr = { rect.x + pad, y, w, 32.0f };
		DrawRectangleRec(sr, (Color){ 18, 62, 46, 255 });
		DrawRectangleLines((int)sr.x, (int)sr.y, (int)sr.width, (int)sr.height, TUI_GREEN);
		DrawTextEx(font_bold, av->saved_msg, (Vector2){ sr.x + 12.0f, sr.y + 8.0f }, 13.0f, 0.0f, TUI_GREEN);
		y += 40.0f;
	}

	const float body_h = (rect.y + rect.height - pad) - y;
	const float gap = 16.0f;

	// Left/Right split: Left = Final Findings (54%), Right = Live Activity Feed (46%)
	const float left_w = av->data.has_findings ? (w * 0.56f) : (w * 0.36f);
	const float right_w = w - left_w - gap;
	const Rectangle left_r = { rect.x + pad, y, left_w, body_h };
	const Rectangle right_r = { rect.x + pad + left_w + gap, y, right_w, body_h };

	//
	// LEFT PANEL: FINAL FINDINGS
	//
	{
		char rtag[64];
		if(av->data.has_findings) snprintf(rtag, sizeof(rtag), "%d item%s  |  %s", av->data.num_findings, (1 == av->data.num_findings) ? "" : "s", av->data.findings_time);
		else snprintf(rtag, sizeof(rtag), "populated when run completes");

		tui_box(left_r, "FINAL FINDINGS", rtag, av->data.has_findings ? TUI_GREEN : TUI_BORDER, av->data.has_findings ? TUI_GREEN : TUI_MUTED, TUI_PANEL, font_bold);

		// Save Result button in top-right of Final Findings panel
		const bool can_save = av->data.has_findings || (av->data.num_items > 0);
		if(tui_action((Rectangle){ left_r.x + left_r.width - 172.0f, left_r.y + 14.0f, 158.0f, 30.0f }, "S", "Save Result", font_reg, font_bold, TUI_GREEN, av->data.has_findings, can_save)
			|| (can_save && IsKeyPressed(KEY_S)))
		{
			char saved_dir[1024] = { 0 };
			if(activity_save_result(&av->data, rom_path, chat_log_path, stats_json_path, saved_dir, sizeof(saved_dir)))
			{
				snprintf(av->saved_msg, sizeof(av->saved_msg), "Saved result bundle to: %.1180s", saved_dir);
				av->saved_until = plat_get_ms() + 6000;
			}
		}

		if(!av->data.has_findings)
		{
			DrawTextEx(font_reg,
				"Final findings will appear here once the\nAI finishes its research and calls\nreport_findings at the end of the run.\n\nWatch live progress updates on the right,\nor switch to TAS Research (Alt+2) to chat.",
				(Vector2){ left_r.x + 16.0f, left_r.y + 58.0f }, 13.5f, 0.0f, TUI_MUTED);
		}
		else
		{
			const Rectangle inner = { left_r.x + 12.0f, left_r.y + 52.0f, left_r.width - 24.0f, left_r.height - 64.0f };
			if(CheckCollisionPointRec(GetMousePosition(), inner))
			{
				const float wh = GetMouseWheelMove();
				if(0.0f != wh) av->findings_scroll -= wh * 42.0f;
			}
			if(av->findings_scroll < 0.0f) av->findings_scroll = 0.0f;

			BeginScissorMode((int)inner.x, (int)inner.y, (int)inner.width, (int)inner.height);
			float fy = inner.y - av->findings_scroll;

			// Summary box
			const Rectangle sbox = { inner.x, fy, inner.width - 6.0f, 76.0f };
			DrawRectangleRec(sbox, TUI_BG);
			DrawRectangleLines((int)sbox.x, (int)sbox.y, (int)sbox.width, (int)sbox.height, TUI_BORDER);
			DrawTextEx(font_bold, "SUMMARY", (Vector2){ sbox.x + 10.0f, sbox.y + 6.0f }, 12.0f, 0.0f, TUI_CYAN);
			draw_wrapped_block(font_reg, av->data.findings_summary, sbox.x + 10.0f, sbox.y + 22.0f, sbox.width - 20.0f, sbox.y + sbox.height - 10.0f, 13.0f, TUI_BRIGHT);
			fy += sbox.height + 12.0f;

			// Typed finding cards
			int play_idx = -1;
			for(int i = 0; i < av->data.num_findings; ++i)
			{
				const finding_item_t *f = av->data.findings + i;
				Texture2D *thumb = get_thumb(av, f->screenshot);
				const bool playable = (0 != f->fm2[0]) && plat_file_exists(f->fm2);
				const float card_h = playable ? 148.0f : 118.0f;
				const Rectangle cr = { inner.x, fy, inner.width - 6.0f, card_h };

				if(((cr.y + cr.height) >= inner.y) && (cr.y <= (inner.y + inner.height)))
				{
					const Color fc = finding_color(f->type);
					DrawRectangleRec(cr, TUI_BG);
					DrawRectangleLines((int)cr.x, (int)cr.y, (int)cr.width, (int)cr.height, fc);
					DrawRectangle((int)cr.x, (int)cr.y, 4, (int)cr.height, fc);

					tui_badge(cr.x + 12.0f, cr.y + 10.0f, finding_label(f->type), TUI_SEL_BG, fc, font_bold);
					DrawTextEx(font_bold, f->title, (Vector2){ cr.x + 122.0f, cr.y + 12.0f }, 14.5f, 0.0f, TUI_BRIGHT);

					// Frame metadata line
					char meta[160] = { 0 };
					size_t mp_len = 0;
					if(f->start_frame >= 0) mp_len += (size_t)snprintf(meta + mp_len, sizeof(meta) - mp_len, "start f%d  ", f->start_frame);
					if(f->hit_frame >= 0) mp_len += (size_t)snprintf(meta + mp_len, sizeof(meta) - mp_len, "hit f%d  ", f->hit_frame);
					if(f->frames_saved != 0) mp_len += (size_t)snprintf(meta + mp_len, sizeof(meta) - mp_len, "(%d frames saved)  ", f->frames_saved);
					if(playable) snprintf(meta + mp_len, sizeof(meta) - mp_len, "%s", f->verified ? "[verified]" : "[unverified]");
					if(meta[0])
					{
						DrawTextEx(font_reg, meta, (Vector2){ cr.x + 12.0f, cr.y + 36.0f }, 12.5f, 0.0f, TUI_TEAL);
					}

					const float thumb_w = thumb ? 128.0f : 0.0f;
					const float text_w = cr.width - 24.0f - (thumb ? (thumb_w + 12.0f) : 0.0f);
					draw_wrapped_block(font_reg, f->description, cr.x + 12.0f, cr.y + (meta[0] ? 56.0f : 38.0f), text_w, cr.y + card_h - (playable ? 44.0f : 12.0f), 13.0f, TUI_TEXT);

					if(thumb)
					{
						const float th = 120.0f;
						const Rectangle tr = { cr.x + cr.width - thumb_w - 10.0f, cr.y + 12.0f, thumb_w, th };
						DrawTexturePro(*thumb,
							(Rectangle){ 0.0f, 0.0f, (float)thumb->width, (float)thumb->height },
							tr, (Vector2){ 0.0f, 0.0f }, 0.0f, WHITE);
						DrawRectangleLines((int)tr.x, (int)tr.y, (int)tr.width, (int)tr.height, TUI_BORDER);
					}

					if(playable)
					{
						char plabel[64];
						if(f->start_frame >= 0) snprintf(plabel, sizeof(plabel), "Play from frame %d", f->start_frame);
						else snprintf(plabel, sizeof(plabel), "Play Replay");
						const Rectangle pbtn = { cr.x + 12.0f, cr.y + card_h - 36.0f, 224.0f, 28.0f };
						if(tui_action(pbtn, "PLAY", plabel, font_reg, font_bold, TUI_GREEN, false, true))
						{
							play_idx = i;
						}
					}
				}
				fy += card_h + 10.0f;
			}
			const float total_h = (fy + av->findings_scroll) - inner.y;
			const float max_sc = (total_h > inner.height) ? (total_h - inner.height) : 0.0f;
			if(av->findings_scroll > max_sc) av->findings_scroll = max_sc;
			EndScissorMode();

			if(play_idx >= 0)
			{
				open_finding_replay(av, av->data.findings + play_idx, rom_path, font_reg, font_bold);
			}
		}
	}

	//
	// RIGHT PANEL: LIVE ACTIVITY FEED (newest first, with NES frame thumbnails)
	//
	{
		char atag[48];
		snprintf(atag, sizeof(atag), "%d update%s", av->data.num_items, (1 == av->data.num_items) ? "" : "s");
		tui_box(right_r, "LIVE ACTIVITY", atag, TUI_BORDER_HI, TUI_CYAN, TUI_PANEL, font_bold);

		const Rectangle inner = { right_r.x + 12.0f, right_r.y + 20.0f, right_r.width - 24.0f, right_r.height - 32.0f };
		if(CheckCollisionPointRec(GetMousePosition(), inner))
		{
			const float wh = GetMouseWheelMove();
			if(0.0f != wh) av->progress_scroll -= wh * 42.0f;
		}
		if(av->progress_scroll < 0.0f) av->progress_scroll = 0.0f;

		BeginScissorMode((int)inner.x, (int)inner.y, (int)inner.width, (int)inner.height);
		if(0 == av->data.num_items)
		{
			DrawTextEx(font_reg,
				"No progress updates yet.\n\nAs the AI maps the game, tests ideas, and runs searches,\nlive updates and NES frame snapshots will stream here.",
				(Vector2){ inner.x + 8.0f, inner.y + 12.0f }, 13.5f, 0.0f, TUI_MUTED);
		}
		else
		{
			float py = inner.y - av->progress_scroll;
			for(int i = av->data.num_items - 1; i >= 0; --i)
			{
				const activity_item_t *it = av->data.items + i;
				Texture2D *thumb = get_thumb(av, it->screenshot);
				const float card_h = thumb ? 96.0f : 64.0f;
				const Rectangle cr = { inner.x, py, inner.width - 4.0f, card_h };

				if(((cr.y + cr.height) >= inner.y) && (cr.y <= (inner.y + inner.height)))
				{
					const Color kc = kind_color(it->kind);
					DrawRectangleRec(cr, TUI_BG);
					DrawRectangleLines((int)cr.x, (int)cr.y, (int)cr.width, (int)cr.height, TUI_BORDER);
					DrawRectangle((int)cr.x, (int)cr.y, 3, (int)cr.height, kc);

					char hdr[64];
					snprintf(hdr, sizeof(hdr), "%s  f%d", it->time, it->frame);
					tui_badge(cr.x + 10.0f, cr.y + 8.0f, it->kind, TUI_SEL_BG, kc, font_bold);
					DrawTextEx(font_reg, hdr, (Vector2){ cr.x + 104.0f, cr.y + 11.0f }, 12.0f, 0.0f, TUI_MUTED);

					const float tw = thumb ? 96.0f : 0.0f;
					const float max_tw = cr.width - 20.0f - (thumb ? (tw + 10.0f) : 0.0f);
					draw_wrapped_block(font_reg, it->message, cr.x + 10.0f, cr.y + 34.0f, max_tw, cr.y + card_h - 10.0f, 13.0f, TUI_TEXT);

					if(thumb)
					{
						const Rectangle tr = { cr.x + cr.width - tw - 8.0f, cr.y + 6.0f, tw, card_h - 12.0f };
						DrawTexturePro(*thumb,
							(Rectangle){ 0.0f, 0.0f, (float)thumb->width, (float)thumb->height },
							tr, (Vector2){ 0.0f, 0.0f }, 0.0f, WHITE);
						DrawRectangleLines((int)tr.x, (int)tr.y, (int)tr.width, (int)tr.height, TUI_BORDER);
					}
				}
				py += card_h + 8.0f;
			}
			const float total_h = (py + av->progress_scroll) - inner.y;
			const float max_sc = (total_h > inner.height) ? (total_h - inner.height) : 0.0f;
			if(av->progress_scroll > max_sc) av->progress_scroll = max_sc;
		}
		EndScissorMode();
	}
}
