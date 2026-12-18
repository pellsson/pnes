#ifndef __PNES_SAVESTATE_H_DEF__
#define __PNES_SAVESTATE_H_DEF__

#include "pnes.h"

//
// A save state file: the console at the start of a frame, and every input that led there from power-on. So it
// is a movie too (pnes_recording_load takes one), and a state of another build can still be reached, by playing
// its inputs. A title and a note make one a bookmark.
//
// Little endian:
//   "PNESSAVE", u32 version, u32 frame, u32 lag, u32 snap_size
//   from version 3: u64 saved_at, u8 rom_sha1[20], u32 title_len, u32 note_len, title, note
//   snap_size bytes of pnes_snapshot_t data, frame bytes of input, from version 2 frame bytes of commands, and in
//   version 4 frame bytes of the second controller's input
//
// A state whose second controller was never touched is written as version 3: what was built before there was a
// second one reads it.
//
#define PNES_SAVESTATE_VERSION		4
#define PNES_SAVESTATE_TITLE_SIZE	128
#define PNES_SAVESTATE_NOTE_SIZE	256

typedef struct pnes_savestate
{
	u32 version;
	u32 frame;
	u32 lag;
	u64 saved_at;		// seconds since 1970, 0 for a file that does not say
	bool has_rom;		// a file before version 3 does not say which ROM it is of
	u8 rom_sha1[20];	// of the ROM file
	char title[PNES_SAVESTATE_TITLE_SIZE];
	char note[PNES_SAVESTATE_NOTE_SIZE];

	u32 snap_size;
	u8 *snap;
	u8 *log;			// frame bytes: the controller byte of every frame so far
	u8 *log2;			// frame bytes: the second controller's. To write: NULL where there is none
	u8 *cmd;			// frame bytes: SESSION_CMD_* of every frame so far
}
pnes_savestate_t;

// What a file says about itself: everything but snap, log, log2 and cmd, which are NULL. Nothing to free.
bool pnes_savestate_info(const char *path, pnes_savestate_t *out);

// All of it, checked: a file that is cut short, says more than it holds or holds what no save state can is
// refused as a whole. The caller frees it.
pnes_savestate_t *pnes_savestate_read(const char *path);
void pnes_savestate_free(pnes_savestate_t *st);

// Written next to the file and moved in place, so that a failed write leaves the file that was there.
// version is ignored: it is what the state takes that is written, 3 or 4. Without saved_at it is now.
bool pnes_savestate_write(const char *path, const pnes_savestate_t *st);

#endif
