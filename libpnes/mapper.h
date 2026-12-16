#ifndef __PNES_MAPPER_H_DEF__
#define __PNES_MAPPER_H_DEF__

typedef struct mapper_ops
{
	void (*power)(void);
	void (*apply)(void);
	write_cb write;
	io_handler_t (*direct_write)(u16 addr);
}
mapper_ops_t;

bool mapper_initialize(u16 mapper_id, u8 sub_mapper);
void mapper_power(void);
void mapper_restore(void);
void mapper_apply(void);
void mapper_set_mirroring(mirroring_t mirr);

io_handler_t mapper_direct_write(const page_info_t *pg, u16 addr);

void mapper_map_prg16(u32 slot, u32 bank16, bool fixed);
void mapper_map_prg8(u32 slot, u32 bank8, bool fixed);
void mapper_map_chr(u32 first_1k, u32 count, u32 bank_1k);

#endif // __PNES_MAPPER_H_DEF__
