#include "models.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int effort_rank(const char *e)
{
	if(!e || !*e || (0 == strcmp(e, "default"))) return 0;
	if(0 == strcmp(e, "none")) return 1;
	if(0 == strcmp(e, "minimal")) return 2;
	if(0 == strcmp(e, "low")) return 3;
	if(0 == strcmp(e, "medium")) return 4;
	if(0 == strcmp(e, "high")) return 5;
	if(0 == strcmp(e, "xhigh")) return 6;
	if(0 == strcmp(e, "max")) return 7;
	if(0 == strcmp(e, "ultra")) return 8;
	return 9;
}

static void add_effort_sorted(model_option_t *opt, const char *effort, const char *model_id, bool via_flag)
{
	for(int i = 0; i < opt->num_efforts; ++i)
	{
		if(0 == strcmp(opt->efforts[i], effort))
		{
			snprintf(opt->effort_model_ids[i], sizeof(opt->effort_model_ids[i]), "%s", model_id);
			opt->effort_via_flag[i] = via_flag;
			return;
		}
	}
	if(opt->num_efforts >= MODEL_MAX_EFFORTS)
	{
		return;
	}
	const int r = effort_rank(effort);
	int ins = opt->num_efforts;
	while((ins > 0) && (effort_rank(opt->efforts[ins - 1]) > r))
	{
		snprintf(opt->efforts[ins], sizeof(opt->efforts[ins]), "%s", opt->efforts[ins - 1]);
		snprintf(opt->effort_model_ids[ins], sizeof(opt->effort_model_ids[ins]), "%s", opt->effort_model_ids[ins - 1]);
		opt->effort_via_flag[ins] = opt->effort_via_flag[ins - 1];
		--ins;
	}
	snprintf(opt->efforts[ins], sizeof(opt->efforts[ins]), "%s", effort);
	snprintf(opt->effort_model_ids[ins], sizeof(opt->effort_model_ids[ins]), "%s", model_id);
	opt->effort_via_flag[ins] = via_flag;
	++opt->num_efforts;
	opt->default_effort = opt->num_efforts - 1;
}

static void add_cli_default_fallback(model_catalog_t *cat, bool include_none)
{
	if(cat->count >= MODEL_MAX_ITEMS)
	{
		return;
	}
	model_option_t *opt = cat->items + cat->count++;
	memset(opt, 0, sizeof(*opt));
	opt->id[0] = 0;
	snprintf(opt->label, sizeof(opt->label), "CLI Default (let agent decide)");
	add_effort_sorted(opt, "", "", false);
	if(include_none) add_effort_sorted(opt, "none", "", true);
	add_effort_sorted(opt, "low", "", true);
	add_effort_sorted(opt, "medium", "", true);
	add_effort_sorted(opt, "high", "", true);
	add_effort_sorted(opt, "xhigh", "", true);
	add_effort_sorted(opt, "max", "", true);
	opt->default_effort = 0;
}

static void cancel_fetch(model_catalog_t *cat)
{
	if(cat->fetch_pty)
	{
		plat_pty_close(cat->fetch_pty);
		cat->fetch_pty = NULL;
	}
	free(cat->fetch_buf);
	cat->fetch_buf = NULL;
	cat->fetch_len = 0;
	cat->fetch_cap = 0;
	cat->loading = false;
}

void models_init(model_catalog_t *cat)
{
	memset(cat, 0, sizeof(*cat));
}

void models_shutdown(model_catalog_t *cat)
{
	cancel_fetch(cat);
}

