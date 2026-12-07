#ifndef __PNES_MAPPER_H_DEF__
#define __PNES_MAPPER_H_DEF__

//
// A mapper is a set of ops over the shared PRG/CHR mapping helpers below. Its registers live
// in pnes->mapper_regs (saved prefix): apply() derives the page tables from them, so a
// snapshot restores the mapping by replaying it (mapper_restore).
//
typedef struct mapper_ops
{
	void (*power)(void);		// register reset (they are zeroed first), NULL if that is all
	void (*apply)(void);		// page / chr tables + mirroring from the registers
	write_cb write;				// $8000-$FFFF
	io_handler_t (*direct_write)(u16 addr);	// JIT: handler for a write with a known address
}
mapper_ops_t;

bool mapper_initialize(u16 mapper_id, u8 sub_mapper);
void mapper_power(void);		// from pnes_power_on
void mapper_restore(void);		// from pnes_snapshot_load
void mapper_apply(void);		// ops->apply, then the JIT entries follow the new mapping
void mapper_set_mirroring(mirroring_t mirr);

// JIT: handler for a write to pg (a ROM page) with the address known at translation time.
io_handler_t mapper_direct_write(const page_info_t *pg, u16 addr);

//
// Helpers for the mappers. They compare with the current mapping and do nothing when equal.
// PRG slot 0 is $8000, the next is $C000 (16K slots) or $A000 (8K slots). A fixed slot never
// changes while the game runs in this configuration; the JIT bakes its code and data
// unconditionally. A slot changing fixedness drops every translation. Translations are kept
// per bank mapped in the lowest switchable slot: a mapper stays with one slot size, and what
// its other switchable slots hold has to follow from that bank. CHR maps count 1K pages at
// first_1k from 1K bank bank_1k: CHR ROM, or the 8K chr_ram when the ROM has no CHR.
//
void mapper_map_prg16(u32 slot, u32 bank16, bool fixed);
void mapper_map_prg8(u32 slot, u32 bank8, bool fixed);
void mapper_map_chr(u32 first_1k, u32 count, u32 bank_1k);

#endif // __PNES_MAPPER_H_DEF__
