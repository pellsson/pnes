#ifndef __STUDIO_CONFIG_H_DEF__
#define __STUDIO_CONFIG_H_DEF__

#include <emu_input.h>

#include <stdbool.h>

typedef struct studio_config
{
	char config_path[1024];
	char last_dir[1024];
	char default_agent[32];
	char agent_model[3][128];	// indexed by agent_kind_t (claude, agy, codex)
	char agent_effort[3][32];	// indexed by agent_kind_t
	bool keep_game_running; // the Playground emulates on while it is not on screen
	emu_binding_t bindings[EMU_ACTION_COUNT]; // what the keys and the controllers are for in the game
}
studio_config_t;

void config_load(studio_config_t *cfg);
bool config_save(const studio_config_t *cfg);
// The directory the configuration is in. The sessions and what is known about each ROM are kept there too.
void config_dir(const studio_config_t *cfg, char *out, size_t out_size);

#endif