void models_load_claude(model_catalog_t *cat)
{
	cancel_fetch(cat);
	cat->agent = AGENT_CLAUDE;
	cat->count = 0;
	snprintf(cat->source_note, sizeof(cat->source_note), "Claude Code model aliases");

	static const struct { const char *id; const char *label; bool has_xhigh_max; } list[] = {
		{ "fable",  "Claude Fable (latest)",  true },
		{ "opus",   "Claude Opus (latest)",   true },
		{ "sonnet", "Claude Sonnet (latest)", true },
		{ "haiku",  "Claude Haiku (latest)",  false }
	};
	for(size_t i = 0; i < (sizeof(list) / sizeof(list[0])); ++i)
	{
		model_option_t *opt = cat->items + cat->count++;
		memset(opt, 0, sizeof(*opt));
		snprintf(opt->id, sizeof(opt->id), "%s", list[i].id);
		snprintf(opt->label, sizeof(opt->label), "%s", list[i].label);
		add_effort_sorted(opt, "low", list[i].id, true);
		add_effort_sorted(opt, "medium", list[i].id, true);
		add_effort_sorted(opt, "high", list[i].id, true);
		if(list[i].has_xhigh_max)
		{
			add_effort_sorted(opt, "xhigh", list[i].id, true);
			add_effort_sorted(opt, "max", list[i].id, true);
		}
		opt->default_effort = opt->num_efforts - 1;
	}
	add_cli_default_fallback(cat, false);
	cat->loaded = true;
}

static bool strip_agy_effort_suffix(const char *id, char *out_base, size_t base_cap, char *out_effort, size_t eff_cap)
{
	static const char *const suffixes[] = { "-xhigh", "-medium", "-high", "-low", "-max", "-none" };
	const size_t len = strlen(id);
	for(size_t i = 0; i < (sizeof(suffixes) / sizeof(suffixes[0])); ++i)
	{
		const size_t sl = strlen(suffixes[i]);
		if((len > sl) && (0 == strcmp(id + len - sl, suffixes[i])))
		{
			const size_t bl = len - sl;
			const size_t copy_l = (bl < (base_cap - 1)) ? bl : (base_cap - 1);
			memcpy(out_base, id, copy_l);
			out_base[copy_l] = 0;
			snprintf(out_effort, eff_cap, "%s", suffixes[i] + 1);
			return true;
		}
	}
	return false;
}

static void strip_paren_effort(char *label)
{
	const size_t len = strlen(label);
	if((len < 5) || (')' != label[len - 1]))
	{
		return;
	}
	char *open = strrchr(label, '(');
	if(!open || (open == label))
	{
		return;
	}
	static const char *const tags[] = { "(low)", "(medium)", "(high)", "(xhigh)", "(max)", "(none)" };
	char low[32];
	const size_t tl = strlen(open);
	if(tl >= sizeof(low))
	{
		return;
	}
	for(size_t i = 0; i <= tl; ++i)
	{
		low[i] = (char)tolower((unsigned char)open[i]);
	}
	for(size_t i = 0; i < (sizeof(tags) / sizeof(tags[0])); ++i)
	{
		if(0 == strcmp(low, tags[i]))
		{
			while((open > label) && (' ' == open[-1])) --open;
			*open = 0;
			return;
		}
	}
}

static void strip_ansi_copy(const char *in, char *out, size_t cap)
{
	size_t n = 0;
	const char *p = in;
	while(*p && ((n + 1) < cap))
	{
		if(0x1B == (unsigned char)*p)
		{
			++p;
			if('[' == *p)
			{
				++p;
				while(*p && !(((unsigned char)*p >= 0x40) && ((unsigned char)*p <= 0x7E))) ++p;
				if(*p) ++p;
			}
			else if(']' == *p)
			{
				++p;
				while(*p && (0x07 != (unsigned char)*p))
				{
					if((0x1B == (unsigned char)*p) && ('\\' == p[1])) { p += 2; break; }
					++p;
				}
				if(0x07 == (unsigned char)*p) ++p;
			}
			continue;
		}
		out[n++] = *p++;
	}
	out[n] = 0;
}

