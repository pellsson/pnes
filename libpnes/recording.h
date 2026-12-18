#ifndef __PNES_RECORDING_H_DEF__
#define __PNES_RECORDING_H_DEF__

#include "pnes.h"

// Controller byte: bit0=A, bit1=B, bit2=Select, bit3=Start, bit4=Up, bit5=Down, bit6=Left, bit7=Right.
// Command byte: bit0=soft reset, bit1=power.
typedef struct pnes_input_stream
{
	u32 num_input_frames;
	u8 input_frame[];
}
pnes_input_stream_t;

typedef struct pnes_recording
{
	pnes_input_stream_t *controllers[2];
	pnes_input_stream_t *commands;
	u32 num_frames;
	u8 start_command;
	bool repeat;
	bool fceux;	// an FM2: recorded on FCEUX
}
pnes_recording_t;

// An FM2, a BK2, or a save state: its inputs.
pnes_recording_t *pnes_recording_load(const char *path);

void pnes_recording_free(pnes_recording_t *rec);

bool pnes_play_recording(const pnes_recording_t *rec);

// Frame f's input is the one applied when frame f starts, counted from power-on.
// A controller byte as FM2 writes it: "RLDUTSBA", '.' for a button that is up.
void pnes_recording_buttons(char out[9], u8 v);

bool pnes_recording_save_fm2(const char *path, const u8 *pad0, const u8 *pad1, const u8 *cmd, u32 num_frames);

#endif
