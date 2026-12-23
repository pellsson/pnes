// stdin: `command key=value ...` (values percent-encoded). stdout: one JSON object per line.

#include "tas.h"
#include "search.h"
#include "plat.h"

#include <decode.h>
#include <stdarg.h>
#include <stdatomic.h>

#define SCREEN_W 256
#define SCREEN_H 240

static struct
{
	tas_t t;
	char rom[1024];
	FILE *out;

	bool shot;
	u32 pixels[SCREEN_W * SCREEN_H];

	search_spec_t spec;
	pnes_snapshot_t *start;
	pnes_snapshot_t *scratch;
	bool have_search;
	int search_branch;
	u32 search_depth;
	bool tail_fixed;
}
g;

// What the beam search and the glitch hunt have emulated: each adds its own count once, when it is done.
static struct
{
	u64 runs;
	u64 frames;
	double seconds;
	double thread_seconds;
}
g_work;

static const char *g_live_stats_path;
static struct timespec g_live_stats_last;

static double elapsed_since(const struct timespec *began)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)(now.tv_sec - began->tv_sec) + ((double)(now.tv_nsec - began->tv_nsec) / 1e9);
}

static void live_stats_write(const char *kind, u64 extra_frames, u64 extra_seqs, double extra_sec, u32 threads, bool force)
{
	if(!g_live_stats_path || !*g_live_stats_path)
	{
		return;
	}

	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if(!force && (elapsed_since(&g_live_stats_last) < 0.2))
	{
		return;
	}
	g_live_stats_last = now;

	char tmp[1088];
	snprintf(tmp, sizeof(tmp), "%s.tmp", g_live_stats_path);
	FILE *fp = fopen(tmp, "wb");
	if(!fp)
	{
		return;
	}
	const bool active = (NULL != kind);
	fprintf(fp, "{\"active\":%s,\"kind\":\"%s\",\"extra_frames\":%llu,\"extra_seqs\":%llu,"
		"\"extra_seconds\":%.3f,\"extra_thread_seconds\":%.3f,\"threads\":%u}\n",
		active ? "true" : "false", active ? kind : "",
		(unsigned long long)extra_frames, (unsigned long long)extra_seqs,
		extra_sec, extra_sec * threads, threads);
	if(0 == fclose(fp))
	{
#ifdef PNES_WIN
		remove(g_live_stats_path);
#endif
		rename(tmp, g_live_stats_path);
	}
	else
	{
		remove(tmp);
	}
}

static void work_add(u64 frames, const struct timespec *began, u32 threads)
{
	const double seconds = elapsed_since(began);

	g_work.runs += 1;
	g_work.frames += frames;
	g_work.seconds += seconds;
	g_work.thread_seconds += seconds * threads;
}

static char *g_buf;
static size_t g_len, g_cap;

static void jb(const char *fmt, ...)
{
	for(;;)
	{
		va_list args;
		va_start(args, fmt);
		const int n = vsnprintf(g_buf + g_len, g_cap - g_len, fmt, args);
		va_end(args);
		if((n >= 0) && ((size_t)n < (g_cap - g_len)))
		{
			g_len += (size_t)n;
			return;
		}
		g_cap = (g_cap * 2) + (size_t)((n > 0) ? n : 0) + 256;
		g_buf = realloc(g_buf, g_cap);
	}
}

static void jb_str(const char *s)
{
	jb("\"");
	for(; *s; ++s)
	{
		const unsigned char c = (unsigned char)*s;
		if(('"' == c) || ('\\' == c))	jb("\\%c", c);
		else if(c < 0x20)				jb("\\u%04x", c);
		else							jb("%c", c);
	}
	jb("\"");
}

static void jb_hex(const u8 *data, size_t n)
{
	jb("\"");
	for(size_t i = 0; i < n; ++i)
	{
		jb("%02x", data[i]);
	}
	jb("\"");
}

static bool fail(const char *fmt, ...)
{
	char msg[512];
	va_list args;
	va_start(args, fmt);
	vsnprintf(msg, sizeof(msg), fmt, args);
	va_end(args);
	g_len = 0;
	jb("{\"ok\":false,\"error\":");
	jb_str(msg);
	return false;
}

#define MAX_ARGS 96
static struct { char *key; char *value; } g_args[MAX_ARGS];
static u32 g_num_args;

static int hexval(char c)
{
	if((c >= '0') && (c <= '9')) return c - '0';
	if((c >= 'a') && (c <= 'f')) return c - 'a' + 10;
	if((c >= 'A') && (c <= 'F')) return c - 'A' + 10;
	return -1;
}

static void percent_decode(char *s)
{
	char *o = s;
	for(; *s; ++s)
	{
		if(('%' == s[0]) && (hexval(s[1]) >= 0) && (hexval(s[2]) >= 0))
		{
			*o++ = (char)((hexval(s[1]) << 4) | hexval(s[2]));
			s += 2;
		}
		else
		{
			*o++ = *s;
		}
	}
	*o = 0;
}

static char *parse_line(char *line)
{
	char *save = NULL;
	char *cmd = strtok_r(line, " \t\r\n", &save);
	g_num_args = 0;
	for(char *tok; cmd && (NULL != (tok = strtok_r(NULL, " \t\r\n", &save))); )
	{
		char *eq = strchr(tok, '=');
		if(!eq || (g_num_args == MAX_ARGS))
		{
			return NULL;
		}
		*eq = 0;
		percent_decode(eq + 1);
		g_args[g_num_args].key = tok;
		g_args[g_num_args].value = eq + 1;
		++g_num_args;
	}
	return cmd;
}

static const char *arg(const char *key)
{
	for(u32 i = 0; i < g_num_args; ++i)
	{
		if(0 == strcmp(g_args[i].key, key))
		{
			return g_args[i].value;
		}
	}
	return NULL;
}

static const char *arg_i(const char *key, u32 i)
{
	char name[64];
	snprintf(name, sizeof(name), "%s%u", key, i);
	return arg(name);
}

static bool parse_num(const char *s, s64 *out)
{
	char *end = NULL;
	if(!s || !*s)
	{
		return false;
	}
	if('$' == *s)
	{
		*out = (s64)strtoull(s + 1, &end, 16);
	}
	else
	{
		*out = strtoll(s, &end, 0);
	}
	return end && !*end && (end != s) && !(('$' == *s) && (end == (s + 1)));
}

static bool num(const char *key, s64 def, s64 lo, s64 hi, s64 *out)
{
	const char *s = arg(key);
	*out = def;
	if(!s)
	{
		return true;
	}
	if(!parse_num(s, out) || (*out < lo) || (*out > hi))
	{
		return fail("%s must be a number from %lld to %lld", key, (long long)lo, (long long)hi);
	}
	return true;
}

typedef struct pos
{
	int branch;
	u32 frame;
}
pos_t;

static void beam_forget(int branch); // the beam / glitch results found on a branch (-1: any)

// The furthest frame a command may go to: well past the longest branch, not to the end of time.
#define FRAME_SLACK 600000

static s64 max_frame(void)
{
	u32 longest = 0;
	for(int b = 0; b < TAS_MAX_BRANCHES; ++b)
	{
		if(g.t.br[b].used && (g.t.br[b].num_frames > longest))
		{
			longest = g.t.br[b].num_frames;
		}
	}
	return (s64)longest + FRAME_SLACK;
}

static pos_t pos_save(void)
{
	const pos_t p = { g.t.cur, g.t.frame };
	return p;
}

static void pos_restore(pos_t p)
{
	if(g.t.cur != p.branch)
	{
		tas_branch_select(&g.t, p.branch);
	}
	g.t.pure = false;
	tas_seek(&g.t, p.frame, tas_engine_emu);
}

static void finish_frame(void)
{
	if(g.t.mid)
	{
		tas_run_frame(&g.t, tas_engine_emu);
	}
}

static void jb_where(void)
{
	jb(",\"frame\":%u,\"branch\":%d,\"mid\":%s,\"frames\":%u,\"lag\":%u,\"jammed\":%s,\"hash\":\"%016llx\"",
		g.t.frame, g.t.cur, g.t.mid ? "true" : "false", g.t.br[g.t.cur].num_frames, pnes->lag_frames, pnes->jammed ? "true" : "false",
		(unsigned long long)tas_hash(&g.t));
}

static void jb_disasm_line(u16 addr, u32 *size)
{
	decode_t d;
	const bool ok = decode_at(&d, addr);
	const u32 n = (ok && d.size) ? d.size : 1;
	u8 bytes[4] = { 0 };

	for(u32 i = 0; (i < n) && (i < 4); ++i)
	{
		bytes[i] = pnes_read_u8((u16)(addr + i));
	}
	jb("{\"addr\":%u,\"bytes\":", addr);
	jb_hex(bytes, (n < 4) ? n : 4);
	jb(",\"text\":");
	jb_str(ok ? decode_get_disasm(&d) : "???");
	jb("}");
	*size = n;
}

static void jb_hits(const pnes_debug_result_t *r)
{
	jb("[");
	for(u32 i = 0; (i < r->num_hits) && (i < PNES_DEBUG_MAX_HITS); ++i)
	{
		const pnes_debug_access_t *h = r->hits + i;
		jb("%s{\"pc\":%u,\"addr\":%u,\"value\":%u,\"kind\":\"%s\",\"watch\":%d,\"bank\":%d,\"pc_bank\":%d}", i ? "," : "", h->pc, h->addr, h->value,
			(PNES_DEBUG_READ == h->kind) ? "read" : ((PNES_DEBUG_WRITE == h->kind) ? "write" : "exec"), h->watch,
			(PNES_DEBUG_NO_BANK == h->bank) ? -1 : h->bank, (PNES_DEBUG_NO_BANK == h->pc_bank) ? -1 : h->pc_bank);
	}
	jb("]");
}

static bool need_loaded(void)
{
	return g.t.loaded ? true : fail("no ROM loaded");
}

static bool parse_arg_expr(expr_t *e, const char *key, const char *text)
{
	char err[160];
	if(!expr_parse(e, text, err, sizeof(err)))
	{
		return fail("%s: %s", key, err);
	}
	return true;
}

static void on_end_of_frame(pnes_state_t *inst, void *context)
{
	(void)context;
	if(g.shot)
	{
		pnes_render_frame(inst, g.pixels);
	}
}

// A state with a name: the console as it was, pokes included, and where in which branch that was. It is not
// something a branch produces, so it is only ever gone back to, never looked up.
#define STATE_MAX	1024
#define STATE_NAME	48

typedef struct saved_state
{
	bool used;
	bool exact;
	char name[STATE_NAME];
	pnes_snapshot_t *snap;
	int branch;
	u32 frame;
	u32 lag;
}
saved_state_t;

static saved_state_t g_states[STATE_MAX];

static void state_drop(saved_state_t *s)
{
	free(s->snap);
	memset(s, 0, sizeof(*s));
}

static void states_forget(int branch) // -1: all
{
	for(u32 i = 0; i < STATE_MAX; ++i)
	{
		if(g_states[i].used && ((branch < 0) || (branch == g_states[i].branch)))
		{
			state_drop(&g_states[i]);
		}
	}
}

static saved_state_t *state_find(const char *name)
{
	for(u32 i = 0; name && (i < STATE_MAX); ++i)
	{
		if(g_states[i].used && (0 == strcmp(g_states[i].name, name)))
		{
			return &g_states[i];
		}
	}
	return NULL;
}

static bool cmd_load(void)
{
	const char *rom = arg("rom");
	const char *fm2 = arg("fm2");
	s64 threads;

	if(!rom)
	{
		return fail("rom is required");
	}
	if(!num("threads", 0, 0, SEARCH_MAX_THREADS, &threads))
	{
		return false;
	}

	search_pool_stop();
	g.have_search = false;
	beam_forget(-1);
	states_forget(-1);
	pnes_debug_watch_clear();
	if(g.t.loaded)
	{
		tas_free(&g.t);
	}

	if(!tas_load(&g.t, rom, (fm2 && *fm2) ? fm2 : NULL))
	{
		return fail("unable to load %s%s%s (mappers 0, 1, 2 and 9 only; a movie must match the ROM)", rom, fm2 ? " with " : "", fm2 ? fm2 : "");
	}
	snprintf(g.rom, sizeof(g.rom), "%s", rom);

	if(!search_pool_start(rom, (u32)threads))
	{
		return fail("unable to start the search threads");
	}

	jb("{\"ok\":true,\"rom\":");
	jb_str(rom);
	jb(",\"mapper\":%u,\"md5\":", (unsigned)pnes->mapper_id);
	jb_hex(pnes->rom_md5, 16);
	jb(",\"threads\":%u", search_pool_threads());
	jb_where();
	return true;
}

static bool cmd_status(void)
{
	jb("{\"ok\":true,\"loaded\":%s", g.t.loaded ? "true" : "false");
	if(g.t.loaded)
	{
		jb(",\"rom\":");
		jb_str(g.rom);
		jb(",\"mapper\":%u,\"md5\":", (unsigned)pnes->mapper_id);
		jb_hex(pnes->rom_md5, 16);
		jb(",\"threads\":%u,\"pc\":%u", search_pool_threads(), pnes->pc);
		jb_where();
	}
	return true;
}

// A frame is 262 lines of 341 dots.
#define FRAME_CLOCKS ((u64)PNES_PPU_TO_MASTER(PPU_W) * 262)

// Counted where the frames are run, each thread for itself, and only added up here.
static bool cmd_stats(void)
{
	search_totals_t st;
	search_totals(&st);
	jb("{\"ok\":true,\"search_frames\":%llu,\"session_frames\":%llu,\"searches\":%llu,\"sequences\":%llu,"
		"\"search_seconds\":%.3f,\"thread_seconds\":%.3f,\"threads\":%u,\"frame_clocks\":%llu",
		(unsigned long long)(st.frames + g_work.frames), (unsigned long long)tas_frames_run(),
		(unsigned long long)(st.searches + g_work.runs), (unsigned long long)st.sequences,
		st.seconds + g_work.seconds, st.thread_seconds + g_work.thread_seconds, search_pool_threads(),
		(unsigned long long)FRAME_CLOCKS);
	return true;
}

static bool cmd_seek(void)
{
	s64 frame;
	if(!need_loaded() || !num("frame", -1, 0, max_frame(), &frame))
	{
		return false;
	}
	if(frame < 0)
	{
		return fail("frame is required");
	}
	tas_seek(&g.t, (u32)frame, tas_engine_emu);
	jb("{\"ok\":true");
	jb_where();
	return true;
}

static bool cmd_run(void)
{
	s64 n;
	if(!need_loaded() || !num("n", 1, 1, 1000000, &n))
	{
		return false;
	}
	for(s64 i = 0; i < n; ++i)
	{
		tas_run_frame(&g.t, tas_engine_emu);
	}
	jb("{\"ok\":true");
	jb_where();
	return true;
}

static const char *reason_name(const pnes_debug_result_t *r)
{
	return (pnes_debug_stop_watch == r->reason) ? "watch" : ((pnes_debug_stop_frame == r->reason) ? "frame" : "steps");
}

static void jb_cpu(void)
{
	u32 size;
	jb(",\"pc\":%u,\"a\":%u,\"x\":%u,\"y\":%u,\"sp\":%u,\"p\":%u,\"next\":", pnes->pc, pnes->a, pnes->x, pnes->y, pnes->sp, (u8)pnes->status);
	jb_disasm_line(pnes->pc, &size);
}

static bool cmd_step(void)
{
	s64 n, ignore;
	pnes_debug_result_t r;

	if(!need_loaded() || !num("n", 1, 1, max_frame(), &n) || !num("ignore_watches", 0, 0, 1, &ignore))
	{
		return false;
	}
	tas_step(&g.t, (u64)n, 0 != ignore, &r);
	jb("{\"ok\":true,\"reason\":\"%s\",\"steps\":%llu,\"frame_ended\":%s,\"hits\":", reason_name(&r), (unsigned long long)r.steps, r.frame_ended ? "true" : "false");
	jb_hits(&r);
	jb_cpu();
	jb_where();
	return true;
}

static bool cmd_until(void)
{
	const char *expr_text = arg("expr");
	const char *pc_text = arg("pc");
	const char *watch_text = arg("watch");
	s64 limit;

	s64 fast;
	if(!need_loaded() || !num("limit", 3600, 1, 1000000, &limit) || !num("fast", 0, 0, 1, &fast))
	{
		return false;
	}

	if(expr_text)
	{
		static expr_t e, f;
		const char *fail_text = arg("fail");
		bool found = false, failed = false;
		s64 frames = 0;

		if(!parse_arg_expr(&e, "expr", expr_text) || (fail_text && !parse_arg_expr(&f, "fail", fail_text)))
		{
			return false;
		}
		expr_compile(&e);
		if(fail_text)
		{
			expr_compile(&f);
		}
		finish_frame();
		for(; (frames < limit) && !found && !failed; ++frames)
		{
			expr_ctx_t ctx;
			pnes_snapshot_save(g.scratch);
			tas_run_frame(&g.t, fast ? tas_engine_jit : tas_engine_emu);
			tas_expr_ctx(&g.t, &ctx, g.scratch);
			found = (0 != expr_run(&e, &ctx));
			failed = !found && fail_text && (0 != expr_run(&f, &ctx));
		}
		expr_free(&e);
		if(fail_text)
		{
			expr_free(&f);
		}
		jb("{\"ok\":true,\"found\":%s,\"failed\":%s,\"frames_run\":%lld", found ? "true" : "false", failed ? "true" : "false", (long long)frames);
		jb_where();
		return true;
	}

	if(pc_text || watch_text)
	{
		pnes_debug_result_t r;
		int id = -1;
		bool found = false;
		s64 frames = 0, pc = 0, bank = -1;
		u64 steps = 0;

		if(!num("bank", -1, -1, MAX_BANKS - 1, &bank))
		{
			return false;
		}

		if(pc_text)
		{
			if(!parse_num(pc_text, &pc) || (pc < 0) || (pc > 0xFFFF))
			{
				return fail("pc must be an address");
			}
			if((id = pnes_debug_watch_add_bank((u16)pc, (u16)pc, PNES_DEBUG_EXEC, (int)bank)) < 0)
			{
				return fail("no free watch for the breakpoint");
			}
		}
		else
		{
			u16 a, b;
			u8 k;
			bool any = false;
			for(int i = 0; i < PNES_DEBUG_MAX_WATCHES; ++i)
			{
				any = any || pnes_debug_watch_get(i, &a, &b, &k);
			}
			if(!any)
			{
				return fail("no watches are set (watch_add first)");
			}
		}

		memset(&r, 0, sizeof(r));
		while((frames < limit) && !found)
		{
			tas_step(&g.t, ~(u64)0, false, &r);
			steps += r.steps;
			frames += r.frame_ended;
			found = (pnes_debug_stop_watch == r.reason);
		}
		if(id >= 0)
		{
			pnes_debug_watch_remove(id);
		}

		jb("{\"ok\":true,\"found\":%s,\"frames_run\":%lld,\"steps\":%llu,\"hits\":", found ? "true" : "false", (long long)frames, (unsigned long long)steps);
		if(!found)
		{
			r.num_hits = 0;
		}
		jb_hits(&r);
		jb_cpu();
		jb_where();
		return true;
	}

	return fail("until needs expr, pc or watch");
}

