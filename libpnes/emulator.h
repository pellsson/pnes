#ifndef __PNES_EMULATOR_H_DEF__
#define __PNES_EMULATOR_H_DEF__

#include "pnes.h"

void emu_power(void);
void emu_reset(void);
void emu_raise_nmi(void);

void emu_step(void);
void emu_sync_to_status(void);
void emu_sync_from_status(void);

#endif // __PNES_EMULATOR_H_DEF__

