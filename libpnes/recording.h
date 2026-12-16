#ifndef __PNES_RECORDING_H_DEF__
#define __PNES_RECORDING_H_DEF__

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
	u32 num_frames;                      // length of the movie (every stream has this many)
	u8 start_command;                    // the movie's frame 0 command (bit0 reset, bit1 power), 0 if none
	bool repeat;                         // playback: at the end, restart the console and the movie
}
pnes_recording_t;

//
// Load a movie into a recording (a single allocation). The file's content tells the format:
// FM2 (FCEUX, text) or BK2 (BizHawk, a zip archive). Requires a ROM to be loaded. Returns
// NULL on a missing ROM, an unreadable/malformed file, or a ROM checksum in the movie that
// does not match the loaded ROM.
//
pnes_recording_t *pnes_recording_load(const char *path);

void pnes_recording_free(pnes_recording_t *rec);

//
// Begin replaying a recording. Installs a start-of-frame callback that, each frame, applies
// the recorded reset/power commands and feeds the recorded controller input. Past the last
// recorded frame the input is held at zero, unless rec->repeat is set: then the movie starts
// over, restarting the console the way the movie itself starts (its frame 0 reset/power
// command, or a power cycle if it has none). Requires a ROM to be loaded.
//
bool pnes_play_recording(const pnes_recording_t *rec);

//
// Write a movie of the loaded ROM as FM2: one byte per frame and stream, a NULL stream is all
// zero. Frame f's input is the one applied when frame f starts, counted from power-on.
//
bool pnes_recording_save_fm2(const char *path, const u8 *pad0, const u8 *pad1, const u8 *cmd, u32 num_frames);

#endif // __PNES_RECORDING_H_DEF__
