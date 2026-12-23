#include "stats_view.h"
#include "plat.h"
#include "session_store.h"
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MASTER_HZ (236250000.0 / 11.0)

static bool jfind_u64(const char *s, const char *key, u64 *out)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(s, pat);
	if(!p) return false;
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p)) ++p;
	char *end = NULL;
	const unsigned long long v = strtoull(p, &end, 10);
	if(end == p) return false;
	*out = (u64)v;
	return true;
}

static bool jfind_dbl(const char *s, const char *key, double *out)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(s, pat);
	if(!p) return false;
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p)) ++p;
	char *end = NULL;
	const double v = strtod(p, &end);
	if(end == p) return false;
	*out = v;
	return true;
}

static bool jfind_bool(const char *s, const char *key, bool *out)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(s, pat);
	if(!p) return false;
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p)) ++p;
	if(0 == strncmp(p, "true", 4)) { *out = true; return true; }
	if(0 == strncmp(p, "false", 5)) { *out = false; return true; }
	return false;
}

static bool jfind_str(const char *s, const char *key, char *out, size_t cap)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	const char *p = strstr(s, pat);
	if(!p) return false;
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p)) ++p;
	if('"' != *p) return false;
	++p;
	size_t n = 0;
	while(*p && ('"' != *p))
	{
		if(('\\' == *p) && p[1]) ++p;
		if((n + 1) < cap) out[n++] = *p;
		++p;
	}
	out[n] = 0;
	return true;
}

static void parse_history(stats_view_t *sv, const char *json)
{
	const int had = sv->num_history;
	sv->num_history = 0;
	const char *p = strstr(json, "\"history\"");
	if(!p) return;
	p = strchr(p, '[');
	if(!p) return;
	++p;
	while(*p && (']' != *p))
	{
		const char *ob = strchr(p, '{');
		if(!ob) break;
		const char *cb = strchr(ob, '}');
		if(!cb) break;
		char item[512];
		const size_t ilen = (size_t)(cb - ob + 1);
		if(ilen < sizeof(item))
		{
			memcpy(item, ob, ilen);
			item[ilen] = 0;
			if(sv->num_history == sv->cap_history)
			{
				sv->cap_history = sv->cap_history ? (sv->cap_history * 2) : 256;
				sv->history = (stats_hist_item_t *)realloc(sv->history, (size_t)sv->cap_history * sizeof(*sv->history));
				if(!sv->history)
				{
					abort();
				}
			}
			stats_hist_item_t *h = sv->history + sv->num_history;
			memset(h, 0, sizeof(*h));
			jfind_dbl(item, "ts", &h->ts);
			jfind_str(item, "tool", h->tool, sizeof(h->tool));
			jfind_u64(item, "delta_frames", &h->delta_frames);
			jfind_dbl(item, "delta_seconds", &h->delta_seconds);
			jfind_u64(item, "total_frames", &h->total_frames);
			jfind_dbl(item, "fps", &h->fps);
			++sv->num_history;
		}
		p = cb + 1;
	}
	// A list that is scrolled down stays on the rows it shows: the new ones come in above them.
	if((sv->log_scroll > 0) && (sv->num_history > had))
	{
		sv->log_scroll += sv->num_history - had;
	}
}

void stats_view_free(stats_view_t *sv)
{
	free(sv->history);
	sv->history = NULL;
	sv->num_history = 0;
	sv->cap_history = 0;
}

void stats_view_init(stats_view_t *sv, const char *save_dir)
{
	memset(sv, 0, sizeof(*sv));
	studio_session_path(save_dir, SESSION_LOGS, "stats.json", sv->stats_path, sizeof(sv->stats_path));
	studio_session_path(save_dir, SESSION_TEMP, "live.json", sv->live_path, sizeof(sv->live_path));
	sv->opened_at = (double)time(NULL);
}