void models_parse_agy_output(model_catalog_t *cat, const char *raw_output)
{
	cat->agent = AGENT_AGY;
	cat->count = 0;
	snprintf(cat->source_note, sizeof(cat->source_note), "live from `agy models`");

	if(raw_output && *raw_output)
	{
		const char *p = raw_output;
		while(*p)
		{
			const char *nl = strchr(p, '\n');
			const char *end = nl ? nl : (p + strlen(p));
			const char *next_p = nl ? (nl + 1) : end;

			// Strip trailing CRs (PTY ONLCR outputs \r\n) before finding overwritten spinner frames
			while((end > p) && ('\r' == end[-1]))
			{
				--end;
			}
			const char *seg = p;
			for(const char *q = p; q < end; ++q)
			{
				if('\r' == *q)
				{
					seg = q + 1;
				}
			}
			p = next_p;

			char line_raw[512], line[512];
			const size_t seg_len = (size_t)(end - seg);
			const size_t copy_l = (seg_len < (sizeof(line_raw) - 1)) ? seg_len : (sizeof(line_raw) - 1);
			memcpy(line_raw, seg, copy_l);
			line_raw[copy_l] = 0;
			strip_ansi_copy(line_raw, line, sizeof(line));

			// Trim leading & trailing spaces
			char *s = line;
			while((' ' == *s) || ('\t' == *s)) ++s;
			size_t slen = strlen(s);
			while((slen > 0) && ((' ' == s[slen - 1]) || ('\t' == s[slen - 1]))) s[--slen] = 0;
			if((0 == slen) || (NULL != strstr(s, "Fetching available models")))
			{
				continue;
			}

			// Expect "<model-id>  <Display Name>"
			if(!islower((unsigned char)s[0]) && !isdigit((unsigned char)s[0]))
			{
				continue;
			}
			char *sp = s;
			bool valid_id = true;
			while(*sp && (' ' != *sp) && ('\t' != *sp))
			{
				if(!isalnum((unsigned char)*sp) && ('-' != *sp) && ('_' != *sp) && ('.' != *sp))
				{
					valid_id = false;
					break;
				}
				++sp;
			}
			if(!valid_id || !*sp || (sp == s))
			{
				continue;
			}
			*sp++ = 0;
			while((' ' == *sp) || ('\t' == *sp)) ++sp;
			if(!*sp)
			{
				continue;
			}

			const char *id = s;
			char label[128];
			snprintf(label, sizeof(label), "%s", sp);

			char base_id[128], effort[24];
			if(strip_agy_effort_suffix(id, base_id, sizeof(base_id), effort, sizeof(effort)))
			{
				strip_paren_effort(label);
				model_option_t *opt = NULL;
				for(int i = 0; i < cat->count; ++i)
				{
					if(0 == strcmp(cat->items[i].id, base_id))
					{
						opt = cat->items + i;
						break;
					}
				}
				if(!opt)
				{
					if(cat->count >= MODEL_MAX_ITEMS) continue;
					opt = cat->items + cat->count++;
					memset(opt, 0, sizeof(*opt));
					snprintf(opt->id, sizeof(opt->id), "%s", base_id);
					snprintf(opt->label, sizeof(opt->label), "%s", label);
				}
				add_effort_sorted(opt, effort, id, false);
			}
			else
			{
				if(cat->count >= MODEL_MAX_ITEMS) continue;
				model_option_t *opt = cat->items + cat->count++;
				memset(opt, 0, sizeof(*opt));
				snprintf(opt->id, sizeof(opt->id), "%s", id);
				snprintf(opt->label, sizeof(opt->label), "%s", label);
				add_effort_sorted(opt, "low", id, true);
				add_effort_sorted(opt, "medium", id, true);
				add_effort_sorted(opt, "high", id, true);
				add_effort_sorted(opt, "xhigh", id, true);
				add_effort_sorted(opt, "max", id, true);
				opt->default_effort = opt->num_efforts - 1;
			}
		}
	}

	if(0 == cat->count)
	{
		snprintf(cat->source_note, sizeof(cat->source_note), "fallback (`agy models` returned no models)");
	}
	add_cli_default_fallback(cat, true);
	cat->loaded = true;
}

static bool json_str_field(const char *obj, const char *key, char *out, size_t cap)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	const char *p = strstr(obj, pat);
	if(!p) return false;
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p) || ('\n' == *p) || ('\r' == *p)) ++p;
	if(':' != *p) return false;
	++p;
	while((' ' == *p) || ('\t' == *p) || ('\n' == *p) || ('\r' == *p)) ++p;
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

static bool json_int_field(const char *obj, const char *key, int *out)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	const char *p = strstr(obj, pat);
	if(!p) return false;
	p += strlen(pat);
	while((' ' == *p) || ('\t' == *p) || ('\n' == *p) || ('\r' == *p)) ++p;
	if(':' != *p) return false;
	++p;
	while((' ' == *p) || ('\t' == *p) || ('\n' == *p) || ('\r' == *p)) ++p;
	char *end = NULL;
	const long v = strtol(p, &end, 10);
	if(end == p) return false;
	*out = (int)v;
	return true;
}

