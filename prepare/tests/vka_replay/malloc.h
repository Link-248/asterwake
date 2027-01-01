// Host replay builds the device memory tracker. Its unrelated heap log uses Bionic's mallinfo.
#pragma once
#include <stddef.h>
struct mallinfo { size_t uordblks, hblkhd, fordblks; };
static inline struct mallinfo mallinfo(void) { return (struct mallinfo){0}; }