static u8 peek(u32 addr)
{
	addr &= 0xFFFF;
	if(addr < 0x2000)
	{
		return pnes->ram[addr & 0x7FF];
	}
	if((addr >= 0x6000) && (addr < 0x8000))
	{
		return pnes->ex_ram[addr - 0x6000];
	}
	if(addr >= 0x8000)
	{
		return pnes_read_u8((u16)addr);
	}
	return 0; // registers: reading them would change them
}

static bool cmd_ram(void)
{
	s64 addr, n;
	if(!need_loaded() || !num("addr", 0, 0, 0xFFFF, &addr) || !num("n", 256, 1, 0x10000, &n))
	{
		return false;
	}
	jb("{\"ok\":true,\"addr\":%lld,\"data\":\"", (long long)addr);
	for(s64 i = 0; i < n; ++i)
	{
		jb("%02x", peek((u32)(addr + i)));
	}
	jb("\"");
	jb_where();
	return true;
}

static bool cmd_state(void)
{
	u16 v, t;
	if(!need_loaded())
	{
		return false;
	}
	memcpy(&v, &pnes->ppu.v, sizeof(v));
	memcpy(&t, &pnes->ppu.t, sizeof(t));
	jb("{\"ok\":true");
	jb_cpu();
	const unsigned bank_k = (9 == pnes->mapper_id) ? 8 : 16;
	jb(",\"mapper\":%u,\"bank_k\":%u,\"prg_banks\":%u,\"prg\":[%u,%u]", (unsigned)pnes->mapper_id, bank_k,
		(unsigned)pnes->num_prg_banks * (16 / bank_k), (unsigned)pnes_debug_bank(0x8000), (unsigned)pnes_debug_bank(0xC000));
	jb(",\"cpuclk\":%llu,\"ppu\":{\"ctrl\":%u,\"mask\":%u,\"status\":%u,\"oam_addr\":%u,\"v\":%u,\"t\":%u,\"x\":%u,\"oam\":",
		(unsigned long long)pnes->cpuclk, pnes->ppu.ctrl, pnes->ppu.mask, pnes->ppu.status, pnes->ppu.oam_addr, v, t, (unsigned)pnes->ppu.x);
	jb_hex((const u8 *)pnes->ppu.oam, 256);
	jb(",\"palette\":");
	jb_hex((const u8 *)pnes->ppu.palette, 32);
	jb("}");
	jb_where();
	return true;
}

static bool cmd_disasm(void)
{
	s64 addr, n;
	if(!need_loaded() || !num("addr", pnes->pc, 0, 0xFFFF, &addr) || !num("n", 16, 1, 512, &n))
	{
		return false;
	}
	jb("{\"ok\":true,\"lines\":[");
	for(s64 i = 0; (i < n) && (addr <= 0xFFFF); ++i)
	{
		u32 size;
		jb("%s", i ? "," : "");
		jb_disasm_line((u16)addr, &size);
		addr += size;
	}
	jb("]");
	jb_where();
	return true;
}

static bool cmd_inputs(void)
{
	s64 from, n, b;
	if(!need_loaded() || !num("from", g.t.frame, 0, max_frame(), &from) || !num("n", 60, 1, 100000, &n) || !num("branch", g.t.cur, 0, TAS_MAX_BRANCHES - 1, &b))
	{
		return false;
	}
	if(!g.t.br[b].used)
	{
		return fail("no such branch");
	}
	jb("{\"ok\":true,\"from\":%lld,\"of_branch\":%lld,\"length\":%u", (long long)from, (long long)b, g.t.br[b].num_frames);
	for(int what = 0; what < 3; ++what)
	{
		jb(",\"%s\":\"", (0 == what) ? "pad1" : ((1 == what) ? "pad2" : "cmd"));
		for(s64 i = 0; i < n; ++i)
		{
			jb("%02x", tas_branch_get(&g.t, (int)b, (u32)(from + i), what));
		}
		jb("\"");
	}
	jb_where();
	return true;
}

static bool cmd_watch_add(void)
{
	s64 first, last, bank;
	const char *kinds_text = arg("kinds");
	u8 kinds = 0;

	if(!need_loaded() || !num("first", -1, 0, 0xFFFF, &first) || !num("last", -1, 0, 0xFFFF, &last)
		|| !num("bank", -1, -1, MAX_BANKS - 1, &bank))
	{
		return false;
	}
	if(first < 0)
	{
		return fail("first is required");
	}
	if(last < 0)
	{
		last = first;
	}
	for(const char *k = kinds_text ? kinds_text : "w"; *k; ++k)
	{
		if('r' == *k)		kinds |= PNES_DEBUG_READ;
		else if('w' == *k)	kinds |= PNES_DEBUG_WRITE;
		else if('x' == *k)	kinds |= PNES_DEBUG_EXEC;
		else				return fail("kinds is a combination of r, w and x");
	}
	const int id = pnes_debug_watch_add_bank((u16)first, (u16)last, kinds, (int)bank);
	if(id < 0)
	{
		return fail("bad range, or all %d watches are in use", PNES_DEBUG_MAX_WATCHES);
	}
	jb("{\"ok\":true,\"id\":%d", id);
	return true;
}

static bool cmd_watch_remove(void)
{
	s64 id;
	if(!num("id", -1, -1, PNES_DEBUG_MAX_WATCHES - 1, &id))
	{
		return false;
	}
	if(id < 0)
	{
		pnes_debug_watch_clear();
	}
	else if(!pnes_debug_watch_remove((int)id))
	{
		return fail("no such watch");
	}
	jb("{\"ok\":true");
	return true;
}

static bool cmd_watch_list(void)
{
	bool first_out = true;
	jb("{\"ok\":true,\"watches\":[");
	for(int i = 0; i < PNES_DEBUG_MAX_WATCHES; ++i)
	{
		u16 a, b;
		u8 k;
		if(pnes_debug_watch_get(i, &a, &b, &k))
		{
			jb("%s{\"id\":%d,\"first\":%u,\"last\":%u,\"kinds\":\"%s%s%s\",\"bank\":%d}", first_out ? "" : ",", i, a, b,
				(k & PNES_DEBUG_READ) ? "r" : "", (k & PNES_DEBUG_WRITE) ? "w" : "", (k & PNES_DEBUG_EXEC) ? "x" : "",
				pnes_debug_watch_bank(i));
			first_out = false;
		}
	}
	jb("]");
	return true;
}

static bool branch_arg(const char *key, s64 def, s64 *b)
{
	if(!num(key, def, 0, TAS_MAX_BRANCHES - 1, b))
	{
		return false;
	}
	return g.t.br[*b].used ? true : fail("no such branch");
}

static bool cmd_branch_new(void)
{
	s64 from;
	if(!need_loaded() || !branch_arg("from", g.t.cur, &from))
	{
		return false;
	}
	const int b = tas_branch_new(&g.t, (int)from);
	if(b < 0)
	{
		return fail("all %d branches are in use", TAS_MAX_BRANCHES);
	}
	jb("{\"ok\":true,\"new_branch\":%d", b);
	jb_where();
	return true;
}

static bool cmd_branch_select(void)
{
	s64 b, frame;
	if(!need_loaded() || !branch_arg("b", g.t.cur, &b) || !num("frame", g.t.frame, 0, max_frame(), &frame))
	{
		return false;
	}
	tas_branch_select(&g.t, (int)b);
	tas_seek(&g.t, (u32)frame, tas_engine_emu);
	jb("{\"ok\":true");
	jb_where();
	return true;
}

static bool cmd_branch_set(void)
{
	s64 b, frame, pad;
	const char *data = arg("data");

	if(!need_loaded() || !branch_arg("b", g.t.cur, &b) || !num("frame", -1, 0, max_frame(), &frame) || !num("pad", 0, 0, 1, &pad))
	{
		return false;
	}
	if(0 == b)
	{
		return fail("branch 0 is the movie as loaded and cannot be edited: make a branch first");
	}
	const size_t len = data ? strlen(data) : 0;
	if((frame < 0) || (0 == len) || (len & 1) || (len > 200000))
	{
		return fail("frame and data (two hex digits per frame) are required");
	}
	for(size_t i = 0; i < len; ++i)
	{
		if(hexval(data[i]) < 0)
		{
			return fail("data is not hex");
		}
	}
	static u8 bytes[100000];
	for(size_t i = 0; i < (len / 2); ++i)
	{
		bytes[i] = (u8)((hexval(data[i * 2]) << 4) | hexval(data[(i * 2) + 1]));
	}
	if(!tas_branch_set_many(&g.t, (int)b, (u32)frame, (int)pad, bytes, (u32)(len / 2)))
	{
		return fail("unable to set the frames from %u", (u32)frame);
	}
	jb("{\"ok\":true,\"set\":%u", (u32)(len / 2));
	jb_where();
	return true;
}

static bool cmd_branch_splice(void)
{
	s64 b, frame, del, ins;

	if(!need_loaded() || !branch_arg("b", g.t.cur, &b) || !num("frame", -1, 0, max_frame(), &frame)
		|| !num("delete", 0, 0, max_frame(), &del) || !num("insert", 0, 0, max_frame(), &ins))
	{
		return false;
	}
	if(0 == b)
	{
		return fail("branch 0 is the movie as loaded and cannot be edited: make a branch first");
	}
	if((frame < 0) || (0 == (del | ins)))
	{
		return fail("frame and delete and/or insert are required");
	}

	const u32 before = g.t.br[b].num_frames;
	if(((s64)before + ins) > max_frame())
	{
		return fail("the branch would get too long");
	}
	if(!tas_branch_splice(&g.t, (int)b, (u32)frame, (u32)del, (u32)ins))
	{
		return fail("unable to splice at frame %u", (u32)frame);
	}
	beam_forget((int)b);
	jb("{\"ok\":true,\"before\":%u,\"length\":%u", before, g.t.br[b].num_frames);
	jb_where();
	return true;
}

static bool cmd_branch_list(void)
{
	bool first_out = true;
	if(!need_loaded())
	{
		return false;
	}
	jb("{\"ok\":true,\"branches\":[");
	for(int b = 0; b < TAS_MAX_BRANCHES; ++b)
	{
		const tas_branch_t *br = &g.t.br[b];
		if(!br->used)
		{
			continue;
		}
		s64 differs = -1;
		const u32 n = (br->num_frames > g.t.br[0].num_frames) ? br->num_frames : g.t.br[0].num_frames;
		for(u32 f = 0; b && (f < n) && (differs < 0); ++f)
		{
			if((tas_branch_get(&g.t, b, f, 0) != tas_branch_get(&g.t, 0, f, 0))
				|| (tas_branch_get(&g.t, b, f, 1) != tas_branch_get(&g.t, 0, f, 1))
				|| (tas_branch_get(&g.t, b, f, 2) != tas_branch_get(&g.t, 0, f, 2)))
			{
				differs = f;
			}
		}
		jb("%s{\"branch\":%d,\"length\":%u,\"first_difference\":%lld}", first_out ? "" : ",", b, br->num_frames, (long long)differs);
		first_out = false;
	}
	jb("]");
	jb_where();
	return true;
}

static bool cmd_branch_delete(void)
{
	s64 b;
	if(!need_loaded() || !branch_arg("b", -1, &b))
	{
		return false;
	}
	if((0 == b) || (b == g.t.cur))
	{
		return fail("cannot delete branch 0 or the selected branch");
	}
	if(!tas_branch_delete(&g.t, (int)b))
	{
		return fail("unable to delete the branch");
	}
	// Results are inputs on top of the branch they were found on.
	if(b == g.search_branch)
	{
		g.have_search = false;
	}
	beam_forget((int)b);
	states_forget((int)b);
	jb("{\"ok\":true");
	jb_where();
	return true;
}

// Frames of one branch written over those of another (or of itself): both controllers and the commands.
static bool cmd_branch_copy(void)
{
	s64 from, b, src, n, frame, truncate;

	if(!need_loaded() || !branch_arg("from", 0, &from) || !branch_arg("b", g.t.cur, &b) || !num("src", 0, 0, max_frame(), &src)
		|| !num("n", -1, -1, max_frame(), &n) || !num("frame", -1, 0, max_frame(), &frame) || !num("truncate", 0, 0, 1, &truncate))
	{
		return false;
	}
	if(0 == b)
	{
		return fail("branch 0 is the movie as loaded and cannot be edited: make a branch first");
	}
	if(frame < 0)
	{
		return fail("frame is required");
	}
	const u32 have = g.t.br[from].num_frames;
	if(n < 0)
	{
		n = (src < (s64)have) ? ((s64)have - src) : 0;
	}
	if((frame + n) > max_frame())
	{
		return fail("the branch would get too long");
	}

	const u32 before = g.t.br[b].num_frames;
	u8 *buf = malloc(n ? (size_t)n : 1);
	if(!buf)
	{
		return fail("out of memory");
	}
	for(int what = 0; n && (what < 3); ++what)
	{
		for(s64 i = 0; i < n; ++i)
		{
			buf[i] = tas_branch_get(&g.t, (int)from, (u32)(src + i), what);
		}
		if(!tas_branch_set_many(&g.t, (int)b, (u32)frame, what, buf, (u32)n))
		{
			free(buf);
			return fail("unable to set the frames from %u", (u32)frame);
		}
	}
	free(buf);
	if(truncate && ((s64)g.t.br[b].num_frames > (frame + n)))
	{
		tas_branch_splice(&g.t, (int)b, (u32)(frame + n), g.t.br[b].num_frames - (u32)(frame + n), 0);
	}
	beam_forget((int)b);
	jb("{\"ok\":true,\"copied\":%lld,\"before\":%u,\"length\":%u", (long long)n, before, g.t.br[b].num_frames);
	jb_where();
	return true;
}

static bool cmd_branch_import(void)
{
	const char *path = arg("path");
	if(!need_loaded())
	{
		return false;
	}
	const int b = path ? tas_branch_import(&g.t, path) : -1;
	if(b < 0)
	{
		return fail("unable to import %s (a movie of this ROM, and a free branch out of %d, are needed)", path ? path : "(no path)", TAS_MAX_BRANCHES);
	}
	jb("{\"ok\":true,\"new_branch\":%d,\"length\":%u", b, g.t.br[b].num_frames);
	jb_where();
	return true;
}

static bool cmd_export(void)
{
	s64 b;
	const char *path = arg("path");
	if(!need_loaded() || !branch_arg("b", g.t.cur, &b))
	{
		return false;
	}
	if(!path || !tas_export_fm2(&g.t, (int)b, path))
	{
		return fail("unable to write %s", path ? path : "(no path)");
	}
	jb("{\"ok\":true,\"length\":%u", g.t.br[b].num_frames);
	return true;
}

#define SERIES_MAX_EXPRS 16

static bool cmd_series(void)
{
	static expr_t e[SERIES_MAX_EXPRS];
	u32 cnt = 0;
	s64 from, to, step, fast, live;

	if(!need_loaded() || !num("from", g.t.frame, 0, max_frame(), &from) || !num("to", -1, 0, max_frame(), &to)
		|| !num("step", 1, 1, 1000000, &step) || !num("fast", 0, 0, 1, &fast) || !num("live", 0, 0, 1, &live))
	{
		return false;
	}
	if(live && (g.t.mid || (from != (s64)g.t.frame)))
	{
		return fail("live starts at the current frame, at a frame boundary");
	}
	if(to < from)
	{
		return fail("to is required and must not be before from");
	}
	if(((to - from) / step) >= 500000)
	{
		return fail("more than 500000 points: use a larger step");
	}
	for(; (cnt < SERIES_MAX_EXPRS) && arg_i("expr", cnt); ++cnt)
	{
		if(!parse_arg_expr(e + cnt, "expr", arg_i("expr", cnt)))
		{
			return false;
		}
	}
	if(0 == cnt)
	{
		return fail("expr0 is required");
	}

	const pos_t pos = pos_save();
	const tas_engine_t engine = fast ? tas_engine_jit : tas_engine_emu;
	static s64 *values;
	const size_t points = (size_t)((to - from) / step) + 1;
	values = realloc(values, points * cnt * sizeof(s64));

	if(!values)
	{
		return fail("out of memory");
	}

	// Live: from the console as it is, pokes included, and back to it afterwards.
	static pnes_snapshot_t *keep;
	const u32 keep_lag = pnes->lag_frames;
	const bool keep_pure = g.t.pure;
	if(live)
	{
		if(!keep && (NULL == (keep = pnes_snapshot_create())))
		{
			return fail("out of memory");
		}
		pnes_snapshot_save(keep);
	}
	else
	{
		tas_seek(&g.t, (u32)(from ? (from - 1) : 0), tas_engine_emu);
	}
	pnes_snapshot_save(g.scratch);
	size_t p = 0;
	for(s64 f = from; f <= to; f += step, ++p)
	{
		while((s64)g.t.frame < f)
		{
			if(((s64)g.t.frame + 1) == f)
			{
				pnes_snapshot_save(g.scratch);
			}
			tas_run_frame(&g.t, engine);
		}
		expr_ctx_t ctx;
		tas_expr_ctx(&g.t, &ctx, g.scratch);
		for(u32 i = 0; i < cnt; ++i)
		{
			values[(p * cnt) + i] = expr_eval(e + i, &ctx);
		}
	}
	if(live)
	{
		pnes_snapshot_load(keep);
		pnes->lag_frames = keep_lag;
		g.t.frame = (u32)from;
		g.t.mid = false;
		g.t.pure = keep_pure;
	}
	else
	{
		pos_restore(pos);
	}

	jb("{\"ok\":true,\"from\":%lld,\"step\":%lld,\"points\":%zu,\"values\":[", (long long)from, (long long)step, points);
	for(u32 i = 0; i < cnt; ++i)
	{
		jb("%s[", i ? "," : "");
		for(size_t k = 0; k < points; ++k)
		{
			jb("%s%lld", k ? "," : "", (long long)values[(k * cnt) + i]);
		}
		jb("]");
	}
	jb("]");
	jb_where();
	return true;
}