static const char *find_matching_delim(const char *p, char open_ch, char close_ch)
{
	if(*p != open_ch) return NULL;
	int depth = 0;
	bool in_str = false;
	while(*p)
	{
		if('"' == *p)
		{
			in_str = !in_str;
		}
		else if(in_str && ('\\' == *p) && p[1])
		{
			++p;
		}
		else if(!in_str)
		{
			if(*p == open_ch) ++depth;
			else if(*p == close_ch)
			{
				if(0 == --depth) return p;
			}
		}
		++p;
	}
	return NULL;
}

typedef struct codex_parsed
{
	model_option_t opt;
	int priority;
	bool visible;
}
codex_parsed_t;

void models_parse_codex_json(model_catalog_t *cat, const char *json)
{
	cat->agent = AGENT_CODEX;
	cat->count = 0;
	snprintf(cat->source_note, sizeof(cat->source_note), "from ~/.codex/models_cache.json");

	codex_parsed_t parsed[MODEL_MAX_ITEMS];
	int nparsed = 0;
	int nvisible = 0;

	if(json)
	{
		const char *m = strstr(json, "\"models\"");
		const char *arr = m ? strchr(m, '[') : NULL;
		const char *arr_end = arr ? find_matching_delim(arr, '[', ']') : NULL;
		if(arr && arr_end)
		{
			const char *p = arr + 1;
			while((p < arr_end) && (nparsed < MODEL_MAX_ITEMS))
			{
				while((p < arr_end) && ('{' != *p)) ++p;
				if(p >= arr_end) break;
				const char *obj_end = find_matching_delim(p, '{', '}');
				if(!obj_end || (obj_end > arr_end)) break;

				const size_t olen = (size_t)(obj_end - p + 1);
				char *obj = malloc(olen + 1);
				if(!obj) break;
				memcpy(obj, p, olen);
				obj[olen] = 0;

				codex_parsed_t *cp = parsed + nparsed;
				memset(cp, 0, sizeof(*cp));
				cp->priority = 9999;
				cp->visible = true;

				if(json_str_field(obj, "slug", cp->opt.id, sizeof(cp->opt.id)) && cp->opt.id[0])
				{
					if(!json_str_field(obj, "display_name", cp->opt.label, sizeof(cp->opt.label)) || !cp->opt.label[0])
					{
						snprintf(cp->opt.label, sizeof(cp->opt.label), "%s", cp->opt.id);
					}
					json_int_field(obj, "priority", &cp->priority);
					char vis[32] = { 0 };
					if(json_str_field(obj, "visibility", vis, sizeof(vis)) && (0 == strcmp(vis, "hide")))
					{
						cp->visible = false;
					}

					// Parse supported_reasoning_levels array
					const char *srl = strstr(obj, "\"supported_reasoning_levels\"");
					const char *sarr = srl ? strchr(srl, '[') : NULL;
					const char *send = sarr ? find_matching_delim(sarr, '[', ']') : NULL;
					if(sarr && send)
					{
						const char *ep = sarr + 1;
						while(ep < send)
						{
							while((ep < send) && ('{' != *ep)) ++ep;
							if(ep >= send) break;
							const char *eend = find_matching_delim(ep, '{', '}');
							if(!eend || (eend > send)) break;
							const size_t elen = (size_t)(eend - ep + 1);
							if(elen < 512)
							{
								char eobj[512];
								memcpy(eobj, ep, elen);
								eobj[elen] = 0;
								char eff[24] = { 0 };
								if(json_str_field(eobj, "effort", eff, sizeof(eff)) && eff[0])
								{
									add_effort_sorted(&cp->opt, eff, cp->opt.id, true);
								}
							}
							ep = eend + 1;
						}
					}
					if(0 == cp->opt.num_efforts)
					{
						add_effort_sorted(&cp->opt, "low", cp->opt.id, true);
						add_effort_sorted(&cp->opt, "medium", cp->opt.id, true);
						add_effort_sorted(&cp->opt, "high", cp->opt.id, true);
						add_effort_sorted(&cp->opt, "xhigh", cp->opt.id, true);
						add_effort_sorted(&cp->opt, "max", cp->opt.id, true);
					}
					cp->opt.default_effort = cp->opt.num_efforts - 1;
					if(cp->visible) ++nvisible;
					++nparsed;
				}
				free(obj);
				p = obj_end + 1;
			}
		}
	}

	// Sort parsed models: visible ("list") first, then priority ascending
	for(int i = 1; i < nparsed; ++i)
	{
		codex_parsed_t key = parsed[i];
		int j = i - 1;
		while(j >= 0)
		{
			const bool swap = (parsed[j].visible != key.visible)
				? (!parsed[j].visible && key.visible)
				: (parsed[j].priority > key.priority);
			if(!swap) break;
			parsed[j + 1] = parsed[j];
			--j;
		}
		parsed[j + 1] = key;
	}

	(void)nvisible;
	for(int i = 0; (i < nparsed) && (cat->count < (MODEL_MAX_ITEMS - 1)); ++i)
	{
		cat->items[cat->count++] = parsed[i].opt;
	}

	if(0 == cat->count)
	{
		snprintf(cat->source_note, sizeof(cat->source_note), "fallback (~/.codex/models_cache.json not found)");
	}
	add_cli_default_fallback(cat, false);
	cat->loaded = true;
}

