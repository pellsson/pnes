#ifndef __PNES_SHA1_H_DEF__
#define __PNES_SHA1_H_DEF__

#include "types.h"

#include <stddef.h>

void sha1(const void *head, size_t head_size, const void *data, size_t size, u8 out[20]);

#endif
