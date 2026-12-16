#ifndef __PNES_RECORDING_PRIVATE_H_DEF__
#define __PNES_RECORDING_PRIVATE_H_DEF__

#include "recording.h"

pnes_recording_t *recording_build(const u8 *pad0, const u8 *pad1, const u8 *cmd, u32 num_frames, bool has_pad0, bool has_pad1);

pnes_recording_t *recording_parse_fm2(const char *text);
pnes_recording_t *recording_parse_bk2(const u8 *zip, size_t size);

#endif
