#include "config.h"
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void resolve_config_path(char out[1024])
{
#ifdef PNES_WIN
	const char *appdata = getenv("APPDATA");
	if(appdata && *appdata)
	{
		snprintf(out, 1024, "%.900s/pnes-studio/config", appdata);
		return;
	}
	const char *home = getenv("USERPROFILE");
	if(home && *home)
	{
		snprintf(out, 1024, "%.900s/.config/pnes-studio/config", home);
		return;
	}
#else
	const char *xdg = getenv("XDG_CONFIG_HOME");
	if(xdg && *xdg)
	{
		snprintf(out, 1024, "%.900s/pnes-studio/config", xdg);
		return;
	}
	const char *home = getenv("HOME");
	if(home && *home)
	{
		snprintf(out, 1024, "%.900s/.config/pnes-studio/config", home);
		return;
	}
#endif
	snprintf(out, 1024, ".pnes-studio.config");
}

static void trim_crlf(char *s)
{
	size_t n = strlen(s);
	while((n > 0) && (('\r' == s[n - 1]) || ('\n' == s[n - 1]) || (' ' == s[n - 1]) || ('\t' == s[n - 1])))
	{
		s[--n] = 0;
	}
}

// "bind_<action>=<key>,<controller>,<button>": a line for an action there is, with a key and a button there are.
static void load_binding(studio_config_t *cfg, const char *action, const char *val)
{
	int key = 0, pad = 0, button = 0;
	if(3 != sscanf(val, "%d,%d,%d", &key, &pad, &button))
	{
		return;
	}
	const emu_binding_t b = { key, pad, button };
	for(int a = 0; a < EMU_ACTION_COUNT; ++a)
	{
		if((0 == strcmp(action, emu_action_id((emu_action_t)a))) && emu_binding_valid(&b))
		{
			cfg->bindings[a] = b;
		}
	}
}

void config_load(studio_config_t *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	resolve_config_path(cfg->config_path);
	emu_bindings_default(cfg->bindings, 0, EMU_ACTION_COUNT);

	FILE *fp = fopen(cfg->config_path, "rb");
	if(!fp)
	{
		return;
	}
	char line[1280];
	while(fgets(line, sizeof(line), fp))
	{
		trim_crlf(line);
		if((0 == line[0]) || ('#' == line[0]))
		{
			continue;
		}
		char *eq = strchr(line, '=');
		if(!eq)
		{
			continue;
		}
		*eq = 0;
		const char *val = eq + 1;
		while((' ' == *val) || ('\t' == *val)) ++val;

		if(0 == strcmp(line, "last_dir"))
		{
			snprintf(cfg->last_dir, sizeof(cfg->last_dir), "%s", val);
		}
		else if(0 == strcmp(line, "default_agent"))
		{
			snprintf(cfg->default_agent, sizeof(cfg->default_agent), "%s", val);
		}
		else if(0 == strcmp(line, "model_claude"))
		{
			snprintf(cfg->agent_model[0], sizeof(cfg->agent_model[0]), "%s", val);
		}
		else if(0 == strcmp(line, "effort_claude"))
		{
			snprintf(cfg->agent_effort[0], sizeof(cfg->agent_effort[0]), "%s", val);
		}
		else if(0 == strcmp(line, "model_agy"))
		{
			snprintf(cfg->agent_model[1], sizeof(cfg->agent_model[1]), "%s", val);
		}
		else if(0 == strcmp(line, "effort_agy"))
		{
			snprintf(cfg->agent_effort[1], sizeof(cfg->agent_effort[1]), "%s", val);
		}
		else if(0 == strcmp(line, "model_codex"))
		{
			snprintf(cfg->agent_model[2], sizeof(cfg->agent_model[2]), "%s", val);
		}
		else if(0 == strcmp(line, "effort_codex"))
		{
			snprintf(cfg->agent_effort[2], sizeof(cfg->agent_effort[2]), "%s", val);
		}
		else if(0 == strcmp(line, "keep_game_running"))
		{
			cfg->keep_game_running = (0 != atoi(val));
		}
		else if(0 == strncmp(line, "bind_", 5))
		{
			load_binding(cfg, line + 5, val);
		}
	}
	fclose(fp);
}

void config_dir(const studio_config_t *cfg, char *out, size_t out_size)
{
	snprintf(out, out_size, "%s", cfg->config_path);
	char *sep = strrchr(out, '/');
	char *bsep = strrchr(out, '\\');
	if(bsep && (!sep || (bsep > sep))) sep = bsep;
	if(sep && (sep > out))
	{
		*sep = 0;
	}
	else
	{
		snprintf(out, out_size, ".");
	}
}

bool config_save(const studio_config_t *cfg)
{
	enum { CAP = 8192 };

	if(!cfg || !cfg->config_path[0])
	{
		return false;
	}
	char dir[1024];
	config_dir(cfg, dir, sizeof(dir));
	plat_mkdir_p(dir);

	char *buf = malloc(CAP);
	if(!buf)
	{
		return false;
	}
	int n = snprintf(buf, CAP,
		"# pnes-studio user configuration\n"
		"last_dir=%s\n"
		"default_agent=%s\n"
		"model_claude=%s\n"
		"effort_claude=%s\n"
		"model_agy=%s\n"
		"effort_agy=%s\n"
		"model_codex=%s\n"
		"effort_codex=%s\n"
		"keep_game_running=%d\n",
		cfg->last_dir, cfg->default_agent,
		cfg->agent_model[0], cfg->agent_effort[0],
		cfg->agent_model[1], cfg->agent_effort[1],
		cfg->agent_model[2], cfg->agent_effort[2],
		cfg->keep_game_running ? 1 : 0);
	bool ok = (n > 0) && (n < CAP);
	for(int a = 0; ok && (a < EMU_ACTION_COUNT); ++a)
	{
		const emu_binding_t *b = cfg->bindings + a;
		n += snprintf(buf + n, (size_t)(CAP - n), "bind_%s=%d,%d,%d\n", emu_action_id((emu_action_t)a), (int)b->key, (int)b->pad, (int)b->button);
		ok = (n < CAP);
	}
	ok = ok && plat_write_file_atomic(cfg->config_path, buf, (size_t)n);
	free(buf);
	return ok;
}