// Expressions on the console as it is. prev() is the state itself.
static bool cmd_eval(void)
{
	static expr_t e;
	expr_ctx_t ctx;
	u32 cnt = 0;

	if(!need_loaded())
	{
		return false;
	}
	tas_expr_ctx(&g.t, &ctx, NULL);
	jb("{\"ok\":true,\"values\":[");
	for(; (cnt < SERIES_MAX_EXPRS) && arg_i("expr", cnt); ++cnt)
	{
		if(!parse_arg_expr(&e, "expr", arg_i("expr", cnt)))
		{
			return false;
		}
		jb("%s%lld", cnt ? "," : "", (long long)expr_eval(&e, &ctx));
	}
	if(0 == cnt)
	{
		return fail("expr0 is required");
	}
	jb("]");
	jb_where();
	return true;
}

static bool state_name_ok(const char *name)
{
	const size_t len = name ? strlen(name) : 0;
	if((0 == len) || (len >= STATE_NAME))
	{
		return false;
	}
	for(size_t i = 0; i < len; ++i)
	{
		const char c = name[i];
		if(!(((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) || ('_' == c) || ('-' == c) || ('.' == c)))
		{
			return false;
		}
	}
	return true;
}

static bool cmd_state_save(void)
{
	const char *name = arg("name");
	saved_state_t *s;

	if(!need_loaded())
	{
		return false;
	}
	if(!state_name_ok(name))
	{
		return fail("name is required: up to %d letters, digits, _ - .", STATE_NAME - 1);
	}
	if(g.t.mid)
	{
		return fail("mid-frame: finish the frame first (run_frame)");
	}
	s = state_find(name);
	for(u32 i = 0; !s && (i < STATE_MAX); ++i)
	{
		if(!g_states[i].used)
		{
			s = &g_states[i];
		}
	}
	if(!s)
	{
		return fail("all %d states are in use: delete one", STATE_MAX);
	}
	if(!s->snap && (NULL == (s->snap = pnes_snapshot_create())))
	{
		return fail("out of memory");
	}
	pnes_snapshot_save(s->snap);
	snprintf(s->name, sizeof(s->name), "%s", name);
	s->used = true;
	s->exact = g.t.pure;
	s->branch = g.t.cur;
	s->frame = g.t.frame;
	s->lag = pnes->lag_frames;
	jb("{\"ok\":true,\"exact\":%s", s->exact ? "true" : "false");
	jb_where();
	return true;
}

static bool cmd_state_load(void)
{
	saved_state_t *s = state_find(arg("name"));

	if(!need_loaded())
	{
		return false;
	}
	if(!s)
	{
		return fail("no such state");
	}
	if((g.t.cur != s->branch) && !tas_branch_select(&g.t, s->branch))
	{
		return fail("the branch of the state is gone");
	}
	if(!pnes_snapshot_load(s->snap))
	{
		return fail("unable to load the state");
	}
	pnes->lag_frames = s->lag;
	g.t.frame = s->frame;
	g.t.mid = false;
	g.t.pure = false;
	jb("{\"ok\":true,\"exact\":%s", s->exact ? "true" : "false");
	jb_where();
	return true;
}

static bool cmd_state_list(void)
{
	bool first = true;
	jb("{\"ok\":true,\"states\":[");
	for(u32 i = 0; i < STATE_MAX; ++i)
	{
		const saved_state_t *s = &g_states[i];
		if(!s->used)
		{
			continue;
		}
		jb("%s{\"name\":", first ? "" : ",");
		jb_str(s->name);
		jb(",\"branch\":%d,\"frame\":%u,\"exact\":%s}", s->branch, s->frame, s->exact ? "true" : "false");
		first = false;
	}
	jb("]");
	return true;
}

static bool cmd_state_delete(void)
{
	s64 all;
	saved_state_t *s = state_find(arg("name"));

	if(!num("all", 0, 0, 1, &all))
	{
		return false;
	}
	if(all)
	{
		states_forget(-1);
	}
	else if(s)
	{
		state_drop(s);
	}
	else
	{
		return fail("no such state");
	}
	jb("{\"ok\":true");
	return true;
}

static bool cmd_screenshot(void)
{
	s64 frame;
	const char *path = arg("path");
	if(!need_loaded() || !num("frame", g.t.frame, 0, max_frame(), &frame))
	{
		return false;
	}
	if(!path)
	{
		return fail("path is required");
	}

	// What is on screen at the start of frame F is what frame F - 1 drew.
	const pos_t pos = pos_save();
	const bool was_mid = g.t.mid;
	memset(g.pixels, 0, sizeof(g.pixels));
	if(frame > 0)
	{
		tas_seek(&g.t, (u32)frame - 1, tas_engine_emu);
		g.shot = true;
		tas_run_frame(&g.t, tas_engine_emu);
		g.shot = false;
	}
	if(was_mid || (pos.frame != (u32)frame))
	{
		pos_restore(pos);
	}

	FILE *f = fopen(path, "wb");
	if(!f || (1 != fwrite(g.pixels, sizeof(g.pixels), 1, f)))
	{
		if(f)
		{
			fclose(f);
		}
		return fail("unable to write %s", path);
	}
	fclose(f);
	jb("{\"ok\":true,\"width\":%d,\"height\":%d,\"of_frame\":%lld", SCREEN_W, SCREEN_H, (long long)frame);
	jb_where();
	return true;
}

static bool build_spec(void)
{
	search_spec_t *s = &g.spec;
	s64 frame, tail, any, minimize, max, presses, hold;
	const char *text;
	u32 depth = 0;

	memset(s, 0, sizeof(*s));
	g.have_search = false;

	if(!num("frame", g.t.frame, 0, max_frame(), &frame) || !num("tail", 0, 0, SEARCH_MAX_TAIL, &tail) || !num("any", 0, 0, 1, &any)
		|| !num("minimize", 0, 0, 1, &minimize) || !num("max", 0, 0, (s64)1 << 62, &max) || !num("presses", 0, 0, SEARCH_MAX_DEPTH, &presses)
		|| !num("hold", 0, 0, SEARCH_MAX_DEPTH, &hold))
	{
		return false;
	}

	for(u32 i = 0; NULL != (text = arg_i("seg", i)); ++i)
	{
		if(i == SEARCH_MAX_SEGMENTS)
		{
			return fail("at most %d segments", SEARCH_MAX_SEGMENTS);
		}
		search_segment_t *seg = s->seg + i;
		char *end = NULL;
		const unsigned long frames = strtoul(text, &end, 10);
		if((end == text) || (':' != *end) || (0 == frames) || (frames > SEARCH_MAX_DEPTH))
		{
			return fail("seg%u must be frames:hex,hex,...", i);
		}
		seg->frames = (u32)frames;
		for(const char *p = end + 1; *p; )
		{
			if((hexval(p[0]) < 0) || (hexval(p[1]) < 0) || (p[2] && (',' != p[2])) || (seg->num_inputs == 256))
			{
				return fail("seg%u must be frames:hex,hex,...", i);
			}
			seg->inputs[seg->num_inputs++] = (u8)((hexval(p[0]) << 4) | hexval(p[1]));
			p += p[2] ? 3 : 2;
		}
		depth += seg->frames;
		s->num_segments = i + 1;
	}

	char err[160];
	s->tail_frames = (u32)tail;
	s->max_presses = (u32)presses;
	s->press_frames = (u32)hold;
	if(0 == search_total(s, err, sizeof(err)))
	{
		return fail("%s", err);
	}

	text = arg("tail_input");
	s64 fixed = 0;
	g.tail_fixed = text && (0 != strcmp(text, "movie"));
	if(g.tail_fixed && (!parse_num(text, &fixed) || (fixed < 0) || (fixed > 255)))
	{
		return fail("tail_input is 'movie' or an input byte");
	}
	for(u32 f = 0; f < (depth + s->tail_frames); ++f)
	{
		s->pad1[f] = tas_branch_get(&g.t, g.t.cur, (u32)frame + f, 1);
		if(f >= depth)
		{
			s->tail_pad0[f - depth] = g.tail_fixed ? (u8)fixed : tas_branch_get(&g.t, g.t.cur, (u32)frame + f, 0);
		}
	}

	if(NULL == (text = arg("cond")))
	{
		return fail("cond is required");
	}
	if(!parse_arg_expr(&s->cond, "cond", text))
	{
		return false;
	}
	s->any = (0 != any);
	if(NULL != (text = arg("prune")))
	{
		s->has_prune = true;
		if(!parse_arg_expr(&s->prune, "prune", text)) return false;
	}
	if(NULL != (text = arg("objective")))
	{
		s->has_objective = true;
		s->minimize = (0 != minimize);
		if(!parse_arg_expr(&s->objective, "objective", text)) return false;
	}
	if(NULL != (text = arg("key")))
	{
		s->has_key = true;
		if(!parse_arg_expr(&s->key, "key", text)) return false;
	}
	for(u32 i = 0; NULL != (text = arg_i("value", i)); ++i)
	{
		if(i == SEARCH_MAX_VALUES)
		{
			return fail("at most %d values", SEARCH_MAX_VALUES);
		}
		if(!parse_arg_expr(&s->value[i].expr, "value", text)) return false;
		if(NULL != (text = arg_i("when", i)))
		{
			s->value[i].has_when = true;
			if(!parse_arg_expr(&s->value[i].when, "when", text)) return false;
		}
		s->num_values = i + 1;
	}
	s->max_sequences = (u64)max;

	const pos_t pos = pos_save();
	const bool moved = g.t.mid || (g.t.frame != (u32)frame) || !g.t.pure;
	if(moved)
	{
		g.t.pure = false;
		tas_seek(&g.t, (u32)frame, tas_engine_emu);
	}
	pnes_snapshot_save(g.start);
	s->start = g.start;
	s->start_lag = pnes->lag_frames;
	s->start_frame = (u32)frame;
	if(pos.frame != (u32)frame)
	{
		pos_restore(pos);
	}

	g.search_branch = g.t.cur;
	g.search_depth = depth;
	return true;
}

static double spec_frames(const search_spec_t *s)
{
	double frames = 0, prefix = 1;
	for(u32 i = 0; i < s->num_segments; ++i)
	{
		for(u32 f = 0; f < s->seg[i].frames; ++f)
		{
			prefix *= s->seg[i].num_inputs;
			frames += prefix;
		}
	}
	return frames + (prefix * s->tail_frames);
}

#define ESTIMATE_SAMPLE_MS 2000

static bool cmd_search_estimate(void)
{
	s64 threads, sample_ms;
	char err[160];
	search_status_t st;

	if(!need_loaded() || !num("threads", 0, 0, SEARCH_MAX_THREADS, &threads) || !num("sample_ms", ESTIMATE_SAMPLE_MS, 10, 60000, &sample_ms))
	{
		return false;
	}
	search_status(&st);
	if(st.running)
	{
		return fail("a search is running (search_cancel it first)");
	}
	if(!build_spec())
	{
		return false;
	}
	const double frames = spec_frames(&g.spec);
	if(!search_start(&g.spec, (u32)threads, err, sizeof(err)))
	{
		return fail("%s", err);
	}
	g.have_search = false;
	for(;;)
	{
		search_status(&st);
		if(!st.running || ((st.seconds * 1000.0) >= (double)sample_ms))
		{
			break;
		}
		usleep(2000);
	}
	const bool finished = !st.running && !st.cancelled;
	search_cancel();
	search_wait();
	search_status(&st);

	const double rate = ((st.seconds > 0.0) && st.done) ? ((double)st.done / st.seconds) : 0.0;
	const double total = (double)st.total;
	const double seconds = finished ? st.seconds : ((rate > 0.0) ? (total / rate) : -1.0);
	jb("{\"ok\":true,\"sequences\":%llu,\"frames\":%.0f,\"threads\":%u,\"finished\":%s,\"sampled\":%llu,\"sample_seconds\":%.3f,"
		"\"sample_frames\":%llu,\"sample_hits\":%llu,\"sequences_per_second\":%.0f,\"seconds\":%.3f",
		(unsigned long long)st.total, frames, st.threads, finished ? "true" : "false", (unsigned long long)st.done, st.seconds,
		(unsigned long long)st.frames, (unsigned long long)st.hits, rate, seconds);
	return true;
}

static bool cmd_search_start(void)
{
	s64 threads;
	char err[160];
	search_status_t st;

	if(!need_loaded() || !num("threads", 0, 0, SEARCH_MAX_THREADS, &threads))
	{
		return false;
	}
	search_status(&st);
	if(st.running)
	{
		return fail("a search is already running (search_cancel it first)");
	}
	if(!build_spec())
	{
		return false;
	}
	if(!search_start(&g.spec, (u32)threads, err, sizeof(err)))
	{
		return fail("%s", err);
	}
	g.have_search = true;
	search_status(&st);
	jb("{\"ok\":true,\"sequences\":%llu,\"threads\":%u,\"start_frame\":%u", (unsigned long long)st.total, st.threads, g.spec.start_frame);
	return true;
}

static void jb_search_status(const search_status_t *st)
{
	jb("\"running\":%s,\"stopped_early\":%s,\"sequences\":%llu,\"done\":%llu,\"hits\":%llu,\"emulated\":%llu,\"seconds\":%.3f,\"threads\":%u",
		st->running ? "true" : "false", st->cancelled ? "true" : "false", (unsigned long long)st->total,
		(unsigned long long)st->done, (unsigned long long)st->hits, (unsigned long long)st->frames, st->seconds, st->threads);
}

static bool cmd_search_status(void)
{
	search_status_t st;
	s64 wait_ms;
	if(!num("wait_ms", 0, 0, 60000, &wait_ms))
	{
		return false;
	}
	if(!g.have_search)
	{
		return fail("no search has been started");
	}
	for(s64 waited = 0; ; waited += 10)
	{
		search_status(&st);
		if(st.running)
		{
			live_stats_write("search_start", st.frames, st.done, st.seconds, st.threads, false);
		}
		else
		{
			live_stats_write(NULL, 0, 0, 0.0, 0, true);
		}
		if(!st.running || (waited >= wait_ms))
		{
			break;
		}
		const struct timespec nap = { 0, 10 * 1000 * 1000 };
		nanosleep(&nap, NULL);
	}
	jb("{\"ok\":true,");
	jb_search_status(&st);
	return true;
}

static bool cmd_search_cancel(void)
{
	search_status_t st;
	if(!g.have_search)
	{
		return fail("no search has been started");
	}
	search_cancel();
	search_wait();
	search_status(&st);
	jb("{\"ok\":true,");
	jb_search_status(&st);
	return true;
}

static int branch_for_hit(const search_hit_t *h)
{
	const search_spec_t *s = &g.spec;
	if(!g.t.br[g.search_branch].used)
	{
		return -1;
	}
	const int b = tas_branch_new(&g.t, g.search_branch);
	if(b < 0)
	{
		return -1;
	}
	for(u32 f = 0; f < h->depth; ++f)
	{
		tas_branch_set(&g.t, b, s->start_frame + f, 0, h->inputs[f]);
	}
	for(u32 f = 0; g.tail_fixed && (h->depth == g.search_depth) && (f < s->tail_frames) && ((g.search_depth + f) < h->hit_frame); ++f)
	{
		tas_branch_set(&g.t, b, s->start_frame + g.search_depth + f, 0, s->tail_pad0[f]);
	}
	return b;
}

typedef struct verdict
{
	bool ok;
	bool cond;
	s64 first_frame;
	s64 values[SEARCH_MAX_VALUES];
	s64 objective;
}
verdict_t;

static bool verify_hit(const search_hit_t *h, verdict_t *v)
{
	const search_spec_t *s = &g.spec;
	u32 sampled = 0;
	bool dead = false;

	memset(v, 0, sizeof(*v));
	v->first_frame = -1;

	const int b = branch_for_hit(h);
	if(b < 0)
	{
		return false;
	}
	tas_branch_select(&g.t, b);
	tas_seek(&g.t, s->start_frame, tas_engine_emu);

	expr_ctx_t ctx;
	for(u32 f = 1; (f <= h->hit_frame) && !dead; ++f)
	{
		tas_run_frame(&g.t, tas_engine_emu);
		tas_expr_ctx(&g.t, &ctx, g.start);
		ctx.input[1] = s->pad1[f - 1];

		for(u32 i = 0; i < s->num_values; ++i)
		{
			if(s->value[i].has_when && !(sampled & (1u << i)) && expr_eval(&s->value[i].when, &ctx))
			{
				v->values[i] = expr_eval(&s->value[i].expr, &ctx);
				sampled |= 1u << i;
			}
		}

		dead = s->has_prune && expr_eval(&s->prune, &ctx);
		if(!dead && (s->any || (f == h->hit_frame)) && expr_eval(&s->cond, &ctx))
		{
			v->first_frame = f;
			break;
		}
	}

	v->cond = (v->first_frame == (s64)h->hit_frame);
	if(!dead)
	{
		for(u32 i = 0; i < s->num_values; ++i)
		{
			if(!(sampled & (1u << i)))
			{
				v->values[i] = expr_eval(&s->value[i].expr, &ctx);
			}
		}
		v->objective = s->has_objective ? expr_eval(&s->objective, &ctx) : 0;
	}

	v->ok = v->cond && (sampled == h->sampled) && (v->objective == h->objective)
		&& (0 == memcmp(v->values, h->values, sizeof(s64) * s->num_values));

	tas_branch_select(&g.t, g.search_branch);
	tas_branch_delete(&g.t, b);
	return true;
}

static search_hit_t g_hits[SEARCH_MAX_RESULTS];

static bool search_done(search_status_t *st)
{
	if(!g.have_search)
	{
		return fail("no search has been started");
	}
	search_status(st);
	if(st->running)
	{
		return fail("the search is still running");
	}
	return true;
}

static bool cmd_search_results(void)
{
	search_status_t st;
	s64 n, verify;

	if(!num("n", 20, 1, SEARCH_MAX_RESULTS, &n) || !num("verify", 1, 0, 1, &verify) || !search_done(&st))
	{
		return false;
	}

	const u32 count = search_results(g_hits, SEARCH_MAX_RESULTS);
	const u32 shown = (count < (u32)n) ? count : (u32)n;
	const pos_t pos = pos_save();
	u32 verified = 0, differ = 0;

	jb("{\"ok\":true,");
	jb_search_status(&st);
	jb(",\"start_frame\":%u,\"of_branch\":%d,\"distinct\":%u,\"results\":[", g.spec.start_frame, g.search_branch, count);
	for(u32 i = 0; i < shown; ++i)
	{
		const search_hit_t *h = g_hits + i;
		jb("%s{\"index\":%u,\"sequence\":%llu,\"hit_frame\":%u,\"presses\":%u,\"inputs\":", i ? "," : "", i,
			(unsigned long long)h->sequence, g.spec.start_frame + h->hit_frame, h->presses);
		jb_hex(h->inputs, h->depth);
		if(g.spec.has_objective)
		{
			jb(",\"objective\":%lld", (long long)h->objective);
		}
		jb(",\"values\":[");
		for(u32 k = 0; k < g.spec.num_values; ++k)
		{
			jb("%s%lld", k ? "," : "", (long long)h->values[k]);
		}
		jb("]");

		verdict_t v;
		if(verify && verify_hit(h, &v))
		{
			jb(",\"verified\":%s", v.ok ? "true" : "false");
			verified += v.ok;
			differ += !v.ok;
			if(!v.ok)
			{
				jb(",\"interpreter\":{\"condition\":%s,\"values\":[", v.cond ? "true" : "false");
				for(u32 k = 0; k < g.spec.num_values; ++k)
				{
					jb("%s%lld", k ? "," : "", (long long)v.values[k]);
				}
				jb("],\"objective\":%lld}", (long long)v.objective);
			}
		}
		jb("}");
	}
	jb("],\"verified\":%u,\"differ\":%u", verified, differ);

	if(verify && shown)
	{
		pos_restore(pos);
	}
	jb_where();
	return true;
}

static bool cmd_search_apply(void)
{
	search_status_t st;
	s64 index;

	if(!num("index", 0, 0, SEARCH_MAX_RESULTS - 1, &index) || !search_done(&st))
	{
		return false;
	}
	const u32 count = search_results(g_hits, SEARCH_MAX_RESULTS);
	if((u32)index >= count)
	{
		return fail("there are only %u results", count);
	}
	const int b = branch_for_hit(g_hits + index);
	if(b < 0)
	{
		return fail("no free branch, or the branch the search started from is gone");
	}
	jb("{\"ok\":true,\"new_branch\":%d,\"start_frame\":%u,\"hit_frame\":%u", b, g.spec.start_frame, g.spec.start_frame + g_hits[index].hit_frame);
	jb_where();
	return true;
}

static bool cmd_poke(void)
{
	s64 addr, value;
	if(!need_loaded() || !num("addr", -1, 0, 0xFFFF, &addr) || !num("value", -1, 0, 255, &value))
	{
		return false;
	}
	if((addr < 0) || (value < 0))
	{
		return fail("addr and value are required");
	}
	if(addr < 0x2000)
	{
		pnes->ram[addr & 0x7FF] = (u8)value;
	}
	else if((addr >= 0x6000) && (addr < 0x8000))
	{
		pnes->ex_ram[addr - 0x6000] = (u8)value;
	}
	else
	{
		return fail("only RAM ($0000-$1FFF, $6000-$7FFF) can be poked");
	}
	g.t.pure = false;
	jb("{\"ok\":true");
	jb_where();
	return true;
}

static u8 g_cov[2][PNES_DEBUG_COVERAGE_SIZE];

static void run_coverage(int branch, u32 from, u32 to, u8 *map)
{
	memset(map, 0, PNES_DEBUG_COVERAGE_SIZE);
	if(g.t.cur != branch)
	{
		tas_branch_select(&g.t, branch);
	}
	g.t.pure = false;
	tas_seek(&g.t, from, tas_engine_emu);
	pnes_debug_set_coverage(map);
	while(g.t.frame < to)
	{
		pnes_debug_result_t r;
		tas_step(&g.t, ~(u64)0, true, &r);
	}
	pnes_debug_set_coverage(NULL);
}

static bool cmd_coverage(void)
{
	s64 from, to, base_from, base_to, base_branch;
	if(!need_loaded() || !num("from", -1, 0, max_frame(), &from) || !num("to", -1, 0, max_frame(), &to)
		|| !num("base_from", -1, 0, max_frame(), &base_from) || !num("base_to", -1, 0, max_frame(), &base_to)
		|| !branch_arg("base_branch", g.t.cur, &base_branch))
	{
		return false;
	}
	if((from < 0) || (to <= from) || ((to - from) > 200000))
	{
		return fail("from and to are required, to after from, at most 200000 frames");
	}
	const bool diff = (base_from >= 0);
	if(diff && ((base_to <= base_from) || ((base_to - base_from) > 200000)))
	{
		return fail("base_to must be after base_from, at most 200000 frames");
	}

	const pos_t pos = pos_save();
	run_coverage(pos.branch, (u32)from, (u32)to, g_cov[0]);
	if(diff)
	{
		run_coverage((int)base_branch, (u32)base_from, (u32)base_to, g_cov[1]);
	}
	else
	{
		memset(g_cov[1], 0, sizeof(g_cov[1]));
	}
	pos_restore(pos);

	const u32 size = PNES_DEBUG_COVERAGE_SIZE;
	u32 count = 0, ranges = 0, executed = 0;
	for(u32 a = 0; a < size; ++a)
	{
		executed += (0 != g_cov[0][a]);
	}
	jb("{\"ok\":true,\"ranges\":[");
	for(u32 a = 0; a < size; )
	{
		if(!g_cov[0][a] || g_cov[1][a])
		{
			++a;
			continue;
		}
		const u32 end = (a < 0x8000) ? 0x8000 : (0x8000 + ((((a - 0x8000) / 0x4000) + 1) * 0x4000));
		u32 last = a, n = 0;
		for(u32 b = a; (b < end) && (b <= (last + 3)); ++b)
		{
			if(g_cov[0][b] && !g_cov[1][b])
			{
				if(g_cov[0][b] != g_cov[0][a])
				{
					break;
				}
				last = b;
				++n;
			}
			else if(g_cov[0][b])
			{
				break;
			}
		}
		if(ranges < 400)
		{
			const u8 bank = pnes_debug_coverage_bank(a);
			jb("%s[%u,%u,%u,%d]", ranges ? "," : "", pnes_debug_coverage_addr(a, g_cov[0][a]), pnes_debug_coverage_addr(last, g_cov[0][last]), n,
				(PNES_DEBUG_NO_BANK == bank) ? -1 : bank);
		}
		++ranges;
		count += n;
		a = last + 1;
	}
	jb("],\"num_ranges\":%u,\"instructions\":%u,\"executed\":%u", ranges, count, executed);
	jb_where();
	return true;
}

#define BEAM_MAX_WIDTH	(1 << 18)
#define BEAM_MAX_DEPTH	3600
#define BEAM_MAX_INPUTS	64
#define BEAM_MAX_HITS	1024
#define BEAM_MAX_NODES	(64u << 20)
#define BEAM_MAX_EXTRA	8

typedef struct beam_cand
{
	u64 key;
	s64 objective;
	s64 bucket;
	u32 rank;
	u32 parent;
	u8 input;
	u8 hit;
	u8 dead;
}
beam_cand_t;

static struct
{
	bool have;
	int branch;
	u32 start_frame;
	u32 num_hits;
	u32 len[BEAM_MAX_HITS];
	s64 objective[BEAM_MAX_HITS];
	u8 *path[BEAM_MAX_HITS];
	expr_t cond, objective_expr;
	bool has_cond, has_objective, minimize;
}
g_beam;

static bool g_beam_minimize;

// More objectives than one: a candidate is as good as its best place among them, so the best by each stay.
// Their values are kept by candidate, larger is better, and found again through what made the candidate.
static struct
{
	expr_t expr[BEAM_MAX_EXTRA];
	bool minimize[BEAM_MAX_EXTRA];
	u32 num;
	u32 num_inputs;
	u8 input_index[256];
	s64 *values;
	const struct beam_cand *cand;
	u32 by;
}
g_extra;

static int cand_by_objective(const void *pa, const void *pb)
{
	const beam_cand_t *a = pa, *b = pb;
	if(a->rank != b->rank)
	{
		return (a->rank < b->rank) ? -1 : 1;
	}
	if(a->objective != b->objective)
	{
		return ((a->objective > b->objective) != g_beam_minimize) ? -1 : 1;
	}
	if(a->parent != b->parent)
	{
		return (a->parent < b->parent) ? -1 : 1;
	}
	return (int)a->input - (int)b->input;
}

static int cand_by_bucket(const void *pa, const void *pb)
{
	const beam_cand_t *a = pa, *b = pb;
	if(a->bucket != b->bucket)
	{
		return (a->bucket < b->bucket) ? -1 : 1;
	}
	return cand_by_objective(pa, pb);
}

static pnes_inline s64 extra_of(const beam_cand_t *c, u32 o)
{
	const size_t k = ((size_t)c->parent * g_extra.num_inputs) + g_extra.input_index[c->input];
	return g_extra.values[(k * g_extra.num) + o];
}

// Indices into g_extra.cand: by bucket, then best first by objective g_extra.by.
static int order_by_extra(const void *pa, const void *pb)
{
	const beam_cand_t *a = g_extra.cand + *(const u32 *)pa, *b = g_extra.cand + *(const u32 *)pb;
	if(a->bucket != b->bucket)
	{
		return (a->bucket < b->bucket) ? -1 : 1;
	}
	const s64 va = extra_of(a, g_extra.by), vb = extra_of(b, g_extra.by);
	if(va != vb)
	{
		return (va > vb) ? -1 : 1;
	}
	if(a->parent != b->parent)
	{
		return (a->parent < b->parent) ? -1 : 1;
	}
	return (int)a->input - (int)b->input;
}

static void cand_select(beam_cand_t *a, u32 n, u32 k)
{
	s64 lo = 0, hi = (s64)n - 1;
	while(lo < hi)
	{
		const beam_cand_t p = a[lo + ((hi - lo) / 2)];
		s64 i = lo, j = hi;
		while(i <= j)
		{
			while(cand_by_objective(&a[i], &p) < 0) ++i;
			while(cand_by_objective(&a[j], &p) > 0) --j;
			if(i <= j)
			{
				const beam_cand_t t = a[i];
				a[i] = a[j];
				a[j] = t;
				++i;
				--j;
			}
		}
		if((s64)k <= (j + 1))
		{
			hi = j;
		}
		else if((s64)k >= i)
		{
			lo = i;
		}
		else
		{
			break;
		}
	}
}

// A level of the search is two jobs for the threads. The first makes the states of the level out of those of the
// level before, tries every input on each, and tells apart the candidates that are the same state: the best of them
// stays. The second puts what is left in order, in segments. Both are shared out as they go: a thread takes the
// next states, or the next segment, so that neither waits for a thread that is slow to wake up.
typedef struct beam_job
{
	// How the states of this level are reached from those of the level before. Not for the first: it is there.
	pnes_snapshot_t **from;
	const u32 *lag_from;
	const u32 *parents;
	const u8 *via;
	u8 pad1_from;

	pnes_snapshot_t **state;
	u32 *lag;
	u32 states;
	u32 chunk;

	const u8 *inputs;
	u32 num_inputs;
	u8 pad1;
	expr_ctx_t ctx;
	const expr_t *prune, *key, *bucket;

	// A candidate for every state and input. Gone: pruned, or the same state as a better candidate.
	beam_cand_t *cand;
	u8 *gone;
	u32 items;

	// The candidate of each state that was reached, by its key: an open table of indices into cand.
	atomic_uint *slots;
	u32 mask;

	// What is left of the candidates, in segments: best first in each, unless they are yet to be ranked.
	beam_cand_t *sorted;
	bool sort;
	u32 segs;
	u32 seg_lo[SEARCH_MAX_THREADS];
	u32 seg_n[SEARCH_MAX_THREADS];

	atomic_uint next;
	atomic_ullong frames;
	atomic_uint uniq;
	atomic_uint hit;
}
beam_job_t;

static u64 ram_key(void);

#define BEAM_NONE UINT32_MAX

static pnes_inline u32 beam_slot(const beam_job_t *j, u64 key)
{
	return (u32)((key * 0x9e3779b97f4a7c15ULL) >> 32) & j->mask;
}

// Enters candidate k for its state. Of the candidates of one state the best is left: the same one whatever the
// order the threads come in, as no two candidates compare equal. 1 if the state had not been reached before.
static u32 beam_claim(beam_job_t *j, u32 k)
{
	const beam_cand_t *cand = j->cand;
	const u64 key = cand[k].key;

	for(u32 at = beam_slot(j, key); ; at = (at + 1) & j->mask)
	{
		u32 cur = atomic_load(&j->slots[at]);
		if((BEAM_NONE == cur) && atomic_compare_exchange_strong(&j->slots[at], &cur, k))
		{
			return 1;
		}
		if(cand[cur].key != key)
		{
			continue;
		}
		for(;;)
		{
			if(cand_by_objective(&cand[k], &cand[cur]) > 0)
			{
				j->gone[k] = 1;
				return 0;
			}
			if(atomic_compare_exchange_weak(&j->slots[at], &cur, k))
			{
				j->gone[cur] = 1;
				return 0;
			}
		}
	}
}

// The candidate that is left for a state, or BEAM_NONE.
static u32 beam_find(beam_job_t *j, u64 key)
{
	for(u32 at = beam_slot(j, key); ; at = (at + 1) & j->mask)
	{
		const u32 cur = atomic_load(&j->slots[at]);
		if((BEAM_NONE == cur) || (j->cand[cur].key == key))
		{
			return cur;
		}
	}
}

static void beam_expand(void *arg, u32 thread, u32 threads)
{
	beam_job_t *j = arg;
	expr_ctx_t ctx = j->ctx;
	u64 frames = 0;
	u32 uniq = 0;
	bool hit = false;

	(void)thread;
	(void)threads;
	ctx.state = pnes;

	for(;;)
	{
		const u32 first = atomic_fetch_add(&j->next, j->chunk);
		if(first >= j->states)
		{
			break;
		}
		const u32 end = ((first + j->chunk) < j->states) ? (first + j->chunk) : j->states;

		for(u32 s = first; s < end; ++s)
		{
			pnes_snapshot_t *state = j->state[s];

			if(j->from)
			{
				pnes_snapshot_load_lean(j->from[j->parents[s]]);
				pnes->lag_frames = j->lag_from[j->parents[s]];
				pnes_set_input(0, j->via[s]);
				pnes_set_input(1, j->pad1_from);
				pnes_jit_run_frame();
				++frames;
				pnes_snapshot_save_lean(state);
				j->lag[s] = pnes->lag_frames;
			}

			for(u32 i = 0; i < j->num_inputs; ++i)
			{
				const u32 k = (s * j->num_inputs) + i;
				const u8 input = j->inputs[i];
				beam_cand_t *c = j->cand + k;

				pnes_snapshot_load_lean(state);
				pnes->lag_frames = j->lag[s];
				pnes_set_input(0, input);
				pnes_set_input(1, j->pad1);
				pnes_jit_run_frame();
				++frames;

				ctx.lag = pnes->lag_frames;
				ctx.input[0] = input;
				j->gone[k] = (j->prune && expr_eval(j->prune, &ctx)) ? 1 : 0;
				if(j->gone[k])
				{
					continue;
				}
				c->parent = s;
				c->input = input;
				c->dead = 0;
				c->hit = g_beam.has_cond && (0 != expr_eval(&g_beam.cond, &ctx));
				c->objective = g_beam.has_objective ? expr_eval(&g_beam.objective_expr, &ctx) : 0;
				for(u32 o = 0; o < g_extra.num; ++o)
				{
					const s64 v = expr_eval(&g_extra.expr[o], &ctx);
					g_extra.values[((size_t)k * g_extra.num) + o] = g_extra.minimize[o] ? -v : v;
				}
				c->key = j->key ? (u64)expr_eval(j->key, &ctx) : ram_key();
				c->bucket = j->bucket ? expr_eval(j->bucket, &ctx) : 0;
				c->rank = 0;
				hit = hit || c->hit;
				uniq += beam_claim(j, k);
			}
		}
	}

	atomic_fetch_add(&j->frames, frames);
	atomic_fetch_add(&j->uniq, uniq);
	if(hit)
	{
		atomic_store(&j->hit, 1);
	}
}

static void beam_gather(void *arg, u32 thread, u32 threads)
{
	beam_job_t *j = arg;

	(void)thread;
	(void)threads;

	for(;;)
	{
		const u32 seg = atomic_fetch_add(&j->next, 1);
		if(seg >= j->segs)
		{
			break;
		}
		const u32 lo = (u32)(((u64)j->items * seg) / j->segs);
		const u32 hi = (u32)(((u64)j->items * (seg + 1)) / j->segs);
		beam_cand_t *out = j->sorted + lo;
		u32 n = 0;

		for(u32 k = lo; k < hi; ++k)
		{
			if(!j->gone[k])
			{
				out[n++] = j->cand[k];
			}
		}
		if(j->sort)
		{
			qsort(out, n, sizeof(*out), cand_by_objective);
		}
		j->seg_lo[seg] = lo;
		j->seg_n[seg] = n;
	}
}

static void beam_run(beam_job_t *j, void (*fn)(void *arg, u32 thread, u32 threads), u32 threads)
{
	atomic_store(&j->next, 0);
	if(!search_pool_run(fn, j, threads))
	{
		fn(j, 0, 1);
	}
}

// How many of what is left are better than a candidate. Of sorted segments.
static u32 beam_better(const beam_job_t *j, u32 segs, const beam_cand_t *than)
{
	u32 better = 0;
	for(u32 s = 0; s < segs; ++s)
	{
		const beam_cand_t *seg = j->sorted + j->seg_lo[s];
		u32 lo = 0, hi = j->seg_n[s];
		while(lo < hi)
		{
			const u32 mid = lo + ((hi - lo) / 2);
			if(cand_by_objective(&seg[mid], than) < 0)
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		better += lo;
	}
	return better;
}

static pnes_inline const beam_cand_t *merge_head(const beam_job_t *j, const u32 *at, u32 seg)
{
	return j->sorted + j->seg_lo[seg] + at[seg];
}

static void merge_sift(const beam_job_t *j, u32 *heap, const u32 *at, u32 n, u32 i)
{
	for(;;)
	{
		const u32 l = (2 * i) + 1;
		const u32 r = l + 1;
		u32 best = i;
		if((l < n) && (cand_by_objective(merge_head(j, at, heap[l]), merge_head(j, at, heap[best])) < 0))
		{
			best = l;
		}
		if((r < n) && (cand_by_objective(merge_head(j, at, heap[r]), merge_head(j, at, heap[best])) < 0))
		{
			best = r;
		}
		if(best == i)
		{
			return;
		}
		const u32 t = heap[i];
		heap[i] = heap[best];
		heap[best] = t;
		i = best;
	}
}

// The best `take` of what is left, in order: the sorted segments merged, through a heap of their heads.
static void beam_merge(const beam_job_t *j, u32 segs, beam_cand_t *out, u32 take)
{
	u32 heap[SEARCH_MAX_THREADS];
	u32 at[SEARCH_MAX_THREADS];
	u32 n = 0;

	for(u32 s = 0; s < segs; ++s)
	{
		at[s] = 0;
		if(j->seg_n[s])
		{
			heap[n++] = s;
		}
	}
	for(u32 i = n / 2; i > 0; --i)
	{
		merge_sift(j, heap, at, n, i - 1);
	}
	for(u32 done = 0; (done < take) && n; ++done)
	{
		const u32 s = heap[0];
		out[done] = *merge_head(j, at, s);
		if(++at[s] == j->seg_n[s])
		{
			heap[0] = heap[--n];
		}
		merge_sift(j, heap, at, n, 0);
	}
}

static u8 g_key_mask[sizeof(((pnes_state_t *)0)->ram)];
static bool g_key_masked;

static u64 ram_key(void)
{
	u64 h = 0xcbf29ce484222325ULL;
	for(u32 i = 0; i < sizeof(pnes->ram); i += 8)
	{
		u64 v;
		memcpy(&v, pnes->ram + i, 8);
		if(g_key_masked)
		{
			u64 m;
			memcpy(&m, g_key_mask + i, 8);
			v &= m;
		}
		h = (h ^ v) * 0x100000001b3ULL;
		h ^= h >> 32;
	}
	return h;
}

// Snapshots for this many states are kept from one search to the next.
#define BEAM_POOL_KEEP 16384

// What the glitch hunt takes for normal (g_base) was made of these frames of these inputs: see cmd_glitch.
static bool g_base_have;
static s64 g_base_from, g_base_to;
static u64 g_base_hash;
static void glitch_forget(int branch);

static void beam_forget(int branch)
{
	if((branch < 0) || (branch == g_beam.branch))
	{
		g_beam.have = false;
	}
	if(branch < 0)
	{
		g_base_have = false; // another game
	}
	glitch_forget(branch);
}

static bool cmd_beam(void)
{
	static expr_t prune, key, bucket;
	static u8 *slab[2];
	static pnes_snapshot_t **pool[2];
	static u32 pool_size;
	s64 frame, depth, width, minimize, budget, threads, seconds, keep_ref, max_hits, live;
	const char *text;
	search_status_t running;
	u8 inputs[BEAM_MAX_INPUTS];
	u32 num_inputs = 0;
	bool has_prune = false, has_key = false, has_bucket = false;

	if(!need_loaded() || !num("frame", g.t.frame, 0, max_frame(), &frame) || !num("depth", 60, 1, BEAM_MAX_DEPTH, &depth)
		|| !num("width", 512, 1, BEAM_MAX_WIDTH, &width) || !num("minimize", 0, 0, 1, &minimize)
		|| !num("budget", 1000000000000LL, 1000, 1000000000000LL, &budget) || !num("threads", 0, 0, SEARCH_MAX_THREADS, &threads)
		|| !num("seconds", 120, 1, 3600, &seconds) || !num("keep_ref", 1, 0, 1, &keep_ref)
		|| !num("results", 16, 1, BEAM_MAX_HITS, &max_hits) || !num("live", 0, 0, 1, &live))
	{
		return false;
	}
	if(live && g.t.mid)
	{
		return fail("live starts at a frame boundary: finish the frame first (run_frame)");
	}
	if(live)
	{
		frame = g.t.frame;
	}
	search_status(&running);
	if(running.running)
	{
		return fail("a search is running (search_cancel it first): the beam search uses the same threads");
	}
	if(((u64)depth * (u64)width) > BEAM_MAX_NODES)
	{
		return fail("depth * width is limited to %u", BEAM_MAX_NODES);
	}

	text = arg("inputs");
	for(const char *p = text ? text : ""; *p; )
	{
		if((hexval(p[0]) < 0) || (hexval(p[1]) < 0) || (p[2] && (',' != p[2])) || (num_inputs == BEAM_MAX_INPUTS))
		{
			return fail("inputs must be hex,hex,... (at most %d)", BEAM_MAX_INPUTS);
		}
		inputs[num_inputs++] = (u8)((hexval(p[0]) << 4) | hexval(p[1]));
		p += p[2] ? 3 : 2;
	}
	if(0 == num_inputs)
	{
		return fail("inputs is required");
	}
	g_extra.num_inputs = num_inputs;
	for(u32 i = 0; i < num_inputs; ++i)
	{
		g_extra.input_index[inputs[i]] = (u8)i;
	}

	g_beam.have = false;
	g_extra.num = 0;
	g_beam.has_cond = (NULL != (text = arg("cond")));
	if(g_beam.has_cond && !parse_arg_expr(&g_beam.cond, "cond", text)) return false;
	g_beam.has_objective = (NULL != (text = arg("objective")));
	if(g_beam.has_objective && !parse_arg_expr(&g_beam.objective_expr, "objective", text)) return false;
	if((NULL != (text = arg("prune"))) && !(has_prune = parse_arg_expr(&prune, "prune", text))) return false;
	if((NULL != (text = arg("key"))) && !(has_key = parse_arg_expr(&key, "key", text))) return false;
	if((NULL != (text = arg("bucket"))) && !(has_bucket = parse_arg_expr(&bucket, "bucket", text))) return false;
	g_key_masked = false;
	if(NULL != (text = arg("ignore")))
	{
		memset(g_key_mask, 0xff, sizeof(g_key_mask));
		for(const char *p = text; *p; )
		{
			char *end;
			const unsigned long lo = strtoul(p, &end, 16);
			unsigned long hi = lo;
			bool ok = (end != p);
			if(ok && ('-' == *end))
			{
				p = end + 1;
				hi = strtoul(p, &end, 16);
				ok = (end != p);
			}
			if(!ok || (hi < lo) || (hi >= sizeof(g_key_mask)) || (*end && (',' != *end)))
			{
				return fail("ignore must be hex addresses or ranges inside the RAM: lo-hi,addr,...");
			}
			memset(g_key_mask + lo, 0, (size_t)(hi - lo) + 1);
			p = *end ? (end + 1) : end;
		}
		g_key_masked = true;
	}
	if(!g_beam.has_cond && !g_beam.has_objective)
	{
		return fail("beam needs cond, objective or both");
	}
	u32 num_extra = 0;
	for(; (num_extra < BEAM_MAX_EXTRA) && (NULL != (text = arg_i("objective", num_extra + 1))); ++num_extra)
	{
		s64 extra_min;
		char name[32];
		snprintf(name, sizeof(name), "minimize%u", num_extra + 1);
		if(!parse_arg_expr(&g_extra.expr[num_extra], "objective", text) || !num(name, 0, 0, 1, &extra_min))
		{
			return false;
		}
		g_extra.minimize[num_extra] = (0 != extra_min);
	}
	if(num_extra && !g_beam.has_objective)
	{
		return fail("more objectives need a first one");
	}
	g_beam.minimize = g_beam_minimize = (0 != minimize);

	// The snapshots of a level are one piece of memory: a wide search has a hundred thousand of them, which
	// take a second to give back one by one.
	const size_t stride = (sizeof(u32) + (size_t)g.start->size + 63) & ~(size_t)63;
	bool oom = false;
	if(pool_size < (u32)width)
	{
		for(int k = 0; k < 2; ++k)
		{
			plat_aligned_free(slab[k]);
			free(pool[k]);
			slab[k] = plat_aligned_alloc(64, stride * (size_t)width);
			pool[k] = malloc(sizeof(pnes_snapshot_t *) * (size_t)width);
			oom = oom || !slab[k] || !pool[k];
		}
		pool_size = oom ? 0 : (u32)width;
		for(u32 i = 0; i < pool_size; ++i)
		{
			pool[0][i] = (pnes_snapshot_t *)(void *)(slab[0] + (i * stride));
			pool[1][i] = (pnes_snapshot_t *)(void *)(slab[1] + (i * stride));
		}
	}

	u32 *parents = malloc(sizeof(u32) * (size_t)depth * (size_t)width);
	u8 *via = malloc((size_t)depth * (size_t)width);
	u32 *lag[2] = { malloc(sizeof(u32) * (size_t)width), malloc(sizeof(u32) * (size_t)width) };
	beam_cand_t *cand = malloc(sizeof(beam_cand_t) * (size_t)width * num_inputs);
	beam_cand_t *sorted = malloc(sizeof(beam_cand_t) * (size_t)width * num_inputs);
	u8 *gone = malloc((size_t)width * num_inputs);
	atomic_uint *slots = malloc(sizeof(atomic_uint) * 4 * (size_t)width * num_inputs);
	u64 *ref_key = malloc(sizeof(u64) * (size_t)depth);
	s64 *extra = num_extra ? malloc(sizeof(s64) * (size_t)width * num_inputs * num_extra) : NULL;
	u32 *order = num_extra ? malloc(sizeof(u32) * (size_t)width * num_inputs) : NULL;
	if(oom || !parents || !via || !lag[0] || !lag[1] || !cand || !sorted || !gone || !slots || !ref_key || (num_extra && (!extra || !order)))
	{
		free(extra);
		free(order);
		for(int k = 0; oom && (k < 2); ++k)
		{
			plat_aligned_free(slab[k]);
			free(pool[k]);
			slab[k] = NULL;
			pool[k] = NULL;
		}
		free(parents);
		free(via);
		free(lag[0]);
		free(lag[1]);
		free(cand);
		free(sorted);
		free(gone);
		free((void *)slots);
		free(ref_key);
		return fail("out of memory: use a smaller width");
	}
	struct timespec began, now;
	clock_gettime(CLOCK_MONOTONIC, &began);

	// Live: from the console as it is, pokes included, and back to it afterwards.
	const pos_t pos = pos_save();
	if(!live)
	{
		g.t.pure = false;
		tas_seek(&g.t, (u32)frame, tas_engine_emu);
	}
	pnes_snapshot_save(g.start);
	const u32 start_lag = pnes->lag_frames;
	g.have_search = false;
	g_extra.num = num_extra;
	g_extra.values = extra;

	memcpy(pool[0][0], g.start, sizeof(u32) + g.start->size);
	lag[0][0] = pnes->lag_frames;

	const u32 used_threads = (search_pool_threads() && ((0 == threads) || ((u32)threads > search_pool_threads()))) ? search_pool_threads() : (threads ? (u32)threads : 1);

	u32 count = 1, level = 0, max_states = 1;
	u64 frames = 0;
	bool truncated = false, out_of_budget = false, out_of_time = false;
	u32 num_hits = 0;
	static beam_cand_t hits[BEAM_MAX_HITS];
	int cur = 0;
	expr_ctx_t ctx;
	ctx.state = pnes;
	ctx.prev = g.start->data;

	bool ref_alive = true;
	s64 ref_lost_level = -1, ref_lost_rank = -1, ref_lost_objective = 0, ref_lost_cutoff = 0;
	s64 ref_worst_rank = 0, ref_worst_level = 0;
	u32 ref_rescued = 0;
	pnes_snapshot_load(g.start);
	pnes->lag_frames = lag[0][0];
	for(u32 l = 0; l < (u32)depth; ++l)
	{
		const u8 in0 = tas_branch_get(&g.t, pos.branch, (u32)frame + l, 0);
		const u8 in1 = tas_branch_get(&g.t, pos.branch, (u32)frame + l, 1);
		pnes_set_input(0, in0);
		pnes_set_input(1, in1);
		pnes_jit_run_frame();
		ctx.frame = frame + l + 1;
		ctx.input[0] = in0;
		ctx.input[1] = in1;
		ctx.lag = pnes->lag_frames;
		ref_key[l] = has_key ? (u64)expr_eval(&key, &ctx) : ram_key();
	}

	// The states of a level are in pool[cur]. Those of the first are the start; the others are made at the start
	// of their level, out of the level before in the other pool, by the threads that then try the inputs on them.
	static beam_job_t job;
	for(level = 0; (level < (u32)depth) && count && !num_hits; ++level)
	{
		const u8 pad1 = tas_branch_get(&g.t, pos.branch, (u32)frame + level, 1);
		const u32 items = count * num_inputs;

		if((frames + (u64)items + (level ? count : 0)) > (u64)budget)
		{
			out_of_budget = true;
			break;
		}

		clock_gettime(CLOCK_MONOTONIC, &now);
		if(((double)(now.tv_sec - began.tv_sec) + ((double)(now.tv_nsec - began.tv_nsec) / 1e9)) > (double)seconds)
		{
			out_of_time = true;
			break;
		}

		ctx.frame = frame + level + 1;
		ctx.input[1] = pad1;

		u32 mask = 1;
		while(mask < (2 * items)) mask <<= 1;
		--mask;
		memset((void *)slots, 0xff, sizeof(*slots) * ((size_t)mask + 1));

		job.from = level ? pool[cur ^ 1] : NULL;
		job.lag_from = lag[cur ^ 1];
		job.parents = level ? (parents + ((size_t)(level - 1) * (size_t)width)) : NULL;
		job.via = level ? (via + ((size_t)(level - 1) * (size_t)width)) : NULL;
		job.pad1_from = level ? tas_branch_get(&g.t, pos.branch, (u32)frame + level - 1, 1) : 0;
		job.state = pool[cur];
		job.lag = lag[cur];
		job.states = count;
		job.chunk = count / (used_threads * 4);
		job.chunk = (job.chunk < 1) ? 1 : ((job.chunk > 8) ? 8 : job.chunk);
		job.inputs = inputs;
		job.num_inputs = num_inputs;
		job.pad1 = pad1;
		job.ctx = ctx;
		job.prune = has_prune ? &prune : NULL;
		job.key = has_key ? &key : NULL;
		job.bucket = has_bucket ? &bucket : NULL;
		job.cand = cand;
		job.gone = gone;
		job.items = items;
		job.slots = slots;
		job.mask = mask;
		job.sorted = sorted;
		atomic_store(&job.frames, 0);
		atomic_store(&job.uniq, 0);
		atomic_store(&job.hit, 0);
		beam_run(&job, beam_expand, (count < 4) ? 1 : (u32)threads); // a few states are done before a thread is woken
		frames += atomic_load(&job.frames);

		// With buckets and more states than can stay, the candidates are ranked inside their bucket before they
		// are put in order: all of them together, here.
		u32 uniq = atomic_load(&job.uniq);
		const bool ranked = (has_bucket || num_extra) && (uniq > (u32)width);
		const u32 segs = ((items / 512) < 1) ? 1 : (((items / 512) > used_threads) ? used_threads : (items / 512));
		job.sort = !ranked;
		job.segs = segs;
		beam_run(&job, beam_gather, (1 == segs) ? 1 : (u32)threads);

		for(u32 s = 0; atomic_load(&job.hit) && (s < segs); ++s)
		{
			for(u32 i = 0; i < job.seg_n[s]; ++i)
			{
				const beam_cand_t *c = sorted + job.seg_lo[s] + i;
				if(!c->hit)
				{
					continue;
				}
				u32 at = num_hits;
				while(at && (cand_by_objective(c, &hits[at - 1]) < 0))
				{
					if(at < (u32)max_hits)
					{
						hits[at] = hits[at - 1];
					}
					--at;
				}
				if(at < (u32)max_hits)
				{
					hits[at] = *c;
					num_hits += (num_hits < (u32)max_hits) ? 1 : 0;
				}
			}
		}

		bool ref_here = false, ref_rescue = false;
		beam_cand_t ref_cand = { 0 };
		u32 ref_rank = 0;
		if(ranked)
		{
			u32 n = 0;
			for(u32 s = 0; s < segs; ++s)
			{
				memcpy(cand + n, sorted + job.seg_lo[s], sizeof(*cand) * job.seg_n[s]);
				n += job.seg_n[s];
			}
			qsort(cand, uniq, sizeof(*cand), cand_by_bucket);
			u32 rank = 0;
			for(u32 i = 0; i < uniq; ++i)
			{
				rank = (i && (cand[i].bucket == cand[i - 1].bucket)) ? (rank + 1) : 0;
				cand[i].rank = rank;
			}
			g_extra.cand = cand;
			for(u32 o = 0; o < num_extra; ++o)
			{
				for(u32 i = 0; i < uniq; ++i)
				{
					order[i] = i;
				}
				g_extra.by = o;
				qsort(order, uniq, sizeof(*order), order_by_extra);
				rank = 0;
				for(u32 i = 0; i < uniq; ++i)
				{
					beam_cand_t *c = cand + order[i];
					rank = (i && (c->bucket == cand[order[i - 1]].bucket)) ? (rank + 1) : 0;
					if(rank < c->rank)
					{
						c->rank = rank;
					}
				}
			}
			for(u32 i = 0; ref_alive && (i < uniq); ++i)
			{
				if(cand[i].key == ref_key[level])
				{
					ref_cand = cand[i];
					ref_here = true;
					break;
				}
			}
			for(u32 i = 0; ref_here && (i < uniq); ++i)
			{
				ref_rank += (cand_by_objective(&cand[i], &ref_cand) < 0) ? 1 : 0;
			}
		}
		else if(ref_alive)
		{
			const u32 at = beam_find(&job, ref_key[level]);
			if(BEAM_NONE != at)
			{
				ref_cand = cand[at];
				ref_here = true;
				ref_rank = beam_better(&job, segs, &ref_cand);
			}
		}

		if(ref_alive && !ref_here)
		{
			ref_alive = false;
			ref_lost_level = level;
		}
		else if(ref_alive)
		{
			if((s64)ref_rank > ref_worst_rank)
			{
				ref_worst_rank = ref_rank;
				ref_worst_level = level;
			}
			if(ref_rank >= (u32)width)
			{
				if(keep_ref)
				{
					ref_rescue = true;
					++ref_rescued;
				}
				else
				{
					ref_alive = false;
					ref_lost_level = level;
					ref_lost_rank = ref_rank;
					ref_lost_objective = ref_cand.objective;
				}
			}
		}

		const u32 take = (uniq > (u32)width) ? (u32)width : uniq;
		truncated = truncated || (uniq > (u32)width);
		if(ranked)
		{
			cand_select(cand, uniq, take);
			qsort(cand, take, sizeof(*cand), cand_by_objective);
		}
		else
		{
			beam_merge(&job, segs, cand, take);
		}
		uniq = take;

		if(ref_here && !ref_alive && (ref_lost_rank >= 0))
		{
			ref_lost_cutoff = cand[uniq - 1].objective;
		}
		if(ref_rescue)
		{
			cand[uniq - 1] = ref_cand;
		}
		max_states = (uniq > max_states) ? uniq : max_states;

		for(u32 i = 0; i < uniq; ++i)
		{
			parents[((size_t)level * (size_t)width) + i] = cand[i].parent;
			via[((size_t)level * (size_t)width) + i] = cand[i].input;
		}
		count = uniq;
		cur ^= 1;
		live_stats_write("beam_search", frames, 0, elapsed_since(&began), used_threads, false);
	}

	const bool final_states = !g_beam.has_cond && level && count;
	if(final_states)
	{
		for(u32 i = 0; (i < count) && (num_hits < (u32)max_hits); ++i)
		{
			hits[num_hits].parent = parents[((size_t)(level - 1) * (size_t)width) + i];
			hits[num_hits].input = via[((size_t)(level - 1) * (size_t)width) + i];
			hits[num_hits].objective = cand[i].objective;
			++num_hits;
		}
	}

	g_beam.num_hits = num_hits;
	g_beam.branch = pos.branch;
	g_beam.start_frame = (u32)frame;
	for(u32 h = 0; h < num_hits; ++h)
	{
		const u32 len = level;
		u32 at = hits[h].parent;
		g_beam.path[h] = realloc(g_beam.path[h], len ? len : 1);
		g_beam.len[h] = len;
		g_beam.objective[h] = hits[h].objective;
		g_beam.path[h][len - 1] = hits[h].input;
		for(s32 l = (s32)len - 2; l >= 0; --l)
		{
			g_beam.path[h][l] = via[((size_t)l * (size_t)width) + at];
			at = parents[((size_t)l * (size_t)width) + at];
		}
	}
	g_beam.have = true;

	// A wide search leaves gigabytes of snapshots: only what an ordinary one needs is kept.
	if(pool_size > BEAM_POOL_KEEP)
	{
		for(int k = 0; k < 2; ++k)
		{
			plat_aligned_free(slab[k]);
			free(pool[k]);
			slab[k] = NULL;
			pool[k] = NULL;
		}
		pool_size = 0;
	}

	free(ref_key);
	free(extra);
	free(order);
	g_extra.values = NULL;
	g_extra.num = 0;
	free((void *)slots);
	free(parents);
	free(via);
	free(lag[0]);
	free(lag[1]);
	free(cand);
	free(sorted);
	free(gone);

	work_add(frames + (u64)depth, &began, used_threads); // the branch's own path ran too
	live_stats_write(NULL, 0, 0, 0.0, 0, true);

	jb("{\"ok\":true,\"start_frame\":%lld,\"levels\":%u,\"emulated\":%llu,\"max_states\":%u,\"truncated\":%s,\"out_of_budget\":%s,\"out_of_time\":%s,\"threads\":%u,\"found\":%s,\"live\":%s,\"results\":[",
		(long long)frame, level, (unsigned long long)frames, max_states, truncated ? "true" : "false", out_of_budget ? "true" : "false",
		out_of_time ? "true" : "false", used_threads,
		(num_hits && !final_states) ? "true" : "false", live ? "true" : "false");
	for(u32 h = 0; h < num_hits; ++h)
	{
		const int b = live ? -1 : tas_branch_new(&g.t, pos.branch);
		bool ok = false;
		s64 objective = 0;
		s64 extras[BEAM_MAX_EXTRA] = { 0 };
		if(live)
		{
			// No branch leads to where this started: the inputs are played on the interpreter from the start itself.
			u8 in0 = 0, in1 = 0;
			pnes_snapshot_load(g.start);
			pnes->lag_frames = start_lag;
			for(u32 f = 0; f < g_beam.len[h]; ++f)
			{
				in0 = g_beam.path[h][f];
				in1 = tas_branch_get(&g.t, pos.branch, (u32)frame + f, 1);
				pnes_set_input(0, in0);
				pnes_set_input(1, in1);
				pnes_emu_run_frame();
			}
			ctx.state = pnes;
			ctx.prev = g.start->data;
			ctx.frame = frame + g_beam.len[h];
			ctx.lag = pnes->lag_frames;
			ctx.input[0] = in0;
			ctx.input[1] = in1;
			objective = g_beam.has_objective ? expr_eval(&g_beam.objective_expr, &ctx) : 0;
			ok = (!g_beam.has_cond || expr_eval(&g_beam.cond, &ctx)) && (objective == g_beam.objective[h]);
			for(u32 o = 0; o < num_extra; ++o)
			{
				extras[o] = expr_eval(&g_extra.expr[o], &ctx);
			}
		}
		else if(b >= 0)
		{
			for(u32 f = 0; f < g_beam.len[h]; ++f)
			{
				tas_branch_set(&g.t, b, (u32)frame + f, 0, g_beam.path[h][f]);
			}
			tas_branch_select(&g.t, b);
			tas_seek(&g.t, (u32)frame + g_beam.len[h], tas_engine_emu);
			tas_expr_ctx(&g.t, &ctx, g.start);
			objective = g_beam.has_objective ? expr_eval(&g_beam.objective_expr, &ctx) : 0;
			ok = (!g_beam.has_cond || expr_eval(&g_beam.cond, &ctx)) && (objective == g_beam.objective[h]);
			for(u32 o = 0; o < num_extra; ++o)
			{
				extras[o] = expr_eval(&g_extra.expr[o], &ctx);
			}
			tas_branch_select(&g.t, pos.branch);
			tas_branch_delete(&g.t, b);
		}
		jb("%s{\"index\":%u,\"frames\":%u,\"objective\":%lld,\"verified\":%s,\"interpreter_objective\":%lld,\"extras\":[", h ? "," : "", h,
			g_beam.len[h], (long long)g_beam.objective[h], ok ? "true" : "false", (long long)objective);
		for(u32 o = 0; o < num_extra; ++o)
		{
			jb("%s%lld", o ? "," : "", (long long)extras[o]);
		}
		jb("],\"inputs\":");
		jb_hex(g_beam.path[h], g_beam.len[h]);
		jb("}");
	}
	jb("],\"ref\":{\"alive\":%s,\"lost_level\":%lld,\"lost_rank\":%lld,\"lost_objective\":%lld,\"cutoff_objective\":%lld,\"worst_rank\":%lld,\"worst_level\":%lld,\"rescued\":%u}",
		ref_alive ? "true" : "false", (long long)ref_lost_level, (long long)ref_lost_rank, (long long)ref_lost_objective, (long long)ref_lost_cutoff,
		(long long)ref_worst_rank, (long long)ref_worst_level, ref_rescued);
	if(live)
	{
		pnes_snapshot_load(g.start);
		pnes->lag_frames = start_lag;
		g.t.frame = (u32)frame;
		g.t.mid = false;
		g.t.pure = false;
	}
	else
	{
		pos_restore(pos);
	}
	jb_where();
	return true;
}

static bool cmd_beam_apply(void)
{
	s64 index;
	if(!num("index", 0, 0, BEAM_MAX_HITS - 1, &index))
	{
		return false;
	}
	if(!g_beam.have || ((u32)index >= g_beam.num_hits))
	{
		return fail("no such beam result");
	}
	if(!g.t.br[g_beam.branch].used)
	{
		return fail("the branch the beam search started from is gone");
	}
	const int b = tas_branch_new(&g.t, g_beam.branch);
	if(b < 0)
	{
		return fail("no free branch");
	}
	for(u32 f = 0; f < g_beam.len[index]; ++f)
	{
		tas_branch_set(&g.t, b, g_beam.start_frame + f, 0, g_beam.path[index][f]);
	}
	jb("{\"ok\":true,\"new_branch\":%d,\"start_frame\":%u,\"hit_frame\":%u", b, g_beam.start_frame, g_beam.start_frame + g_beam.len[index]);
	jb_where();
	return true;
}

// The glitch hunt: random inputs from a frame, on every thread of the pool, and what they do that the baseline (a
// stretch of the branch) never does. What is odd is told by what it is, not by the trial: every RAM address that
// took a value it never has, every place a frame ended at that none does, a jam, a stack deeper or higher than
// ever. Of each the trial is kept that got there first, and its inputs only as far as there. With a condition to
// keep, the trials it held in are kept whatever else they did.

#define GLITCH_KEEP_MAX	1024	// trials kept for their condition
#define GLITCH_PCS		512		// new places a frame ends at that are told apart: a power of two
#define GLITCH_RESULTS	4096	// trials that can be put in a branch after
#define GLITCH_REPLAYS	128		// of them gone through on the interpreter, when there is the time
#define GLITCH_ENUM		24		// an address with no more values than this in the baseline is one of states: any other value is odd
#define GLITCH_LIST		12		// values of an address that are listed

#define GLITCH_JAM	0
#define GLITCH_DEEP	1
#define GLITCH_HIGH	2

static struct
{
	u8 cov[PNES_DEBUG_COVERAGE_SIZE];
	u8 pcs[0x10000];
	u8 seen[0x800][32];	// the values every address had, a bit each
	u8 lo[0x800], hi[0x800];
	u8 min_sp, max_sp;
}
g_base;

// How often something odd was seen, the trial that got to it first in its frames, and the first trial that had it.
typedef struct glitch_seen
{
	u32 trials;
	u32 best_frame;
	s64 best_trial;
	s64 first_trial;
}
glitch_seen_t;

typedef struct glitch_addr
{
	glitch_seen_t seen;
	u8 best_value;
	u8 values[32];	// every odd value it took, a bit each
}
glitch_addr_t;

typedef struct glitch_pc
{
	glitch_seen_t seen;
	u32 pc_plus;	// 0: free
}
glitch_pc_t;

typedef struct glitch_hit
{
	s64 trial;
	s64 objective;
	u32 frame;
	u32 odd;	// the addresses that were odd on the way
}
glitch_hit_t;

// What one thread saw, and then what all of them did.
typedef struct glitch_agg
{
	glitch_addr_t addr[0x800];
	glitch_pc_t pc[GLITCH_PCS];
	glitch_seen_t flag[3];
	glitch_hit_t hits[GLITCH_KEEP_MAX];
	u32 num_hits;
	u64 all_hits;
}
glitch_agg_t;

// What can be put in a branch: the inputs of a trial come of its seed, and are cut where it got to what it is for.
static struct
{
	bool have;
	int branch;
	u32 start_frame;
	u32 frames;
	u32 hold;
	u64 seed;
	u8 alphabet[BEAM_MAX_INPUTS];
	u32 num_inputs;
	u32 num;
	s64 trial[GLITCH_RESULTS];
	u32 cut[GLITCH_RESULTS];
}
g_glitch;

// The inputs of a trial: all of them come of its seed.
static u32 glitch_rnd(u64 *rng)
{
	*rng ^= *rng << 13;
	*rng ^= *rng >> 7;
	*rng ^= *rng << 17;
	return (u32)(*rng >> 16);
}

static void glitch_inputs(u64 seed, u8 *out, u32 frames, const u8 *alphabet, u32 num_inputs, u32 hold)
{
	u64 rng = (seed * 0x9E3779B97F4A7C15ULL) | 1;
	for(u32 i = 0; i < 4; ++i)
	{
		glitch_rnd(&rng);
	}
	for(u32 f = 0; f < frames; )
	{
		const u8 input = alphabet[glitch_rnd(&rng) % num_inputs];
		const u32 n = 1 + (glitch_rnd(&rng) % hold);
		for(u32 i = 0; (i < n) && (f < frames); ++i)
		{
			out[f++] = input;
		}
	}
}

static void base_observe(void)
{
	for(u32 a = 0; a < 0x800; ++a)
	{
		const u8 v = pnes->ram[a];
		g_base.seen[a][v >> 3] |= (u8)(1 << (v & 7));
		g_base.lo[a] = (v < g_base.lo[a]) ? v : g_base.lo[a];
		g_base.hi[a] = (v > g_base.hi[a]) ? v : g_base.hi[a];
	}
	g_base.pcs[pnes->pc] = 1;
	g_base.min_sp = (pnes->sp < g_base.min_sp) ? pnes->sp : g_base.min_sp;
	g_base.max_sp = (pnes->sp > g_base.max_sp) ? pnes->sp : g_base.max_sp;
}

static u32 bits_set(const u8 *bits, u32 bytes)
{
	u32 n = 0;
	for(u32 i = 0; i < bytes; ++i)
	{
		for(u8 b = bits[i]; b; b &= (u8)(b - 1))
		{
			++n;
		}
	}
	return n;
}

// Whether an address is one of states (few values, any other is odd) or of amounts (odd outside of what it spans).
static bool base_is_enum(u32 a)
{
	return bits_set(g_base.seen[a], 32) <= GLITCH_ENUM;
}

static void seen_note(glitch_seen_t *s, u32 frame, s64 trial)
{
	if(!s->trials || (frame < s->best_frame) || ((frame == s->best_frame) && (trial < s->best_trial)))
	{
		s->best_frame = frame;
		s->best_trial = trial;
	}
	if(!s->trials || (trial < s->first_trial))
	{
		s->first_trial = trial;
	}
	++s->trials;
}

// False when what is merged in is the better of the two: its other fields are then to be taken too.
static bool seen_merge(glitch_seen_t *to, const glitch_seen_t *from)
{
	bool kept = true;
	if(!from->trials)
	{
		return true;
	}
	if(!to->trials || (from->best_frame < to->best_frame) || ((from->best_frame == to->best_frame) && (from->best_trial < to->best_trial)))
	{
		to->best_frame = from->best_frame;
		to->best_trial = from->best_trial;
		kept = false;
	}
	if(!to->trials || (from->first_trial < to->first_trial))
	{
		to->first_trial = from->first_trial;
	}
	to->trials += from->trials;
	return kept;
}

static glitch_pc_t *glitch_pc_slot(glitch_agg_t *agg, u16 pc)
{
	u32 at = ((u32)pc * 2654435761u) >> 23; // 9 bits
	for(u32 n = 0; n < GLITCH_PCS; ++n, at = (at + 1) & (GLITCH_PCS - 1))
	{
		if((0 == agg->pc[at].pc_plus) || (agg->pc[at].pc_plus == ((u32)pc + 1)))
		{
			agg->pc[at].pc_plus = (u32)pc + 1;
			return agg->pc + at;
		}
	}
	return NULL; // more places than are told apart
}

// The trials that were tried, by their inputs: two seeds that come to the same inputs are one trial, and only run
// once. Which of them runs does not depend on the threads: the one of the lowest number. (A later one may have
// been run before that one came, and is then run for nothing: that is rare, and changes no result.)
#define GLITCH_TRIED		(1u << 21)	// a power of two
#define GLITCH_TRIED_MOST	((GLITCH_TRIED / 4) * 3)	// trials after that many are not told apart
#define GLITCH_SAME_RUN		20000		// so many in a row that were tried before: there are no others left

// The trials are run by all the threads of the pool: each takes the next few, until there are no more or the
// time is up, and keeps what it saw. Trial i has seed + i, whoever runs it.
#define GLITCH_CHUNK 8

typedef struct glitch_job
{
	const expr_t *prune;
	const expr_t *keep;
	const expr_t *objective;
	bool minimize;
	const u8 *alphabet;
	const u8 *pad1;		// controller 2, on every frame of a trial
	u32 num_inputs;
	u32 hold;
	u32 frames;
	u32 start_lag;
	s64 frame;
	u64 seed;
	s64 trials;			// 0: as many as there is time for
	double seconds;
	struct timespec began;
	u32 threads;
	const pnes_state_t *caller;	// the console of the thread that asked: it says how far the others are
	u8 start_ram[0x800];
	u8 allowed[0x800][32];		// the values that are normal for every address, a bit each
	atomic_llong next;
	atomic_uint stop;
	atomic_uint out_of_time;
	atomic_ullong emulated;
	atomic_ullong odd;
	atomic_ullong done;
	glitch_agg_t *agg;			// of every thread
	atomic_ullong *tried;		// the inputs of a trial, hashed: 0 is free
	atomic_ullong *tried_by;	// the lowest trial that had them, plus one
	atomic_uint tried_count;
	atomic_ullong skipped;
	atomic_uint exhausted;
}
glitch_job_t;

// Whether a lower trial has the same inputs: this one is not run then.
static bool glitch_tried(glitch_job_t *j, const u8 *path, s64 trial)
{
	const unsigned long long mine = (unsigned long long)trial + 1;
	unsigned long long h = 0xcbf29ce484222325ULL;
	for(u32 f = 0; f < j->frames; ++f)
	{
		h = (h ^ path[f]) * 0x100000001b3ULL;
	}
	h ^= h >> 29;
	h = h ? h : 1;

	u32 at = (u32)(h >> 8) & (GLITCH_TRIED - 1);
	for(u32 n = 0; n < 64; ++n, at = (at + 1) & (GLITCH_TRIED - 1))
	{
		unsigned long long cur = atomic_load(&j->tried[at]);
		if(0 == cur)
		{
			if(atomic_load(&j->tried_count) >= GLITCH_TRIED_MOST)
			{
				return false;
			}
			if(atomic_compare_exchange_strong(&j->tried[at], &cur, h))
			{
				atomic_fetch_add(&j->tried_count, 1);
				cur = h;
			}
		}
		if(cur == h)
		{
			unsigned long long by = atomic_load(&j->tried_by[at]);
			while((0 == by) || (mine < by))
			{
				if(atomic_compare_exchange_weak(&j->tried_by[at], &by, mine))
				{
					return false;
				}
			}
			return by != mine;
		}
	}
	return false;
}

// The better of two trials that were kept for the condition: by what is to be the most or the least, then the
// one that got there first. No two compare equal, so which are kept does not depend on who ran them.
static bool glitch_hit_better(const glitch_job_t *j, const glitch_hit_t *a, const glitch_hit_t *b)
{
	if(j->objective && (a->objective != b->objective))
	{
		return (a->objective > b->objective) != j->minimize;
	}
	if(a->frame != b->frame)
	{
		return a->frame < b->frame;
	}
	return a->trial < b->trial;
}

static void glitch_hit_keep(const glitch_job_t *j, glitch_agg_t *agg, const glitch_hit_t *h)
{
	if(agg->num_hits < GLITCH_KEEP_MAX)
	{
		agg->hits[agg->num_hits++] = *h;
		return;
	}
	u32 worst = 0;
	for(u32 i = 1; i < agg->num_hits; ++i)
	{
		if(glitch_hit_better(j, agg->hits + worst, agg->hits + i))
		{
			worst = i;
		}
	}
	if(glitch_hit_better(j, h, agg->hits + worst))
	{
		agg->hits[worst] = *h;
	}
}

static void glitch_work(void *arg, u32 thread, u32 threads)
{
	glitch_job_t *j = arg;
	glitch_agg_t *agg = j->agg + thread;
	u8 *path = malloc(j->frames);
	u8 prev[0x800], flags[0x800], value[0x800];
	u16 odd_at[0x800], odd_frame[0x800];
	struct { u16 pc; u32 frame; } new_pc[8];
	u32 same_run = 0;
	expr_ctx_t ctx;

	(void)threads;
	memset(&ctx, 0, sizeof(ctx));
	memset(flags, 0, sizeof(flags));
	ctx.state = pnes;
	ctx.prev = g.start->data;

	while(path && !atomic_load(&j->stop))
	{
		const s64 first = atomic_fetch_add(&j->next, GLITCH_CHUNK);
		if(j->trials && (first >= j->trials))
		{
			break;
		}
		if(elapsed_since(&j->began) >= j->seconds)
		{
			atomic_store(&j->out_of_time, 1);
			atomic_store(&j->stop, 1);
			break;
		}
		const s64 end = (j->trials && ((first + GLITCH_CHUNK) > j->trials)) ? j->trials : (first + GLITCH_CHUNK);
		u64 emulated = 0, odd = 0, skipped = 0;

		for(s64 i = first; i < end; ++i)
		{
			glitch_inputs(j->seed + (u64)i, path, j->frames, j->alphabet, j->num_inputs, j->hold);
			if(j->tried && glitch_tried(j, path, i))
			{
				++skipped;
				++same_run;
				continue;
			}
			same_run = 0;

			u32 num_odd = 0, num_pc = 0, when[3] = { 0, 0, 0 }, kept_at = 0;
			memcpy(prev, j->start_ram, sizeof(prev));
			pnes_snapshot_load(g.start);
			pnes->lag_frames = j->start_lag;

			for(u32 f = 0; f < j->frames; ++f)
			{
				pnes_set_input(0, path[f]);
				pnes_set_input(1, j->pad1[f]);
				pnes_jit_run_frame();
				++emulated;

				if(j->prune || j->keep)
				{
					ctx.frame = j->frame + f + 1;
					ctx.lag = pnes->lag_frames;
					ctx.input[0] = path[f];
					ctx.input[1] = j->pad1[f];
				}
				if(j->prune && expr_eval(j->prune, &ctx))
				{
					break;
				}

				// Only what changed in the frame can have become odd, and that is little: the rest is passed
				// over eight at a time.
				const u8 *ram = pnes->ram;
				for(u32 w = 0; w < 0x800; w += 8)
				{
					u64 now, was;
					memcpy(&now, ram + w, sizeof(now));
					memcpy(&was, prev + w, sizeof(was));
					if(now == was)
					{
						continue;
					}
					for(u32 a = w; a < (w + 8); ++a)
					{
						const u8 v = ram[a];
						if((v != prev[a]) && !flags[a] && !(j->allowed[a][v >> 3] & (1 << (v & 7))))
						{
							flags[a] = 1;
							value[a] = v;
							odd_frame[num_odd] = (u16)(f + 1);
							odd_at[num_odd++] = (u16)a;
						}
					}
					memcpy(prev + w, &now, sizeof(now));
				}
				if(!g_base.pcs[pnes->pc])
				{
					u32 k = 0;
					while((k < num_pc) && (new_pc[k].pc != pnes->pc))
					{
						++k;
					}
					if((k == num_pc) && (num_pc < 8))
					{
						new_pc[num_pc].pc = pnes->pc;
						new_pc[num_pc++].frame = f + 1;
					}
				}
				if(!when[GLITCH_DEEP] && (pnes->sp < g_base.min_sp)) when[GLITCH_DEEP] = f + 1;
				if(!when[GLITCH_HIGH] && (pnes->sp > g_base.max_sp)) when[GLITCH_HIGH] = f + 1;
				if(pnes->jammed)
				{
					when[GLITCH_JAM] = f + 1;
				}
				if(j->keep && expr_eval(j->keep, &ctx))
				{
					kept_at = f + 1;
					break; // it is kept for getting here: as far as its inputs are needed
				}
				if(pnes->jammed)
				{
					break; // nothing more happens
				}
			}

			if(num_odd || num_pc || when[0] || when[1] || when[2])
			{
				++odd;
			}
			for(u32 k = 0; k < num_odd; ++k)
			{
				const u32 a = odd_at[k];
				glitch_addr_t *ga = agg->addr + a;
				if(!ga->seen.trials || (odd_frame[k] < ga->seen.best_frame) || ((odd_frame[k] == ga->seen.best_frame) && (i < ga->seen.best_trial)))
				{
					ga->best_value = value[a];
				}
				seen_note(&ga->seen, odd_frame[k], i);
				ga->values[value[a] >> 3] |= (u8)(1 << (value[a] & 7));
				flags[a] = 0;
			}
			for(u32 k = 0; k < num_pc; ++k)
			{
				glitch_pc_t *gp = glitch_pc_slot(agg, new_pc[k].pc);
				if(gp)
				{
					seen_note(&gp->seen, new_pc[k].frame, i);
				}
			}
			for(u32 k = 0; k < 3; ++k)
			{
				if(when[k])
				{
					seen_note(agg->flag + k, when[k], i);
				}
			}
			if(kept_at)
			{
				glitch_hit_t h;
				h.trial = i;
				h.frame = kept_at;
				h.odd = num_odd;
				h.objective = j->objective ? expr_eval(j->objective, &ctx) : 0;
				++agg->all_hits;
				glitch_hit_keep(j, agg, &h);
			}
		}

		atomic_fetch_add(&j->emulated, emulated);
		atomic_fetch_add(&j->odd, odd);
		atomic_fetch_add(&j->skipped, skipped);
		if(!j->trials && (same_run >= GLITCH_SAME_RUN))
		{
			// Nothing but what was tried before, for a long while: every sequence there is has been tried.
			atomic_store(&j->exhausted, 1);
			atomic_store(&j->stop, 1);
		}
		atomic_fetch_add(&j->done, (unsigned long long)(end - first));
		if(pnes == j->caller)
		{
			live_stats_write("glitch_hunt", atomic_load(&j->emulated), atomic_load(&j->done), elapsed_since(&j->began), j->threads, false);
		}
	}
	free(path);
}

// The inputs the baseline was made of: every frame up to its end, as that is what leads there.
static u64 base_inputs_hash(int branch, u32 to)
{
	u64 h = 0xcbf29ce484222325ULL;
	for(u32 f = 0; f < to; ++f)
	{
		for(int what = 0; what < 3; ++what)
		{
			h = (h ^ tas_branch_get(&g.t, branch, f, what)) * 0x100000001b3ULL;
		}
	}
	return h;
}

// What a trial that is gone through on the interpreter is gone through for.
typedef struct glitch_replay
{
	u32 index;		// of g_glitch
	u8 what;		// 'k' kept, 'j' 'd' 'h' a flag, 'p' a place, 'a' an address
	u16 at;			// the place, or the address
	u8 value;
	bool confirmed;
	u32 new_code, ram_exec;
	u16 first_new;
	int first_new_bank;
}
glitch_replay_t;

static int addr_rarer(const void *pa, const void *pb)
{
	const glitch_addr_t *a = *(const glitch_addr_t *const *)pa, *b = *(const glitch_addr_t *const *)pb;
	if(a->seen.trials != b->seen.trials)
	{
		return (a->seen.trials < b->seen.trials) ? -1 : 1;
	}
	return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int pc_rarer(const void *pa, const void *pb)
{
	const glitch_pc_t *a = *(const glitch_pc_t *const *)pa, *b = *(const glitch_pc_t *const *)pb;
	if(a->seen.trials != b->seen.trials)
	{
		return (a->seen.trials < b->seen.trials) ? -1 : 1;
	}
	return (a->pc_plus < b->pc_plus) ? -1 : ((a->pc_plus > b->pc_plus) ? 1 : 0);
}

static const glitch_job_t *g_hit_job;

static int hit_order(const void *pa, const void *pb)
{
	const glitch_hit_t *a = pa, *b = pb;
	return glitch_hit_better(g_hit_job, a, b) ? -1 : (glitch_hit_better(g_hit_job, b, a) ? 1 : 0);
}

// Another trial that can be put in a branch: which it is, -1 when there is no room for more.
static int glitch_result(s64 trial, u32 cut)
{
	if(g_glitch.num == GLITCH_RESULTS)
	{
		return -1;
	}
	g_glitch.trial[g_glitch.num] = trial;
	g_glitch.cut[g_glitch.num] = cut;
	return (int)g_glitch.num++;
}

static void jb_values(const u8 *bits)
{
	u32 n = 0;
	jb("[");
	for(u32 v = 0; (v < 256) && (n < GLITCH_LIST); ++v)
	{
		if(bits[v >> 3] & (1 << (v & 7)))
		{
			jb("%s%u", n++ ? "," : "", v);
		}
	}
	jb("]");
}

static bool cmd_glitch(void)
{
	static expr_t prune, keep, objective;
	static u8 cov[PNES_DEBUG_COVERAGE_SIZE];
	static glitch_job_t job;
	static const glitch_addr_t *addr_by[0x800];
	static const glitch_pc_t *pc_by[GLITCH_PCS];
	static glitch_replay_t replay[GLITCH_REPLAYS];
	s64 frame, frames, trials, hold, seed, base_from, base_to, seconds, threads, minimize;
	u8 alphabet[BEAM_MAX_INPUTS];
	u32 num_inputs = 0;
	bool has_prune = false, has_keep = false, has_objective = false;
	const char *text;

	if(!need_loaded() || !num("frame", g.t.frame, 0, max_frame(), &frame) || !num("frames", 120, 1, BEAM_MAX_DEPTH, &frames)
		|| !num("trials", 0, 0, (s64)1 << 40, &trials) || !num("hold", 8, 1, 600, &hold) || !num("seed", 1, 0, (s64)1 << 62, &seed)
		|| !num("base_from", -1, 0, max_frame(), &base_from) || !num("base_to", -1, 0, max_frame(), &base_to)
		|| !num("seconds", 120, 1, 3600, &seconds) || !num("threads", 0, 0, SEARCH_MAX_THREADS, &threads)
		|| !num("minimize", 0, 0, 1, &minimize))
	{
		return false;
	}

	search_status_t running;
	search_status(&running);
	if(running.running)
	{
		return fail("a search is running (search_cancel it first): the glitch hunt uses its threads");
	}

	text = arg("inputs");
	for(const char *p = text ? text : ""; *p; )
	{
		if((hexval(p[0]) < 0) || (hexval(p[1]) < 0) || (p[2] && (',' != p[2])) || (num_inputs == BEAM_MAX_INPUTS))
		{
			return fail("inputs must be hex,hex,... (at most %d)", BEAM_MAX_INPUTS);
		}
		alphabet[num_inputs++] = (u8)((hexval(p[0]) << 4) | hexval(p[1]));
		p += p[2] ? 3 : 2;
	}
	if(0 == num_inputs)
	{
		return fail("inputs is required");
	}
	if((NULL != (text = arg("prune"))) && !(has_prune = parse_arg_expr(&prune, "prune", text)))
	{
		return false;
	}
	if((NULL != (text = arg("keep"))) && !(has_keep = parse_arg_expr(&keep, "keep", text)))
	{
		return false;
	}
	if((NULL != (text = arg("objective"))) && !(has_objective = parse_arg_expr(&objective, "objective", text)))
	{
		return false;
	}
	if(has_objective && !has_keep)
	{
		return fail("what is to be the most or the least is of the trials that are kept: give keep");
	}

	const u32 length = g.t.br[g.t.cur].num_frames;
	if(base_from < 0)
	{
		base_from = (frame > 3000) ? (frame - 3000) : 0;
	}
	if(base_to < 0)
	{
		base_to = frame + frames + 3000;
		base_to = ((base_to > (s64)length) && ((s64)length > base_from)) ? (s64)length : base_to;
	}
	if((base_to <= base_from) || ((base_to - base_from) > 200000))
	{
		return fail("the baseline is base_from to base_to (not included), at most 200000 frames");
	}

	const pos_t pos = pos_save();
	pnes_debug_result_t r;

	// What is normal is made once for a stretch of inputs: a hunt after another over the same one starts at once.
	const u64 base_hash = base_inputs_hash(pos.branch, (u32)base_to);
	const bool base_cached = g_base_have && (g_base_from == base_from) && (g_base_to == base_to) && (g_base_hash == base_hash);
	g.t.pure = false;
	g_glitch.have = false;
	if(!base_cached)
	{
		g_base_have = false;
		memset(&g_base, 0, sizeof(g_base));
		memset(g_base.lo, 0xFF, sizeof(g_base.lo));
		g_base.min_sp = 0xFF;
		tas_seek(&g.t, (u32)base_from, tas_engine_emu);
		base_observe();
		pnes_debug_set_coverage(g_base.cov);
		while((s64)g.t.frame < base_to)
		{
			tas_step(&g.t, ~(u64)0, true, &r);
			if(r.frame_ended)
			{
				base_observe();
			}
		}
		pnes_debug_set_coverage(NULL);
		g_base_have = true;
		g_base_from = base_from;
		g_base_to = base_to;
		g_base_hash = base_hash;
	}

	tas_seek(&g.t, (u32)frame, tas_engine_emu);
	pnes_snapshot_save(g.start);
	g.have_search = false;

	const u32 used_threads = (search_pool_threads() && ((0 == threads) || ((u32)threads > search_pool_threads()))) ? search_pool_threads() : (threads ? (u32)threads : 1);
	u8 *path = malloc((size_t)frames);
	u8 *pad1 = malloc((size_t)frames);
	for(u32 f = 0; f < (u32)frames; ++f)
	{
		pad1[f] = tas_branch_get(&g.t, pos.branch, (u32)frame + f, 1);
	}

	memset(&job, 0, sizeof(job));
	job.prune = has_prune ? &prune : NULL;
	job.keep = has_keep ? &keep : NULL;
	job.objective = has_objective ? &objective : NULL;
	job.minimize = (0 != minimize);
	job.alphabet = alphabet;
	job.pad1 = pad1;
	job.num_inputs = num_inputs;
	job.hold = (u32)hold;
	job.frames = (u32)frames;
	job.start_lag = pnes->lag_frames;
	job.frame = frame;
	job.seed = (u64)seed;
	job.trials = trials;
	job.seconds = (double)seconds;
	job.threads = used_threads;
	job.caller = pnes;
	memcpy(job.start_ram, pnes->ram, sizeof(job.start_ram));

	// What is normal for every address: the values it had where they are few, and all it spans where they are
	// many. The stack is never odd, and neither is what was asked to be left out (ignore=first-last,... in hex).
	for(u32 a = 0; a < 0x800; ++a)
	{
		if(base_is_enum(a))
		{
			memcpy(job.allowed[a], g_base.seen[a], 32);
		}
		else
		{
			for(u32 v = g_base.lo[a]; v <= g_base.hi[a]; ++v)
			{
				job.allowed[a][v >> 3] |= (u8)(1 << (v & 7));
			}
		}
	}
	memset(job.allowed[0x100], 0xFF, 0x100 * 32);
	// With watch only the addresses of it can be odd, and with ignore those of it never are.
	for(u32 pass = 0; pass < 2; ++pass)
	{
		static u8 in[0x800];
		text = arg(pass ? "ignore" : "watch");
		memset(in, 0, sizeof(in));
		for(const char *p = text ? text : ""; *p; )
		{
			char *e = NULL;
			const unsigned long lo = strtoul(p, &e, 16);
			unsigned long hi = lo;
			if((e != p) && ('-' == *e))
			{
				p = e + 1;
				hi = strtoul(p, &e, 16);
			}
			if((e == p) || (*e && (',' != *e)) || (lo > hi) || (hi >= 0x800))
			{
				free(path);
				free(pad1);
				pos_restore(pos);
				return fail("%s must be hex ranges of RAM below $0800: first-last,first-last,...", pass ? "ignore" : "watch");
			}
			memset(in + lo, 1, (size_t)(hi - lo + 1));
			p = *e ? (e + 1) : e;
		}
		for(u32 a = 0; text && (a < 0x800); ++a)
		{
			if(pass ? in[a] : !in[a])
			{
				memset(job.allowed[a], 0xFF, 32);
			}
		}
	}

	job.agg = calloc(used_threads + 1, sizeof(*job.agg)); // and one for all of them
	job.tried = calloc(GLITCH_TRIED, sizeof(*job.tried));
	job.tried_by = calloc(GLITCH_TRIED, sizeof(*job.tried_by));
	if(!job.agg || !path || !pad1)
	{
		free(job.agg);
		free((void *)job.tried);
		free((void *)job.tried_by);
		free(path);
		free(pad1);
		pos_restore(pos);
		return fail("out of memory");
	}
	if(!job.tried || !job.tried_by)
	{
		free((void *)job.tried);
		free((void *)job.tried_by);
		job.tried = NULL; // without them every trial is run
		job.tried_by = NULL;
	}
	clock_gettime(CLOCK_MONOTONIC, &job.began);
	const struct timespec began = job.began;

	if(!search_pool_run(glitch_work, &job, used_threads))
	{
		glitch_work(&job, 0, 1);
	}

	// What all of them saw.
	glitch_agg_t *all = job.agg + used_threads;
	for(u32 t = 0; t < used_threads; ++t)
	{
		const glitch_agg_t *one = job.agg + t;
		for(u32 a = 0; a < 0x800; ++a)
		{
			if(!seen_merge(&all->addr[a].seen, &one->addr[a].seen))
			{
				all->addr[a].best_value = one->addr[a].best_value;
			}
			for(u32 k = 0; k < 32; ++k)
			{
				all->addr[a].values[k] |= one->addr[a].values[k];
			}
		}
		for(u32 k = 0; k < GLITCH_PCS; ++k)
		{
			glitch_pc_t *to = one->pc[k].pc_plus ? glitch_pc_slot(all, (u16)(one->pc[k].pc_plus - 1)) : NULL;
			if(to)
			{
				seen_merge(&to->seen, &one->pc[k].seen);
			}
		}
		for(u32 k = 0; k < 3; ++k)
		{
			seen_merge(all->flag + k, one->flag + k);
		}
		for(u32 k = 0; k < one->num_hits; ++k)
		{
			glitch_hit_keep(&job, all, one->hits + k);
		}
		all->all_hits += one->all_hits;
	}
	g_hit_job = &job;
	qsort(all->hits, all->num_hits, sizeof(all->hits[0]), hit_order);

	const u64 emulated = atomic_load(&job.emulated), odd = atomic_load(&job.odd), skipped = atomic_load(&job.skipped);
	const s64 done = (s64)atomic_load(&job.done);
	const u64 ran = (u64)done - skipped;
	const bool out_of_time = (0 != atomic_load(&job.out_of_time));
	const double took = elapsed_since(&began);
	work_add(emulated, &began, used_threads);
	live_stats_write(NULL, 0, 0, 0.0, 0, true);
	free((void *)job.tried);
	free((void *)job.tried_by);
	free(pad1);

	// The addresses and the places, the rarest first: what nearly every trial does says little.
	u32 num_addr = 0, num_pc = 0;
	s64 last_new = -1;
	for(u32 a = 0; a < 0x800; ++a)
	{
		if(all->addr[a].seen.trials)
		{
			addr_by[num_addr++] = all->addr + a;
			last_new = (all->addr[a].seen.first_trial > last_new) ? all->addr[a].seen.first_trial : last_new;
		}
	}
	for(u32 k = 0; k < GLITCH_PCS; ++k)
	{
		if(all->pc[k].pc_plus)
		{
			pc_by[num_pc++] = all->pc + k;
			last_new = (all->pc[k].seen.first_trial > last_new) ? all->pc[k].seen.first_trial : last_new;
		}
	}
	for(u32 k = 0; k < 3; ++k)
	{
		if(all->flag[k].trials && (all->flag[k].first_trial > last_new))
		{
			last_new = all->flag[k].first_trial;
		}
	}
	qsort((void *)addr_by, num_addr, sizeof(addr_by[0]), addr_rarer);
	qsort((void *)pc_by, num_pc, sizeof(pc_by[0]), pc_rarer);

	// What can be put in a branch, and of that what is gone through on the interpreter: first what is the most
	// telling, then as much of the rest as there is the time for.
	g_glitch.num = 0;
	g_glitch.branch = pos.branch;
	g_glitch.start_frame = (u32)frame;
	g_glitch.frames = (u32)frames;
	g_glitch.hold = (u32)hold;
	g_glitch.seed = (u64)seed;
	g_glitch.num_inputs = num_inputs;
	memcpy(g_glitch.alphabet, alphabet, num_inputs);

	u32 num_replay = 0;
	#define REPLAY(i, w, where, v) \
		if(((i) >= 0) && (num_replay < GLITCH_REPLAYS)) \
		{ \
			memset(replay + num_replay, 0, sizeof(replay[0])); \
			replay[num_replay].index = (u32)(i); \
			replay[num_replay].what = (w); \
			replay[num_replay].at = (u16)(where); \
			replay[num_replay++].value = (u8)(v); \
		}
	const u32 hit_first = g_glitch.num;
	for(u32 k = 0; k < all->num_hits; ++k)
	{
		glitch_result(all->hits[k].trial, all->hits[k].frame);
	}
	int flag_index[3];
	static const char flag_what[3] = { 'j', 'd', 'h' };
	for(u32 k = 0; k < 3; ++k)
	{
		flag_index[k] = all->flag[k].trials ? glitch_result(all->flag[k].best_trial, all->flag[k].best_frame) : -1;
		REPLAY(flag_index[k], flag_what[k], 0, 0);
	}
	const u32 pc_first = g_glitch.num;
	for(u32 k = 0; k < num_pc; ++k)
	{
		const int i = glitch_result(pc_by[k]->seen.best_trial, pc_by[k]->seen.best_frame);
		if(k < 16)
		{
			REPLAY(i, 'p', pc_by[k]->pc_plus - 1, 0);
		}
	}
	for(u32 k = 0; (k < all->num_hits) && (k < 8); ++k)
	{
		REPLAY((int)(hit_first + k), 'k', 0, 0);
	}
	const u32 addr_first = g_glitch.num;
	for(u32 k = 0; k < num_addr; ++k)
	{
		const int i = glitch_result(addr_by[k]->seen.best_trial, addr_by[k]->seen.best_frame);
		if(((u64)addr_by[k]->seen.trials * 4) <= ran) // not what most trials do
		{
			REPLAY(i, 'a', addr_by[k] - all->addr, addr_by[k]->best_value);
		}
	}
	#undef REPLAY

	const double replay_seconds = ((double)seconds / 8.0 < 4.0) ? 4.0 : ((double)seconds / 8.0 > 30.0 ? 30.0 : (double)seconds / 8.0);
	struct timespec replay_began;
	clock_gettime(CLOCK_MONOTONIC, &replay_began);
	u32 replayed = 0;
	const int scratch = num_replay ? tas_branch_new(&g.t, pos.branch) : -1;
	for(u32 k = 0; (scratch >= 0) && (k < num_replay) && ((k < 8) || (elapsed_since(&replay_began) < replay_seconds)); ++k)
	{
		glitch_replay_t *c = replay + k;
		const u32 cut = g_glitch.cut[c->index];
		glitch_inputs((u64)seed + (u64)g_glitch.trial[c->index], path, (u32)frames, alphabet, num_inputs, (u32)hold);
		tas_branch_select(&g.t, pos.branch);
		for(u32 f = 0; f < cut; ++f)
		{
			tas_branch_set(&g.t, scratch, (u32)frame + f, 0, path[f]);
		}
		tas_branch_select(&g.t, scratch);
		tas_seek(&g.t, (u32)frame, tas_engine_emu);

		memset(cov, 0, sizeof(cov));
		pnes_debug_set_coverage(cov);
		while(g.t.frame < ((u32)frame + cut))
		{
			const u32 was = g.t.frame;
			tas_step(&g.t, ~(u64)0, true, &r);
			if(pnes->jammed && (g.t.frame == was))
			{
				break;
			}
		}
		pnes_debug_set_coverage(NULL);

		if('k' == c->what)
		{
			expr_ctx_t ctx;
			tas_expr_ctx(&g.t, &ctx, g.start);
			c->confirmed = (0 != expr_eval(&keep, &ctx));
		}
		else if('a' == c->what)	c->confirmed = (pnes->ram[c->at] == c->value);
		else if('p' == c->what)	c->confirmed = (pnes->pc == c->at);
		else if('j' == c->what)	c->confirmed = (0 != pnes->jammed);
		else if('d' == c->what)	c->confirmed = (pnes->sp < g_base.min_sp);
		else					c->confirmed = (pnes->sp > g_base.max_sp);

		for(u32 a = 0; a < PNES_DEBUG_COVERAGE_SIZE; ++a)
		{
			if(cov[a] && !g_base.cov[a])
			{
				if(!c->new_code)
				{
					const u8 bank = pnes_debug_coverage_bank(a);
					c->first_new = pnes_debug_coverage_addr(a, cov[a]);
					c->first_new_bank = (PNES_DEBUG_NO_BANK == bank) ? -1 : bank;
				}
				++c->new_code;
				c->ram_exec += (a < ROM_BASE);
			}
		}
		++replayed;
	}
	if(scratch >= 0)
	{
		tas_branch_select(&g.t, pos.branch);
		tas_branch_delete(&g.t, scratch);
	}
	g_glitch.have = true;

	jb("{\"ok\":true,\"start_frame\":%lld,\"trial_frames\":%lld,\"trials\":%lld,\"ran\":%llu,\"odd_trials\":%llu,\"emulated\":%llu,\"base_from\":%lld,\"base_to\":%lld,"
		"\"seconds\":%.3f,\"threads\":%u,\"out_of_time\":%s,\"base_cached\":%s,\"last_new\":%lld,\"skipped\":%llu,\"exhausted\":%s,\"results\":%u,",
		(long long)frame, (long long)frames, (long long)done, (unsigned long long)ran, (unsigned long long)odd, (unsigned long long)emulated, (long long)base_from, (long long)base_to,
		took, used_threads, out_of_time ? "true" : "false", base_cached ? "true" : "false", (long long)last_new,
		(unsigned long long)skipped, atomic_load(&job.exhausted) ? "true" : "false", g_glitch.num);

	// The trials that were kept for the condition: all of them can be put in a branch, the best are listed.
	jb("\"kept\":%u,\"kept_of\":%llu,\"hits\":[", all->num_hits, (unsigned long long)all->all_hits);
	for(u32 k = 0; (k < all->num_hits) && (k < 40); ++k)
	{
		jb("%s{\"index\":%u,\"frame\":%lld,\"objective\":%lld,\"odd\":%u}", k ? "," : "", hit_first + k,
			(long long)(frame + all->hits[k].frame), (long long)all->hits[k].objective, all->hits[k].odd);
	}
	jb("],\"flags\":[");
	for(u32 k = 0, n = 0; k < 3; ++k)
	{
		if(all->flag[k].trials)
		{
			jb("%s{\"what\":\"%c\",\"index\":%d,\"trials\":%u,\"frame\":%lld}", n++ ? "," : "", flag_what[k], flag_index[k], all->flag[k].trials,
				(long long)(frame + all->flag[k].best_frame));
		}
	}
	jb("],\"num_pcs\":%u,\"pcs\":[", num_pc);
	for(u32 k = 0; (k < num_pc) && (k < 24); ++k)
	{
		jb("%s{\"pc\":%u,\"index\":%d,\"trials\":%u,\"frame\":%lld}", k ? "," : "", pc_by[k]->pc_plus - 1,
			((pc_first + k) < g_glitch.num) ? (int)(pc_first + k) : -1, pc_by[k]->seen.trials, (long long)(frame + pc_by[k]->seen.best_frame));
	}
	jb("],\"num_addrs\":%u,\"addrs\":[", num_addr);
	for(u32 k = 0; k < num_addr; ++k)
	{
		const u32 a = (u32)(addr_by[k] - all->addr);
		const bool states = base_is_enum(a);
		jb("%s{\"addr\":%u,\"index\":%d,\"trials\":%u,\"frame\":%lld,\"value\":%u,\"num_values\":%u,\"values\":", k ? "," : "", a,
			((addr_first + k) < g_glitch.num) ? (int)(addr_first + k) : -1, addr_by[k]->seen.trials, (long long)(frame + addr_by[k]->seen.best_frame),
			addr_by[k]->best_value, bits_set(addr_by[k]->values, 32));
		jb_values(addr_by[k]->values);
		jb(",\"states\":%s,\"lo\":%u,\"hi\":%u,\"num_normal\":%u,\"normal\":", states ? "true" : "false", g_base.lo[a], g_base.hi[a], bits_set(g_base.seen[a], 32));
		jb_values(g_base.seen[a]);
		jb("}");
	}
	jb("],\"replayed\":%u,\"replays\":[", replayed);
	for(u32 k = 0; k < replayed; ++k)
	{
		const glitch_replay_t *c = replay + k;
		jb("%s{\"index\":%u,\"what\":\"%c\",\"at\":%u,\"value\":%u,\"confirmed\":%s,\"new_code\":%u,\"first_new\":%u,\"first_new_bank\":%d,\"ram_exec\":%u}", k ? "," : "",
			c->index, c->what, c->at, c->value, c->confirmed ? "true" : "false", c->new_code, c->first_new, c->first_new_bank, c->ram_exec);
	}
	jb("]");

	free(job.agg);
	free(path);
	pos_restore(pos);
	jb_where();
	return true;
}

static void glitch_forget(int branch)
{
	if((branch < 0) || (branch == g_glitch.branch))
	{
		g_glitch.have = false;
	}
}

static bool cmd_glitch_apply(void)
{
	s64 index;
	if(!num("index", 0, 0, GLITCH_RESULTS - 1, &index))
	{
		return false;
	}
	if(!g_glitch.have || ((u32)index >= g_glitch.num))
	{
		return fail("no such glitch hunt result (there are %u)", g_glitch.have ? g_glitch.num : 0);
	}
	if(!g.t.br[g_glitch.branch].used)
	{
		return fail("the branch the glitch hunt started from is gone");
	}
	const int b = tas_branch_new(&g.t, g_glitch.branch);
	if(b < 0)
	{
		return fail("no free branch");
	}
	u8 *path = malloc(g_glitch.frames);
	const u32 cut = g_glitch.cut[index];
	glitch_inputs(g_glitch.seed + (u64)g_glitch.trial[index], path, g_glitch.frames, g_glitch.alphabet, g_glitch.num_inputs, g_glitch.hold);
	for(u32 f = 0; f < cut; ++f)
	{
		tas_branch_set(&g.t, b, g_glitch.start_frame + f, 0, path[f]);
	}
	jb("{\"ok\":true,\"new_branch\":%d,\"start_frame\":%u,\"hit_frame\":%u,\"inputs\":", b, g_glitch.start_frame, g_glitch.start_frame + cut);
	jb_hex(path, cut);
	free(path);
	jb_where();
	return true;
}

static const struct
{
	const char *name;
	bool (*fn)(void);
}
g_commands[] =
{
	{ "load", cmd_load }, { "status", cmd_status }, { "stats", cmd_stats }, { "seek", cmd_seek }, { "run", cmd_run },
	{ "step", cmd_step }, { "until", cmd_until }, { "ram", cmd_ram }, { "state", cmd_state },
	{ "disasm", cmd_disasm }, { "inputs", cmd_inputs },
	{ "watch_add", cmd_watch_add }, { "watch_remove", cmd_watch_remove }, { "watch_list", cmd_watch_list },
	{ "branch_new", cmd_branch_new }, { "branch_select", cmd_branch_select }, { "branch_set", cmd_branch_set }, { "branch_splice", cmd_branch_splice },
	{ "branch_list", cmd_branch_list }, { "branch_delete", cmd_branch_delete }, { "export", cmd_export }, { "branch_import", cmd_branch_import },
	{ "branch_copy", cmd_branch_copy },
	{ "series", cmd_series }, { "eval", cmd_eval }, { "screenshot", cmd_screenshot },
	{ "state_save", cmd_state_save }, { "state_load", cmd_state_load }, { "state_list", cmd_state_list }, { "state_delete", cmd_state_delete },
	{ "search_estimate", cmd_search_estimate }, { "search_start", cmd_search_start }, { "search_status", cmd_search_status },
	{ "search_cancel", cmd_search_cancel }, { "search_results", cmd_search_results }, { "search_apply", cmd_search_apply },
	{ "poke", cmd_poke }, { "coverage", cmd_coverage }, { "beam", cmd_beam }, { "beam_apply", cmd_beam_apply }, { "glitch", cmd_glitch }, { "glitch_apply", cmd_glitch_apply },
};

int main(void)
{
	char *line = NULL;
	size_t cap = 0;

	// Keep stdout for replies only: anything the library prints goes to stderr.
	const int out_fd = dup(STDOUT_FILENO);
	if((out_fd < 0) || (dup2(STDERR_FILENO, STDOUT_FILENO) < 0) || (NULL == (g.out = fdopen(out_fd, "w"))))
	{
		return 1;
	}

	if(!pnes_initialize(NULL, NULL))
	{
		fprintf(stderr, "pnes_initialize failed.\n");
		return 1;
	}
	g_live_stats_path = getenv("PNES_TAS_LIVE_STATS");
	plat_binary_stream(stdin);
	plat_binary_stream(g.out);
	pnes_set_end_of_frame_callback(on_end_of_frame, NULL);
	g.start = pnes_snapshot_create();
	g.scratch = pnes_snapshot_create();

	while(getline(&line, &cap, stdin) > 0)
	{
		const char *cmd = parse_line(line);
		bool known = false;

		g_len = 0;
		if(!cmd)
		{
			fail("malformed request");
		}
		else if(0 == strcmp(cmd, "quit"))
		{
			break;
		}
		else
		{
			for(u32 i = 0; i < pnes_countof(g_commands); ++i)
			{
				if(0 == strcmp(cmd, g_commands[i].name))
				{
					known = true;
					g_commands[i].fn();
					break;
				}
			}
			if(!known)
			{
				fail("unknown command '%s'", cmd);
			}
		}

		jb("}");
		fprintf(g.out, "%s\n", g_buf);
		fflush(g.out);
	}

	search_pool_stop();
	free(line);
	return 0;
}
