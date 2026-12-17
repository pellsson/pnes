#ifndef __STUDIO_CONFIG_H_DEF__
#define __STUDIO_CONFIG_H_DEF__

#include <stdbool.h>

typedef struct studio_config
{
	char config_path[1024];
	char last_dir[1024];
	char default_agent[32];
	char default_model[128];
}
studio_config_t;

void config_load(studio_config_t *cfg);
bool config_save(const studio_config_t *cfg);

#endif
