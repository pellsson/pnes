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

void config_load(studio_config_t *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	resolve_config_path(cfg->config_path);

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
		else if(0 == strcmp(line, "default_model"))
		{
			snprintf(cfg->default_model, sizeof(cfg->default_model), "%s", val);
		}
	}
	fclose(fp);
}

bool config_save(const studio_config_t *cfg)
{
	if(!cfg || !cfg->config_path[0])
	{
		return false;
	}
	// Ensure parent directory exists
	char dir[1024];
	snprintf(dir, sizeof(dir), "%s", cfg->config_path);
	char *sep = strrchr(dir, '/');
	char *bsep = strrchr(dir, '\\');
	if(bsep && (!sep || (bsep > sep))) sep = bsep;
	if(sep && (sep > dir))
	{
		*sep = 0;
		plat_mkdir_p(dir);
	}

	char buf[2048];
	const int n = snprintf(buf, sizeof(buf),
		"# pnes-studio user configuration\n"
		"last_dir=%s\n"
		"default_agent=%s\n"
		"default_model=%s\n",
		cfg->last_dir, cfg->default_agent, cfg->default_model);
	if((n <= 0) || ((size_t)n >= sizeof(buf)))
	{
		return false;
	}
	return plat_write_file_atomic(cfg->config_path, buf, (size_t)n);
}
