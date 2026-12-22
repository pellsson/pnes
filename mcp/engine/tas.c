#include "tas.h"

#include <emulator.h>
#include <recording.h>

static bool branch_reserve(tas_branch_t *b, u32 frames)
{
	if(frames <= b->cap_frames)
	{
		return true;
	}

	u32 cap = b->cap_frames ? b->cap_frames : 1024;
	while(cap < frames)
	{
		cap *= 2;
	}

	u8 **arrays[3] = { &b->pad[0], &b->pad[1], &b->cmd };
	for(u32 i = 0; i < 3; ++i)
	{
		u8 *n = realloc(*arrays[i], cap);
		if(!n)
		{
			return false;
		}
		memset(n + b->cap_frames, 0, cap - b->cap_frames);
		*arrays[i] = n;
	}
	b->cap_frames = cap;
	return true;
}

static bool branch_reserve_kf(tas_branch_t *b, u32 idx)
{
	if(idx < b->num_kf)
	{
		return true;
	}

	u32 n = b->num_kf ? b->num_kf : 64;
	while(n <= idx)
	{
		n *= 2;
	}

	tas_keyframe_t *kf = realloc(b->kf, n * sizeof(*kf));
	if(!kf)
	{
		return false;
	}
	memset(kf + b->num_kf, 0, (n - b->num_kf) * sizeof(*kf));
	b->kf = kf;
	b->num_kf = n;
	return true;
}

static void kf_release(tas_keyframe_t *kf)
{
	if(kf->snap && (0 == --*kf->refs))
	{
		free(kf->snap);
		free(kf->refs);
	}
	memset(kf, 0, sizeof(*kf));
}

static void kf_share(tas_keyframe_t *dst, const tas_keyframe_t *src)
{
	*dst = *src;
	++*dst->refs;
}

static void branch_drop_kf_after(tas_branch_t *b, u32 first_idx)
{
	for(u32 i = first_idx; i < b->num_kf; ++i)
	{
		kf_release(&b->kf[i]);
	}
}

static void branch_free(tas_branch_t *b)
{
	branch_drop_kf_after(b, 0);
	free(b->kf);
	free(b->pad[0]);
	free(b->pad[1]);
	free(b->cmd);
	memset(b, 0, sizeof(*b));
}

static void branch_fill(tas_branch_t *b, const pnes_recording_t *rec)
{
	for(u32 c = 0; c < 2; ++c)
	{
		if(rec->controllers[c])
		{
			memcpy(b->pad[c], rec->controllers[c]->input_frame, rec->num_frames);
		}
	}
	if(rec->commands)
	{
		memcpy(b->cmd, rec->commands->input_frame, rec->num_frames);
	}
	b->num_frames = rec->num_frames;
}

static bool branch_valid(const tas_t *t, int b)
{
	return (b >= 0) && (b < TAS_MAX_BRANCHES) && t->br[b].used;
}

u8 tas_branch_get(const tas_t *t, int b, u32 frame, int what)
{
	if(!branch_valid(t, b) || (frame >= t->br[b].num_frames))
	{
		return 0;
	}
	switch(what)
	{
		case 0:
		case 1:		return t->br[b].pad[what][frame];
		case 2:		return t->br[b].cmd[frame];
		default:	return 0;
	}
}

static void save_keyframe(tas_t *t)
{
	tas_branch_t *b = &t->br[t->cur];
	const u32 idx = t->frame / TAS_KEYFRAME_INTERVAL;

	if(!t->pure || (t->frame % TAS_KEYFRAME_INTERVAL) || !branch_reserve_kf(b, idx) || b->kf[idx].snap)
	{
		return;
	}

	if(NULL == (b->kf[idx].refs = malloc(sizeof(u32))))
	{
		return;
	}
	if(NULL == (b->kf[idx].snap = pnes_snapshot_create()))
	{
		free(b->kf[idx].refs);
		b->kf[idx].refs = NULL;
		return;
	}
	*b->kf[idx].refs = 1;
	pnes_snapshot_save(b->kf[idx].snap);
	b->kf[idx].lag = pnes->lag_frames;
}

static void begin_frame(tas_t *t)
{
	const u8 cmd = tas_branch_get(t, t->cur, t->frame, 2);

	if(cmd & TAS_CMD_POWER)
	{
		pnes_power_on();
		pnes->lag_frames = 0;
	}
	else if(cmd & TAS_CMD_RESET)
	{
		pnes_reset();
	}

	pnes_set_input(0, tas_branch_get(t, t->cur, t->frame, 0));
	pnes_set_input(1, tas_branch_get(t, t->cur, t->frame, 1));
}

// Frames the session has run since the process started, on either engine.
static u64 g_frames_run;

u64 tas_frames_run(void)
{
	return g_frames_run;
}