void stats_view_reset_files(stats_view_t *sv)
{
	plat_remove_file(sv->stats_path);
	plat_remove_file(sv->live_path);
	const char sp[1024] = { 0 };
	(void)sp;
	char saved_stats[1024], saved_live[1024];
	snprintf(saved_stats, sizeof(saved_stats), "%s", sv->stats_path);
	snprintf(saved_live, sizeof(saved_live), "%s", sv->live_path);
	stats_view_free(sv);
	memset(sv, 0, sizeof(*sv));
	snprintf(sv->stats_path, sizeof(sv->stats_path), "%s", saved_stats);
	snprintf(sv->live_path, sizeof(sv->live_path), "%s", saved_live);
}

void stats_view_poll(stats_view_t *sv)
{
	const u64 now = plat_get_ms();
	if((now - sv->last_poll_ms) < 200)
	{
		return;
	}
	sv->last_poll_ms = now;

	const u64 sm = plat_file_mtime_ms(sv->stats_path);
	if(sm && (sm != sv->stats_mtime))
	{
		char *buf = NULL;
		if(plat_read_file(sv->stats_path, &buf, NULL))
		{
			u64 branch_u = 0, frame_u = 0, threads_u = 0, tc_u = 0;
			sv->has_data = true;
			sv->stats_mtime = sm;
			jfind_str(buf, "rom", sv->rom, sizeof(sv->rom));
			if(jfind_u64(buf, "branch", &branch_u)) sv->branch = (int)branch_u;
			if(jfind_u64(buf, "frame", &frame_u)) sv->frame = (u32)frame_u;
			jfind_u64(buf, "search_frames", &sv->search_frames);
			jfind_u64(buf, "session_frames", &sv->session_frames);
			jfind_u64(buf, "searches", &sv->searches);
			jfind_u64(buf, "sequences", &sv->sequences);
			jfind_dbl(buf, "search_seconds", &sv->search_seconds);
			jfind_dbl(buf, "thread_seconds", &sv->thread_seconds);
			jfind_u64(buf, "frame_clocks", &sv->frame_clocks);
			if(jfind_u64(buf, "threads", &threads_u)) sv->threads = (u32)threads_u;
			if(jfind_u64(buf, "tool_calls", &tc_u)) sv->tool_calls = (u32)tc_u;
			jfind_dbl(buf, "tool_seconds", &sv->tool_seconds);
			jfind_dbl(buf, "stats_since", &sv->stats_since);
			jfind_dbl(buf, "updated_at", &sv->updated_at);
			sv->active_tool[0] = 0;
			jfind_str(buf, "active_tool", sv->active_tool, sizeof(sv->active_tool));
			jfind_dbl(buf, "active_since", &sv->active_since);
			if(sv->updated_at < sv->opened_at)
			{
				// A session opened again: the tool its last server was cut off in is not running.
				sv->active_tool[0] = 0;
			}
			jfind_str(buf, "last_tool", sv->last_tool, sizeof(sv->last_tool));
			parse_history(sv, buf);
			free(buf);
		}
	}

	const u64 lm = plat_file_mtime_ms(sv->live_path);
	if(lm && (lm != sv->live_mtime))
	{
		char *buf = NULL;
		if(plat_read_file(sv->live_path, &buf, NULL))
		{
			u64 lt = 0;
			sv->live_mtime = lm;
			sv->live_active = false;
			jfind_bool(buf, "active", &sv->live_active);
			jfind_str(buf, "kind", sv->live_kind, sizeof(sv->live_kind));
			jfind_u64(buf, "extra_frames", &sv->live_extra_frames);
			jfind_u64(buf, "extra_seqs", &sv->live_extra_seqs);
			jfind_dbl(buf, "extra_seconds", &sv->live_extra_seconds);
			jfind_dbl(buf, "extra_thread_seconds", &sv->live_extra_thread_seconds);
			if(jfind_u64(buf, "threads", &lt)) sv->live_threads = (u32)lt;
			free(buf);
		}
	}
}

static void fmt_commas(u64 val, char *out, size_t cap)
{
	char raw[32];
	snprintf(raw, sizeof(raw), "%llu", (unsigned long long)val);
	const int len = (int)strlen(raw);
	int oi = 0;
	for(int i = 0; (i < len) && ((size_t)(oi + 2) < cap); ++i)
	{
		if((i > 0) && (0 == ((len - i) % 3)))
		{
			out[oi++] = ',';
		}
		out[oi++] = raw[i];
	}
	out[oi] = 0;
}

