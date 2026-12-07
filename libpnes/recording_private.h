#ifndef __PNES_RECORDING_PRIVATE_H_DEF__
#define __PNES_RECORDING_PRIVATE_H_DEF__

#include "recording.h"

//
// What a movie parser hands over: one byte per frame for each controller and for the
// commands (see recording.h for the bits). A controller the movie does not have is left out
// of the recording, the commands are when none is set. NULL (and a message) if out of memory.
//
pnes_recording_t *recording_build(const u8 *pad0, const u8 *pad1, const u8 *cmd, u32 num_frames, bool has_pad0, bool has_pad1);

// The parsers. Both check the movie's ROM checksum against the loaded ROM.
pnes_recording_t *recording_parse_fm2(const char *text);				// NUL terminated
pnes_recording_t *recording_parse_bk2(const u8 *zip, size_t size);

#endif // __PNES_RECORDING_PRIVATE_H_DEF__