static void end_frame(tas_t *t)
{
	t->mid = false;
	++t->frame;
	++g_frames_run;
	save_keyframe(t);
}

void tas_step(tas_t *t, u64 max_steps, bool ignore_watches, pnes_debug_result_t *out)
{
	if(!t->mid)
	{
		begin_frame(t);
		t->mid = true;
	}

	pnes_debug_run(max_steps, ignore_watches, out);

	if(out->frame_ended)
	{
		emu_sync_from_status();
		end_frame(t);
	}
}

void tas_run_frame(tas_t *t, tas_engine_t engine)
{
	if(t->mid)
	{
		pnes_debug_result_t r;
		do
		{
			tas_step(t, ~(u64)0, true, &r);
		}
		while(!r.frame_ended);
		return;
	}

	begin_frame(t);

	// The JIT keeps the flags unpacked, the interpreter packed: leave both valid.
	if(tas_engine_jit == engine)
	{
		t->pure = false;
		pnes_jit_run_frame();
		emu_sync_to_status();
	}
	else
	{
		pnes_emu_run_frame();
	}

	end_frame(t);
}

void tas_expr_ctx(const tas_t *t, expr_ctx_t *ctx, const pnes_snapshot_t *prev)
{
	ctx->state = pnes;
	ctx->prev = prev ? prev->data : (const u8 *)pnes;
	ctx->frame = t->frame;
	ctx->lag = pnes->lag_frames;
	ctx->input[0] = t->frame ? tas_branch_get(t, t->cur, t->frame - 1, 0) : 0;
	ctx->input[1] = t->frame ? tas_branch_get(t, t->cur, t->frame - 1, 1) : 0;
}

bool tas_seek(tas_t *t, u32 frame, tas_engine_t engine)
{
	tas_branch_t *b = &t->br[t->cur];
	u32 idx = frame / TAS_KEYFRAME_INTERVAL;

	if(idx >= b->num_kf)
	{
		idx = b->num_kf - 1;
	}
	while(!b->kf[idx].snap)
	{
		--idx;
	}

	const u32 kf_frame = idx * TAS_KEYFRAME_INTERVAL;

	// An interpreter seek never continues from a state the JIT has touched.
	if(t->mid || !((t->frame >= kf_frame) && (t->frame <= frame) && (t->pure || (tas_engine_jit == engine))))
	{
		if(!pnes_snapshot_load(b->kf[idx].snap))
		{
			return false;
		}
		pnes->lag_frames = b->kf[idx].lag;
		t->frame = kf_frame;
		t->pure = true;
		t->mid = false;
	}

	while(t->frame < frame)
	{
		tas_run_frame(t, engine);
	}
	return true;
}

int tas_branch_new(tas_t *t, int from)
{
	if(!branch_valid(t, from))
	{
		return -1;
	}

	for(int i = 1; i < TAS_MAX_BRANCHES; ++i)
	{
		tas_branch_t *b = &t->br[i];
		const tas_branch_t *src = &t->br[from];

		if(b->used)
		{
			continue;
		}

		memset(b, 0, sizeof(*b));
		if(!branch_reserve(b, src->num_frames ? src->num_frames : 1)
			|| !branch_reserve_kf(b, src->num_kf - 1))
		{
			branch_free(b);
			return -1;
		}

		memcpy(b->pad[0], src->pad[0], src->num_frames);
		memcpy(b->pad[1], src->pad[1], src->num_frames);
		memcpy(b->cmd, src->cmd, src->num_frames);
		b->num_frames = src->num_frames;

		for(u32 k = 0; k < src->num_kf; ++k)
		{
			if(src->kf[k].snap)
			{
				kf_share(&b->kf[k], &src->kf[k]);
			}
		}

		b->used = true;
		return i;
	}
	return -1;
}

bool tas_branch_delete(tas_t *t, int b)
{
	if((b <= 0) || !branch_valid(t, b) || (b == t->cur))
	{
		return false;
	}
	branch_free(&t->br[b]);
	return true;
}

bool tas_branch_select(tas_t *t, int b)
{
	if(!branch_valid(t, b))
	{
		return false;
	}
	t->cur = b;
	t->frame = 0xFFFFFFFF;
	return tas_seek(t, 0, tas_engine_emu);
}

bool tas_branch_set_many(tas_t *t, int bi, u32 frame, int what, const u8 *values, u32 n)
{
	if((bi <= 0) || !branch_valid(t, bi) || (what < 0) || (what > 2) || (0 == n))
	{
		return false;
	}

	tas_branch_t *b = &t->br[bi];

	if(!branch_reserve(b, frame + n))
	{
		return false;
	}
	if((frame + n) > b->num_frames)
	{
		b->num_frames = frame + n; // the gap is already zero
	}

	u8 *p = (2 == what) ? &b->cmd[frame] : &b->pad[what][frame];
	u32 first = 0;
	while((first < n) && (p[first] == values[first]))
	{
		++first;
	}
	if(first == n)
	{
		return true;
	}
	memcpy(p + first, values + first, n - first);
	first += frame;

	branch_drop_kf_after(b, (first / TAS_KEYFRAME_INTERVAL) + 1);

	if((bi == t->cur) && ((t->frame > first) || (t->mid && (t->frame == first))))
	{
		const u32 at = t->frame;
		t->frame = 0xFFFFFFFF;
		return tas_seek(t, at, tas_engine_emu);
	}
	return true;
}

