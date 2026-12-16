#ifndef __PNES_IO_H_DEF__
#define __PNES_IO_H_DEF__

bool io_initialize(void);

io_handler_t io_direct_read(const page_info_t *pg, u16 addr);
io_handler_t io_direct_write(const page_info_t *pg, u16 addr);
bool io_is_standard_read(const page_info_t *pg);
bool io_is_standard_write(const page_info_t *pg);

#endif // __PNES_IO_H_DEF__