static void resolve_codex_cache_path(char out[1024])
{
	const char *chome = getenv("CODEX_HOME");
	if(chome && *chome)
	{
		snprintf(out, 1024, "%.960s/models_cache.json", chome);
		return;
	}
#ifdef PNES_WIN
	const char *home = getenv("USERPROFILE");
#else
	const char *home = getenv("HOME");
#endif
	if(home && *home)
	{
		snprintf(out, 1024, "%.960s/.codex/models_cache.json", home);
		return;
	}
	snprintf(out, 1024, ".codex/models_cache.json");
}

void models_begin_load(model_catalog_t *cat, const agent_info_t *agent, const char *cwd)
{
	cancel_fetch(cat);
	cat->agent = agent->kind;
	cat->count = 0;
	cat->loaded = false;
	cat->source_note[0] = 0;

	if(AGENT_CLAUDE == agent->kind)
	{
		models_load_claude(cat);
		return;
	}
	if(AGENT_CODEX == agent->kind)
	{
		char path[1024];
		resolve_codex_cache_path(path);
		char *raw = NULL;
		if(plat_read_file(path, &raw, NULL))
		{
			models_parse_codex_json(cat, raw);
			free(raw);
		}
		else
		{
			models_parse_codex_json(cat, NULL);
		}
		return;
	}

	// AGENT_AGY: fetch asynchronously via `agy models`
	const char *exe = agent->exe_path[0] ? agent->exe_path : agent->exe_name;
	const char *argv[3] = { exe, "models", NULL };
	cat->fetch_pty = plat_pty_spawn(argv, cwd, NULL, 160, 40);
	if(!cat->fetch_pty)
	{
		models_parse_agy_output(cat, NULL);
		return;
	}
	cat->fetch_cap = 8192;
	cat->fetch_buf = malloc(cat->fetch_cap);
	if(!cat->fetch_buf)
	{
		cancel_fetch(cat);
		models_parse_agy_output(cat, NULL);
		return;
	}
	cat->fetch_buf[0] = 0;
	cat->fetch_len = 0;
	cat->fetch_start_ms = plat_get_ms();
	cat->loading = true;
	snprintf(cat->source_note, sizeof(cat->source_note), "fetching via `agy models`...");
}