bool tas_branch_splice(tas_t *t, int bi, u32 frame, u32 del, u32 ins)
{
	if((bi <= 0) || !branch_valid(t, bi) || (0 == (del | ins)))
	{
		return false;
	}

	tas_branch_t *b = &t->br[bi];

	if(frame >= b->num_frames)
	{
		del = 0;
	}
	else if(del > (b->num_frames - frame))
	{
		del = b->num_frames - frame;
	}
	if(0 == (del | ins))
	{
		return true;
	}

	const u32 old_frames = (frame > b->num_frames) ? frame : b->num_frames;
	const u32 new_frames = old_frames - del + ins;
	const u32 tail = old_frames - (frame + del);

	if(!branch_reserve(b, (new_frames > old_frames) ? new_frames : old_frames))
	{
		return false;
	}

	u8 *arrays[3] = { b->pad[0], b->pad[1], b->cmd };
	for(u32 i = 0; i < 3; ++i)
	{
		u8 *p = arrays[i];
		memmove(p + frame + ins, p + frame + del, tail);
		memset(p + frame, 0, ins);
		if(new_frames < old_frames)
		{
			memset(p + new_frames, 0, old_frames - new_frames); // past the end stays zero
		}
	}
	b->num_frames = new_frames;

	branch_drop_kf_after(b, (frame / TAS_KEYFRAME_INTERVAL) + 1);

	if((bi == t->cur) && ((t->frame > frame) || (t->mid && (t->frame == frame))))
	{
		const u32 at = t->frame;
		t->frame = 0xFFFFFFFF;
		return tas_seek(t, at, tas_engine_emu);
	}
	return true;
}

bool tas_branch_set(tas_t *t, int bi, u32 frame, int what, u8 value)
{
	return tas_branch_set_many(t, bi, frame, what, &value, 1);
}

bool tas_load(tas_t *t, const char *rom, const char *fm2)
{
	memset(t, 0, sizeof(*t));

	if(!pnes_load_rom(rom))
	{
		return false;
	}

	pnes_jit_set_exact_timing(true);
	pnes_set_fceux_quirks(true); // what is made here is exported as FM2; a BK2 loaded below says otherwise

	tas_branch_t *b = &t->br[0];

	if(fm2)
	{
		pnes_recording_t *rec = pnes_recording_load(fm2);
		if(!rec)
		{
			return false;
		}
		pnes_set_fceux_quirks(rec->fceux);
		if(!branch_reserve(b, rec->num_frames))
		{
			pnes_recording_free(rec);
			return false;
		}
		branch_fill(b, rec);
		pnes_recording_free(rec);
	}
	else if(!branch_reserve(b, 1))
	{
		return false;
	}

	b->used = true;
	t->cur = 0;
	t->frame = 0;
	t->pure = true;
	pnes->lag_frames = 0;
	emu_sync_from_status();

	save_keyframe(t);
	if(!b->kf || !b->kf[0].snap)
	{
		return false;
	}

	while(t->frame < b->num_frames)
	{
		tas_run_frame(t, tas_engine_emu);
	}

	t->loaded = true;
	t->frame = 0xFFFFFFFF;
	return tas_seek(t, 0, tas_engine_emu);
}

void tas_free(tas_t *t)
{
	for(int i = 0; i < TAS_MAX_BRANCHES; ++i)
	{
		if(t->br[i].used)
		{
			branch_free(&t->br[i]);
		}
	}
	memset(t, 0, sizeof(*t));
}

bool tas_export_fm2(const tas_t *t, int bi, const char *path)
{
	if(!branch_valid(t, bi))
	{
		return false;
	}
	const tas_branch_t *b = &t->br[bi];
	return pnes_recording_save_fm2(path, b->pad[0], b->pad[1], b->cmd, b->num_frames);
}

int tas_branch_import(tas_t *t, const char *path)
{
	pnes_recording_t *rec = pnes_recording_load(path);
	if(!rec)
	{
		return -1;
	}

	for(int i = 1; i < TAS_MAX_BRANCHES; ++i)
	{
		tas_branch_t *b = &t->br[i];
		const tas_branch_t *src = &t->br[0];

		if(b->used)
		{
			continue;
		}

		memset(b, 0, sizeof(*b));
		if(!branch_reserve(b, rec->num_frames ? rec->num_frames : 1) || !branch_reserve_kf(b, 0))
		{
			branch_free(b);
			break;
		}
		branch_fill(b, rec);

		kf_share(&b->kf[0], &src->kf[0]);
		b->used = true;
		pnes_recording_free(rec);
		return i;
	}

	pnes_recording_free(rec);
	return -1;
}

