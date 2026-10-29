#ifndef __PNES_RECORDING_FM2_H_DEF__
#define __PNES_RECORDING_FM2_H_DEF__

#include "pnes.h"

//
// One input byte per frame. For a controller the byte is the NES button state
// (bit0=A, bit1=B, bit2=Select, bit3=Start, bit4=Up, bit5=Down, bit6=Left, bit7=Right).
// For the command stream the byte is the FM2 command bits (bit0=soft reset, bit1=power).
//
typedef struct pnes_input_stream
{
	u32 num_input_frames;
	u8 input_frame[];
}
pnes_input_stream_t;

typedef struct pnes_recording
{
	pnes_input_stream_t *controllers[2]; // NULL if that controller is unused
	pnes_input_stream_t *commands;       // NULL if the movie has no reset/power commands
}
pnes_recording_t;

//
// Parse an FM2 movie into a recording (a single allocation). Requires a ROM to be loaded.
// Returns NULL on a missing ROM, an unreadable/malformed file, or an MD5 mismatch against
// the loaded ROM.
//
pnes_recording_t *pnes_recording_load_fm2(const char *path);

void pnes_recording_free(pnes_recording_t *rec);

//
// Begin replaying a recording. Installs a start-of-frame callback that, each frame, applies
// the recorded reset/power commands and feeds the recorded controller input. Past the last
// recorded frame the input is held at zero. Requires a ROM to be loaded.
//
bool pnes_play_recording(const pnes_recording_t *rec);

#endif // __PNES_RECORDING_FM2_H_DEF__
