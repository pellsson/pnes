#ifndef __PNES_H_DEF__
#define __PNES_H_DEF__

#include "types.h"

typedef struct pnes_state
{
	u16 pc;
}
pnes_state_t;

#define errorf(...) printf("[ERR] " __VA_ARGS__)

#endif // __PNES_H_DEF__

