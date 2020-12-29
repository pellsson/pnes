#ifndef __EXTERN_H_DEF__
#define __EXTERN_H_DEF__

#include "types.h"

#define errorf(...) printf("[ERR] " __VA_ARGS__)

bool sdl_initialize(i32 width, i32 height);

#endif // __EXTERN_H_DEF__


