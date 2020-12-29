#include "pnes.h"

u8 joy_read_pad(u32 pad)
{
	pnes_errorf("joy_read_pad(%d)\n", pad);
	return 0;
}

void joy_strobe_pad(u32 pad, u8 value)
{
	pnes_errorf("joy_strobe_pad(%d, %02X)\n", pad, value);
}