static void fmt_compact(u64 val, char *out, size_t cap)
{
	if(val >= 1000000000ULL) snprintf(out, cap, "%.1fB", (double)val / 1e9);
	else if(val >= 1000000ULL) snprintf(out, cap, "%.1fM", (double)val / 1e6);
	else if(val >= 1000ULL) snprintf(out, cap, "%.1fK", (double)val / 1e3);
	else snprintf(out, cap, "%llu", (unsigned long long)val);
}

static void fmt_span(double sec, char *out, size_t cap)
{
	if(sec < 60.0)
	{
		snprintf(out, cap, "%.1f s", sec);
		return;
	}
	static const struct { const char *name; double size; bool plural; } units[] = {
		{ "year", 31557600.0, true },
		{ "day", 86400.0, true },
		{ "h", 3600.0, false },
		{ "min", 60.0, false },
		{ "s", 1.0, false }
	};
	int parts = 0;
	size_t pos = 0;
	out[0] = 0;
	for(size_t i = 0; i < (sizeof(units) / sizeof(units[0])); ++i)
	{
		const u64 n = (u64)(sec / units[i].size);
		sec -= (double)n * units[i].size;
		if(n || (parts > 0))
		{
			pos += (size_t)snprintf(out + pos, cap - pos, "%s%llu %s%s",
				parts ? " " : "", (unsigned long long)n, units[i].name,
				(units[i].plural && (1 != n)) ? "s" : "");
			if(++parts == 2)
			{
				break;
			}
		}
	}
}

static u64 frames_emulated(const stats_view_t *sv)
{
	return sv->search_frames + sv->session_frames + (sv->live_active ? sv->live_extra_frames : 0);
}

void stats_view_seen(stats_view_t *sv)
{
	sv->seen_frames = frames_emulated(sv);
}

void stats_view_badge(const stats_view_t *sv, char *out, size_t out_size, bool *is_running)
{
	const bool running = sv->live_active || (0 != sv->active_tool[0]);
	if(is_running)
	{
		*is_running = running;
	}
	// Fewer than were seen: the count was started again, and all of it is new.
	const u64 frames = frames_emulated(sv);
	const u64 since = (frames < sv->seen_frames) ? frames : (frames - sv->seen_frames);
	if(since > 0)
	{
		char compact[32];
		fmt_compact(since, compact, sizeof(compact));
		snprintf(out, out_size, "%s%s f", running ? "* " : "", compact);
	}
	else
	{
		out[0] = 0;
	}
}

static void draw_tui_kpi(Rectangle r, const char *title, const char *big_val, const char *sub, Color accent, Font reg, Font bold)
{
	tui_box(r, title, NULL, accent, accent, TUI_PANEL, bold);
	const float avail_w = r.width - 28.0f;
	float fsz = 24.0f;
	const Vector2 m = MeasureTextEx(bold, big_val, fsz, 0.0f);
	if((avail_w > 40.0f) && (m.x > avail_w))
	{
		fsz = fsz * (avail_w / m.x);
		if(fsz < 14.0f) fsz = 14.0f;
	}
	DrawTextEx(bold, big_val, (Vector2){ r.x + 14.0f, r.y + 22.0f + ((24.0f - fsz) * 0.5f) }, fsz, 0.0f, TUI_BRIGHT);
	DrawTextEx(reg, sub, (Vector2){ r.x + 14.0f, r.y + 56.0f }, 13.0f, 0.0f, TUI_MUTED);
}