void tas_canon(const tas_t *t, tas_canon_t *c)
{
	(void)t;
	memset(c, 0, sizeof(*c));
	memcpy(c->ram, pnes->ram, sizeof(c->ram));
	memcpy(c->ex_ram, pnes->ex_ram, sizeof(c->ex_ram));
	c->ppu = pnes->ppu;
	c->cpuclk = pnes->cpuclk;
	c->frame_start_clk = pnes->frame_start_clk;
	c->intclk = pnes->intclk;
	c->lag = pnes->lag_frames;
	c->pc = pnes->pc;
	c->a = pnes->a;
	c->x = pnes->x;
	c->y = pnes->y;
	c->sp = pnes->sp;
	// B and the unused bit only exist on the stack, not in the register.
	c->p = (u8)(pnes->status & ~(PNES_FLAG_B | PNES_FLAG_X));
	c->pad_input[0] = pnes->pad_input_0;
	c->pad_input[1] = pnes->pad_input_1;
	c->pad_shift[0] = pnes->pad_shift_0;
	c->pad_shift[1] = pnes->pad_shift_1;
	c->pad_strobe = pnes->pad_strobe;
	memcpy(c->chr_ram, pnes->chr_ram, sizeof(c->chr_ram));
	memcpy(c->mapper_regs, pnes->mapper_regs, sizeof(c->mapper_regs));
	c->mirroring = (u8)pnes->mirroring;
}

u64 tas_canon_hash(const tas_canon_t *c)
{
	const u8 *p = (const u8 *)c;
	u64 h = 0xcbf29ce484222325ULL;
	size_t i = 0;

	for(; (i + 8) <= sizeof(*c); i += 8)
	{
		u64 v;
		memcpy(&v, p + i, 8);
		h = (h ^ v) * 0x100000001b3ULL;
		h ^= h >> 29;
	}
	for(; i < sizeof(*c); ++i)
	{
		h = (h ^ p[i]) * 0x100000001b3ULL;
	}
	return h;
}

u64 tas_hash(const tas_t *t)
{
	tas_canon_t c;
	tas_canon(t, &c);
	return tas_canon_hash(&c);
}

const char *tas_canon_diff(const tas_canon_t *a, const tas_canon_t *b)
{
	#define CHECK(f) if(0 != memcmp(&a->f, &b->f, sizeof(a->f))) return #f
	CHECK(pc); CHECK(a); CHECK(x); CHECK(y); CHECK(sp); CHECK(p);
	CHECK(ram); CHECK(ex_ram);
	CHECK(cpuclk); CHECK(frame_start_clk); CHECK(intclk); CHECK(lag);
	CHECK(pad_input); CHECK(pad_shift); CHECK(pad_strobe);
	CHECK(mapper_regs); CHECK(mirroring); CHECK(chr_ram);
	CHECK(ppu.ciram); CHECK(ppu.oam); CHECK(ppu.palette);
	CHECK(ppu.ctrl); CHECK(ppu.mask); CHECK(ppu.status); CHECK(ppu.oam_addr);
	CHECK(ppu.latch); CHECK(ppu.last); CHECK(ppu.readbuf); CHECK(ppu.x); CHECK(ppu.v); CHECK(ppu.t);
	CHECK(ppu.flags); CHECK(ppu.wait_hit_pc); CHECK(ppu.wait_pre_pc);
	CHECK(ppu.num_t_updates); CHECK(ppu.dead_frames);
	CHECK(ppu);
	#undef CHECK
	return NULL;
}

void tas_canon_soften(tas_canon_t *c)
{
	memset(c->ram + 0x100, 0, 0x100);
	// A lag frame is interrupted a few instructions apart on the two engines.
	c->a = c->x = c->y = c->sp = 0;
	c->p = 0;
	c->pc = 0;
	c->cpuclk = 0;
	c->intclk = 0;
	c->ppu.flags = 0;
	c->ppu.wait_hit_pc = 0;
	c->ppu.wait_pre_pc = 0;
	for(u32 i = c->ppu.num_t_updates; i < pnes_countof(c->ppu.t_updates); ++i)
	{
		memset(&c->ppu.t_updates[i], 0, sizeof(c->ppu.t_updates[i]));
	}
}

u64 tas_soft_hash(const tas_t *t)
{
	tas_canon_t c;
	tas_canon(t, &c);
	tas_canon_soften(&c);
	return tas_canon_hash(&c);
}
