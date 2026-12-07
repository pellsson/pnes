#ifndef __PNES_SHA1_H_DEF__
#define __PNES_SHA1_H_DEF__

#include "types.h"

#include <stddef.h>

// SHA-1 of a buffer followed by a second one (either may be empty).
void sha1(const void *head, size_t head_size, const void *data, size_t size, u8 out[20]);

#endif // __PNES_SHA1_H_DEF__