bool models_poll_load(model_catalog_t *cat)
{
	if(!cat->loading || !cat->fetch_pty)
	{
		return false;
	}
	u8 tmp[2048];
	for(int i = 0; i < 16; ++i)
	{
		const int n = plat_pty_read(cat->fetch_pty, tmp, (int)sizeof(tmp));
		if(n <= 0)
		{
			break;
		}
		if((cat->fetch_len + (size_t)n + 1) > cat->fetch_cap)
		{
			size_t ncap = cat->fetch_cap * 2;
			while(ncap < (cat->fetch_len + (size_t)n + 1)) ncap *= 2;
			char *nb = realloc(cat->fetch_buf, ncap);
			if(!nb) break;
			cat->fetch_buf = nb;
			cat->fetch_cap = ncap;
		}
		memcpy(cat->fetch_buf + cat->fetch_len, tmp, (size_t)n);
		cat->fetch_len += (size_t)n;
		cat->fetch_buf[cat->fetch_len] = 0;
	}

	int exit_code = 0;
	const bool alive = plat_pty_alive(cat->fetch_pty, &exit_code);
	const bool timed_out = (plat_get_ms() - cat->fetch_start_ms) > 8000;
	if(!alive || timed_out)
	{
		// Final drain
		for(int i = 0; i < 8; ++i)
		{
			const int n = plat_pty_read(cat->fetch_pty, tmp, (int)sizeof(tmp));
			if(n <= 0) break;
			if((cat->fetch_len + (size_t)n + 1) <= cat->fetch_cap)
			{
				memcpy(cat->fetch_buf + cat->fetch_len, tmp, (size_t)n);
				cat->fetch_len += (size_t)n;
				cat->fetch_buf[cat->fetch_len] = 0;
			}
		}
		char *captured = cat->fetch_buf;
		cat->fetch_buf = NULL;
		cancel_fetch(cat);
		models_parse_agy_output(cat, captured);
		free(captured);
		return true;
	}
	return false;
}

void models_find_selection(const model_catalog_t *cat, const char *saved_model, const char *saved_effort, int *out_model_idx, int *out_effort_idx)
{
	if(0 == cat->count)
	{
		*out_model_idx = 0;
		*out_effort_idx = 0;
		return;
	}

	if(saved_model && *saved_model)
	{
		// 1. Exact per-effort model ID match (handles agy suffixed IDs like gemini-4-neon-xhigh)
		for(int m = 0; m < cat->count; ++m)
		{
			const model_option_t *opt = cat->items + m;
			for(int e = 0; e < opt->num_efforts; ++e)
			{
				if(opt->effort_model_ids[e][0] && (0 == strcmp(opt->effort_model_ids[e], saved_model)))
				{
					if(!opt->effort_via_flag[e] || !saved_effort || !*saved_effort || (0 == strcmp(opt->efforts[e], saved_effort)))
					{
						*out_model_idx = m;
						*out_effort_idx = e;
						return;
					}
				}
			}
		}
		// 2. Base model ID match + optional effort match
		for(int m = 0; m < cat->count; ++m)
		{
			const model_option_t *opt = cat->items + m;
			if(0 == strcmp(opt->id, saved_model))
			{
				int e_idx = opt->default_effort;
				if(saved_effort && *saved_effort)
				{
					for(int e = 0; e < opt->num_efforts; ++e)
					{
						if(0 == strcmp(opt->efforts[e], saved_effort))
						{
							e_idx = e;
							break;
						}
					}
				}
				*out_model_idx = m;
				*out_effort_idx = e_idx;
				return;
			}
		}
	}

	// Best default: first model in catalog + its highest effort
	*out_model_idx = 0;
	*out_effort_idx = cat->items[0].default_effort;
}

void models_resolve_launch(const model_catalog_t *cat, int model_idx, int effort_idx,
	char *out_model, size_t model_cap, char *out_effort_flag, size_t effort_cap,
	char *out_effort_name, size_t name_cap)
{
	if(out_model && model_cap) out_model[0] = 0;
	if(out_effort_flag && effort_cap) out_effort_flag[0] = 0;
	if(out_effort_name && name_cap) out_effort_name[0] = 0;
	if((model_idx < 0) || (model_idx >= cat->count))
	{
		return;
	}
	const model_option_t *opt = cat->items + model_idx;
	if((effort_idx < 0) || (effort_idx >= opt->num_efforts))
	{
		effort_idx = opt->default_effort;
	}
	const char *mid = opt->effort_model_ids[effort_idx][0] ? opt->effort_model_ids[effort_idx] : opt->id;
	if(out_model && model_cap)
	{
		snprintf(out_model, model_cap, "%s", mid);
	}
	if(out_effort_name && name_cap)
	{
		snprintf(out_effort_name, name_cap, "%s", opt->efforts[effort_idx]);
	}
	if(out_effort_flag && effort_cap)
	{
		if(opt->effort_via_flag[effort_idx] && opt->efforts[effort_idx][0])
		{
			snprintf(out_effort_flag, effort_cap, "%s", opt->efforts[effort_idx]);
		}
	}
}