static bool hist_rate_meaningful(const stats_hist_item_t *h)
{
	// Only show FPS when a call synchronously emulated substantial frames over measurable time
	if((h->delta_frames < 30) || (h->delta_seconds < 0.01) || (h->fps < 1.0))
	{
		return false;
	}
	static const char *const non_rate_tools[] = {
		"search_start", "search_status", "search_results", "search_stop", "search_estimate",
		"load_rom", "open_rom", "load_movie", "bookmark", "screenshot",
		"report_progress", "report_findings", "play", "open_gui", "stats"
	};
	for(size_t i = 0; i < (sizeof(non_rate_tools) / sizeof(non_rate_tools[0])); ++i)
	{
		if(0 == strcmp(h->tool, non_rate_tools[i]))
		{
			return false;
		}
	}
	return true;
}

void stats_view_draw(stats_view_t *sv, Rectangle rect, Font font_reg, Font font_bold, bool allow_input)
{
	DrawRectangleRec(rect, TUI_BG);
	BeginScissorMode((int)rect.x, (int)rect.y, (int)rect.width, (int)rect.height);

	const float pad = 16.0f;
	float y = rect.y + pad + 6.0f;
	const float w = rect.width - (pad * 2.0f);

	// Top status bar box
	const bool running = sv->live_active || (0 != sv->active_tool[0]);
	const Rectangle hdr = { rect.x + pad, y, w, 46.0f };
	static const char *const spin_chars[4] = { "|", "/", "-", "\\" };
	const char *spin = spin_chars[(plat_get_ms() / 120) & 3];
	char right_tag[64];
	snprintf(right_tag, sizeof(right_tag), "%s %s", running ? spin : "*", running ? "ACTIVE" : (sv->has_data ? "IDLE" : "WAITING"));
	tui_box(hdr, "SESSION STATUS", right_tag, running ? TUI_GREEN : TUI_BORDER, running ? TUI_GREEN : TUI_CYAN, TUI_PANEL, font_bold);

	char status_line[512];
	if(sv->live_active)
	{
		snprintf(status_line, sizeof(status_line), "[%s] running %.63s (%.1fs)   |   rom: %.128s   |   branch %d   frame %u",
			spin, sv->live_kind[0] ? sv->live_kind : "search", sv->live_extra_seconds,
			sv->rom[0] ? sv->rom : "(none)", sv->branch, sv->frame);
	}
	else if(sv->active_tool[0])
	{
		const double now_s = (double)time(NULL);
		const double dt = (sv->active_since > 0.0 && now_s > sv->active_since) ? (now_s - sv->active_since) : 0.0;
		snprintf(status_line, sizeof(status_line), "[%s] calling %.63s (%.1fs)   |   rom: %.128s   |   branch %d   frame %u",
			spin, sv->active_tool, dt, sv->rom[0] ? sv->rom : "(none)", sv->branch, sv->frame);
	}
	else if(sv->has_data)
	{
		snprintf(status_line, sizeof(status_line), "rom: %.128s   |   branch %d   frame %u   |   last: %.63s",
			sv->rom[0] ? sv->rom : "(none)", sv->branch, sv->frame, sv->last_tool[0] ? sv->last_tool : "-");
	}
	else
	{
		snprintf(status_line, sizeof(status_line), "Waiting for agent to invoke pnes-tas MCP tools... stats stream live here.");
	}
	DrawTextEx(running ? font_bold : font_reg, status_line, (Vector2){ hdr.x + 14.0f, hdr.y + 15.0f }, 14.0f, 0.0f, running ? TUI_GREEN : TUI_TEXT);
	y += hdr.height + 18.0f;

	// Combine committed + live in-progress deltas
	const u64 search_f = sv->search_frames + (sv->live_active ? sv->live_extra_frames : 0);
	const u64 total_f = search_f + sv->session_frames;
	const u64 clocks = total_f * (sv->frame_clocks ? sv->frame_clocks : (341ULL * 4ULL * 262ULL));
	const double nes_sec = (double)clocks / MASTER_HZ;
	const double search_sec = sv->search_seconds + (sv->live_active ? sv->live_extra_seconds : 0.0);
	const double thread_sec = sv->thread_seconds + (sv->live_active ? sv->live_extra_thread_seconds : 0.0);
	const u64 seqs = sv->sequences + (sv->live_active ? sv->live_extra_seqs : 0);
	const u64 searches = sv->searches + (sv->live_active ? 1ULL : 0ULL);
	const u32 threads = (sv->live_active && sv->live_threads) ? sv->live_threads : sv->threads;

	// 4 TUI KPI boxes
	const float gap = 14.0f;
	const float card_w = (w - (gap * 3.0f)) / 4.0f;
	const float card_h = 84.0f;

	char v1[64], s1[96], v2[64], s2[96], v3[64], s3[96], v4[64], s4[96];
	fmt_commas(total_f, v1, sizeof(v1));
	{
		char sf[32], ef[32];
		fmt_compact(search_f, sf, sizeof(sf));
		fmt_compact(sv->session_frames, ef, sizeof(ef));
		snprintf(s1, sizeof(s1), "%s search / %s session", sf, ef);
	}
	fmt_span(nes_sec, v2, sizeof(v2));
	{
		char sc[32];
		fmt_commas((u64)nes_sec, sc, sizeof(sc));
		snprintf(s2, sizeof(s2), "%s s real hardware", sc);
	}
	// The speed of the search that is running: none runs, none is had. Under it what they all came to.
	{
		const double now_fps = (sv->live_active && (sv->live_extra_seconds > 0.001)) ? ((double)sv->live_extra_frames / sv->live_extra_seconds) : 0.0;
		char fc[32];
		fmt_commas((u64)now_fps, fc, sizeof(fc));
		snprintf(v3, sizeof(v3), "%s fps", fc);
	}
	if(search_sec > 0.001)
	{
		const double fps = (double)search_f / search_sec;
		const double mult = (fps * (double)(sv->frame_clocks ? sv->frame_clocks : (341ULL * 4ULL * 262ULL))) / MASTER_HZ;
		char ac[32], mc[32];
		fmt_compact((u64)fps, ac, sizeof(ac));
		fmt_commas((u64)mult, mc, sizeof(mc));
		snprintf(s3, sizeof(s3), "avg %s fps  |  %sx real NES", ac, mc);
	}
	else
	{
		snprintf(s3, sizeof(s3), "awaiting first search");
	}
	fmt_commas(searches, v4, sizeof(v4));
	{
		char qc[32];
		fmt_commas(seqs, qc, sizeof(qc));
		snprintf(s4, sizeof(s4), "%s sequences tested", qc);
	}

	draw_tui_kpi((Rectangle){ rect.x + pad + (0 * (card_w + gap)), y, card_w, card_h }, "FRAMES EMULATED", v1, s1, TUI_CYAN, font_reg, font_bold);
	draw_tui_kpi((Rectangle){ rect.x + pad + (1 * (card_w + gap)), y, card_w, card_h }, "REAL NES TIME", v2, s2, TUI_GREEN, font_reg, font_bold);
	draw_tui_kpi((Rectangle){ rect.x + pad + (2 * (card_w + gap)), y, card_w, card_h }, "SEARCH SPEED", v3, s3, TUI_AMBER, font_reg, font_bold);
	draw_tui_kpi((Rectangle){ rect.x + pad + (3 * (card_w + gap)), y, card_w, card_h }, "SEARCHES", v4, s4, TUI_MAUVE, font_reg, font_bold);
	y += card_h + 20.0f;

	// Bottom split: left = Engine & Session metrics + ratio bar, right = Activity graph + tool log
	const float rem_h = (rect.y + rect.height - pad) - y;
	if(rem_h > 100.0f)
	{
		const float left_w = w * 0.40f;
		const float right_w = w - left_w - gap;
		const Rectangle left_r = { rect.x + pad, y, left_w, rem_h };
		const Rectangle right_r = { rect.x + pad + left_w + gap, y, right_w, rem_h };

		tui_box(left_r, "ENGINE & SESSION", NULL, TUI_BORDER, TUI_TEAL, TUI_PANEL, font_bold);

		char mclk[48], wtime[48], ttime[48], thstr[32], toolstr[64], sess[48];
		fmt_commas(clocks, mclk, sizeof(mclk));
		fmt_span(search_sec, wtime, sizeof(wtime));
		fmt_span(thread_sec, ttime, sizeof(ttime));
		snprintf(thstr, sizeof(thstr), "%u threads", threads);
		{
			char ts[32];
			fmt_span(sv->tool_seconds, ts, sizeof(ts));
			snprintf(toolstr, sizeof(toolstr), "%u calls (%s)", sv->tool_calls, ts);
		}
		if(sv->stats_since > 0.0)
		{
			const double elapsed = (double)time(NULL) - sv->stats_since;
			fmt_span(elapsed > 0.0 ? elapsed : 0.0, sess, sizeof(sess));
		}
		else
		{
			snprintf(sess, sizeof(sess), "--");
		}

		const struct { const char *k; const char *v; Color vc; } rows[] = {
			{ "Master clocks", mclk, TUI_TEXT },
			{ "Search wall time", wtime, TUI_AMBER },
			{ "Search thread time", ttime, TUI_AMBER },
			{ "Worker pool", thstr, TUI_CYAN },
			{ "MCP tool calls", toolstr, TUI_MAUVE },
			{ "Session uptime", sess, TUI_GREEN }
		};
		float ry = left_r.y + 22.0f;
		for(size_t i = 0; i < (sizeof(rows) / sizeof(rows[0])); ++i)
		{
			if(0 == (i & 1))
			{
				DrawRectangle((int)(left_r.x + 8.0f), (int)(ry - 3.0f), (int)(left_r.width - 16.0f), 24, TUI_BG);
			}
			DrawTextEx(font_reg, rows[i].k, (Vector2){ left_r.x + 16.0f, ry }, 14.0f, 0.0f, TUI_MUTED);
			DrawTextEx(font_bold, rows[i].v, (Vector2){ left_r.x + 190.0f, ry }, 14.0f, 0.0f, rows[i].vc);
			ry += 28.0f;
		}

		// Search vs session gauge bar
		if((ry + 44.0f) < (left_r.y + left_r.height))
		{
			ry += 10.0f;
			const float pct = total_f ? ((float)search_f / (float)total_f) : 0.0f;
			char glabel[64];
			snprintf(glabel, sizeof(glabel), "Search Share: %5.1f%%", pct * 100.0f);
			DrawTextEx(font_reg, glabel, (Vector2){ left_r.x + 16.0f, ry }, 13.0f, 0.0f, TUI_MUTED);
			ry += 20.0f;
			const float gx = left_r.x + 16.0f;
			const float gw = left_r.width - 32.0f;
			DrawRectangle((int)gx, (int)ry, (int)gw, 14, TUI_BG);
			DrawRectangleLines((int)gx, (int)ry, (int)gw, 14, TUI_BORDER);
			const int fill_w = (int)((gw - 4.0f) * pct);
			if(fill_w > 0)
			{
				DrawRectangle((int)(gx + 2.0f), (int)(ry + 2.0f), fill_w, 10, TUI_CYAN);
			}
		}

		// Right panel: btop-style vertical bar graph + monospace tool log
		char peak_tag[64] = "no samples yet";
		u64 max_df = 1;
		for(int i = 0; i < sv->num_history; ++i)
		{
			if(sv->history[i].delta_frames > max_df) max_df = sv->history[i].delta_frames;
		}
		if(sv->num_history > 0)
		{
			char pk[32];
			fmt_compact(max_df, pk, sizeof(pk));
			snprintf(peak_tag, sizeof(peak_tag), "peak: +%s frames", pk);
		}
		tui_box(right_r, "ACTIVITY & THROUGHPUT", peak_tag, TUI_BORDER, TUI_CYAN, TUI_PANEL, font_bold);

		const float chart_h = (rem_h > 250.0f) ? 116.0f : (rem_h * 0.4f);
		const Rectangle chart_r = { right_r.x + 14.0f, right_r.y + 22.0f, right_r.width - 28.0f, chart_h };
		DrawRectangleRec(chart_r, TUI_BG);
		DrawRectangleLines((int)chart_r.x, (int)chart_r.y, (int)chart_r.width, (int)chart_r.height, TUI_BORDER);

		// Subtle horizontal grid lines
		for(int g = 1; g <= 3; ++g)
		{
			const float gy = chart_r.y + ((chart_r.height * (float)g) / 4.0f);
			tui_hline(chart_r.x + 1.0f, gy, chart_r.width - 2.0f, (Color){ 26, 32, 46, 255 });
		}

		// The last calls that emulated anything, the newest to the right.
		int shown[36];
		int bars = 0;
		for(int i = sv->num_history - 1; (i >= 0) && (bars < 36); --i)
		{
			if(sv->history[i].delta_frames > 0)
			{
				shown[bars++] = i;
			}
		}
		if(bars > 0)
		{
			const float bw = (chart_r.width - 12.0f) / (float)bars;
			for(int i = 0; i < bars; ++i)
			{
				const stats_hist_item_t *h = sv->history + shown[bars - 1 - i];
				const float frac = (float)h->delta_frames / (float)max_df;
				float bh = frac * (chart_r.height - 14.0f);
				if(bh < 3.0f) bh = 3.0f;
				const float bx = chart_r.x + 6.0f + ((float)i * bw);
				const float by = chart_r.y + chart_r.height - 6.0f - bh;
				const Color bcol = (frac > 0.7f) ? TUI_GREEN : ((frac > 0.3f) ? TUI_CYAN : TUI_BLUE);
				DrawRectangle((int)bx, (int)by, (int)(bw > 4.0f ? bw - 2.0f : bw), (int)bh, bcol);
			}
		}
		else
		{
			DrawTextEx(font_reg, "  Bars populate live as searches and emulation calls finish...",
				(Vector2){ chart_r.x + 10.0f, chart_r.y + (chart_r.height * 0.45f) }, 13.5f, 0.0f, TUI_MUTED);
		}

		// Monospace table header + rows
		float ty = chart_r.y + chart_r.height + 12.0f;
		char head[96];
		snprintf(head, sizeof(head), "TIME      TOOL                FRAMES ADDED     DURATION    RATE     (%d calls)", sv->num_history);
		DrawTextEx(font_bold, head, (Vector2){ right_r.x + 16.0f, ty }, 12.5f, 0.0f, TUI_MUTED);
		ty += 18.0f;
		tui_hline(right_r.x + 14.0f, ty, right_r.width - 28.0f, TUI_BORDER);
		ty += 6.0f;

		// Every call, the newest first: as many rows as there is room for, and the rest scrolled to with the
		// wheel, the keys or the bar.
		const float max_ty = right_r.y + right_r.height - 18.0f;
		const float row_h = 20.0f;
		const int vis = ((max_ty - ty) > row_h) ? (int)((max_ty - ty) / row_h) : 1;
		const int max_scroll = (sv->num_history > vis) ? (sv->num_history - vis) : 0;
		const Rectangle list_r = { right_r.x + 14.0f, ty - 2.0f, right_r.width - 28.0f, (float)vis * row_h };
		const Rectangle bar_r = { right_r.x + right_r.width - 12.0f, list_r.y, 8.0f, list_r.height };
		if(allow_input)
		{
			const Vector2 mp = GetMousePosition();
			if(CheckCollisionPointRec(mp, right_r))
			{
				const float wh = GetMouseWheelMove();
				if(0.0f != wh) sv->log_scroll -= (int)(wh * 3.0f);
			}
			if(tui_key_repeat(KEY_PAGE_DOWN, &sv->key_repeat_ms)) sv->log_scroll += (vis > 2) ? (vis - 1) : 1;
			else if(tui_key_repeat(KEY_PAGE_UP, &sv->key_repeat_ms)) sv->log_scroll -= (vis > 2) ? (vis - 1) : 1;
			else if(tui_key_repeat(KEY_DOWN, &sv->key_repeat_ms)) sv->log_scroll += 1;
			else if(tui_key_repeat(KEY_UP, &sv->key_repeat_ms)) sv->log_scroll -= 1;
			else if(IsKeyPressed(KEY_HOME)) sv->log_scroll = 0;
			else if(IsKeyPressed(KEY_END)) sv->log_scroll = max_scroll;

			if(max_scroll > 0)
			{
				float thumb_h = bar_r.height * ((float)vis / (float)sv->num_history);
				if(thumb_h < 24.0f) thumb_h = 24.0f;
				const float travel = bar_r.height - thumb_h;
				const float thumb_y = bar_r.y + ((travel > 0.0f) ? (travel * ((float)sv->log_scroll / (float)max_scroll)) : 0.0f);
				const Rectangle grab_r = { bar_r.x - 4.0f, bar_r.y, bar_r.width + 8.0f, bar_r.height };
				if(!sv->log_drag && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp, grab_r))
				{
					sv->log_drag = true;
					sv->log_drag_offset = ((mp.y >= thumb_y) && (mp.y <= (thumb_y + thumb_h))) ? (mp.y - thumb_y) : (thumb_h * 0.5f);
				}
				if(sv->log_drag && IsMouseButtonDown(MOUSE_BUTTON_LEFT) && (travel > 0.0f))
				{
					sv->log_scroll = (int)((((mp.y - sv->log_drag_offset - bar_r.y) / travel) * (float)max_scroll) + 0.5f);
				}
			}
		}
		if(!allow_input || !IsMouseButtonDown(MOUSE_BUTTON_LEFT) || (0 == max_scroll))
		{
			sv->log_drag = false;
		}
		if(sv->log_scroll > max_scroll) sv->log_scroll = max_scroll;
		if(sv->log_scroll < 0) sv->log_scroll = 0;
		if(max_scroll > 0)
		{
			float thumb_h = bar_r.height * ((float)vis / (float)sv->num_history);
			if(thumb_h < 24.0f) thumb_h = 24.0f;
			const float thumb_y = bar_r.y + ((bar_r.height - thumb_h) * ((float)sv->log_scroll / (float)max_scroll));
			DrawRectangleRec(bar_r, (Color){ 16, 20, 30, 255 });
			DrawRectangle((int)bar_r.x, (int)thumb_y, (int)bar_r.width, (int)thumb_h, sv->log_drag ? TUI_CYAN : (Color){ 100, 116, 139, 200 });
		}

		int row_n = 0;
		for(int i = sv->num_history - 1 - sv->log_scroll; (i >= 0) && (row_n < vis); --i, ++row_n)
		{
			const stats_hist_item_t *h = sv->history + i;
			if(0 == ((sv->num_history - 1 - i) & 1))
			{
				DrawRectangle((int)(right_r.x + 14.0f), (int)(ty - 2.0f), (int)(right_r.width - 28.0f), 19, TUI_BG);
			}
			char dfc[40], rate_str[40], line[200], when[16] = "--:--:--";
			if(h->ts > 0.0)
			{
				const time_t at = (time_t)h->ts;
				const struct tm *tm = localtime(&at);
				if(tm)
				{
					strftime(when, sizeof(when), "%H:%M:%S", tm);
				}
			}
			if(h->delta_frames > 0)
			{
				char tmp[32];
				fmt_commas(h->delta_frames, tmp, sizeof(tmp));
				snprintf(dfc, sizeof(dfc), "+%s", tmp);
			}
			else
			{
				snprintf(dfc, sizeof(dfc), "-");
			}
			if(hist_rate_meaningful(h))
			{
				char fpsc[32];
				fmt_commas((u64)h->fps, fpsc, sizeof(fpsc));
				snprintf(rate_str, sizeof(rate_str), "%s fps", fpsc);
			}
			else
			{
				snprintf(rate_str, sizeof(rate_str), "-");
			}
			snprintf(line, sizeof(line), "%s  %-18.18s  %14s   %7.2fs   %s", when, h->tool, dfc, h->delta_seconds, rate_str);
			DrawTextEx(font_reg, line, (Vector2){ right_r.x + 16.0f, ty }, 13.0f, 0.0f, (i == (sv->num_history - 1)) ? TUI_BRIGHT : TUI_TEXT);
			ty += row_h;
		}
	}

	EndScissorMode();
}
